/*
 * Unit and loopback redirect tests for CORS Origin header tainting and body
 * header stripping after a tainting redirect followed by a 303.
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net/net.h"

static int
check_pure(void)
{
	struct net_url u;
	struct net_url u_cred_same;
	struct net_url u_cred_other;
	struct net_url u_empty_at;
	struct net_url u_empty_colon;
	char *out;
	int err;

	err = net_url_parse("http://127.0.0.1:8080/a", 23U, NULL, &u);
	if (err != 0)
		return 1;
	if (net_url_parse("http://u:p@127.0.0.1:8080/b", 27U, NULL, &u_cred_same) != 0 ||
	    net_url_parse("http://u:p@127.0.0.1:9090/b", 27U, NULL, &u_cred_other) != 0 ||
	    net_url_parse("http://@127.0.0.1:9090/b", 24U, NULL, &u_empty_at) != 0 ||
	    net_url_parse("http://:@127.0.0.1:9090/b", 25U, NULL, &u_empty_colon) != 0)
		return 1;

	/* URL includes credentials: non-empty username or password only. */
	if (net_url_includes_credentials(&u) != 0 ||
	    net_url_includes_credentials(&u_cred_same) != 1 ||
	    net_url_includes_credentials(&u_cred_other) != 1 ||
	    net_url_includes_credentials(&u_empty_at) != 0 ||
	    net_url_includes_credentials(&u_empty_colon) != 0)
		goto fail_creds;

	/* Fetch HTTP-redirect fetch credentials refusal helper. */
	/* Untainted same-origin with credentials -> allowed (0). */
	if (net_http_cors_redirect_credentials_refused(&u, &u_cred_same,
	    "Origin: http://127.0.0.1:8080\r\n", 0, 0) != 0)
		goto fail_creds;
	/* Cross-origin with credentials -> refused (1). */
	if (net_http_cors_redirect_credentials_refused(&u, &u_cred_other,
	    "Origin: http://127.0.0.1:8080\r\n", 0, 0) != 1)
		goto fail_creds;
	/* CORS-tainted returning to same origin with credentials -> refused (1). */
	if (net_http_cors_redirect_credentials_refused(&u, &u_cred_same,
	    "Origin: http://127.0.0.1:8080\r\n", 1, 0) != 1)
		goto fail_creds;
	/* Cross-origin initial URL (Origin != current) with credentials -> refused (1). */
	if (net_http_cors_redirect_credentials_refused(&u_cred_other, &u_cred_other,
	    "Origin: http://127.0.0.1:8080\r\n", 0, 0) != 1)
		goto fail_creds;
	/* Empty "@" / ":@" -> no credentials -> allowed (0). */
	if (net_http_cors_redirect_credentials_refused(&u, &u_empty_at,
	    "Origin: http://127.0.0.1:8080\r\n", 1, 1) != 0 ||
	    net_http_cors_redirect_credentials_refused(&u, &u_empty_colon,
	    "Origin: http://127.0.0.1:8080\r\n", 1, 1) != 0)
		goto fail_creds;
	net_url_release(&u_cred_same);
	net_url_release(&u_cred_other);
	net_url_release(&u_empty_at);
	net_url_release(&u_empty_colon);

	/* Fail-closed when headers are NULL, missing Origin, null, or unparseable. */
	if (net_http_header_origin_same(&u, NULL) != 0)
		goto fail;
	if (net_http_header_origin_same(&u, "Accept: */*\r\n") != 0)
		goto fail;
	if (net_http_header_origin_same(&u, "Origin: null\r\n") != 0)
		goto fail;
	if (net_http_header_origin_same(&u, "Origin: not-a-url\r\n") != 0)
		goto fail;
	if (net_http_header_origin_same(&u, "Origin: http://127.0.0.1:9090\r\n") != 0)
		goto fail;

	/* Matching origin, case-insensitivity, whitespace, and multiple headers. */
	if (net_http_header_origin_same(&u, "Origin: http://127.0.0.1:8080\r\n") != 1)
		goto fail;
	if (net_http_header_origin_same(&u, "oRiGiN:   http://127.0.0.1:8080  \r\n") != 1)
		goto fail;
	if (net_http_header_origin_same(&u, "Accept: */*\r\noRiGiN: http://127.0.0.1:8080\r\nX-Test: 1\r\n") != 1)
		goto fail;

	/* Rewriting Origin to null preserves other headers and handles missing/case-insensitive Origin. */
	out = NULL;
	if (net_http_header_origin_null("Accept: */*\r\noRiGiN: http://127.0.0.1:8080\r\nX-Test: 1\r\n", &out) != 0)
		goto fail;
	if (strcmp(out, "Accept: */*\r\nOrigin: null\r\nX-Test: 1\r\n") != 0) {
		free(out);
		goto fail;
	}
	free(out);

	out = NULL;
	if (net_http_header_origin_null("Accept: */*\r\n", &out) != 0)
		goto fail;
	if (strcmp(out, "Accept: */*\r\nOrigin: null\r\n") != 0) {
		free(out);
		goto fail;
	}
	free(out);

	out = NULL;
	if (net_http_header_origin_null(NULL, &out) != 0)
		goto fail;
	if (strcmp(out, "Origin: null\r\n") != 0) {
		free(out);
		goto fail;
	}
	free(out);

	/* Direct CORS response header checks. */
	if (net_cors_allows_origin("http://127.0.0.1:8080", "Access-Control-Allow-Origin: *\r\n", 32U, 0) != 1)
		goto fail;
	if (net_cors_allows_origin("http://127.0.0.1:8080", "Access-Control-Allow-Origin: *\r\n", 32U, 1) != 0)
		goto fail;
	if (net_cors_allows_origin("http://127.0.0.1:8080",
	    "Access-Control-Allow-Origin: http://127.0.0.1:8080\r\nAccess-Control-Allow-Credentials: true\r\n", 93U, 1) != 1)
		goto fail;
	if (net_cors_allows_origin("http://127.0.0.1:8080",
	    "Access-Control-Allow-Origin: http://127.0.0.1:8080\r\n", 52U, 1) != 0)
		goto fail;
	if (net_cors_allows_origin("null", "Access-Control-Allow-Origin: null\r\n", 35U, 0) != 1)
		goto fail;
	if (net_cors_allows_origin("null", "Access-Control-Allow-Origin: http://127.0.0.1:8080\r\n", 52U, 0) != 0)
		goto fail;
	/* Duplicate Access-Control-Allow-Origin or Access-Control-Allow-Credentials lines must fail. */
	if (net_cors_allows_origin("http://127.0.0.1:8080",
	    "Access-Control-Allow-Origin: *\r\nAccess-Control-Allow-Origin: *\r\n", 64U, 0) != 0)
		goto fail;
	if (net_cors_allows_origin("http://127.0.0.1:8080",
	    "Access-Control-Allow-Origin:\r\nAccess-Control-Allow-Origin: *\r\n", 62U, 0) != 0)
		goto fail;
	if (net_cors_allows_origin("http://127.0.0.1:8080",
	    "Access-Control-Allow-Origin: *\r\nAccess-Control-Allow-Origin:\r\n", 62U, 0) != 0)
		goto fail;
	if (net_cors_allows_origin("http://127.0.0.1:8080",
	    "Access-Control-Allow-Origin: http://127.0.0.1:8080\r\n"
	    "Access-Control-Allow-Credentials: true\r\n"
	    "Access-Control-Allow-Credentials: true\r\n", 132U, 1) != 0)
		goto fail;
	if (net_cors_allows_origin("http://127.0.0.1:8080",
	    "Access-Control-Allow-Origin: http://127.0.0.1:8080\r\n"
	    "Access-Control-Allow-Credentials:\r\n"
	    "Access-Control-Allow-Credentials: true\r\n", 127U, 1) != 0)
		goto fail;

	/* Intermediate-hop CORS redirect checks. */
	/* Same-origin initial hop needs no ACAO. */
	if (net_http_cors_redirect_allowed(&u, "Origin: http://127.0.0.1:8080\r\n", 0, 0,
	    NET_CREDENTIALS_OMIT, "", 0U) != 1)
		goto fail;
	/* Cross-origin initial hop (Origin != url) requires ACAO. */
	if (net_http_cors_redirect_allowed(&u, "Origin: http://127.0.0.1:9090\r\n", 0, 0,
	    NET_CREDENTIALS_OMIT, "", 0U) != 0)
		goto fail;
	if (net_http_cors_redirect_allowed(&u, "Origin: http://127.0.0.1:9090\r\n", 0, 0,
	    NET_CREDENTIALS_OMIT, "Access-Control-Allow-Origin: http://127.0.0.1:9090\r\n", 52U) != 1)
		goto fail;
	/* Missing Origin header (e.g. file: page) checks against "null". */
	if (net_http_cors_redirect_allowed(&u, NULL, 0, 0, NET_CREDENTIALS_OMIT, "", 0U) != 0)
		goto fail;
	if (net_http_cors_redirect_allowed(&u, NULL, 0, 0, NET_CREDENTIALS_OMIT,
	    "Access-Control-Allow-Origin: *\r\n", 32U) != 1)
		goto fail;
	if (net_http_cors_redirect_allowed(&u, NULL, 0, 0, NET_CREDENTIALS_OMIT,
	    "Access-Control-Allow-Origin: null\r\n", 35U) != 1)
		goto fail;
	if (net_http_cors_redirect_allowed(&u, NULL, 0, 0, NET_CREDENTIALS_OMIT,
	    "Access-Control-Allow-Origin: http://127.0.0.1:8080\r\n", 52U) != 0)
		goto fail;
	/* Tainted hop checks against "null", rejecting fixed page origin. */
	if (net_http_cors_redirect_allowed(&u, "Origin: http://127.0.0.1:8080\r\n", 2, 1,
	    NET_CREDENTIALS_OMIT, "Access-Control-Allow-Origin: http://127.0.0.1:8080\r\n", 52U) != 0)
		goto fail;
	if (net_http_cors_redirect_allowed(&u, "Origin: http://127.0.0.1:8080\r\n", 2, 1,
	    NET_CREDENTIALS_OMIT, "Access-Control-Allow-Origin: null\r\n", 35U) != 1)
		goto fail;
	/* Credentialed hop rejects "*" and missing ACAC: true. */
	if (net_http_cors_redirect_allowed(&u, "Origin: http://127.0.0.1:9090\r\n", 0, 0,
	    NET_CREDENTIALS_INCLUDE, "Access-Control-Allow-Origin: *\r\n", 32U) != 0)
		goto fail;
	if (net_http_cors_redirect_allowed(&u, "Origin: http://127.0.0.1:9090\r\n", 0, 0,
	    NET_CREDENTIALS_INCLUDE, "Access-Control-Allow-Origin: http://127.0.0.1:9090\r\n", 52U) != 0)
		goto fail;
	if (net_http_cors_redirect_allowed(&u, "Origin: http://127.0.0.1:9090\r\n", 0, 0,
	    NET_CREDENTIALS_INCLUDE,
	    "Access-Control-Allow-Origin: http://127.0.0.1:9090\r\nAccess-Control-Allow-Credentials: true\r\n", 93U) != 1)
		goto fail;

	net_url_release(&u);
	return 0;

fail_creds:
	net_url_release(&u_cred_same);
	net_url_release(&u_cred_other);
	net_url_release(&u_empty_at);
	net_url_release(&u_empty_colon);
fail:
	net_url_release(&u);
	return 1;
}

static int
check_post_taint_303(
	const char *start_url,
	const char *origin_a)
{
	struct net_send send;
	struct net_response response;
	char headers[256];
	const unsigned char body[] = "hello";
	int err;

	snprintf(headers, sizeof(headers), "Origin: %s\r\nContent-Type: text/plain\r\nContent-Length: 5\r\n", origin_a);
	memset(&send, 0, sizeof(send));
	send.method = "POST";
	send.headers = headers;
	send.body = body;
	send.body_length = 5U;
	send.mode = NET_MODE_CORS;
	send.credentials = NET_CREDENTIALS_OMIT;
	send.keep_kind = 1;

	net_response_init(&response);
	err = net_http_fetch_send(NULL, start_url, &send, &response);
	if (err != 0 || response.status != 200 || response.origin_tainted != 1 ||
	    response.body.length != 2U || memcmp(response.body.data, "OK", 2U) != 0) {
		fprintf(stderr, "post_taint_303 failed: err=%d status=%d tainted=%d body=%.*s\n",
		    err, response.status, response.origin_tainted, (int)response.body.length,
		    response.body.data != NULL ? (const char *)response.body.data : "");
		net_response_release(&response);
		return 1;
	}
	net_response_release(&response);
	return 0;
}

int
main(
	int argc,
	char **argv)
{
	if (check_pure() != 0) {
		printf("browser-http-origin-taint-host-test: FAIL (pure)\n");
		return 1;
	}
	if (argc >= 3 && check_post_taint_303(argv[1], argv[2]) != 0) {
		printf("browser-http-origin-taint-host-test: FAIL (post-taint-303)\n");
		return 1;
	}
	printf("browser-http-origin-taint-host-test: PASS\n");
	return 0;
}
