/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the PDF helper on zedBSD: starts /usr/libexec/keiland-pdf
 * in its sandbox the way a program that shows a document does (two pipes
 * and a shared file of the tiles' pixels) and checks what it answers.
 *
 *   pdfhelpertest [HELPER]
 *
 * 1. A one-page document: OPEN, SIZES, TILE, the colour of fixed points of
 *    the tile, and the helper's end when the requests end.
 * 2. A smaller limit of memory: a document too large for it is told NOMEM.
 * 3. A document of 8 MiB is sent; the time it took is printed (no check).
 * 4. A page that takes longer than 2 s of processor time: the helper is
 *    ended by a signal, its time (wait4's rusage) between 1 and 4 s; the
 *    signal and the time are printed.
 * 5. Text in fonts the document does not carry: in Helvetica it is drawn
 *    with a font of the helper's (pixels that are not white); in Symbol,
 *    which the helper has none for, the helper stays alive.
 * 6. The helper started without a sandbox ends with status 70.
 *
 * A test that has not finished in TEST_TIMEOUT seconds fails.
 *
 * Each line is "PDFHELPER ..." on standard output; the last is
 * "PDFHELPER PASS" (status 0) or "PDFHELPER FAIL n of m" (status 1).
 */

#include "include/libc/sandbox.h"
#include "userland/desktop/pdfhelper/protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The helper, as installed. */
#define TEST_HELPER	"/usr/libexec/keiland-pdf"

/* The name the shared file has for a moment. */
#define TEST_SHM	"/pdfhelpertest-slots"

/* The limits of an ordinary start, and of the small one. */
#define TEST_MEMORY	(512ULL * 1024U * 1024U)
#define TEST_MEMORY_SMALL	(64ULL * 1024U * 1024U)
#define TEST_CPU	600U
#define TEST_CPU_SHORT	2U

/* The seconds the whole test may take. */
#define TEST_TIMEOUT	120U

/* The padding of the large document, and the fills of the slow page. */
#define TEST_PADDING	(8U * 1024U * 1024U)
#define TEST_FILLS	200000U

/* A helper started: its process, the two pipes' ends and the shared file. */
struct test_helper {
	pid_t pid;
	int request;
	int reply;
	int slots;
};

/* A document being made: its bytes, and where each object starts. */
struct test_document {
	char *bytes;
	size_t length;
	size_t capacity;
};

/* The checks run and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The helper's image, open, and its path. */
static int test_image;
static const char *test_path;

/* The sequence number of the last request. */
static uint32_t test_sequence;

int main(int argc, char **argv);
static void test_timeout(int signal_number);
static void test_check(int passed, const char *what);
static void test_append(struct test_document *document, const void *bytes, size_t length);
static void test_text(struct test_document *document, const char *text);
static void test_make(struct test_document *document, unsigned width, unsigned height, const char *content, size_t length, const char *font, size_t padding);
static int test_start(struct test_helper *helper, uint64_t memory, uint64_t cpu);
static int test_send(int descriptor, const void *bytes, size_t length);
static int test_receive(int descriptor, void *bytes, size_t length);
static int test_request(struct test_helper *helper, struct pdfp_message *request, struct pdfp_message *reply, void *payload, uint32_t page_count);
static int test_open(struct test_helper *helper, const void *bytes, uint64_t length, size_t sent, struct pdfp_message *reply);
static void test_end(struct test_helper *helper, int *status, struct rusage *usage);
static void test_page(void);
static void test_memory(void);
static void test_large(void);
static void test_processor(void);
static void test_fonts(void);
static void test_font(const char *font, int drawn);
static void test_unconfined(void);

/*
 * Runs every part and reports the result.
 */
int
main(
	int argc,
	char **argv)
{
	/* Lines reach the output as they are made, even if the test is ended. */
	(void)setvbuf(stdout, NULL, _IOLBF, 0);

	/* A helper that does not answer must not stop the run without a line. */
	(void)signal(SIGALRM, test_timeout);
	(void)alarm(TEST_TIMEOUT);

	/* The helper's image; a helper that ends early must not end the test by SIGPIPE. */
	test_path = TEST_HELPER;
	if (argc == 2)
		test_path = argv[1];
	(void)signal(SIGPIPE, SIG_IGN);
	test_image = open(test_path, O_RDONLY);
	if (test_image < 0) {
		printf("PDFHELPER FAIL open %s errno=%d\n", test_path, errno);
		return 1;
	}

	/* The parts. */
	test_page();
	test_memory();
	test_large();
	test_processor();
	test_fonts();
	test_unconfined();
	close(test_image);

	/* A failure. */
	if (test_failures != 0U) {
		printf("PDFHELPER FAIL %u of %u\n", test_failures, test_checks);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("PDFHELPER PASS\n");
	return 0;
}

/* Ends a test that took too long, saying so (only calls a signal may make). */
static void
test_timeout(
	int signal_number)
{
	static const char line[] = "PDFHELPER FAIL timed out\n";

	/* The line, then the end; the helper ends at the end of its pipes or of its time. */
	(void)signal_number;
	(void)write(1, line, sizeof(line) - 1U);
	_exit(1);
}

/* Counts a check and says a failed one. */
static void
test_check(
	int passed,
	const char *what)
{
	/* Counted. */
	test_checks++;
	if (passed)
		return;

	/* The failure, named. */
	test_failures++;
	printf("PDFHELPER failed: %s (errno=%d)\n", what, errno);
}

/* Adds bytes to a document; the test cannot go on without memory. */
static void
test_append(
	struct test_document *document,
	const void *bytes,
	size_t length)
{
	size_t capacity;
	char *grown;

	/* Room for them. */
	if (document->length + length > document->capacity) {
		capacity = (document->length + length) * 2U + 4096U;
		grown = realloc(document->bytes, capacity);
		if (grown == NULL) {
			printf("PDFHELPER FAIL no memory\n");
			exit(1);
		}
		document->bytes = grown;
		document->capacity = capacity;
	}

	/* The bytes. */
	memcpy(document->bytes + document->length, bytes, length);
	document->length += length;
}

/* Adds a string to a document. */
static void
test_text(
	struct test_document *document,
	const char *text)
{
	/* Its bytes, without the NUL. */
	test_append(document, text, strlen(text));
}

/*
 * Makes a one-page PDF of width by height points with a content stream, the
 * font F1 (a Type 1 font of that name the document does not carry) when font
 * is not NULL, and an unused object of padding bytes.
 */
static void
test_make(
	struct test_document *document,
	unsigned width,
	unsigned height,
	const char *content,
	size_t length,
	const char *font,
	size_t padding)
{
	char line[256];
	char filler[4096];
	size_t offsets[7];
	size_t xref;
	size_t left;
	size_t piece;
	unsigned objects;
	unsigned number;

	/* The catalog, the pages, the page and its content. */
	memset(document, 0, sizeof(*document));
	test_text(document, "%PDF-1.7\n");
	offsets[1] = document->length;
	test_text(document, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
	offsets[2] = document->length;
	snprintf(line, sizeof(line), "2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 %u %u] >>\nendobj\n", width, height);
	test_text(document, line);
	offsets[3] = document->length;
	if (font != NULL)
		test_text(document, "3 0 obj\n<< /Type /Page /Parent 2 0 R /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>\nendobj\n");
	else
		test_text(document, "3 0 obj\n<< /Type /Page /Parent 2 0 R /Contents 4 0 R /Resources << >> >>\nendobj\n");
	offsets[4] = document->length;
	snprintf(line, sizeof(line), "4 0 obj\n<< /Length %lu >>\nstream\n", (unsigned long)length);
	test_text(document, line);
	test_append(document, content, length);
	test_text(document, "\nendstream\nendobj\n");
	objects = 4U;

	/* The font, one the document names and does not carry. */
	if (font != NULL) {
		objects++;
		offsets[objects] = document->length;
		snprintf(line, sizeof(line), "%u 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /%s >>\nendobj\n", objects, font);
		test_text(document, line);
	}

	/* The padding, a stream nothing refers to. */
	if (padding != 0U) {
		objects++;
		offsets[objects] = document->length;
		snprintf(line, sizeof(line), "%u 0 obj\n<< /Length %lu >>\nstream\n", objects, (unsigned long)padding);
		test_text(document, line);
		memset(filler, 'p', sizeof(filler));
		for (left = padding; left != 0U; left -= piece) {
			piece = sizeof(filler);
			if (left < piece)
				piece = left;
			test_append(document, filler, piece);
		}
		test_text(document, "\nendstream\nendobj\n");
	}

	/* The cross-reference table and the trailer. */
	xref = document->length;
	snprintf(line, sizeof(line), "xref\n0 %u\n0000000000 65535 f \n", objects + 1U);
	test_text(document, line);
	for (number = 1U; number <= objects; number++) {
		snprintf(line, sizeof(line), "%010lu 00000 n \n", (unsigned long)offsets[number]);
		test_text(document, line);
	}
	snprintf(line, sizeof(line), "trailer\n<< /Size %u /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", objects + 1U, (unsigned long)xref);
	test_text(document, line);
}

/* Starts the helper with limits of memory and processor time; 0, or -1. */
static int
test_start(
	struct test_helper *helper,
	uint64_t memory,
	uint64_t cpu)
{
	struct sandbox_spawn request;
	struct sandbox_fd files[3];
	char *argv[2];
	int down[2];
	int up[2];
	int error;

	/* The shared file, with no name once it is open. */
	helper->pid = -1;
	helper->slots = shm_open(TEST_SHM, O_RDWR | O_CREAT | O_EXCL, 0600);
	if (helper->slots < 0)
		return -1;
	(void)shm_unlink(TEST_SHM);
	error = ftruncate(helper->slots, (off_t)PDFP_SLOT_FILE_BYTES);
	if (error != 0)
		return -1;

	/* The two pipes. */
	error = pipe(down);
	if (error != 0)
		return -1;
	error = pipe(up);
	if (error != 0)
		return -1;

	/* The request: the pipes and the shared file at the helper's numbers. */
	files[0].from = down[0];
	files[0].to = PDFP_FD_REQUEST;
	files[1].from = up[1];
	files[1].to = PDFP_FD_REPLY;
	files[2].from = helper->slots;
	files[2].to = PDFP_FD_SLOTS;
	argv[0] = (char *)test_path;
	argv[1] = NULL;
	memset(&request, 0, sizeof(request));
	request.size = sizeof(request);
	request.image = test_image;
	request.fd_count = 3U;
	request.fds = (uint64_t)(uintptr_t)files;
	request.argv = (uint64_t)(uintptr_t)argv;
	request.memory_max = memory;
	request.cpu_seconds = cpu;
	request.write_max = PDFP_SLOT_FILE_BYTES;
	helper->pid = sandbox_spawn(&request);

	/* The helper's ends are its own. */
	close(down[0]);
	close(up[1]);
	helper->request = down[1];
	helper->reply = up[0];
	if (helper->pid < 0)
		return -1;

	/* Succeeded: the helper runs. */
	return 0;
}

/* Writes all the bytes; 0, or -1. */
static int
test_send(
	int descriptor,
	const void *bytes,
	size_t length)
{
	const char *at;
	ssize_t sent;
	size_t done;

	/* Piece by piece. */
	at = bytes;
	for (done = 0; done < length; done += (size_t)sent) {
		sent = write(descriptor, at + done, length - done);
		if (sent <= 0)
			return -1;
	}

	/* Succeeded: all sent. */
	return 0;
}

/* Reads exactly length bytes; 0, or -1 at the end or a failure. */
static int
test_receive(
	int descriptor,
	void *bytes,
	size_t length)
{
	char *at;
	ssize_t got;
	size_t done;

	/* Piece by piece. */
	at = bytes;
	for (done = 0; done < length; done += (size_t)got) {
		got = read(descriptor, at + done, length - done);
		if (got <= 0)
			return -1;
	}

	/* Succeeded: all read. */
	return 0;
}

/* Sends a request and reads its answer, which must answer it; 0, or -1. */
static int
test_request(
	struct test_helper *helper,
	struct pdfp_message *request,
	struct pdfp_message *reply,
	void *payload,
	uint32_t page_count)
{
	unsigned char header[PDFP_HEADER_SIZE];
	int error;
	int matches;

	/* The request. */
	test_sequence++;
	request->sequence = test_sequence;
	pdfp_encode(request, header);
	error = test_send(helper->request, header, sizeof(header));
	if (error != 0)
		return -1;

	/* The answer's header, checked. */
	error = test_receive(helper->reply, header, sizeof(header));
	if (error != 0)
		return -1;
	error = pdfp_decode_reply(header, reply);
	if (error != 0)
		return -1;
	matches = pdfp_reply_matches(request, reply, page_count);
	if (!matches)
		return -1;

	/* Its payload. */
	if (reply->payload_length != 0U) {
		error = test_receive(helper->reply, payload, reply->payload_length);
		if (error != 0)
			return -1;
	}

	/* Succeeded: the request is answered. */
	return 0;
}

/* Sends OPEN with length in its header and sent bytes of the document; 0 with the answer, or -1. */
static int
test_open(
	struct test_helper *helper,
	const void *bytes,
	uint64_t length,
	size_t sent,
	struct pdfp_message *reply)
{
	struct pdfp_message request;
	unsigned char header[PDFP_HEADER_SIZE];
	int error;
	int matches;

	/* The header and the document's bytes. */
	memset(&request, 0, sizeof(request));
	request.kind = PDFP_OPEN;
	test_sequence++;
	request.sequence = test_sequence;
	request.file_length = length;
	pdfp_encode(&request, header);
	error = test_send(helper->request, header, sizeof(header));
	if (error != 0)
		return -1;
	error = test_send(helper->request, bytes, sent);
	if (error != 0)
		return -1;

	/* The answer. */
	error = test_receive(helper->reply, header, sizeof(header));
	if (error != 0)
		return -1;
	error = pdfp_decode_reply(header, reply);
	if (error != 0)
		return -1;
	matches = pdfp_reply_matches(&request, reply, 0U);
	if (!matches)
		return -1;

	/* Succeeded: the document's status is in the reply. */
	return 0;
}

/* Closes the requests, collects the helper and closes the rest. */
static void
test_end(
	struct test_helper *helper,
	int *status,
	struct rusage *usage)
{
	pid_t collected;

	/* The end of the requests, then the process. */
	close(helper->request);
	collected = wait4(helper->pid, status, 0, usage);
	test_check(collected == helper->pid, "wait for the helper");
	close(helper->reply);
	close(helper->slots);
}

/* A one-page document: its size, a tile's colours and the helper's end. */
static void
test_page(void)
{
	static const char content[] = "1 0 0 rg 0 0 100 100 re f 0 0 1 rg 100 0 100 100 re f\n";
	struct test_document document;
	struct test_helper helper;
	struct pdfp_message request;
	struct pdfp_message reply;
	struct rusage usage;
	unsigned char entry[PDFP_SIZES_ENTRY];
	uint32_t *pixels;
	float width;
	float height;
	ssize_t got;
	int status;
	int error;

	/* The document and the helper. */
	test_make(&document, 200U, 100U, content, sizeof(content) - 1U, NULL, 0U);
	error = test_start(&helper, TEST_MEMORY, TEST_CPU);
	test_check(error == 0, "start");
	if (error != 0)
		return;

	/* OPEN. */
	error = test_open(&helper, document.bytes, document.length, document.length, &reply);
	test_check(error == 0 && reply.status == PDFP_OK && reply.page_count == 1U, "open one page");

	/* SIZES. */
	memset(&request, 0, sizeof(request));
	request.kind = PDFP_SIZES;
	request.count = 1U;
	error = test_request(&helper, &request, &reply, entry, 1U);
	width = 0.0f;
	height = 0.0f;
	if (error == 0)
		pdfp_size_decode(entry, &width, &height);
	test_check(width == 200.0f && height == 100.0f, "size of the page");

	/* TILE: the left half red, the right half blue. */
	memset(&request, 0, sizeof(request));
	request.kind = PDFP_TILE;
	request.scale = 1.0f;
	request.width = 200U;
	request.height = 100U;
	error = test_request(&helper, &request, &reply, NULL, 1U);
	test_check(error == 0 && reply.status == PDFP_OK && reply.blank == 0U, "tile");
	pixels = malloc(200U * 100U * sizeof(*pixels));
	got = -1;
	if (pixels != NULL)
		got = pread(helper.slots, pixels, 200U * 100U * sizeof(*pixels), 0);
	test_check(got == (ssize_t)(200U * 100U * sizeof(*pixels)), "read the tile");
	if (got == (ssize_t)(200U * 100U * sizeof(*pixels))) {
		test_check(pixels[50U * 200U + 50U] == 0xffff0000U, "red on the left");
		test_check(pixels[50U * 200U + 150U] == 0xff0000ffU, "blue on the right");
	}
	free(pixels);

	/* The end of the requests ends the helper. */
	test_end(&helper, &status, &usage);
	test_check(WIFEXITED(status) && WEXITSTATUS(status) == PDFP_EXIT_OK, "ends at the end of the requests");
	free(document.bytes);
}

/* A smaller limit of memory: a document that does not fit is told so. */
static void
test_memory(void)
{
	struct test_helper helper;
	struct pdfp_message reply;
	struct rusage usage;
	int status;
	int error;

	/* The helper with little memory. */
	error = test_start(&helper, TEST_MEMORY_SMALL, TEST_CPU);
	test_check(error == 0, "start small");
	if (error != 0)
		return;

	/* A length it cannot hold; no byte is sent. */
	error = test_open(&helper, "", 100ULL * 1024U * 1024U, 0U, &reply);
	test_check(error == 0 && reply.status == PDFP_NOMEM, "too large for its memory");
	test_end(&helper, &status, &usage);
	test_check(WIFEXITED(status) && WEXITSTATUS(status) == PDFP_EXIT_OK, "ends after NOMEM");
}

/* A document of 8 MiB, and the time it took to open (printed, not judged). */
static void
test_large(void)
{
	static const char content[] = "0 g 10 10 50 50 re f\n";
	struct test_document document;
	struct test_helper helper;
	struct pdfp_message reply;
	struct rusage usage;
	struct timespec before;
	struct timespec after;
	long milliseconds;
	int status;
	int error;

	/* The document and the helper. */
	test_make(&document, 200U, 100U, content, sizeof(content) - 1U, NULL, TEST_PADDING);
	error = test_start(&helper, TEST_MEMORY, TEST_CPU);
	test_check(error == 0, "start large");
	if (error != 0)
		return;

	/* Sent and opened, timed. */
	(void)clock_gettime(CLOCK_MONOTONIC, &before);
	error = test_open(&helper, document.bytes, document.length, document.length, &reply);
	(void)clock_gettime(CLOCK_MONOTONIC, &after);
	milliseconds = (long)(after.tv_sec - before.tv_sec) * 1000L + (after.tv_nsec - before.tv_nsec) / 1000000L;
	test_check(error == 0 && reply.status == PDFP_OK && reply.page_count == 1U, "open 8 MiB");
	printf("PDFHELPER time: %lu bytes sent and opened in %ld ms\n", (unsigned long)document.length, milliseconds);
	test_end(&helper, &status, &usage);
	free(document.bytes);
}

/* A page that takes longer than the processor time: the helper is ended and the time is counted. */
static void
test_processor(void)
{
	static const char fill[] = "0 g 0 0 612 792 re f\n";
	struct test_document content;
	struct test_document document;
	struct test_helper helper;
	struct pdfp_message request;
	struct pdfp_message reply;
	struct rusage usage;
	unsigned long milliseconds;
	unsigned index;
	int signal_number;
	int status;
	int error;

	/* Fills enough for hundreds of seconds. */
	memset(&content, 0, sizeof(content));
	for (index = 0; index < TEST_FILLS; index++)
		test_append(&content, fill, sizeof(fill) - 1U);
	test_make(&document, 612U, 792U, content.bytes, content.length, NULL, 0U);
	free(content.bytes);

	/* The helper with 2 s of processor time. */
	error = test_start(&helper, TEST_MEMORY, TEST_CPU_SHORT);
	test_check(error == 0, "start short");
	if (error != 0)
		return;
	error = test_open(&helper, document.bytes, document.length, document.length, &reply);
	test_check(error == 0 && reply.status == PDFP_OK, "open the slow page");

	/* A tile that cannot be drawn in that time: no answer comes. */
	memset(&request, 0, sizeof(request));
	request.kind = PDFP_TILE;
	request.scale = 1.0f;
	request.width = 1024U;
	request.height = 512U;
	error = test_request(&helper, &request, &reply, NULL, 1U);
	test_check(error != 0, "no answer from a helper out of time");

	/* How it ended, and the time it used. */
	test_end(&helper, &status, &usage);
	signal_number = 0;
	if (WIFSIGNALED(status))
		signal_number = WTERMSIG(status);
	milliseconds = (unsigned long)usage.ru_utime.tv_sec * 1000UL + (unsigned long)usage.ru_utime.tv_usec / 1000UL;
	milliseconds += (unsigned long)usage.ru_stime.tv_sec * 1000UL + (unsigned long)usage.ru_stime.tv_usec / 1000UL;
	printf("PDFHELPER cpu: signal %d, %lu ms\n", signal_number, milliseconds);
	test_check(signal_number != 0, "ended by a signal");
	test_check(milliseconds >= 1000UL && milliseconds <= 4000UL, "processor time between 1 and 4 s");
	free(document.bytes);
}

/* Text in fonts a document does not carry. */
static void
test_fonts(void)
{
	/* Helvetica has a font of the helper's in its place; Symbol has none. */
	test_font("Helvetica", 1);
	test_font("Symbol", 0);
}

/*
 * A page of text in one font the document does not carry: the helper
 * answers, pixels are drawn when drawn is 1, and the helper ends as usual.
 */
static void
test_font(
	const char *font,
	int drawn)
{
	static const char content[] = "BT /F1 48 Tf 0 g 10 30 Td (Hamburg) Tj ET\n";
	struct test_document document;
	struct test_helper helper;
	struct pdfp_message request;
	struct pdfp_message reply;
	struct rusage usage;
	uint32_t *pixels;
	size_t count;
	size_t index;
	ssize_t got;
	int painted;
	int status;
	int error;

	/* The document and the helper. */
	test_make(&document, 200U, 100U, content, sizeof(content) - 1U, font, 0U);
	error = test_start(&helper, TEST_MEMORY, TEST_CPU);
	test_check(error == 0, "start font");
	if (error != 0)
		return;
	error = test_open(&helper, document.bytes, document.length, document.length, &reply);
	test_check(error == 0 && reply.status == PDFP_OK, "open the text page");

	/* A tile of the whole page. */
	memset(&request, 0, sizeof(request));
	request.kind = PDFP_TILE;
	request.scale = 1.0f;
	request.width = 200U;
	request.height = 100U;
	error = test_request(&helper, &request, &reply, NULL, 1U);
	test_check(error == 0 && reply.status == PDFP_OK, "tile of the text");

	/* The text drawn: pixels that are not white. */
	if (drawn) {
		count = 200U * 100U;
		painted = 0;
		pixels = malloc(count * sizeof(*pixels));
		got = -1;
		if (pixels != NULL)
			got = pread(helper.slots, pixels, count * sizeof(*pixels), 0);
		if (got == (ssize_t)(count * sizeof(*pixels))) {
			for (index = 0; index < count; index++) {
				if (pixels[index] != 0xffffffffU)
					painted = 1;
			}
		}
		test_check(error == 0 && reply.blank == 0U && painted, "the text is drawn");
		free(pixels);
	}

	/* The helper ends at the end of the requests, not by a signal. */
	test_end(&helper, &status, &usage);
	test_check(WIFEXITED(status) && WEXITSTATUS(status) == PDFP_EXIT_OK, "ends after the text");
	free(document.bytes);
}

/* The helper started without a sandbox, on the descriptors it expects, ends before it reads. */
static void
test_unconfined(void)
{
	char *argv[2];
	int down[2];
	int up[2];
	int slots;
	int status;
	int error;
	pid_t child;
	pid_t collected;

	/* The descriptors: two pipes and the shared file. */
	slots = shm_open(TEST_SHM, O_RDWR | O_CREAT | O_EXCL, 0600);
	test_check(slots >= 0, "shared file");
	if (slots < 0)
		return;
	(void)shm_unlink(TEST_SHM);
	error = ftruncate(slots, (off_t)PDFP_SLOT_FILE_BYTES);
	test_check(error == 0, "shared file size");
	error = pipe(down);
	test_check(error == 0, "request pipe");
	if (error != 0)
		return;
	error = pipe(up);
	test_check(error == 0, "reply pipe");
	if (error != 0)
		return;

	/* The helper, run as any program is, with fd 2 closed as it expects. */
	argv[0] = (char *)test_path;
	argv[1] = NULL;
	child = fork();
	test_check(child >= 0, "fork");
	if (child < 0)
		return;
	if (child == 0) {
		(void)dup2(down[0], PDFP_FD_REQUEST);
		(void)dup2(up[1], PDFP_FD_REPLY);
		(void)dup2(slots, PDFP_FD_SLOTS);
		(void)fcntl(PDFP_FD_SLOTS, F_SETFD, 0);
		(void)close(2);
		(void)execv(test_path, argv);
		_exit(127);
	}

	/* No request is sent: it ends on its own. */
	close(down[0]);
	close(up[1]);
	close(down[1]);
	collected = waitpid(child, &status, 0);
	test_check(collected == child && WIFEXITED(status) && WEXITSTATUS(status) == PDFP_EXIT_NO_SANDBOX,
		   "without a sandbox it ends with status 70");
	close(up[0]);
	close(slots);
}
