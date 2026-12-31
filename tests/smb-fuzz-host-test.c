/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fuzz host test of the SMB client.
 *
 * One conversation of a guest session (which has no keys, so that a changed
 * answer is read as far as it goes) with tests/smb-server-fake.py is
 * recorded: the sign-in, the trees, every request once, a listing, the
 * srvsvc pipe and the LOGOFF.  The answers of each request are then given
 * again to a new client, with no server, with one change at a time: a frame
 * cut at every length, each bit turned, numbers put into every place a
 * number can be, two frames exchanged or one given twice, and random bytes.
 * The readers of a listing entry, of a name and of the list of shares get
 * the same changes on their own.
 *
 * A change must never make the client read outside what it was given, take
 * more than CPU_LIMIT for a run, answer anything but 0, EAGAIN or an errno,
 * or keep memory after it is closed.
 *
 *   smb-fuzz-host-test SERVER.py DIRECTORY [SEED [SECONDS]]
 *
 * SEED and SECONDS are those of the random changes.
 */

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <sanitizer/asan_interface.h>
#include <sanitizer/common_interface_defs.h>

#include "tests/smb-client-link.h"
#include "userland/base/libsmbclient/smb-name.h"
#include "userland/base/libsmbclient/smb-rpc.h"
#include "userland/base/libsmbclient/smb-wire.h"

/* The most frames of the record, and the most of them a run is given (one is added by a change). */
#define FRAMES_MAX		64U

/* The most bytes of one frame. */
#define FRAME_ROOM		16384U

/* The most bytes of data kept for the readers on their own. */
#define PART_ROOM		16384U

/* A frame longer than this gets its first part turned bit by bit, and random places after it. */
#define BITS_ALL_LIMIT		4096U
#define BITS_FIRST		1024U
#define BITS_RANDOM		1000U

/* The CPU time one run may take, in nanoseconds, and the seconds after which a run is called stuck. */
#define CPU_LIMIT		100000000LL
#define STUCK_SECONDS		20U

/* The default seed and seconds of the random changes. */
#define RANDOM_SEED		1U
#define RANDOM_SECONDS		40U

/* The bytes written and read back: the answer of the read is longer than 4 KiB. */
#define FILE_BYTES		5000U

/* The bytes a poke of a finished client gives it. */
#define POKE_BYTES		16U

/* The requests of the conversation, in their order.  Each step has one reply. */
enum step {
	STEP_LOGIN,
	STEP_TREE,
	STEP_CREATE,
	STEP_WRITE,
	STEP_FLUSH,
	STEP_READ,
	STEP_READ_END,
	STEP_SET,
	STEP_LOOK_HANDLE,
	STEP_CLOSE,
	STEP_LOOK,
	STEP_SET_PATH,
	STEP_FOLDER_CREATE,
	STEP_FOLDER_CLOSE,
	STEP_LIST,
	STEP_LIST_NEXT,
	STEP_LIST_CLOSE,
	STEP_RENAME,
	STEP_REMOVE,
	STEP_REMOVE_FOLDER,
	STEP_SPACE,
	STEP_ECHO,
	STEP_PIPE_TREE,
	STEP_PIPE_OPEN,
	STEP_PIPE_BIND,
	STEP_PIPE_ENUM,
	STEP_PIPE_CLOSE,
	STEP_PIPE_TREE_END,
	STEP_TREE_END,
	STEP_LOGOFF,
	STEP_COUNT
};

/* The kinds of changes, for the counts. */
enum kind {
	KIND_CUT_TOLD,		/* cut, the length in front says the new size */
	KIND_CUT,		/* cut, the length in front is left */
	KIND_BIT,
	KIND_FIELD,
	KIND_SWAP,
	KIND_TWICE,
	KIND_RANDOM,
	KIND_ENTRY,		/* the reader of a listing entry on its own */
	KIND_NAME,		/* the reader of a name on its own */
	KIND_SHARES,		/* the reader of the list of shares on its own */
	KIND_COUNT
};

/* One frame of the server: its length in front, its bytes, and the step whose answer it is part of. */
struct frame {
	const uint8_t *bytes;
	size_t size;
	unsigned step;
};

/* The frames a run is given, in the order of the steps. */
struct script {
	struct frame frames[FRAMES_MAX + 1U];
	size_t count;
};

/* What a conversation holds from one step to the next. */
struct talk {
	uint32_t tree;
	uint32_t pipe_tree;
	struct smb_handle file;
	struct smb_handle folder;
	struct smb_handle list;
	struct smb_handle pipe;
	struct smb_rpc_answer *answer;
};

/* What a conversation reached. */
struct reached {
	unsigned steps;			/* steps whose reply came */
	uint32_t status[STEP_COUNT];
	int error[STEP_COUNT];
	int ended;			/* what the connection ended with, or 0 */
};

/* The names of the kinds, as printed. */
static const char *const kind_names[KIND_COUNT] = {
	"cut with the length told", "cut with the length left", "bit", "number", "swap", "twice", "random",
	"listing entry", "name", "list of shares"
};

/* The reply type of each step. */
static const enum smb_reply_type step_types[STEP_COUNT] = {
	SMB_REPLY_READY, SMB_REPLY_TREE, SMB_REPLY_CREATE, SMB_REPLY_WRITE, SMB_REPLY_FLUSH, SMB_REPLY_READ,
	SMB_REPLY_READ, SMB_REPLY_SET, SMB_REPLY_LOOK, SMB_REPLY_CLOSE, SMB_REPLY_LOOK, SMB_REPLY_SET, SMB_REPLY_CREATE,
	SMB_REPLY_CLOSE, SMB_REPLY_LIST, SMB_REPLY_LIST, SMB_REPLY_CLOSE, SMB_REPLY_RENAME, SMB_REPLY_REMOVE,
	SMB_REPLY_REMOVE, SMB_REPLY_SPACE, SMB_REPLY_ECHO, SMB_REPLY_TREE, SMB_REPLY_CREATE, SMB_REPLY_TRANSACT,
	SMB_REPLY_TRANSACT, SMB_REPLY_CLOSE, SMB_REPLY_TREE_END, SMB_REPLY_TREE_END, SMB_REPLY_LOGOFF
};

/* The names of the reply types. */
static const char *const type_names[] = {
	"ready", "tree", "tree end", "create", "close", "read", "write", "flush", "transact", "list", "look", "set",
	"remove", "rename", "space", "echo", "logoff"
};

/* The values a number field is filled with, besides the ones that come from where it is. */
static const uint64_t fixed_values[] = { 0U, 1U, 0x7fffffffU, 0xffffffffU, ~(uint64_t)0 };

/* The frames of the server, recorded once; their bytes are kept until the process ends. */
static struct script recorded;

/* The data of the listing and of the two answers of the pipe, for the readers on their own. */
static uint8_t listing_data[PART_ROOM];
static size_t listing_size;
static uint8_t bind_data[PART_ROOM];
static size_t bind_size;
static uint8_t enum_data[PART_ROOM];
static size_t enum_size;

/* The changed frame of the run that is going on. */
static uint8_t changed[FRAME_ROOM];

/* The runs of each kind, and those that changed a frame of each reply type. */
static unsigned long runs[KIND_COUNT];
static unsigned long types_changed[SMB_REPLY_LOGOFF + 1];

/* The longest CPU time of a run, in nanoseconds. */
static long long longest;

/* The CPU time each kind took in all, in nanoseconds. */
static long long kind_spent[KIND_COUNT];

/* The bytes of the replies are added up here, so that each is read. */
static volatile unsigned long sink;

/* The descriptor of the server while the record is made, else -1. */
static int recording = -1;

static void report_context(void);
static void stuck(int signal_number);
static int random_fixed(void *context_pointer, uint8_t *bytes, size_t size);
static long long cpu_now(void);
static void frame_keep(const uint8_t *bytes, size_t size, unsigned step);
static int socket_exact(int fd, uint8_t *bytes, size_t size);
static size_t socket_frame(int fd, uint8_t *bytes, size_t room);
static int step_issue(struct smb_client *client, struct talk *talk, unsigned step, uint32_t *id);
static void step_take(struct talk *talk, unsigned step, const struct smb_client_reply *reply);
static void data_read(const uint8_t *data, size_t size);
static void listing_read(const uint8_t *data, size_t size);
static void shares_read(const struct smb_rpc_answer *answer);
static void frame_unguard(struct smb_client *client);
static void frame_guard(struct smb_client *client);
static int answers_take(struct smb_client *client, struct talk *talk, unsigned step, uint32_t id, struct reached *reached);
static void client_send(struct smb_client *client);
static int frame_give(struct smb_client *client, struct talk *talk, const struct frame *frame, unsigned step, uint32_t id, struct reached *reached);
static void poke(struct smb_client *client, const struct talk *talk);
static void converse(const struct script *script, struct reached *reached);
static void run_once(const struct script *script, enum kind kind, unsigned step);
static void record(const char *script_path, const char *work);
static void change_cuts(void);
static void change_bits(void);
static void change_numbers(void);
static void change_order(void);
static void change_random(unsigned seed, unsigned seconds);
static void entry_take(const uint8_t *bytes, size_t size);
static void shares_take(const uint8_t *bytes, size_t size, size_t piece);
static void name_take(const uint8_t *bytes, size_t size);
static void part_vary(const uint8_t *data, size_t size, enum kind kind, void (*take)(const uint8_t *, size_t));
static void shares_vary(const uint8_t *bytes, size_t size);
static void names_vary(void);
static void whole_shares(const uint8_t *bytes, size_t size);

/*
 * Records the conversation, changes it in every way, then the readers on
 * their own.
 */
int
main(
	int argc,
	char **argv)
{
	struct reached reached;
	unsigned long total;
	unsigned seed;
	unsigned seconds;
	unsigned kind;
	unsigned type;

	/* The server's script, the directory of the run, and the seed and time of the random changes. */
	if (argc < 3 || argc > 5) {
		fprintf(stderr, "usage: smb-fuzz-host-test SERVER.py DIRECTORY [SEED [SECONDS]]\n");
		return 2;
	}

	seed = RANDOM_SEED;
	if (argc > 3)
		seed = (unsigned)strtoul(argv[3], NULL, 10);

	/* The seconds. */
	seconds = RANDOM_SECONDS;
	if (argc > 4)
		seconds = (unsigned)strtoul(argv[4], NULL, 10);

	/* A server that closed must not end the test with a signal; a run that hangs or breaks says which it was. */
	(void)signal(SIGPIPE, SIG_IGN);
	(void)signal(SIGALRM, stuck);
	__sanitizer_set_death_callback(report_context);
	setvbuf(stdout, NULL, _IONBF, 0);
	srand(seed);

	/* The record, which unchanged gives every reply again. */
	record(argv[1], argv[2]);
	(void)snprintf(context, sizeof(context), "the record again");
	converse(&recorded, &reached);
	check(reached.steps == STEP_COUNT, "every step of the record replayed");

	/* One change at a time of the frames. */
	change_cuts();
	change_bits();
	change_numbers();
	change_order();
	change_random(seed, seconds);

	/* The readers on their own. */
	part_vary(listing_data, listing_size, KIND_ENTRY, entry_take);
	names_vary();
	shares_vary(bind_data, bind_size);
	shares_vary(enum_data, enum_size);
	alarm(0U);

	/* Every reply type had a frame of its own changed. */
	(void)snprintf(context, sizeof(context), "coverage");
	for (type = 0U; type <= SMB_REPLY_LOGOFF; type++) {
		check(types_changed[type] != 0U, type_names[type]);
		printf("smb-fuzz: reply %-8s %lu runs\n", type_names[type], types_changed[type]);
	}

	/* The counts. */
	total = 0U;
	for (kind = 0U; kind < KIND_COUNT; kind++) {
		printf("smb-fuzz: %-26s %lu runs, %.1f s of CPU\n", kind_names[kind], runs[kind], (double)kind_spent[kind] / 1e9);
		total += runs[kind];
	}

	printf("smb-fuzz: %lu runs, %zu frames, seed %u, longest run %lld us, %lu checks, %lu failures\n", total,
	    recorded.count, seed, longest / 1000LL, checks, failures);

	/* A test that did too little tells so. */
	check(total >= 100000U, "at least 100000 runs");
	check(longest <= CPU_LIMIT, "no run above the CPU limit");
	if (failures != 0U)
		return 1;

	/* Succeeded. */
	return 0;
}

/* Tells which change was being tried when a sanitizer ended the test. */
static void
report_context(void)
{
	/* The context names the change. */
	fprintf(stderr, "smb-fuzz: while: %s\n", context);
}

/* Tells which change hangs, then ends the test. */
static void
stuck(
	int signal_number)
{
	ssize_t written;
	size_t length;

	(void)signal_number;

	/* Only calls that may be made from a signal. */
	length = strlen(context);
	written = write(2, "smb-fuzz: stuck: ", 17U);
	written = write(2, context, length);
	written = write(2, "\n", 1U);
	(void)written;
	_exit(1);
}

/* The same bytes at every run. */
static int
random_fixed(
	void *context_pointer,
	uint8_t *bytes,
	size_t size)
{
	uint64_t *counter;
	size_t index;

	/* Counts on from the last call. */
	counter = context_pointer;
	for (index = 0U; index < size; index++) {
		(*counter)++;
		bytes[index] = (uint8_t)(*counter * 37U + 11U);
	}

	/* Succeeded. */
	return 0;
}

/* The CPU time of this thread, in nanoseconds. */
static long long
cpu_now(void)
{
	struct timespec now;

	/* The clock that does not move while others run. */
	(void)clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);

	/* Succeeded. */
	return (long long)now.tv_sec * 1000000000LL + now.tv_nsec;
}

/* Keeps one frame of the record, with its length in front. */
static void
frame_keep(
	const uint8_t *bytes,
	size_t size,
	unsigned step)
{
	uint8_t *kept;

	/* The record has room for all of them. */
	check(recorded.count < FRAMES_MAX, "room for a frame");
	if (recorded.count >= FRAMES_MAX)
		exit(2);

	/* A copy of its own. */
	kept = malloc(size);
	if (kept == NULL)
		exit(2);

	memcpy(kept, bytes, size);
	recorded.frames[recorded.count].bytes = kept;
	recorded.frames[recorded.count].size = size;
	recorded.frames[recorded.count].step = step;
	recorded.count++;
}

/* Reads exactly size bytes, waiting no longer than WAIT_SECONDS for each part.  Returns 0 or an errno. */
static int
socket_exact(
	int fd,
	uint8_t *bytes,
	size_t size)
{
	struct pollfd ready;
	size_t have;
	ssize_t got;
	int number;

	/* One part after another. */
	ready.fd = fd;
	ready.events = POLLIN;
	have = 0U;
	while (have < size) {
		number = poll(&ready, 1, WAIT_SECONDS * 1000);
		if (number <= 0)
			return ETIMEDOUT;
		got = read(fd, bytes + have, size - have);
		if (got <= 0)
			return EPIPE;
		have += (size_t)got;
	}

	/* Succeeded. */
	return 0;
}

/* Reads one frame with its length; returns its whole size, or 0 when none came. */
static size_t
socket_frame(
	int fd,
	uint8_t *bytes,
	size_t room)
{
	size_t length;
	int error;

	/* The four bytes in front. */
	error = socket_exact(fd, bytes, SMB_LENGTH_SIZE);
	if (error != 0)
		return 0U;

	/* The bytes it announces. */
	length = ((size_t)bytes[1] << 16) | ((size_t)bytes[2] << 8) | bytes[3];
	if (length > room - SMB_LENGTH_SIZE)
		return 0U;

	error = socket_exact(fd, bytes + SMB_LENGTH_SIZE, length);
	if (error != 0)
		return 0U;

	/* Succeeded. */
	return SMB_LENGTH_SIZE + length;
}

/* Queues the request of one step.  STEP_LOGIN queued its own when the client was opened. */
static int
step_issue(
	struct smb_client *client,
	struct talk *talk,
	unsigned step,
	uint32_t *id)
{
	static uint8_t bytes[FILE_BYTES];
	struct smb_change change;
	uint8_t request[512];
	size_t size;
	int error;

	/* A change of everything a file has. */
	memset(&change, 0, sizeof(change));
	change.set = SMB_SET_SIZE | SMB_SET_ACCESSED | SMB_SET_MODIFIED | SMB_SET_ATTRIBUTES;
	change.size = 4096U;
	change.accessed.tv_sec = 1600000000;
	change.modified.tv_sec = 1600000000;
	change.attributes = SMB_ATTRIBUTE_ARCHIVE;

	/* Each step asks one thing. */
	*id = 0U;
	error = 0;
	switch (step) {
	case STEP_LOGIN:
		break;
	case STEP_TREE:
		error = smb_client_tree(client, "data", id);
		break;
	case STEP_CREATE:
		error = smb_client_create(client, talk->tree, "fz.bin", SMB_OPEN_READ | SMB_OPEN_WRITE | SMB_OPEN_NEW, 0U, id);
		break;
	case STEP_WRITE:
		size = sizeof(bytes);
		error = smb_client_write(client, &talk->file, 0U, bytes, &size, id);
		break;
	case STEP_FLUSH:
		error = smb_client_flush(client, &talk->file, id);
		break;
	case STEP_READ:
		size = sizeof(bytes);
		error = smb_client_read(client, &talk->file, 0U, &size, id);
		break;
	case STEP_READ_END:
		size = sizeof(bytes);
		error = smb_client_read(client, &talk->file, 100000U, &size, id);
		break;
	case STEP_SET:
		error = smb_client_set(client, &talk->file, &change, id);
		break;
	case STEP_LOOK_HANDLE:
		error = smb_client_look_handle(client, &talk->file, id);
		break;
	case STEP_CLOSE:
		error = smb_client_close_handle(client, &talk->file, id);
		break;
	case STEP_LOOK:
		error = smb_client_look(client, talk->tree, "fz.bin", id);
		break;
	case STEP_SET_PATH:
		change.set = SMB_SET_SIZE | SMB_SET_MODIFIED;
		error = smb_client_set_path(client, talk->tree, "fz.bin", &change, id);
		break;
	case STEP_FOLDER_CREATE:
		error = smb_client_create(client, talk->tree, "fz.d", SMB_OPEN_READ | SMB_OPEN_NEW | SMB_OPEN_FOLDER, 0U, id);
		break;
	case STEP_FOLDER_CLOSE:
		error = smb_client_close_handle(client, &talk->folder, id);
		break;
	case STEP_LIST:
		error = smb_client_list(client, talk->tree, "", id);
		break;
	case STEP_LIST_NEXT:
		error = smb_client_list_next(client, &talk->list, id);
		break;
	case STEP_LIST_CLOSE:
		error = smb_client_close_handle(client, &talk->list, id);
		break;
	case STEP_RENAME:
		error = smb_client_rename(client, talk->tree, "fz.bin", "fz2.bin", 0, id);
		break;
	case STEP_REMOVE:
		error = smb_client_remove(client, talk->tree, "fz2.bin", 0, id);
		break;
	case STEP_REMOVE_FOLDER:
		error = smb_client_remove(client, talk->tree, "fz.d", 1, id);
		break;
	case STEP_SPACE:
		error = smb_client_space(client, talk->tree, id);
		break;
	case STEP_ECHO:
		error = smb_client_echo(client, id);
		break;
	case STEP_PIPE_TREE:
		error = smb_client_tree(client, "IPC$", id);
		break;
	case STEP_PIPE_OPEN:
		error = smb_client_create(client, talk->pipe_tree, "srvsvc", SMB_OPEN_READ | SMB_OPEN_WRITE, 0U, id);
		break;
	case STEP_PIPE_BIND:
		error = smb_rpc_bind(request, sizeof(request), &size);
		if (error == 0)
			error = smb_client_transact(client, &talk->pipe, request, size, 4096U, id);
		break;
	case STEP_PIPE_ENUM:
		error = smb_rpc_share_enum("127.0.0.1", request, sizeof(request), &size);
		if (error == 0)
			error = smb_client_transact(client, &talk->pipe, request, size, 4096U, id);
		break;
	case STEP_PIPE_CLOSE:
		error = smb_client_close_handle(client, &talk->pipe, id);
		break;
	case STEP_PIPE_TREE_END:
		error = smb_client_tree_end(client, talk->pipe_tree, id);
		break;
	case STEP_TREE_END:
		error = smb_client_tree_end(client, talk->tree, id);
		break;
	default:
		error = smb_client_logoff(client, id);
		break;
	}

	/* Tells why nothing was queued. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Keeps what a step's reply gives the later ones, and reads all the bytes it gives. */
static void
step_take(
	struct talk *talk,
	unsigned step,
	const struct smb_client_reply *reply)
{
	int error;

	/* Data a reply gives is all readable. */
	if (reply->data != NULL)
		data_read(reply->data, reply->size);

	/* Each step keeps its own. */
	switch (step) {
	case STEP_TREE:
		talk->tree = reply->tree;
		talk->file.tree = reply->tree;
		talk->folder.tree = reply->tree;
		talk->list.tree = reply->tree;
		break;
	case STEP_PIPE_TREE:
		talk->pipe_tree = reply->tree;
		talk->pipe.tree = reply->tree;
		break;
	case STEP_CREATE:
		if (reply->has_handle)
			talk->file = reply->handle;
		break;
	case STEP_FOLDER_CREATE:
		if (reply->has_handle)
			talk->folder = reply->handle;
		break;
	case STEP_PIPE_OPEN:
		if (reply->has_handle)
			talk->pipe = reply->handle;
		break;
	case STEP_LIST:
		if (reply->has_handle)
			talk->list = reply->handle;
		if (reply->data != NULL) {
			listing_read(reply->data, reply->size);
			if (recording >= 0 && reply->size <= sizeof(listing_data)) {
				memcpy(listing_data, reply->data, reply->size);
				listing_size = reply->size;
			}
		}

		break;
	case STEP_LIST_NEXT:
		if (reply->data != NULL)
			listing_read(reply->data, reply->size);
		break;
	case STEP_PIPE_BIND:
	case STEP_PIPE_ENUM:
		if (reply->data == NULL)
			break;
		if (recording >= 0 && step == STEP_PIPE_BIND && reply->size <= sizeof(bind_data)) {
			memcpy(bind_data, reply->data, reply->size);
			bind_size = reply->size;
		} else if (recording >= 0 && step == STEP_PIPE_ENUM && reply->size <= sizeof(enum_data)) {
			memcpy(enum_data, reply->data, reply->size);
			enum_size = reply->size;
		}

		smb_rpc_answer_clear(talk->answer);
		error = smb_rpc_answer_add(talk->answer, reply->data, reply->size);
		if (error == 0)
			shares_read(talk->answer);
		break;
	default:
		break;
	}
}

/* Adds up every byte, one at a time. */
static void
data_read(
	const uint8_t *data,
	size_t size)
{
	size_t index;

	/* One byte after another. */
	for (index = 0U; index < size; index++)
		sink += data[index];
}

/* Reads the entries of a listing to the end or the first that makes no sense. */
static void
listing_read(
	const uint8_t *data,
	size_t size)
{
	struct smb_info info;
	char name[256];
	size_t offset;
	size_t skipped;
	size_t previous;
	int error;

	/* Each entry moves the offset forward. */
	offset = 0U;
	skipped = 0U;
	for (;;) {
		previous = offset;
		error = smb_list_entry(data, size, &offset, name, &info, &skipped);
		if (error != 0)
			break;
		check(offset > previous, "an entry moves on");
		check(strlen(name) < sizeof(name), "a name ends");
		sink += info.size;
		if (offset <= previous)
			break;
	}

	/* The only ends there are. */
	check(error == EAGAIN || error == EPROTO, "what a listing ends with");
}

/* Reads every share of a whole answer. */
static void
shares_read(
	const struct smb_rpc_answer *answer)
{
	struct smb_rpc_share share;
	size_t index;
	int error;

	/* The check of a bind answers for any whole answer. */
	error = smb_rpc_bind_check(answer);
	check(error == 0 || error == EPROTO || error == EOPNOTSUPP, "what the bind check answers");

	/* Each share to the first that is refused. */
	for (index = 0U; index <= 4097U; index++) {
		error = smb_rpc_share(answer, index, &share);
		if (error != 0)
			break;
		sink += strlen(share.name) + strlen(share.comment);
	}

	check(error == ENOENT || error == EPROTO || error == EACCES || error == EIO, "what the shares answer");
}

/* Lets the room of a frame be read and written again, before the client touches it. */
static void
frame_unguard(
	struct smb_client *client)
{
	/* The whole room. */
	if (client->frame != NULL)
		ASAN_UNPOISON_MEMORY_REGION(client->frame, client->frame_room);
}

/* Forbids the room behind a whole frame, so that a read past the frame is seen. */
static void
frame_guard(
	struct smb_client *client)
{
	/* Only behind a whole one. */
	if (client->frame != NULL && client->frame_whole && client->frame_size < client->frame_room)
		ASAN_POISON_MEMORY_REGION(client->frame + client->frame_size, client->frame_room - client->frame_size);
}

/*
 * Takes every reply there is.  Returns 1 when the one of the step was among
 * them.
 */
static int
answers_take(
	struct smb_client *client,
	struct talk *talk,
	unsigned step,
	uint32_t id,
	struct reached *reached)
{
	struct smb_client_reply reply;
	unsigned count;
	int found;
	int error;

	/* A client gives no more replies than it has requests for. */
	found = 0;
	for (count = 0U; count < 1000U; count++) {
		error = smb_client_next(client, &reply);
		if (error != 0)
			break;

		/* The reply of the step: READY for the sign-in, else by its id. */
		if (step == STEP_LOGIN && reply.type == SMB_REPLY_READY) {
			found = 1;
			step_take(talk, step, &reply);
		} else if (step != STEP_LOGIN && reply.id == id) {
			found = 1;
			reached->status[step] = reply.status;
			reached->error[step] = reply.error;
			step_take(talk, step, &reply);
		}
	}

	/* The answer is 0, EAGAIN or what ended the connection, and stays that. */
	check(count < 1000U, "the replies end");
	check(error >= 0, "next answers an errno");
	if (error != 0 && error != EAGAIN) {
		reached->ended = error;
		error = smb_client_next(client, &reply);
		check(error == reached->ended, "the end is final");
	}

	/* Succeeded. */
	return found;
}

/* Takes what the client has queued as sent, or sends it to the server while the record is made. */
static void
client_send(
	struct smb_client *client)
{
	const uint8_t *bytes;
	size_t size;
	ssize_t written;

	/* All of it. */
	bytes = smb_client_output(client, &size);
	while (bytes != NULL) {
		data_read(bytes, size);
		if (recording >= 0) {
			written = write(recording, bytes, size);
			if (written <= 0)
				break;
			size = (size_t)written;
		}

		smb_client_written(client, size);
		bytes = smb_client_output(client, &size);
	}
}

/* Gives one frame to the client and takes the replies it brings.  Returns 1 when the step's reply came. */
static int
frame_give(
	struct smb_client *client,
	struct talk *talk,
	const struct frame *frame,
	unsigned step,
	uint32_t id,
	struct reached *reached)
{
	size_t at;
	size_t taken;
	int stalled;
	int found;
	int error;

	/* Until every byte is taken, or nothing more is taken. */
	at = 0U;
	stalled = 0;
	found = 0;
	while (at < frame->size && stalled < 2 && reached->ended == 0) {
		client_send(client);
		taken = 0U;
		frame_unguard(client);
		error = smb_client_input(client, frame->bytes + at, frame->size - at, &taken);
		frame_guard(client);
		check(error >= 0, "input answers an errno");
		check(taken <= frame->size - at, "no more is taken than given");
		at += taken;
		stalled++;
		if (taken != 0U)
			stalled = 0;
		found |= answers_take(client, talk, step, id, reached);
	}

	/* Succeeded. */
	return found;
}

/* Calls every function of a client that has been through a run; none may harm it. */
static void
poke(
	struct smb_client *client,
	const struct talk *talk)
{
	static const uint8_t garbage[POKE_BYTES] = { 0U, 0U, 0U, 8U, 0xfeU, 'S', 'M', 'B', 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U };
	struct smb_client_facts facts;
	struct smb_client_failure failure;
	struct smb_client_reply reply;
	struct smb_change change;
	uint8_t bytes[8];
	uint32_t id;
	uint32_t other;
	size_t size;
	size_t taken;
	unsigned count;
	int error;

	/* What it says of itself. */
	smb_client_facts(client, &facts);
	smb_client_failure(client, &failure);
	sink += smb_client_room(client);
	sink += facts.dialect + (unsigned long)failure.reason;

	/* More bytes, whatever the client is waiting for, and the replies they bring. */
	frame_unguard(client);
	taken = 0U;
	error = smb_client_input(client, garbage, sizeof(garbage), &taken);
	frame_guard(client);
	check(error >= 0, "input after the run");
	for (count = 0U; count < 1000U; count++) {
		error = smb_client_next(client, &reply);
		if (error != 0)
			break;
	}

	check(error > 0, "next after the run");

	/* Every request, which is queued or refused: each answers 0 or an errno, so their OR is never negative. */
	memset(&change, 0, sizeof(change));
	change.set = SMB_SET_SIZE;
	memset(bytes, 0, sizeof(bytes));
	size = sizeof(bytes);
	error = smb_client_tree(client, "data", &id);
	error |= smb_client_tree_end(client, talk->tree, &other);
	error |= smb_client_create(client, talk->tree, "x", SMB_OPEN_READ, 0U, &id);
	error |= smb_client_close_handle(client, &talk->file, &id);
	error |= smb_client_read(client, &talk->file, 0U, &size, &id);
	size = sizeof(bytes);
	error |= smb_client_write(client, &talk->file, 0U, bytes, &size, &id);
	error |= smb_client_flush(client, &talk->file, &id);
	error |= smb_client_set(client, &talk->file, &change, &id);
	error |= smb_client_look_handle(client, &talk->file, &id);
	error |= smb_client_transact(client, &talk->pipe, bytes, sizeof(bytes), 64U, &id);
	error |= smb_client_list(client, talk->tree, "", &id);
	error |= smb_client_list_next(client, &talk->list, &id);
	error |= smb_client_look(client, talk->tree, "x", &id);
	error |= smb_client_set_path(client, talk->tree, "x", &change, &id);
	error |= smb_client_remove(client, talk->tree, "x", 0, &id);
	error |= smb_client_rename(client, talk->tree, "x", "y", 1, &id);
	error |= smb_client_space(client, talk->tree, &id);
	error |= smb_client_echo(client, &id);
	error |= smb_client_logoff(client, &id);
	check(error >= 0, "requests after the run");

	/* Giving requests up, known or not. */
	for (other = 0U; other < 4U; other++) {
		smb_client_cancel(client, other);
		smb_client_abandon(client, other);
	}

	client_send(client);
}

/* One conversation of a new client with the frames of a script, or with the server while the record is made. */
static void
converse(
	const struct script *script,
	struct reached *reached)
{
	static uint8_t received[FRAME_ROOM];
	struct smb_client_options options;
	struct smb_client *client;
	struct talk talk;
	struct frame frame;
	uint64_t counter;
	uint32_t id;
	unsigned step;
	size_t next;
	size_t size;
	int found;
	int error;

	/* A guest: an account the server does not know, which it lets in without keys. */
	memset(reached, 0, sizeof(*reached));
	options_default(&options);
	options.host = "127.0.0.1";
	options.user = "stranger";
	options.password = PASSWORD;
	options.flags = SMB_CLIENT_GUEST;
	counter = 0U;
	options.random = random_fixed;
	options.random_context = &counter;
	options.wall_time.tv_sec = 1700000000;
	error = smb_client_open(&options, &client);
	check(error == 0, "open");
	if (error != 0)
		return;

	/* The answer of the pipe. */
	memset(&talk, 0, sizeof(talk));
	error = smb_rpc_answer_open(&talk.answer);
	check(error == 0, "answer open");

	/* Step by step; a step whose reply does not come ends the conversation. */
	next = 0U;
	for (step = 0U; step < STEP_COUNT && reached->ended == 0; step++) {
		error = step_issue(client, &talk, step, &id);
		if (error != 0)
			break;
		found = 0;

		/* The server's frames while the record is made, else those of the script for this step. */
		while (recording >= 0 && !found && reached->ended == 0) {
			client_send(client);
			size = socket_frame(recording, received, sizeof(received));
			if (size == 0U)
				break;
			frame_keep(received, size, step);
			frame.bytes = received;
			frame.size = size;
			frame.step = step;
			found = frame_give(client, &talk, &frame, step, id, reached);
		}

		while (recording < 0 && next < script->count && script->frames[next].step <= step && reached->ended == 0) {
			found |= frame_give(client, &talk, &script->frames[next], step, id, reached);
			next++;
		}

		client_send(client);
		if (!found)
			break;
		reached->steps = step + 1U;
	}

	/* Nothing more may harm it, and it keeps nothing when closed. */
	poke(client, &talk);
	smb_rpc_answer_close(talk.answer);
	frame_unguard(client);
	smb_client_close(client);
}

/* Runs one changed conversation, counted by its kind and the reply whose frame was changed. */
static void
run_once(
	const struct script *script,
	enum kind kind,
	unsigned step)
{
	struct reached reached;
	long long before;
	long long spent;

	/* A run that hangs is named. */
	alarm(STUCK_SECONDS);
	before = cpu_now();
	converse(script, &reached);
	spent = cpu_now() - before;

	/* Within the time, and counted. */
	if (spent > longest)
		longest = spent;
	kind_spent[kind] += spent;
	check(spent <= CPU_LIMIT, "within the CPU limit");
	runs[kind]++;
	types_changed[step_types[step]]++;
}

/* Records the conversation with the fake server. */
static void
record(
	const char *script_path,
	const char *work)
{
	static const char *const guest_options[] = { "--guest", "--seed", "1", NULL };
	static const char *const names[] = {
		"alpha.txt", "beta.dat", "a longer name of a file for the listing.bin", "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e.txt"
	};
	static char template[PATH_ROOM - 16U];
	char path[PATH_ROOM + 128U];
	struct sockaddr_in address;
	struct server server;
	struct reached reached;
	FILE *file;
	char *made;
	unsigned index;
	unsigned step;
	int error;

	/* A share of its own for this run, with files to list. */
	(void)snprintf(context, sizeof(context), "record");
	(void)snprintf(template, sizeof(template), "%s/share-XXXXXX", work);
	made = mkdtemp(template);
	if (made == NULL) {
		perror("mkdtemp");
		exit(2);
	}

	for (index = 0U; index < sizeof(names) / sizeof(names[0]); index++) {
		(void)snprintf(path, sizeof(path), "%s/%s", template, names[index]);
		file = fopen(path, "w");
		if (file == NULL) {
			perror(path);
			exit(2);
		}

		(void)fputs("hello\n", file);
		(void)fclose(file);
	}

	/* The server, as a guest server with fixed random bytes. */
	server_script = script_path;
	directory = work;
	(void)snprintf(share_option, sizeof(share_option), "data=%s", template);
	server_start(&server, guest_options);

	/* The conversation through a socket. */
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_port = htons((uint16_t)server.port);
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	recording = socket(AF_INET, SOCK_STREAM, 0);
	if (recording < 0) {
		perror("socket");
		exit(2);
	}

	error = connect(recording, (const struct sockaddr *)&address, sizeof(address));
	if (error != 0) {
		perror("connect");
		exit(2);
	}

	converse(&recorded, &reached);
	(void)close(recording);
	recording = -1;
	server_stop(&server);

	/* Every step was answered as a success. */
	check(reached.steps == STEP_COUNT, "every step recorded");
	for (step = 0U; step < reached.steps; step++) {
		(void)snprintf(context, sizeof(context), "record step %u: status %08x error %d", step, reached.status[step],
		    reached.error[step]);
		check(reached.status[step] == 0U && reached.error[step] == 0, "the step succeeded");
	}

	/* The data the readers on their own start from. */
	(void)snprintf(context, sizeof(context), "record");
	check(listing_size != 0U && bind_size != 0U && enum_size != 0U, "the data of the listing and of the pipe");
	if (reached.steps != STEP_COUNT)
		exit(1);
}

/* A frame cut at every length, with and without the length in front told anew. */
static void
change_cuts(void)
{
	struct script script;
	size_t index;
	size_t length;
	size_t size;
	int told;

	/* Each frame, each length. */
	for (index = 0U; index < recorded.count; index++) {
		size = recorded.frames[index].size;
		for (length = 0U; length < size; length++) {
			for (told = 0; told < 2; told++) {
				/* A length too short to tell is left as it is. */
				if (told != 0 && length < SMB_LENGTH_SIZE)
					continue;
				script = recorded;
				memcpy(changed, recorded.frames[index].bytes, length);
				if (told != 0) {
					changed[1] = (uint8_t)((length - SMB_LENGTH_SIZE) >> 16);
					changed[2] = (uint8_t)((length - SMB_LENGTH_SIZE) >> 8);
					changed[3] = (uint8_t)(length - SMB_LENGTH_SIZE);
				}

				script.frames[index].bytes = changed;
				script.frames[index].size = length;
				(void)snprintf(context, sizeof(context), "cut frame %zu at %zu, length told %d", index, length, told);
				if (told != 0)
					run_once(&script, KIND_CUT_TOLD, recorded.frames[index].step);
				else
					run_once(&script, KIND_CUT, recorded.frames[index].step);
			}
		}
	}
}

/* Each bit of each frame turned, or for a long frame its first part and random places. */
static void
change_bits(void)
{
	struct script script;
	size_t index;
	size_t size;
	size_t bit;
	size_t bits;
	size_t place;
	unsigned number;

	/* Each frame. */
	for (index = 0U; index < recorded.count; index++) {
		size = recorded.frames[index].size;
		memcpy(changed, recorded.frames[index].bytes, size);
		script = recorded;
		script.frames[index].bytes = changed;
		bits = size * 8U;
		if (size > BITS_ALL_LIMIT)
			bits = BITS_FIRST * 8U + BITS_RANDOM;

		/* Each bit, or a random one after the first part of a long frame. */
		for (number = 0U; number < bits; number++) {
			bit = number;
			if (size > BITS_ALL_LIMIT && number >= BITS_FIRST * 8U)
				bit = BITS_FIRST * 8U + (size_t)rand() % (size * 8U - BITS_FIRST * 8U);
			place = bit / 8U;
			changed[place] ^= (uint8_t)(1U << (bit % 8U));
			(void)snprintf(context, sizeof(context), "bit %zu of byte %zu of frame %zu", bit % 8U, place, index);
			run_once(&script, KIND_BIT, recorded.frames[index].step);
			changed[place] ^= (uint8_t)(1U << (bit % 8U));
		}
	}
}

/*
 * A number put into every place a number of 2, 4 or 8 bytes can be: the
 * fixed values and those that come from how much is left behind the place.
 */
static void
change_numbers(void)
{
	struct script script;
	uint64_t values[sizeof(fixed_values) / sizeof(fixed_values[0]) + 3U];
	uint64_t remaining;
	size_t index;
	size_t size;
	size_t width;
	size_t at;
	size_t count;
	size_t number;
	size_t byte;

	/* Each frame. */
	for (index = 0U; index < recorded.count; index++) {
		size = recorded.frames[index].size;

		/* Each width, at each of its places counted from the start of the message; the length in front too. */
		for (width = 2U; width <= 8U; width *= 2U) {
			for (at = 0U; at + width <= size; at += width) {
				if (at < SMB_LENGTH_SIZE && at != 0U)
					continue;
				remaining = size - at;
				count = 0U;
				for (number = 0U; number < sizeof(fixed_values) / sizeof(fixed_values[0]); number++)
					values[count++] = fixed_values[number];
				values[count++] = remaining;
				values[count++] = remaining - 1U;
				values[count++] = remaining + 1U;

				/* Each value, little endian, cut to the width. */
				for (number = 0U; number < count; number++) {
					memcpy(changed, recorded.frames[index].bytes, size);
					for (byte = 0U; byte < width; byte++)
						changed[at + byte] = (uint8_t)(values[number] >> (8U * byte));
					script = recorded;
					script.frames[index].bytes = changed;
					(void)snprintf(context, sizeof(context), "width %zu at %zu value %llu of frame %zu", width, at,
					    (unsigned long long)values[number], index);
					run_once(&script, KIND_FIELD, recorded.frames[index].step);
				}
			}
		}
	}
}

/* Two frames exchanged, and one given twice. */
static void
change_order(void)
{
	struct script script;
	size_t first;
	size_t second;
	size_t index;

	/* Each pair; the steps stay where they were. */
	for (first = 0U; first < recorded.count; first++) {
		for (second = first + 1U; second < recorded.count; second++) {
			script = recorded;
			script.frames[first].bytes = recorded.frames[second].bytes;
			script.frames[first].size = recorded.frames[second].size;
			script.frames[second].bytes = recorded.frames[first].bytes;
			script.frames[second].size = recorded.frames[first].size;
			(void)snprintf(context, sizeof(context), "swap frames %zu and %zu", first, second);
			run_once(&script, KIND_SWAP, recorded.frames[first].step);
		}
	}

	/* Each frame twice. */
	for (first = 0U; first < recorded.count; first++) {
		script = recorded;
		for (index = script.count; index > first; index--)
			script.frames[index] = script.frames[index - 1U];
		script.count++;
		(void)snprintf(context, sizeof(context), "frame %zu twice", first);
		run_once(&script, KIND_TWICE, recorded.frames[first].step);
	}
}

/* One to eight random bytes in a frame, until the time is over. */
static void
change_random(
	unsigned seed,
	unsigned seconds)
{
	struct script script;
	struct timespec now;
	time_t until;
	unsigned long number;
	size_t index;
	size_t size;
	size_t place;
	unsigned bytes;
	unsigned count;

	/* Until the time is over. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	until = now.tv_sec + (time_t)seconds;
	number = 0U;
	while (now.tv_sec < until) {
		index = (size_t)rand() % recorded.count;
		size = recorded.frames[index].size;
		memcpy(changed, recorded.frames[index].bytes, size);
		bytes = 1U + (unsigned)rand() % 8U;
		for (count = 0U; count < bytes; count++) {
			place = (size_t)rand() % size;
			changed[place] = (uint8_t)rand();
		}

		script = recorded;
		script.frames[index].bytes = changed;
		(void)snprintf(context, sizeof(context), "random: seed %u run %lu, %u bytes of frame %zu", seed, number, bytes,
		    index);
		run_once(&script, KIND_RANDOM, recorded.frames[index].step);
		number++;
		(void)clock_gettime(CLOCK_MONOTONIC, &now);
	}
}

/* The reader of listing entries on bytes of its own exact size. */
static void
entry_take(
	const uint8_t *bytes,
	size_t size)
{
	/* Reads to the end or the first fault. */
	listing_read(bytes, size);
}

/* The reader of the list of shares, given the bytes in pieces of a size. */
static void
shares_take(
	const uint8_t *bytes,
	size_t size,
	size_t piece)
{
	struct smb_rpc_answer *answer;
	size_t at;
	size_t length;
	int error;

	/* A new answer for each. */
	error = smb_rpc_answer_open(&answer);
	check(error == 0, "answer open");
	if (error != 0)
		return;

	/* The pieces, until the answer is whole or broken. */
	error = EAGAIN;
	for (at = 0U; at < size && error == EAGAIN; at += length) {
		length = size - at;
		if (length > piece)
			length = piece;
		error = smb_rpc_answer_add(answer, bytes + at, length);
	}

	check(error == 0 || error == EAGAIN || error == EPROTO || error == EACCES || error == EIO || error == ENOMEM,
	    "what the add answers");
	shares_read(answer);
	smb_rpc_answer_close(answer);
}

/* A name of bytes of its own exact size. */
static void
name_take(
	const uint8_t *bytes,
	size_t size)
{
	char name[256];
	int error;

	/* A name a file can have, or none. */
	error = smb_name_read(bytes, size, name);
	check(error == 0 || error == EINVAL, "what a name answers");
	if (error == 0)
		check(strlen(name) < sizeof(name), "a name ends");
}

/*
 * One part of the engine on its own: the data cut at every length, each bit
 * turned, numbers put everywhere and random bytes, each given in a buffer of
 * its exact size.
 */
static void
part_vary(
	const uint8_t *data,
	size_t size,
	enum kind kind,
	void (*take)(const uint8_t *, size_t))
{
	uint8_t *copy;
	uint64_t value;
	size_t length;
	size_t room;
	size_t at;
	size_t width;
	size_t byte;
	size_t number;
	long long before;
	unsigned bit;
	unsigned count;

	/* Nothing to vary. */
	if (size == 0U)
		return;

	/* A run that hangs is named. */
	alarm(STUCK_SECONDS);
	before = cpu_now();

	/* Cut at every length. */
	for (length = 0U; length <= size; length++) {
		/* Nothing is allocated as one byte, which is not read. */
		room = length;
		if (room == 0U)
			room = 1U;
		copy = malloc(room);
		if (copy == NULL)
			exit(2);
		memcpy(copy, data, length);
		(void)snprintf(context, sizeof(context), "%s cut at %zu", kind_names[kind], length);
		take(copy, length);
		runs[kind]++;
		free(copy);
	}

	/* Each bit turned, in a buffer of the exact size. */
	copy = malloc(size);
	if (copy == NULL)
		exit(2);

	memcpy(copy, data, size);
	for (at = 0U; at < size; at++) {
		for (bit = 0U; bit < 8U; bit++) {
			copy[at] ^= (uint8_t)(1U << bit);
			(void)snprintf(context, sizeof(context), "%s bit %u of byte %zu", kind_names[kind], bit, at);
			take(copy, size);
			runs[kind]++;
			copy[at] ^= (uint8_t)(1U << bit);
		}
	}

	/* Numbers of 2, 4 and 8 bytes at their places. */
	for (width = 2U; width <= 8U; width *= 2U) {
		for (at = 0U; at + width <= size; at += width) {
			for (number = 0U; number < sizeof(fixed_values) / sizeof(fixed_values[0]) + 3U; number++) {
				if (number < sizeof(fixed_values) / sizeof(fixed_values[0]))
					value = fixed_values[number];
				else
					value = (uint64_t)(size - at) + number - sizeof(fixed_values) / sizeof(fixed_values[0]) - 1U;
				memcpy(copy, data, size);
				for (byte = 0U; byte < width; byte++)
					copy[at + byte] = (uint8_t)(value >> (8U * byte));
				(void)snprintf(context, sizeof(context), "%s width %zu at %zu value %llu", kind_names[kind], width, at,
				    (unsigned long long)value);
				take(copy, size);
				runs[kind]++;
			}
		}
	}

	/* Random bytes. */
	for (number = 0U; number < 4000U; number++) {
		memcpy(copy, data, size);
		count = 1U + (unsigned)rand() % 8U;
		for (byte = 0U; byte < count; byte++)
			copy[(size_t)rand() % size] = (uint8_t)rand();
		(void)snprintf(context, sizeof(context), "%s random %zu", kind_names[kind], number);
		take(copy, size);
		runs[kind]++;
	}

	free(copy);
	kind_spent[kind] += cpu_now() - before;
}

/* The reader of the list of shares on the whole answer at once, then a byte at a time. */
static void
whole_shares(
	const uint8_t *bytes,
	size_t size)
{
	/* Both ways of arriving. */
	shares_take(bytes, size, size + 1U);
	shares_take(bytes, size, 1U);
}

/* Varies one answer of the pipe. */
static void
shares_vary(
	const uint8_t *bytes,
	size_t size)
{
	/* The same changes as the other parts. */
	part_vary(bytes, size, KIND_SHARES, whole_shares);
}

/* Varies each name of the recorded listing. */
static void
names_vary(void)
{
	size_t offset;
	size_t next;
	size_t length;

	/* The entries of the listing, by their own offsets (MS-FSCC 2.4.18: next at 0, name length at 60, name at 104). */
	offset = 0U;
	while (offset + 104U <= listing_size) {
		next = smb_get32(listing_data + offset);
		length = smb_get32(listing_data + offset + 60U);
		if (length <= listing_size - offset - 104U)
			part_vary(listing_data + offset + 104U, length, KIND_NAME, name_take);
		if (next == 0U || next > listing_size - offset)
			break;
		offset += next;
	}
}
