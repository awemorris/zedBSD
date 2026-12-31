#!/usr/bin/env python3
"""Upload build caches and OS releases to Cloudflare R2 (S3 API) and update releases.json."""

import argparse
import datetime
import hashlib
import hmac
import json
import os
import random
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
import xml.etree.ElementTree as ET
from collections.abc import Callable

DEFAULT_ENDPOINT = "https://feed805b419c4c174a5118a4df81e2b6.r2.cloudflarestorage.com"
DEFAULT_BUCKET = "zedbsd-releases"
DEFAULT_PUBLIC_URL = "https://pub-963f6fc4b65f454bbbe43eb2389d3a1b.r2.dev"
MULTIPART_THRESHOLD = 32 * 1024 * 1024
PART_SIZE = 32 * 1024 * 1024

# How many of the newest nightlies and of the newest UAT releases stay; the older ones are deleted.
# A tag of another form (an official release) is never deleted.
KEEP_PER_KIND = 2

# How often the update of releases.json is tried again when another run changed it in between.
UPDATE_TRIES = 20

# Two releases can be made at the same time.  The files of the one that is still uploading are in the bucket
# before releases.json names it, so files younger than this are left for a later run.
PRUNE_MIN_AGE = datetime.timedelta(minutes=15)
TAG_KINDS = (
    ("nightly", re.compile(r"nightly-[0-9]+")),
    ("uat", re.compile(r"r[0-9]+-uat-[0-9]+(-acc)?")),
)


class ChangedError(RuntimeError):
    """The object is no longer the one that was read, so it was not written."""


def sign(key: bytes, msg: str) -> bytes:
    return hmac.new(key, msg.encode("utf-8"), hashlib.sha256).digest()


class R2Client:
    """Minimal SigV4 S3 client for Cloudflare R2 using Python stdlib only."""

    def __init__(self, access_key: str, secret_key: str, endpoint: str, bucket: str, public_url: str):
        parsed = urllib.parse.urlparse(endpoint.rstrip("/"))
        self.scheme = parsed.scheme or "https"
        self.host = parsed.netloc
        self.access_key = access_key
        self.secret_key = secret_key
        self.bucket = bucket
        self.public_url = public_url.rstrip("/")

    def _request(
        self,
        method: str,
        key: str,
        query: str = "",
        body: bytes = b"",
        content_type: str | None = None,
        extra_headers: dict[str, str] | None = None,
    ) -> tuple[int, dict[str, str], bytes]:
        now = datetime.datetime.now(datetime.timezone.utc)
        amz_date = now.strftime("%Y%m%dT%H%M%SZ")
        date_stamp = now.strftime("%Y%m%d")

        quoted_key = urllib.parse.quote(key.lstrip("/"), safe="/-_.~")
        canonical_uri = f"/{self.bucket}/{quoted_key}" if quoted_key else f"/{self.bucket}"
        payload_hash = hashlib.sha256(body).hexdigest()

        headers = {
            "host": self.host,
            "x-amz-content-sha256": payload_hash,
            "x-amz-date": amz_date,
        }
        if content_type:
            headers["content-type"] = content_type
        if extra_headers:
            for k, v in extra_headers.items():
                headers[k.lower()] = v

        sorted_keys = sorted(headers.keys())
        canonical_headers = "".join(f"{k}:{headers[k]}\n" for k in sorted_keys)
        signed_headers = ";".join(sorted_keys)
        canonical_req = f"{method}\n{canonical_uri}\n{query}\n{canonical_headers}\n{signed_headers}\n{payload_hash}"

        scope = f"{date_stamp}/auto/s3/aws4_request"
        string_to_sign = (
            f"AWS4-HMAC-SHA256\n{amz_date}\n{scope}\n"
            + hashlib.sha256(canonical_req.encode("utf-8")).hexdigest()
        )
        k_date = sign(("AWS4" + self.secret_key).encode("utf-8"), date_stamp)
        k_region = sign(k_date, "auto")
        k_service = sign(k_region, "s3")
        k_signing = sign(k_service, "aws4_request")
        signature = hmac.new(k_signing, string_to_sign.encode("utf-8"), hashlib.sha256).hexdigest()

        auth = (
            f"AWS4-HMAC-SHA256 Credential={self.access_key}/{scope}, "
            f"SignedHeaders={signed_headers}, Signature={signature}"
        )
        req_headers = {k: v for k, v in headers.items() if k != "host"}
        req_headers["Authorization"] = auth

        url = f"{self.scheme}://{self.host}{canonical_uri}"
        if query:
            url = f"{url}?{query}"

        req = urllib.request.Request(url, data=body if method in ("PUT", "POST") else None, headers=req_headers, method=method)
        try:
            with urllib.request.urlopen(req, timeout=300) as resp:
                return resp.status, {k.lower(): v for k, v in resp.headers.items()}, resp.read()
        except urllib.error.HTTPError as err:
            err_body = err.read().decode("utf-8", errors="replace")
            # 412: the condition of the write does not hold.  409: another write of the object was under way.
            if method == "PUT" and err.code in (409, 412):
                raise ChangedError(f"S3 {method} {canonical_uri}: {err.code}") from err
            raise RuntimeError(f"S3 {method} {canonical_uri}?{query} failed: {err.code} {err_body}") from err

    def get_object_optional(self, key: str) -> tuple[bytes, str] | None:
        """The object with its ETag, or None when there is no such object."""
        try:
            _, headers, data = self._request("GET", key)
        except RuntimeError as err:
            if " 404 " in str(err) or "NoSuchKey" in str(err):
                return None
            raise
        etag = headers.get("etag", "")
        if not etag:
            raise RuntimeError(f"Missing ETag for {key}")
        return data, etag

    def list_objects(self, prefix: str) -> list[tuple[str, datetime.datetime]]:
        """The key and the time of the upload of every object under a prefix."""
        objects: list[tuple[str, datetime.datetime]] = []
        token = ""
        while True:
            # The signature wants the query's names in order.
            query = f"list-type=2&prefix={urllib.parse.quote(prefix, safe='')}"
            if token:
                query = f"continuation-token={urllib.parse.quote(token, safe='')}&{query}"
            _, _, data = self._request("GET", "", query=query)
            root = ET.fromstring(data)
            ns = root.tag.split("}", 1)[0] + "}" if root.tag.startswith("{") else ""
            for el in root.findall(f"{ns}Contents"):
                key = el.findtext(f"{ns}Key")
                modified = el.findtext(f"{ns}LastModified")
                if not key or not modified:
                    raise RuntimeError("Missing Key or LastModified in a listing")
                objects.append((key, datetime.datetime.fromisoformat(modified.replace("Z", "+00:00"))))
            if root.findtext(f"{ns}IsTruncated") != "true":
                return objects
            token = root.findtext(f"{ns}NextContinuationToken") or ""
            if not token:
                raise RuntimeError("Missing NextContinuationToken in a truncated listing")

    def delete_object(self, key: str) -> None:
        self._request("DELETE", key)

    def put_bytes(
        self,
        key: str,
        data: bytes,
        content_type: str = "application/octet-stream",
        cache_control: str | None = None,
        condition: dict[str, str] | None = None,
    ) -> None:
        """Write an object; with a condition (If-Match or If-None-Match) ChangedError tells that it does not hold."""
        extra = dict(condition or {})
        if cache_control:
            extra["cache-control"] = cache_control
        self._request("PUT", key, body=data, content_type=content_type, extra_headers=extra)

    def upload_file(self, path: str, key: str, content_type: str = "application/octet-stream") -> tuple[int, str]:
        size = os.path.getsize(path)
        sha256 = hashlib.sha256()
        with open(path, "rb") as f:
            while True:
                chunk = f.read(1024 * 1024)
                if not chunk:
                    break
                sha256.update(chunk)
        digest = sha256.hexdigest()

        if size <= MULTIPART_THRESHOLD:
            with open(path, "rb") as f:
                self.put_bytes(key, f.read(), content_type=content_type)
            return size, digest

        # Multipart upload for large tarballs / images.
        _, _, init_xml = self._request("POST", key, query="uploads=", content_type=content_type)
        root = ET.fromstring(init_xml)
        ns = ""
        if root.tag.startswith("{"):
            ns = root.tag.split("}", 1)[0] + "}"
        upload_id_el = root.find(f"{ns}UploadId")
        if upload_id_el is None or not upload_id_el.text:
            raise RuntimeError(f"Missing UploadId in response: {init_xml!r}")
        upload_id = upload_id_el.text
        q_upload_id = urllib.parse.quote(upload_id, safe="")

        parts: list[tuple[int, str]] = []
        try:
            with open(path, "rb") as f:
                part_num = 1
                while True:
                    chunk = f.read(PART_SIZE)
                    if not chunk:
                        break
                    query = f"partNumber={part_num}&uploadId={q_upload_id}"
                    _, resp_headers, _ = self._request("PUT", key, query=query, body=chunk)
                    etag = resp_headers.get("etag", "")
                    if not etag:
                        raise RuntimeError(f"Missing ETag for part {part_num}")
                    parts.append((part_num, etag))
                    print(f"  uploaded {key} part {part_num} ({len(chunk)} bytes)", flush=True)
                    part_num += 1

            xml_parts = "".join(
                f"<Part><PartNumber>{num}</PartNumber><ETag>{etag}</ETag></Part>"
                for num, etag in parts
            )
            complete_body = f"<CompleteMultipartUpload>{xml_parts}</CompleteMultipartUpload>".encode("utf-8")
            self._request("POST", key, query=f"uploadId={q_upload_id}", body=complete_body, content_type="application/xml")
        except Exception:
            try:
                self._request("DELETE", key, query=f"uploadId={q_upload_id}")
            except Exception:
                pass
            raise

        return size, digest


def build_client(args: argparse.Namespace) -> R2Client:
    access_key = os.environ.get("R2_ACCESS_KEY_ID", "")
    secret_key = os.environ.get("R2_SECRET_ACCESS_KEY", "")
    if not access_key or not secret_key:
        raise SystemExit("error: R2_ACCESS_KEY_ID and R2_SECRET_ACCESS_KEY must be set")
    endpoint = os.environ.get("R2_ENDPOINT", DEFAULT_ENDPOINT)
    bucket = os.environ.get("R2_BUCKET", DEFAULT_BUCKET)
    public_url = os.environ.get("R2_PUBLIC_URL", DEFAULT_PUBLIC_URL)
    return R2Client(access_key, secret_key, endpoint, bucket, public_url)


def cmd_upload(args: argparse.Namespace) -> int:
    client = build_client(args)
    size, digest = client.upload_file(args.file, args.key)
    print(f"Uploaded {args.file} -> {client.public_url}/{args.key} (size={size}, sha256={digest})")
    return 0


def tag_kind(tag: str) -> str | None:
    """The kind of a release whose old ones are deleted, or None for one that always stays."""
    for kind, pattern in TAG_KINDS:
        if pattern.fullmatch(tag):
            return kind
    return None


def tag_order(tag: str) -> tuple[int, ...]:
    """The numbers of a nightly's or a UAT release's tag, which grow with the commits that were built.

    The time of a release does not order them: two builds can end in the other order than their commits.
    """
    return tuple(int(number) for number in re.findall(r"[0-9]+", tag))


def commit_time(text: str) -> str:
    """An ISO 8601 time with an offset, in the form of releases.json, which sysinst compares as text."""
    try:
        moment = datetime.datetime.fromisoformat(text.replace("Z", "+00:00"))
    except ValueError as err:
        raise argparse.ArgumentTypeError(f"not an ISO 8601 time: {text!r}") from err
    if moment.tzinfo is None:
        raise argparse.ArgumentTypeError(f"the time has no offset: {text!r}")
    return moment.astimezone(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def official_nightlies(github: list[dict]) -> set[str]:
    """The nightlies that were made official releases, from the list of `gh release list --json`.

    Such a nightly keeps its tag and is no longer a prerelease on GitHub.  releases.json does not learn of it.
    """
    return {r["tagName"] for r in github if tag_kind(r["tagName"]) == "nightly" and not r["isPrerelease"]}


def newest_releases(releases: list[dict], official: set[str]) -> list[dict]:
    """The releases that stay, newest first: the newest of each kind, the official ones and every other one."""
    old: set[str] = set()
    for kind, _ in TAG_KINDS:
        tags = {r.get("tag_name", "") for r in releases} - official
        ordered = sorted((tag for tag in tags if tag_kind(tag) == kind), key=tag_order, reverse=True)
        old.update(ordered[KEEP_PER_KIND:])
    ordered_releases = sorted(releases, key=lambda r: r.get("published_at", ""), reverse=True)
    return [release for release in ordered_releases if release.get("tag_name", "") not in old]


def old_release_keys(
    objects: list[tuple[str, datetime.datetime]], releases: list[dict], official: set[str], now: datetime.datetime
) -> list[str]:
    """The keys under releases/ of the nightlies and UAT releases that neither stay nor are official.

    The files of a release uploaded within PRUNE_MIN_AGE are not among them: it may not be in releases.json yet.
    """
    named = {release.get("tag_name") for release in releases} | official
    unnamed: dict[str, list[tuple[str, datetime.datetime]]] = {}
    for key, modified in objects:
        parts = key.split("/", 2)
        if len(parts) != 3 or parts[0] != "releases":
            continue
        if tag_kind(parts[1]) is not None and parts[1] not in named:
            unnamed.setdefault(parts[1], []).append((key, modified))
    old = []
    for files in unnamed.values():
        if now - max(modified for _, modified in files) >= PRUNE_MIN_AGE:
            old += [key for key, _ in files]
    return old


def read_releases(client: R2Client) -> tuple[list[dict], dict[str, str]]:
    """The releases of releases.json, and the condition under which it is still the one that was read."""
    found = client.get_object_optional("releases.json")
    if found is None:
        return [], {"if-none-match": "*"}
    raw, etag = found
    releases = json.loads(raw.decode("utf-8")) if raw else []
    return releases if isinstance(releases, list) else [], {"if-match": etag}


def update_releases(client: R2Client, change: Callable[[list[dict]], list[dict]]) -> list[dict]:
    """Write what change makes of releases.json's releases, and return it.

    Another run can write the list between the read and the write.  The write is refused then, and change is
    applied to the new list, so that no run loses the release of another.
    """
    for _ in range(UPDATE_TRIES):
        before, condition = read_releases(client)
        releases = change(before)
        if releases == before:
            return releases
        payload = json.dumps(releases, indent=2).encode("utf-8")
        try:
            client.put_bytes(
                "releases.json", payload, content_type="application/json", cache_control="max-age=60", condition=condition
            )
        except ChangedError:
            print("releases.json was changed by another run; reading it again", flush=True)
            time.sleep(random.uniform(0.2, 2.0))
            continue
        print(f"Updated {client.public_url}/releases.json ({len(releases)} releases)")
        return releases
    raise SystemExit("error: releases.json was changed by other runs each time; it was not written")


def cmd_prune(args: argparse.Namespace) -> int:
    with open(args.github, encoding="utf-8") as f:
        github = json.load(f)
    if not github:
        raise SystemExit("error: the GitHub list names no release; nothing is deleted")
    official = official_nightlies(github)
    client = build_client(args)

    def without_old(before: list[dict]) -> list[dict]:
        releases = newest_releases(before, official)
        if not releases:
            raise SystemExit("error: releases.json names no release; nothing is deleted")
        return releases

    # The list first, so that it never names a file that is gone.
    if args.dry_run:
        releases = without_old(read_releases(client)[0])
    else:
        releases = update_releases(client, without_old)
    now = datetime.datetime.now(datetime.timezone.utc)
    old = old_release_keys(client.list_objects("releases/"), releases, official, now)
    print("Keeping: " + " ".join(release["tag_name"] for release in releases))
    if args.dry_run:
        for key in old:
            print(f"Would delete {key}")
        return 0
    for key in old:
        client.delete_object(key)
        print(f"Deleted {key}", flush=True)
    return 0


def cmd_old_tags(args: argparse.Namespace) -> int:
    """Print the tags of the old releases in the list that `gh release list --json` gives on the standard input."""
    github = json.load(sys.stdin)
    releases = [{"tag_name": r["tagName"], "published_at": r["publishedAt"]} for r in github]
    kept = [release["tag_name"] for release in newest_releases(releases, official_nightlies(github))]
    for release in releases:
        if release["tag_name"] not in kept:
            print(release["tag_name"])
    return 0


def cmd_publish_release(args: argparse.Namespace) -> int:
    client = build_client(args)
    assets = []
    for path in args.files:
        name = os.path.basename(path)
        key = f"releases/{args.tag}/{name}"
        print(f"Uploading {path} -> {key}...", flush=True)
        size, digest = client.upload_file(path, key)
        assets.append(
            {
                "name": name,
                "size": size,
                "digest": f"sha256:{digest}",
                "browser_download_url": f"{client.public_url}/{key}",
            }
        )

    entry = {
        "tag_name": args.tag,
        "name": args.name or args.tag,
        "published_at": args.published_at,
        "draft": False,
        "prerelease": bool(args.prerelease),
        "assets": assets,
    }

    def with_entry(before: list[dict]) -> list[dict]:
        releases = [r for r in before if r.get("tag_name") != args.tag]
        releases.append(entry)
        releases.sort(key=lambda r: r.get("published_at", ""), reverse=True)
        return releases

    update_releases(client, with_entry)
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_up = sub.add_parser("upload", help="Upload one file to R2")
    p_up.add_argument("file", help="Local file path")
    p_up.add_argument("key", help="Destination object key in bucket")
    p_up.set_defaults(func=cmd_upload)

    p_rel = sub.add_parser("publish-release", help="Upload release assets and update releases.json")
    p_rel.add_argument("--tag", required=True)
    p_rel.add_argument("--name", default="")
    p_rel.add_argument(
        "--commit-time",
        dest="published_at",
        type=commit_time,
        required=True,
        help="The time of the commit that was built (git log -1 --format=%%cI), written as published_at: "
        "sysinst takes the release with the latest one as the newest",
    )
    p_rel.add_argument("--prerelease", action="store_true")
    p_rel.add_argument("files", nargs="+")
    p_rel.set_defaults(func=cmd_publish_release)

    p_prune = sub.add_parser("prune", help="Delete the old nightlies and UAT releases")
    p_prune.add_argument("--github", required=True, help="The file with the GitHub release list (JSON), which tells the official releases")
    p_prune.add_argument("--dry-run", action="store_true", help="Only print what would be deleted")
    p_prune.set_defaults(func=cmd_prune)

    p_old = sub.add_parser("old-tags", help="Print the old nightly and UAT tags of a GitHub release list (JSON on stdin)")
    p_old.set_defaults(func=cmd_old_tags)

    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
