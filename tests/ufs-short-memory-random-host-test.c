/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A run of operations picked by a seed, on a few files and directories,
 * while memory runs short (or the medium errs) for a while now and then.  A
 * model of what the files hold follows the answers, and the volume is held
 * against it.
 *
 * What an answer promises:
 *  - success: all of it is done; a short write did the bytes it answered;
 *  - failure: names and attributes are as they were; a write leaves the
 *    size, and each byte of its range old or new; a shrink leaves a size
 *    from the one asked to the one before, the bytes below it as they were
 *    and zeroes past it; a growth leaves the size;
 *  - past the end, where a write that failed or was cut short meant to put
 *    bytes, a later growth may show zeroes or those bytes (counted).
 * Times are not compared.  The one failure let through as done: an extended
 * attribute set on the tail journal that answered failure may be there.
 *
 * After each operation the names, sizes, link counts, modes and attributes
 * in memory are compared, and the bytes of the files it touched.  Every
 * CHECKPOINT operations memory is no longer short, a sync has to answer 0,
 * and what an unmount and a mount read has to be the model exactly, with
 * fsck content.  Where the reclaim worker said that it left an inode for the
 * next mount, fsck may be content only after one more mount (counted).  Now and then the disk is copied, also in the middle of an
 * operation, and another process mounts the copy: fsck has to be content,
 * and each file that has not changed since its last sync or fsync that
 * answered 0 has to be there as it was then.  A sync or fsync that answered
 * failure promises nothing new.
 *
 * A volume that stopped ends that volume: a sync, an fsync or the unmount has
 * to answer an error, and fsck, after a mount replayed the journal, has to be
 * content with what a stop may leave.  The seed goes on from a fresh volume.
 *
 * On the tail journal an unlinked file is freed as its last reference goes,
 * with nothing to answer: once memory has run short on such a volume, fsck
 * may find unlinked files still allocated (counted).
 *
 * What the pages of the page cache would show is not seen: this harness has
 * no page cache.
 *
 * Build and run it with tests/ufs-short-memory-random-host-test.sh.  A
 * scenario is the series of shortages, "memory" or "media"; SEED, STEPS and
 * the variables the script sets choose the rest.
 */

#include "volume-host-harness.inc"
#include "volume-host-vm-resize.inc"

extern char *getenv(const char *);
extern int snprintf(char *, size_t, const char *, ...);
extern long write(int, const void *, unsigned long);
extern int system(const char *);
extern unsigned long strtoul(const char *, char **, int);
extern void exit(int);

/* The directories, the names in each, and the files at most. */
#define DIRS		3
#define NAMES		5
#define FILES		8

/* A slot is a name in a directory or in its subdirectory "s". */
#define SLOTS		(DIRS * 2 * NAMES)

/* The longest a file grows, and the longest one write. */
#define FILE_LIMIT	200000
#define WRITE_LIMIT	20000

/* The longest name, one of the five. */
#define LONG_NAME	200U

/* The longest value of the extended attribute. */
#define XATTR_LIMIT	8000

/* The longest a shortage lasts, and how often one starts (one in this many). */
#define SHORTAGE_STEPS	30U
#define SHORTAGE_CHANCE	10U

/* The operations between two comparisons of the whole volume. */
#define CHECKPOINT	64U

/* How often the disk is copied for another process to mount (one in this many). */
#define CRASH_CHANCE	150U

/* The files whose blocks fill a transaction, and how often they are tried. */
#define SPREAD_FILES	256U
#define SPREAD_PASSES	64U

/* The byte of the superblock, on the volume, that marks it clean. */
#define SUPERBLOCK_CLEAN	(65536U + 209U)

/* The bytes a read or a copy moves at once. */
#define CHUNK		4096U

/* How the check of a volume's image answers when it finds what may be left. */
#define CHECK_ALLOWED	3

/* The operations. */
enum kind {
	OP_APPEND,
	OP_OVERWRITE,
	OP_HOLE,
	OP_SHRINK,
	OP_GROW,
	OP_ALLOCATE,
	OP_CREATE,
	OP_UNLINK,
	OP_MKDIR,
	OP_RMDIR,
	OP_RENAME,
	OP_RENAME_DIR,
	OP_LINK,
	OP_SETXATTR,
	OP_CHMOD,
	OP_FSYNC,
	OP_SYNC,
	OP_COMMIT,
	OP_WORKER,
	OP_EVICT,
	OPS
};

/* The operations' names and weights. */
static const char *const kind_name[OPS] = {
	"append", "overwrite", "hole", "shrink", "grow", "allocate", "create", "unlink", "mkdir", "rmdir",
	"rename", "rename-dir", "link", "setxattr", "chmod", "fsync", "sync", "commit", "worker", "evict"
};
static const unsigned kind_weight[OPS] = {
	20, 10, 8, 8, 5, 5, 9, 6, 4, 3,
	8, 3, 4, 4, 2, 5, 2, 3, 3, 2
};

/* The ways memory runs short, and after them the ways the medium errs. */
enum shortage {
	SHORT_COMMIT,
	SHORT_BEHIND,
	SHORT_ALLOC,
	SHORT_ALLOC_ONE,
	SHORT_READ,
	SHORT_READ_ONE,
	SHORT_EVICT,
	SHORT_EVICT_ONE,
	MEDIA_WRITE,
	MEDIA_FLUSH,
	MEDIA_READ,
	MEDIA_ONE,
	SHORTAGES
};
static const char *const shortage_name[SHORTAGES] = {
	"commit", "behind-truncate", "allocation", "one-allocation", "read", "one-read", "evict",
	"evict-one-read", "write-error", "flush-error", "read-error", "one-error"
};

/* One operation, and the inodes it works on. */
struct step {
	enum kind kind;
	int file;
	int from;		/* slot */
	int to;			/* slot */
	int from_dir;
	int to_dir;
	off_t offset;
	size_t length;
	unsigned value;
	struct inode *inode;
	struct inode *source;
	struct inode *target;
	long answer;
};

/* What the model holds of one file. */
struct model_file {
	int live;
	uint64_t ino;
	unsigned links;
	unsigned mode;
	int xattr_length;	/* -1: none */
	unsigned xattr_seed;
	off_t size;
	off_t written_end;	/* the end of what writes that answered success put down */
	uint8_t data[FILE_LIMIT];

	/* What a growth may show past the end besides zeroes: the last two bytes meant there. */
	uint8_t ghost[2][FILE_LIMIT];
};

/* A file as the last sync or fsync that answered 0 left it. */
struct saved_file {
	int valid;
	off_t size;
	unsigned mode;
	int xattr_length;
	unsigned xattr_seed;
	unsigned places;
	int place[SLOTS];
	uint8_t data[FILE_LIMIT];
};

/* The model: the files, what each slot holds (-1: nothing) and which "s" are. */
static struct model_file files[FILES];
static int slots[SLOTS];
static int subdirectory[DIRS];

/* What has to be there after a crash, and what had to be when the disk was copied. */
static struct saved_file durable[FILES];
static struct saved_file crash_durable[FILES];

/* The copy of the disk, and whether one waits to be looked at. */
static uint8_t *crash_image;
static int crash_taken;

/* The two generators: what is done, and when memory runs short. */
static uint64_t operation_state;
static uint64_t shortage_state;

/* The shortage under way, how many operations of it are left, and whether it began. */
static enum shortage shortage;
static unsigned shortage_left;
static int shortage_fresh;

/* The operation that runs behind a truncate, and whether it ran. */
static struct step *behind;
static int behind_ran;

/* The thread another operation runs as. */
static struct thread other_thread;

/*
 * The names, the last one LONG_NAME times 'z'; each has the room of the
 * longest, so that a comparison by another name's length stays inside.
 */
static char names[NAMES][LONG_NAME + 1U];

/* The seed, the step under way, and the series. */
static unsigned seed;
static unsigned step_number;
static int media;
static int tail_volume;

/* Whether the volume stopped, how often one did, and the volume before any step. */
static int stopped;
static unsigned stopped_volumes;
static uint8_t *fresh_image;

/* How many inodes had been left for the next mount when the volume was mounted. */
static unsigned given_up_at_mount;

/* Whether an operation failed, and memory ran short, on this volume, which decides what fsck may find. */
static int volume_failed;
static int volume_short;

/* The files where the paths of the run are. */
static const char *check_script;
static const char *work_directory;
static const char *binary_path;

/* What the run counted. */
static unsigned shortages;
static unsigned failed;
static unsigned failed_calm;
static unsigned done_on_failure;
static unsigned ghost_seen;
static unsigned crashes;
static unsigned crashed_files;
static unsigned checkpoints;
static unsigned allowed_images;
static unsigned behinds;
static unsigned cleaned_by_mount;
static unsigned attached_again;

static void run_random(void);
static void run_crash(void);
static void one_step(void);
static unsigned random_below(uint64_t *state, unsigned bound);
static void choose_shortage(void);
static int choose(struct step *step, const struct step *avoid);
static int slot_of_file(int file);
static int pick_slot(int used);
static int pick_file(void);
static void prepare(struct step *step);
static void release(struct step *step);
static void mark_changed(const struct step *step);
static void apply_shortage(void);
static void clear_shortage(void);
static void end_shortage(void);
static void execute(struct step *step);
static void fill_and_run_behind(struct step *step);
static void run_behind(void);
static void settle(struct step *step);
static void settle_write(struct step *step);
static void settle_truncate(struct step *step);
static void settle_allocate(struct step *step);
static void settle_names(struct step *step);
static void settle_attributes(struct step *step);
static void adopt_grown(int file, off_t from, off_t to, const uint8_t *found);
static void meant(int file, off_t at, uint8_t byte);
static void clear_ghost(int file, off_t from, off_t to);
static void check_size(const struct model_file *file, off_t size);
static void check_names(void);
static void check_contents(int file);
static void check_all(void);
static const uint8_t *read_file(int file, off_t *size);
static void save_file(int file);
static void save_all(void);
static void take_crash_copy(void);
static void check_crash(void);
static void stopped_end(int noticed);
static void start_over(void);
static void checkpoint(void);
static int check_image(const char *kind);
static const char *image_kind(void);
static void violation(const char *what);
static struct inode *directory_of(int slot);
static struct inode *top_directory(int dir);
static const char *name_of(int slot);
static struct inode *slot_inode(int slot);
static struct inode *lookup_in(struct inode *directory, const char *name);
static void componentname_of(struct componentname *component, const char *name);
static void volume_mount_quiet(void);
static void attach_lost_disk(const struct path *directory, struct fat_mount_args *args);
static void volume_unmount_quiet(void);
static uint8_t write_byte(off_t at);
static uint8_t xattr_byte(unsigned value_seed, unsigned n);
static void fill_directory_names(void);
static void write_names(void);
static void fill_slots(void);
static void write_image(const char *path, const uint8_t *data, int clear_mark);

/* The series of shortages are the scenarios. */
static const struct scenario scenarios[] = {
	{ "memory", run_random },
	{ "media", run_random },
	{ "crash-check", run_crash }
};

/*
 * The truncates here carry no credential and are not a change of content the
 * set-id bits answer to, so neither of these is ever asked.
 */
int
vfs_clear_setid_on_content_change(
	struct inode *inode)
{
	(void)inode;
	CHECK(0);
	return 0;
}

int
vfs_clear_setid_on_write(
	struct inode *inode,
	const struct ucred *cred)
{
	(void)inode;
	(void)cred;
	CHECK(0);
	return 0;
}

/*
 * Runs the series its first argument names on the image its second names.
 */
int
main(
	int argc,
	char **argv)
{
	const char *kind;
	const char *shift;
	int status;

	binary_path = argv[0];
	if (argc >= 2)
		media = kern_strcmp(argv[1], "media") == 0;

	/* A shape whose partition begins off its disk's blocks, as the script's volume kind or SWEEP_SHIFT says. */
	kind = getenv("RANDOM_VOLUME");
	if (kind != NULL && (kern_strcmp(kind, "shift7") == 0 || kern_strcmp(kind, "big7") == 0))
		partition_shift = 7U;
	shift = getenv("SWEEP_SHIFT");
	if (shift != NULL)
		partition_shift = (uint32_t)(shift[0] - '0');

	/* The harness runs it. */
	status = run_scenarios(scenarios, sizeof(scenarios) / sizeof(scenarios[0]), argc, argv);
	return status;
}

/* Runs the operations of one seed. */
static void
run_random(void)
{
	const char *steps_text;
	const char *text;
	unsigned steps;

	/* What the script set. */
	text = getenv("SEED");
	seed = text != NULL ? (unsigned)strtoul(text, NULL, 10) : 1U;
	steps_text = getenv("STEPS");
	steps = steps_text != NULL ? (unsigned)strtoul(steps_text, NULL, 10) : 2000U;
	text = getenv("RANDOM_VOLUME");
	tail_volume = text != NULL && kern_strcmp(text, "tail") == 0;
	check_script = getenv("RANDOM_CHECK");
	work_directory = getenv("RANDOM_WORK");
	CHECK(check_script != NULL && work_directory != NULL);
	operation_state = (uint64_t)seed * 0x9e3779b97f4a7c15ULL + 1U;
	shortage_state = (uint64_t)seed * 0xc2b2ae3d27d4eb4fULL + 7U;
	write_names();
	fill_slots();
	pmem_too = 1;
	crash_image = calloc(1, image_bytes);
	fresh_image = calloc(1, image_bytes);
	CHECK(crash_image != NULL && fresh_image != NULL);

	/* A change of length is made inside a resize, as the VFS makes it. */
	vm_resize_published = 1;

	/* The first mount makes the batched journal; waits move the clock after it. */
	volume_mount_quiet();
	volume_unmount_quiet();
	sleeps_move_clock = 1;
	volume_mount_quiet();
	fill_directory_names();
	CHECK(mount_sync_all() == 0);
	volume_unmount_quiet();
	kern_memcpy(fresh_image, image, image_bytes);
	volume_mount_quiet();

	/* The operations, with the whole volume compared now and then. */
	for (step_number = 0; step_number < steps; step_number++) {
		one_step();
		if (stopped)
			start_over();
		else if ((step_number + 1U) % CHECKPOINT == 0U)
			checkpoint();
	}
	checkpoint();
	printf("RANDOM seed %u %s %s: %u steps, %u shortages, %u failed, %u failed while nothing was short, "
	    "%u done on failure, %u bytes left past the end, %u behind a truncate, %u checkpoints, "
	    "%u crash copies (%u files looked at), %u images with what may be left, "
	    "%u content after another mount, %u stopped, %u disks attached again\n",
	    seed, tail_volume ? "tail" : "plain", media ? "media" : "memory", step_number, shortages,
	    failed, failed_calm, done_on_failure, ghost_seen, behinds, checkpoints, crashes,
	    crashed_files, allowed_images, cleaned_by_mount, stopped_volumes, attached_again);
}

/* Picks an operation, runs it, and holds its answer against the volume. */
static void
one_step(void)
{
	static struct step step;
	static struct step other;
	unsigned stops;
	unsigned lost;
	int crash_now;
	int with_behind;

	/* The shortage of this step, if any. */
	choose_shortage();
	journal_sleeps = 0;
	with_behind = shortage_left != 0U && shortage == SHORT_BEHIND && shortage_fresh;
	shortage_fresh = 0;

	/* The operation, and behind a truncate the one another thread does. */
	while (!choose(&step, NULL))
		;
	behind = NULL;
	if (with_behind) {
		while (step.kind != OP_SHRINK && !choose(&step, NULL))
			;
		step.kind = OP_SHRINK;
		step.file = pick_file();
		if (step.file >= 0 && files[step.file].size > 0) {
			step.from = slot_of_file(step.file);
			step.offset = (off_t)random_below(&operation_state, (unsigned)files[step.file].size);
			if (random_below(&operation_state, 2) == 0U)
				step.offset = 0;
			while (!choose(&other, &step))
				;
			behind = &other;
		} else {
			while (!choose(&step, NULL))
				;
			with_behind = 0;
		}
	}
	printf("step %u: %s file %d slot %d to %d offset %lld length %zu value %u shortage %s\n",
	    step_number, kind_name[step.kind], step.file, step.from, step.to, (long long)step.offset,
	    step.length, step.value, shortage_left != 0U ? shortage_name[shortage] : "none");
	if (behind != NULL)
		printf("step %u: behind it %s file %d slot %d to %d offset %lld length %zu\n", step_number,
		    kind_name[other.kind], other.file, other.from, other.to, (long long)other.offset,
		    other.length);
	prepare(&step);
	if (behind != NULL)
		prepare(behind);
	mark_changed(&step);
	if (behind != NULL)
		mark_changed(behind);

	/* Now and then the disk is copied, at once or at the operation's next write. */
	crash_now = random_below(&shortage_state, CRASH_CHANCE) == 0U;
	if (crash_now && random_below(&shortage_state, 2) == 0U)
		take_crash_copy();
	else if (crash_now)
		during_write = take_crash_copy;

	/* The operation, with what is short. */
	stops = stops_said;
	behind_ran = 0;
	apply_shortage();
	if (with_behind)
		fill_and_run_behind(&step);
	else
		execute(&step);
	clear_shortage();
	during_write = NULL;
	printf("step %u: answered %ld\n", step_number, step.answer);

	/* A disk that lost writes stops the volume at its next write, if it did not yet. */
	lost = disk_flush_lost(volume_disk);
	stopped = stops_said != stops || lost != 0;

	/* The copy is looked at before anything else changes the disk. */
	if (crash_taken) {
		crash_taken = 0;
		check_crash();
	}
	release(&step);
	if (behind != NULL)
		release(behind);
	if (stopped) {
		/* A sync or fsync that answered the failure has said so already. */
		stopped_end((step.kind == OP_SYNC || step.kind == OP_FSYNC) && step.answer < 0);
		return;
	}

	/* What the answers promised. */
	settle(&step);
	if (behind != NULL && behind_ran) {
		printf("step %u: behind it answered %ld\n", step_number, behind->answer);
		behinds++;
		settle(behind);
	}
	check_names();
	if (step.file >= 0 && files[step.file].live)
		check_contents(step.file);
	if (behind != NULL && behind_ran && other.file >= 0 && files[other.file].live)
		check_contents(other.file);
}

/* A number below a bound from a generator (xorshift). */
static unsigned
random_below(
	uint64_t *state,
	unsigned bound)
{
	uint64_t x;

	x = *state;
	x ^= x << 13;
	x ^= x >> 7;
	x ^= x << 17;
	*state = x;
	return (unsigned)((x >> 16) % bound);
}

/* Goes on with the shortage under way, or starts one. */
static void
choose_shortage(void)
{
	if (shortage_left != 0U) {
		shortage_left--;
		if (shortage_left == 0U)
			end_shortage();
	}
	if (shortage_left != 0U || random_below(&shortage_state, SHORTAGE_CHANCE) != 0U)
		return;
	if (media) {
		shortage = (enum shortage)(MEDIA_WRITE + (int)random_below(&shortage_state, SHORTAGES - MEDIA_WRITE));
	} else {
		shortage = (enum shortage)random_below(&shortage_state, MEDIA_WRITE);

		/* The tail journal has no commit to run short, nor a transaction to fill. */
		if (tail_volume && shortage <= SHORT_BEHIND)
			shortage = SHORT_ALLOC;
	}
	shortage_left = 1U + random_below(&shortage_state, SHORTAGE_STEPS);
	volume_short = 1;
	shortage_fresh = 1;
	shortages++;
	printf("step %u: short of %s for %u\n", step_number, shortage_name[shortage], shortage_left);
}

/*
 * Picks an operation the model allows.  With avoid, one that may run behind
 * that truncate: it does not touch its file or its names.
 */
static int
choose(
	struct step *step,
	const struct step *avoid)
{
	struct model_file *file;
	unsigned total;
	unsigned pick;
	unsigned k;
	int dir;
	int sub;
	int n;

	kern_memset(step, 0, sizeof(*step));
	step->file = -1;
	step->from = -1;
	step->to = -1;
	total = 0;
	for (k = 0; k < OPS; k++)
		total += kind_weight[k];
	pick = random_below(&operation_state, total);
	for (k = 0; pick >= kind_weight[k]; k++)
		pick -= kind_weight[k];
	step->kind = (enum kind)k;
	dir = (int)random_below(&operation_state, DIRS);
	step->from_dir = dir;
	if (avoid != NULL && step->kind != OP_APPEND && step->kind != OP_OVERWRITE && step->kind != OP_HOLE &&
	    step->kind != OP_CREATE && step->kind != OP_MKDIR && step->kind != OP_SETXATTR &&
	    step->kind != OP_CHMOD && step->kind != OP_ALLOCATE)
		return 0;

	/* An operation on a file. */
	if (step->kind <= OP_ALLOCATE || step->kind == OP_LINK || step->kind == OP_SETXATTR ||
	    step->kind == OP_CHMOD || step->kind == OP_FSYNC) {
		step->file = pick_file();
		if (step->file < 0 || (avoid != NULL && step->file == avoid->file))
			return 0;
		step->from = slot_of_file(step->file);
	}
	file = step->file >= 0 ? &files[step->file] : NULL;

	/* What each needs besides. */
	if (step->kind == OP_APPEND || step->kind == OP_HOLE) {
		step->offset = file->size;
		if (step->kind == OP_HOLE)
			step->offset += 1 + (off_t)random_below(&operation_state, 40000);
		step->length = 1U + random_below(&operation_state, WRITE_LIMIT);
		return step->offset + (off_t)step->length <= FILE_LIMIT;
	}
	if (step->kind == OP_OVERWRITE) {
		if (file->size == 0)
			return 0;
		step->offset = (off_t)random_below(&operation_state, (unsigned)file->size);
		step->length = 1U + random_below(&operation_state, WRITE_LIMIT);
		return step->offset + (off_t)step->length <= FILE_LIMIT;
	}
	if (step->kind == OP_SHRINK) {
		if (file->size == 0)
			return 0;
		step->offset = (off_t)random_below(&operation_state, (unsigned)file->size);
		return 1;
	}
	if (step->kind == OP_GROW) {
		step->offset = file->size + 1 + (off_t)random_below(&operation_state, 40000);
		return step->offset <= FILE_LIMIT;
	}
	if (step->kind == OP_ALLOCATE) {
		step->offset = (file->size + 4095) & ~(off_t)4095;
		if (random_below(&operation_state, 2) == 0U)
			step->offset = file->size;
		step->length = 4096U * (1U + random_below(&operation_state, 16));
		return step->offset + (off_t)step->length + 8192 <= FILE_LIMIT;
	}
	if (step->kind == OP_CREATE) {
		for (n = 0; n < FILES && files[n].live; n++)
			;
		step->file = n < FILES ? n : -1;
		step->to = pick_slot(0);
		return step->file >= 0 && step->to >= 0;
	}
	if (step->kind == OP_UNLINK) {
		step->from = pick_slot(1);
		if (step->from < 0)
			return 0;
		step->file = slots[step->from];
		return 1;
	}
	if (step->kind == OP_MKDIR)
		return !subdirectory[dir];
	if (step->kind == OP_RMDIR) {
		if (!subdirectory[dir])
			return 0;
		for (n = 0; n < NAMES; n++)
			if (slots[(dir * 2 + 1) * NAMES + n] >= 0)
				return 0;
		return 1;
	}
	if (step->kind == OP_RENAME) {
		step->from = pick_slot(1);
		if (step->from < 0)
			return 0;
		step->file = slots[step->from];
		sub = (int)random_below(&operation_state, 2);
		if (sub && !subdirectory[dir])
			sub = 0;
		step->to = (dir * 2 + sub) * NAMES + (int)random_below(&operation_state, NAMES);
		return step->to != step->from;
	}
	if (step->kind == OP_RENAME_DIR) {
		step->to_dir = (int)random_below(&operation_state, DIRS);
		if (!subdirectory[dir] || step->to_dir == dir)
			return 0;
		for (n = 0; subdirectory[step->to_dir] && n < NAMES; n++)
			if (slots[(step->to_dir * 2 + 1) * NAMES + n] >= 0)
				return 0;
		return 1;
	}
	if (step->kind == OP_LINK) {
		step->to = pick_slot(0);
		return step->to >= 0;
	}
	if (step->kind == OP_SETXATTR) {
		step->length = 1U + random_below(&operation_state, XATTR_LIMIT / 2);
		if (random_below(&operation_state, 4) == 0U)
			step->length = XATTR_LIMIT;
		step->value = random_below(&operation_state, 1000000);
		return 1;
	}
	if (step->kind == OP_CHMOD) {
		step->value = 0600U | random_below(&operation_state, 0200);
		return 1;
	}

	/* A worker that gets no memory for its commit would go on for ever. */
	if (step->kind == OP_WORKER && shortage_left != 0U && shortage <= SHORT_BEHIND)
		return 0;
	return 1;
}

/* The first slot that names a file. */
static int
slot_of_file(
	int file)
{
	int s;

	for (s = 0; s < SLOTS; s++)
		if (slots[s] == file)
			return s;
	violation("the model lost a file's name");
	return -1;
}

/* A slot that names a file (used) or nothing, in a directory there is; -1 for none found. */
static int
pick_slot(
	int used)
{
	int tries;
	int s;

	for (tries = 0; tries < 16; tries++) {
		s = (int)random_below(&operation_state, SLOTS);
		if ((s / NAMES) % 2 == 1 && !subdirectory[s / NAMES / 2])
			continue;
		if ((slots[s] >= 0) == (used != 0))
			return s;
	}
	return -1;
}

/* A file there is; -1 for none. */
static int
pick_file(void)
{
	int tries;
	int file;

	for (tries = 0; tries < 16; tries++) {
		file = (int)random_below(&operation_state, FILES);
		if (files[file].live)
			return file;
	}
	return -1;
}

/* Finds the inodes the operation works on, with nothing short. */
static void
prepare(
	struct step *step)
{
	step->inode = NULL;
	step->source = NULL;
	step->target = NULL;
	if (step->file >= 0 && step->kind != OP_CREATE && step->kind != OP_UNLINK && step->kind != OP_RENAME)
		step->inode = slot_inode(step->from);
	if (step->kind == OP_CREATE || step->kind == OP_LINK)
		step->target = directory_of(step->to);
	if (step->kind == OP_UNLINK || step->kind == OP_RENAME)
		step->source = directory_of(step->from);
	if (step->kind == OP_RENAME)
		step->target = directory_of(step->to);
	if (step->kind == OP_MKDIR || step->kind == OP_RMDIR || step->kind == OP_RENAME_DIR)
		step->source = top_directory(step->from_dir);
	if (step->kind == OP_RENAME_DIR)
		step->target = top_directory(step->to_dir);
}

/* Lets the inodes go. */
static void
release(
	struct step *step)
{
	if (step->inode != NULL)
		inode_release(step->inode);
	if (step->source != NULL)
		inode_release(step->source);
	if (step->target != NULL)
		inode_release(step->target);
}

/* Takes away the promise for the files the operation may change. */
static void
mark_changed(
	const struct step *step)
{
	int dir;
	int n;
	int s;

	if (step->kind == OP_FSYNC || step->kind == OP_SYNC || step->kind == OP_COMMIT ||
	    step->kind == OP_WORKER || step->kind == OP_EVICT)
		return;
	if (step->file >= 0)
		durable[step->file].valid = 0;
	if (step->to >= 0 && slots[step->to] >= 0)
		durable[slots[step->to]].valid = 0;
	if (step->kind == OP_RENAME_DIR)
		for (dir = 0; dir < 2; dir++)
			for (n = 0; n < NAMES; n++) {
				s = ((dir == 0 ? step->from_dir : step->to_dir) * 2 + 1) * NAMES + n;
				if (slots[s] >= 0)
					durable[slots[s]].valid = 0;
			}
}

/* Makes what is short short, for the one operation. */
static void
apply_shortage(void)
{
	int k;

	if (shortage_left == 0U)
		return;
	k = (int)random_below(&shortage_state, shortage == SHORT_READ || shortage == SHORT_READ_ONE ? 8U : 40U);
	read_once = shortage == SHORT_READ_ONE || shortage == SHORT_EVICT_ONE;
	evictions = 0;
	switch (shortage) {
	case SHORT_COMMIT:
	case SHORT_BEHIND:
		flush_error = ENOMEM;
		break;
	case SHORT_ALLOC:
		malloc_after = k;
		break;
	case SHORT_ALLOC_ONE:
		malloc_only = k + 1;
		break;
	case SHORT_READ:
	case SHORT_READ_ONE:
		read_nomem_after = k;
		break;
	case SHORT_EVICT:
	case SHORT_EVICT_ONE:
		evict_at = k;
		break;
	case MEDIA_WRITE:
		write_error = EIO;
		break;
	case MEDIA_FLUSH:
		flush_error = EIO;
		break;
	case MEDIA_READ:
		read_error = EIO;
		break;
	case MEDIA_ONE:
		fail_after = k;
		fail_once = EIO;
		break;
	default:
		break;
	}
}

/* Lets everything work again, until the next operation of the shortage. */
static void
clear_shortage(void)
{
	malloc_after = -1;
	malloc_only = -1;
	read_nomem_after = -1;
	evict_at = -1;
	flush_error = 0;
	write_error = 0;
	read_error = 0;
	fail_after = -1;
}

/* Says that the shortage is over. */
static void
end_shortage(void)
{
	clear_shortage();
	printf("step %u: no longer short\n", step_number);
}

/* Runs one operation and keeps what it answered. */
static void
execute(
	struct step *step)
{
	static uint8_t data[FILE_LIMIT];
	static uint8_t value[XATTR_LIMIT];
	struct inode_creation_request request;
	struct inode_data_extent extent;
	struct componentname component;
	struct componentname second;
	struct file open_file;
	struct stat status;
	struct inode *made;
	size_t n;
	int error;

	kern_memset(&open_file, 0, sizeof(open_file));
	if (step->inode != NULL) {
		open_file.f_inode = step->inode;
		open_file.f_vm_inode = step->inode;
		open_file.f_ops = step->inode->i_fop;
	}
	error = 0;
	made = NULL;
	switch (step->kind) {
	case OP_APPEND:
	case OP_OVERWRITE:
	case OP_HOLE:
		for (n = 0; n < step->length; n++)
			data[n] = write_byte(step->offset + (off_t)n);
		step->answer = vm_resize_pwrite(&open_file, data, step->length, step->offset);
		return;
	case OP_SHRINK:
	case OP_GROW:
		error = inode_truncate_limited_cred(step->inode, step->offset, UINT64_MAX, NULL, NULL);
		break;
	case OP_ALLOCATE:
		error = vm_resize_data_map(step->inode, step->offset, step->length, INODE_DATA_ALLOCATE,
		    NULL, &extent);
		break;
	case OP_CREATE:
		CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
		componentname_of(&component, name_of(step->to));
		error = inode_create(step->target, &component, &request, &made);
		break;
	case OP_MKDIR:
		CHECK(inode_creation_request_system(INODE_DIR, 0755, 0, 0, 0, &request) == 0);
		componentname_of(&component, "s");
		error = inode_mkdir(step->source, &component, &request, &made);
		break;
	case OP_UNLINK:
		componentname_of(&component, name_of(step->from));
		error = inode_unlink(step->source, &component);
		break;
	case OP_RMDIR:
		componentname_of(&component, "s");
		error = inode_rmdir(step->source, &component);
		break;
	case OP_RENAME:
		componentname_of(&component, name_of(step->from));
		componentname_of(&second, name_of(step->to));
		error = inode_rename(step->source, &component, step->target, &second, 0);
		break;
	case OP_RENAME_DIR:
		componentname_of(&component, "s");
		componentname_of(&second, "s");
		error = inode_rename(step->source, &component, step->target, &second, 0);
		break;
	case OP_LINK:
		componentname_of(&component, name_of(step->to));
		error = inode_link(step->target, &component, step->inode);
		break;
	case OP_SETXATTR:
		for (n = 0; n < step->length; n++)
			value[n] = xattr_byte(step->value, (unsigned)n);
		error = step->inode->i_op->setxattr(step->inode, "user.x", value, step->length, 0);
		break;
	case OP_CHMOD:
		kern_memset(&status, 0, sizeof(status));
		status.st_mode = (step->inode->i_mode & 0170000) | step->value;
		error = step->inode->i_op->setattr(step->inode, &status, INODE_ATTR_MODE);
		break;
	case OP_FSYNC:
		error = file_fsync(&open_file);
		break;
	case OP_SYNC:
		error = mount_sync_all();
		break;
	case OP_COMMIT:
		if (hook != NULL)
			hook(hook_argument);
		break;
	case OP_WORKER:
		if (thread_entry != NULL)
			worker_pass();
		break;
	case OP_EVICT:
		(void)buf_reclaim((size_t)1 << 30, 0);
		break;
	default:
		break;
	}
	if (made != NULL)
		inode_release(made);
	step->answer = -error;
}

/*
 * Fills the running transaction while no commit gets memory, then truncates
 * with another operation run in the truncate's first wait.
 */
static void
fill_and_run_behind(
	struct step *step)
{
	static uint8_t value[XATTR_LIMIT];
	struct componentname component;
	struct inode *spread;
	struct inode *file;
	char name[16];
	unsigned pass;
	unsigned n;
	int error;

	componentname_of(&component, "spread");
	CHECK(inode_lookup(volume->m_root, &component, &spread) == 0);
	error = 0;
	for (pass = 0; pass < SPREAD_PASSES && error == 0; pass++) {
		kern_memset(value, (int)('a' + pass % 26U), sizeof(value));
		for (n = 0; n < SPREAD_FILES && error == 0; n++) {
			(void)snprintf(name, sizeof(name), "s%u", n);
			file = lookup_in(spread, name);
			error = file->i_op->setxattr(file, "user.fill", value, sizeof(value), 0);
			inode_release(file);
		}
	}
	inode_release(spread);
	printf("step %u: the transaction filled, the last change answered %d\n", step_number, error);
	journal_sleeps = 0;
	in_journal_sleep = run_behind;
	execute(step);
	in_journal_sleep = NULL;
}

/* The other thread's operation, in the truncate's wait. */
static void
run_behind(void)
{
	in_journal_sleep = NULL;
	running = &other_thread;
	execute(behind);
	running = &test_thread;
	behind_ran = 1;
}

/* Brings the model up to the answer, checking what the answer promised. */
static void
settle(
	struct step *step)
{
	if (step->answer < 0) {
		failed++;
		volume_failed = 1;

		/*
		 * A sync may answer a commit's earlier want of memory, and an
		 * allocation over a partial last block is not supported.
		 */
		if (shortage_left == 0U && step->kind != OP_ALLOCATE &&
		    !((step->kind == OP_SYNC || step->kind == OP_FSYNC) && step->answer == -ENOMEM)) {
			failed_calm++;
			printf("step %u: failed while nothing was short\n", step_number);
		}
	}
	switch (step->kind) {
	case OP_APPEND:
	case OP_OVERWRITE:
	case OP_HOLE:
		settle_write(step);
		break;
	case OP_SHRINK:
	case OP_GROW:
		settle_truncate(step);
		break;
	case OP_ALLOCATE:
		settle_allocate(step);
		break;
	case OP_CREATE:
	case OP_UNLINK:
	case OP_MKDIR:
	case OP_RMDIR:
	case OP_RENAME:
	case OP_RENAME_DIR:
	case OP_LINK:
		settle_names(step);
		break;
	case OP_SETXATTR:
	case OP_CHMOD:
		settle_attributes(step);
		break;
	case OP_FSYNC:
		if (step->answer == 0)
			save_file(step->file);
		break;
	case OP_SYNC:
		if (step->answer == 0)
			save_all();
		break;
	default:
		break;
	}
}

/* A write: the bytes answered are there, the rest of the range old or new. */
static void
settle_write(
	struct step *step)
{
	struct model_file *file;
	const uint8_t *found;
	off_t size;
	off_t wanted;
	off_t end;
	off_t at;
	off_t done;

	file = &files[step->file];
	done = step->answer > 0 ? step->offset + step->answer : step->offset;
	end = step->offset + (off_t)step->length;
	wanted = file->size;
	if (step->answer > 0 && done > wanted)
		wanted = done;
	found = read_file(step->file, &size);
	if (size != wanted)
		violation(step->answer > 0 && size < done ? "a write that answered success is not there" :
		    "a write left a wrong size");

	/* The bytes written, those a growth passed over, and those of the range. */
	adopt_grown(step->file, file->size, step->offset < size ? step->offset : size, found);
	for (at = step->offset; at < size && at < end; at++) {
		if (found[at] == write_byte(at))
			file->data[at] = found[at];
		else if (at < done)
			violation("a write that answered success is not there");
		else if (at >= file->size || found[at] != file->data[at])
			violation("a write left a byte neither old nor new");
	}
	for (at = 0; at < file->size && at < step->offset; at++)
		if (found[at] != file->data[at])
			violation("a write changed a byte before it");
	for (at = end; at < file->size; at++)
		if (found[at] != file->data[at])
			violation("a write changed a byte after it");
	file->size = size;
	if (step->answer > 0 && done > file->written_end)
		file->written_end = done;
	clear_ghost(step->file, 0, size);

	/* Past the end it may show what it meant to put there. */
	for (at = size; at < end; at++)
		meant(step->file, at, write_byte(at));
}

/*
 * A truncate: the size asked when it succeeds, and the size from before when it
 * fails (a tail-journal volume may leave a shrink that failed part way).
 */
static void
settle_truncate(
	struct step *step)
{
	struct model_file *file;
	const uint8_t *found;
	off_t size;
	off_t before;

	file = &files[step->file];
	before = file->size;
	found = read_file(step->file, &size);
	if (step->answer >= 0 && size != step->offset)
		violation("a truncate that answered success left another size");
	if (step->answer < 0 && step->offset >= before && size != before)
		violation("a growth that failed changed the size");
	if (step->answer < 0 && step->offset < before && !tail_volume && size != before)
		violation("a shrink that failed changed the size");
	if (step->answer < 0 && step->offset < before && (size < step->offset || size > before))
		violation("a shrink that failed left a size out of range");
	if (size > before) {
		adopt_grown(step->file, before, size, found);
	} else {
		/* Zeroes from here to the old end. */
		kern_memset(file->data + size, 0, (size_t)(before - size));
		clear_ghost(step->file, size, before);
	}
	file->size = size;
	if (size < file->written_end)
		file->written_end = size;
}

/* An allocation: a growth over zeroes, or nothing. */
static void
settle_allocate(
	struct step *step)
{
	struct model_file *file;
	const uint8_t *found;
	off_t size;

	file = &files[step->file];
	found = read_file(step->file, &size);
	if (step->answer < 0 && size != file->size)
		violation("an allocation that failed changed the size");
	if (size < file->size || size > step->offset + (off_t)step->length + 8192)
		violation("an allocation left a wrong size");
	adopt_grown(step->file, file->size, size, found);
	file->size = size;
}

/* A change of names: all of it, or none. */
static void
settle_names(
	struct step *step)
{
	struct model_file *file;
	struct inode *made;
	int replaced;
	int from;
	int to;
	int n;

	if (step->answer < 0)
		return;
	switch (step->kind) {
	case OP_CREATE:
		slots[step->to] = step->file;
		file = &files[step->file];
		kern_memset(file, 0, sizeof(*file));
		file->live = 1;
		file->links = 1;
		file->mode = 0644;
		file->xattr_length = -1;
		made = slot_inode(step->to);
		if (made == NULL)
			violation("a create that answered success made no name");
		file->ino = made->i_ino;
		inode_release(made);
		durable[step->file].valid = 0;
		break;
	case OP_UNLINK:
		slots[step->from] = -1;
		if (--files[step->file].links == 0U)
			files[step->file].live = 0;
		break;
	case OP_RENAME:
		replaced = slots[step->to];
		if (replaced == step->file)
			break;
		if (replaced >= 0 && --files[replaced].links == 0U)
			files[replaced].live = 0;
		slots[step->to] = step->file;
		slots[step->from] = -1;
		break;
	case OP_LINK:
		slots[step->to] = step->file;
		files[step->file].links++;
		break;
	case OP_MKDIR:
		subdirectory[step->from_dir] = 1;
		break;
	case OP_RMDIR:
		subdirectory[step->from_dir] = 0;
		break;
	case OP_RENAME_DIR:
		for (n = 0; n < NAMES; n++) {
			from = (step->from_dir * 2 + 1) * NAMES + n;
			to = (step->to_dir * 2 + 1) * NAMES + n;
			slots[to] = slots[from];
			slots[from] = -1;
		}
		subdirectory[step->from_dir] = 0;
		subdirectory[step->to_dir] = 1;
		break;
	default:
		break;
	}
}

/* A change of an attribute: all of it, or none. */
static void
settle_attributes(
	struct step *step)
{
	static uint8_t value[XATTR_LIMIT];
	struct model_file *file;
	struct inode *inode;
	ssize_t length;
	size_t n;

	file = &files[step->file];
	if (step->answer >= 0) {
		if (step->kind == OP_CHMOD)
			file->mode = step->value;
		else {
			file->xattr_length = (int)step->length;
			file->xattr_seed = step->value;
		}
		return;
	}
	if (step->kind != OP_SETXATTR || !tail_volume)
		return;

	/* On the tail journal the new attribute may be there after a failure. */
	inode = slot_inode(step->from);
	length = inode->i_op->getxattr(inode, "user.x", value, sizeof(value));
	inode_release(inode);
	if (length != (ssize_t)step->length)
		return;
	for (n = 0; n < step->length; n++)
		if (value[n] != xattr_byte(step->value, (unsigned)n))
			return;
	done_on_failure++;
	file->xattr_length = (int)step->length;
	file->xattr_seed = step->value;
}

/* Takes what a growth shows between two places: zeroes, or bytes meant there. */
static void
adopt_grown(
	int file,
	off_t from,
	off_t to,
	const uint8_t *found)
{
	struct model_file *model;
	off_t at;

	model = &files[file];
	for (at = from; at < to; at++) {
		if (found[at] != 0) {
			if (found[at] != model->ghost[0][at] && found[at] != model->ghost[1][at])
				violation("a growth shows bytes no write meant there");
			ghost_seen++;
		}
		model->data[at] = found[at];
	}
	clear_ghost(file, from, to);
}

/* Notes a byte a write meant to put past the end. */
static void
meant(
	int file,
	off_t at,
	uint8_t byte)
{
	files[file].ghost[1][at] = files[file].ghost[0][at];
	files[file].ghost[0][at] = byte;
}

/* Forgets what was meant between two places. */
static void
clear_ghost(
	int file,
	off_t from,
	off_t to)
{
	if (to <= from)
		return;
	kern_memset(files[file].ghost[0] + from, 0, (size_t)(to - from));
	kern_memset(files[file].ghost[1] + from, 0, (size_t)(to - from));
}

/* Holds a size against the model. */
static void
check_size(
	const struct model_file *file,
	off_t size)
{
	if (size == file->size)
		return;
	printf("the size is %lld, the model's %lld, writes reached %lld\n", (long long)size,
	    (long long)file->size, (long long)file->written_end);
	if (size < file->written_end)
		violation("a write that answered success is not there");
	violation("a size is wrong");
}

/* Holds every name, and what every file says of itself, against the model. */
static void
check_names(void)
{
	static uint8_t value[XATTR_LIMIT];
	struct componentname component;
	struct model_file *file;
	struct inode *directory;
	struct inode *found;
	ssize_t length;
	unsigned n;
	int file_number;
	int dir;
	int s;

	for (dir = 0; dir < DIRS; dir++) {
		directory = top_directory(dir);
		componentname_of(&component, "s");
		found = lookup_in(directory, "s");
		inode_release(directory);
		if ((found != NULL) != subdirectory[dir])
			violation("a subdirectory is not as the model says");
		if (found != NULL)
			inode_release(found);
	}
	for (s = 0; s < SLOTS; s++) {
		if ((s / NAMES) % 2 == 1 && !subdirectory[s / NAMES / 2])
			continue;
		file_number = slots[s];
		found = slot_inode(s);
		if ((found != NULL) != (file_number >= 0))
			violation("a name is not as the model says");
		if (found == NULL)
			continue;
		file = &files[file_number];
		if (found->i_ino != file->ino)
			violation("a name holds another file");
		if (found->i_linkcount != file->links)
			violation("a link count is wrong");
		check_size(file, found->i_size);
		if (((unsigned)found->i_mode & 07777U) != file->mode)
			violation("a mode is wrong");
		length = found->i_op->getxattr(found, "user.x", value, sizeof(value));
		if ((length >= 0 ? (int)length : -1) != file->xattr_length)
			violation("an attribute's length is wrong");
		for (n = 0; length > 0 && n < (unsigned)length; n++)
			if (value[n] != xattr_byte(file->xattr_seed, n))
				violation("an attribute's bytes are wrong");
		inode_release(found);
	}
}

/* Holds the bytes of one file against the model. */
static void
check_contents(
	int file)
{
	const uint8_t *found;
	off_t size;

	found = read_file(file, &size);
	check_size(&files[file], size);
	if (kern_memcmp(found, files[file].data, (size_t)size) != 0)
		violation("a file's bytes differ from the model");
}

/* Holds the whole volume against the model. */
static void
check_all(void)
{
	int n;

	check_names();
	for (n = 0; n < FILES; n++)
		if (files[n].live)
			check_contents(n);
}

/* Reads a file whole, by one of its names. */
static const uint8_t *
read_file(
	int file,
	off_t *size)
{
	static uint8_t data[FILE_LIMIT + 16384];
	struct file open_file;
	struct inode *inode;
	size_t amount;
	off_t at;

	inode = slot_inode(slot_of_file(file));
	if (inode == NULL)
		violation("a file's name is gone");
	*size = inode->i_size;
	if (*size > (off_t)sizeof(data))
		violation("a file grew past anything asked");
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = inode;
	open_file.f_ops = inode->i_fop;
	for (at = 0; at < *size; at += (off_t)amount) {
		amount = CHUNK;
		if ((off_t)amount > *size - at)
			amount = (size_t)(*size - at);
		if (open_file.f_ops->pread(&open_file, data + at, amount, at) != (ssize_t)amount)
			violation("a read failed");
	}
	inode_release(inode);
	return data;
}

/* Keeps a file as a sync or fsync that answered 0 left it. */
static void
save_file(
	int file)
{
	struct saved_file *saved;
	int s;

	saved = &durable[file];
	saved->valid = files[file].live;
	saved->size = files[file].size;
	saved->mode = files[file].mode;
	saved->xattr_length = files[file].xattr_length;
	saved->xattr_seed = files[file].xattr_seed;
	saved->places = 0;
	for (s = 0; s < SLOTS; s++)
		if (slots[s] == file)
			saved->place[saved->places++] = s;
	kern_memcpy(saved->data, files[file].data, FILE_LIMIT);
}

/* Keeps every file. */
static void
save_all(void)
{
	int n;

	for (n = 0; n < FILES; n++)
		save_file(n);
}

/* Copies the disk as it is, with what has to be on it. */
static void
take_crash_copy(void)
{
	kern_memcpy(crash_image, image, image_bytes);
	kern_memcpy(crash_durable, durable, sizeof(durable));
	crash_taken = 1;
}

/* Has another process mount the copy of the disk and look at it. */
static void
check_crash(void)
{
	static char image_path[512];
	static char wanted_path[512];
	static char command[2048];
	int fd;
	int status;
	int n;

	(void)snprintf(image_path, sizeof(image_path), "%s/crash.img", work_directory);
	(void)snprintf(wanted_path, sizeof(wanted_path), "%s/crash.wanted", work_directory);
	write_image(image_path, crash_image, 0);
	fd = open(wanted_path, 0x241, 0644);
	CHECK(fd >= 0);
	CHECK(write(fd, crash_durable, sizeof(crash_durable)) == (long)sizeof(crash_durable));
	(void)close(fd);
	(void)snprintf(command, sizeof(command),
	    "CRASH_WANTED='%s' CRASH_DUMP='%s/crash-after.img' CRASH_KIND=%s RANDOM_CHECK='%s' "
	    "'%s' crash-check '%s' >'%s/crash.log' 2>&1",
	    wanted_path, work_directory, image_kind(), check_script, binary_path,
	    image_path, work_directory);
	fflush(NULL);
	status = system(command);
	crashes++;
	for (n = 0; n < FILES; n++)
		if (crash_durable[n].valid)
			crashed_files++;
	if (status == CHECK_ALLOWED * 256)
		allowed_images++;
	else if (status != 0)
		violation("the copy of the disk, mounted by another process, is wrong (see crash.log)");
}

/*
 * The other process: mounts the copy, looks at the files that have to be
 * there, unmounts, and has fsck read it.
 */
static void
run_crash(void)
{
	static struct saved_file wanted[FILES];
	static char command[2048];
	static uint8_t value[XATTR_LIMIT];
	static uint8_t data[FILE_LIMIT];
	struct saved_file *saved;
	struct file open_file;
	struct inode *inode;
	uint64_t ino;
	ssize_t length;
	size_t amount;
	unsigned n;
	unsigned place;
	off_t at;
	int fd;
	int file;
	int status;

	fd = open(getenv("CRASH_WANTED"), 0);
	CHECK(fd >= 0);
	CHECK(read(fd, wanted, sizeof(wanted)) == (ssize_t)sizeof(wanted));
	(void)close(fd);
	write_names();
	volume_mount_quiet();

	/* Each file that has not changed since its sync. */
	for (file = 0; file < FILES; file++) {
		saved = &wanted[file];
		if (!saved->valid)
			continue;
		ino = 0;
		for (place = 0; place < saved->places; place++) {
			inode = slot_inode(saved->place[place]);
			CHECK(inode != NULL);
			CHECK(place == 0 || inode->i_ino == ino);
			ino = inode->i_ino;
			CHECK(inode->i_linkcount == saved->places);
			CHECK(inode->i_size == saved->size);
			CHECK(((unsigned)inode->i_mode & 07777U) == saved->mode);
			length = inode->i_op->getxattr(inode, "user.x", value, sizeof(value));
			CHECK((length >= 0 ? (int)length : -1) == saved->xattr_length);
			for (n = 0; length > 0 && n < (unsigned)length; n++)
				CHECK(value[n] == xattr_byte(saved->xattr_seed, n));
			kern_memset(&open_file, 0, sizeof(open_file));
			open_file.f_inode = inode;
			open_file.f_ops = inode->i_fop;
			for (at = 0; at < saved->size; at += (off_t)amount) {
				amount = CHUNK;
				if ((off_t)amount > saved->size - at)
					amount = (size_t)(saved->size - at);
				CHECK(open_file.f_ops->pread(&open_file, data + at, amount, at) == (ssize_t)amount);
			}
			CHECK(kern_memcmp(data, saved->data, (size_t)saved->size) == 0);
			inode_release(inode);
		}
	}
	volume_unmount_quiet();

	/* What fsck finds on the volume the replay leaves. */
	write_image(getenv("CRASH_DUMP"), image, 1);
	(void)snprintf(command, sizeof(command), "sh '%s' %s '%s'", getenv("RANDOM_CHECK"), getenv("CRASH_KIND"),
	    getenv("CRASH_DUMP"));
	fflush(NULL);
	status = system(command);
	fflush(NULL);
	if (status != 0)
		exit(status == CHECK_ALLOWED * 256 ? CHECK_ALLOWED : 1);
}

/* A stopped volume has to say so, and leaves only what a stop may. */
static void
stopped_end(
	int noticed)
{
	int first;

	printf("step %u: the volume stopped\n", step_number);
	clear_shortage();
	noticed |= mount_sync_all() != 0;
	noticed |= mount_sync_all() != 0;
	if (thread_entry != NULL)
		worker_pass();
	first = unmount("/vol", 0);
	if (first != 0) {
		noticed = 1;
		CHECK(unmount("/vol", 0) == 0);
	}
	if (!noticed)
		violation("stopped and no sync or unmount said so");

	/* The next mount replays the journal; fsck reads what it leaves. */
	volume_mount_quiet();
	volume_unmount_quiet();
	if (check_image("stopped") != 0)
		violation("fsck found what a stop may not leave");
}

/* Puts the volume back as it was before any step, and the model with it. */
static void
start_over(void)
{
	stopped_volumes++;
	stopped = 0;
	shortage_left = 0;
	volume_failed = 0;
	volume_short = 0;
	CHECK(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1) == 0);
	kern_memcpy(image, fresh_image, image_bytes);
	kern_memset(files, 0, sizeof(files));
	kern_memset(durable, 0, sizeof(durable));
	kern_memset(subdirectory, 0, sizeof(subdirectory));
	fill_slots();
	volume_mount_quiet();
}

/* Memory is no longer short: a sync, a fresh mount, and the whole volume compared. */
static void
checkpoint(void)
{
	int error;

	if (shortage_left != 0U) {
		shortage_left = 0;
		end_shortage();
	}
	journal_sleeps = 0;
	error = mount_sync_all();
	if (error != 0)
		error = mount_sync_all();
	if (error != 0)
		violation("the sync after a shortage answers an error");
	check_all();
	save_all();
	if (thread_entry != NULL)
		worker_pass();
	if (unmount("/vol", 0) != 0)
		violation("the unmount after a sync answers an error");
	if (check_image(image_kind()) != 0) {
		/* An inode the reclaim worker said it left is freed by the next mount. */
		if (given_up_said == given_up_at_mount)
			violation("fsck found what the volume may not leave");
		volume_mount_quiet();
		volume_unmount_quiet();
		if (check_image(image_kind()) != 0)
			violation("fsck found what the volume may not leave");
		cleaned_by_mount++;
	}
	volume_mount_quiet();
	check_all();
	checkpoints++;
}

/* Has fsck read the unmounted volume; 0 when it finds nothing, or only what may be left. */
static int
check_image(
	const char *kind)
{
	static char path[512];
	static char command[1024];
	int status;

	(void)snprintf(path, sizeof(path), "%s/check.img", work_directory);
	write_image(path, image, 1);
	(void)snprintf(command, sizeof(command), "sh '%s' %s '%s'", check_script, kind, path);
	fflush(NULL);
	status = system(command);
	if (status == CHECK_ALLOWED * 256) {
		allowed_images++;
		return 0;
	}
	return status;
}

/* What fsck may find on the volume now, while it has not stopped. */
static const char *
image_kind(void)
{
	if (tail_volume && volume_short)
		return "leaked";
	return volume_failed ? "failed" : "done";
}

/* Names what does not hold, and ends the run. */
static void
violation(
	const char *what)
{
	printf("VIOLATION seed %u %s %s step %u: %s\n", seed, tail_volume ? "tail" : "plain",
	    media ? "media" : "memory", step_number, what);
	fflush(NULL);
	exit(1);
}

/* The directory a slot is in. */
static struct inode *
directory_of(
	int slot)
{
	struct inode *top;
	struct inode *found;

	top = top_directory(slot / NAMES / 2);
	if ((slot / NAMES) % 2 == 0)
		return top;
	found = lookup_in(top, "s");
	inode_release(top);
	if (found == NULL)
		violation("a subdirectory is gone");
	return found;
}

/* One of the directories under the root. */
static struct inode *
top_directory(
	int dir)
{
	struct inode *found;
	char name[8];

	(void)snprintf(name, sizeof(name), "d%d", dir);
	found = lookup_in(volume->m_root, name);
	if (found == NULL)
		violation("a directory is gone");
	return found;
}

/* The name of a slot in its directory. */
static const char *
name_of(
	int slot)
{
	return names[slot % NAMES];
}

/* Empties every slot. */
static void
fill_slots(void)
{
	unsigned s;

	for (s = 0; s < SLOTS; s++)
		slots[s] = -1;
}

/* Writes the names, the last of them long. */
static void
write_names(void)
{
	unsigned n;

	for (n = 0; n + 1U < NAMES; n++)
		(void)snprintf(names[n], sizeof(names[n]), "f%u", n);
	kern_memset(names[NAMES - 1], 'z', LONG_NAME);
}

/* The file a slot names, or NULL. */
static struct inode *
slot_inode(
	int slot)
{
	struct inode *directory;
	struct inode *found;

	directory = directory_of(slot);
	found = lookup_in(directory, name_of(slot));
	inode_release(directory);
	return found;
}

/* Finds a name of a directory, or NULL. */
static struct inode *
lookup_in(
	struct inode *directory,
	const char *name)
{
	struct componentname component;
	struct inode *found;
	int error;

	componentname_of(&component, name);
	found = NULL;
	error = inode_lookup(directory, &component, &found);
	if (error != 0 && error != ENOENT)
		violation("a lookup failed");
	return error == 0 ? found : NULL;
}

/* Names a component. */
static void
componentname_of(
	struct componentname *component,
	const char *name)
{
	component->cn_nameptr = name;
	component->cn_namelen = kern_strlen(name);
	component->cn_flags = 0;
}

/* Mounts the volume on /vol. */
static void
volume_mount_quiet(void)
{
	struct fat_mount_args args;
	struct path directory;

	/* A mount that makes no reclaim worker leaves none to run. */
	thread_entry = NULL;
	given_up_at_mount = given_up_said;
	kern_memset(&args, 0, sizeof(args));
	args.fspec = partition_shift != 0U ? "sda1" : "sda";
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	attach_lost_disk(&directory, &args);
	CHECK(mount_at("ufs", &directory, "vol", 0, &args, &volume) == 0);
	path_release(&directory);
}

/*
 * After a failed cache flush the disk takes no writable mount, which has to say
 * so, until it is attached again.  Attaches it again then: nothing of it stays
 * cached, and the loss is forgotten.  Any other disk is left alone.
 */
static void
attach_lost_disk(
	const struct path *directory,
	struct fat_mount_args *args)
{
	struct disk *leaf;
	int error;

	/* No flush failed. */
	if (disk_flush_lost(volume_disk) == 0)
		return;

	/* The loss is refused, and nothing is mounted. */
	error = mount_at("ufs", directory, "vol", 0, args, &volume);
	CHECK(error == EROFS);

	/* The disk as it is found again, its loss kept on the whole disk. */
	leaf = volume_disk;
	while (leaf->d_parent != NULL)
		leaf = leaf->d_parent;
	error = buf_invalidate_disk(leaf, BUF_INVALIDATE_DISCARD);
	CHECK(error == 0);
	leaf->d_flush_lost = 0;
	leaf->d_flush_covered = 0;
	attached_again++;
}

/* Runs the worker for the entries the unmount would wait on, and unmounts. */
static void
volume_unmount_quiet(void)
{
	if (thread_entry != NULL)
		worker_pass();
	CHECK(unmount("/vol", 0) == 0);
}

/* The byte this step's write puts at an offset: never zero. */
static uint8_t
write_byte(
	off_t at)
{
	return (uint8_t)(1U + ((uint64_t)at * 31U + (uint64_t)at / 251U + (uint64_t)step_number * 97U) % 255U);
}

/* The bytes of the attribute's value of a seed. */
static uint8_t
xattr_byte(
	unsigned value_seed,
	unsigned n)
{
	return (uint8_t)(value_seed + n * 7U + n / 253U);
}

/* Makes the directories, and the files whose blocks fill a transaction. */
static void
fill_directory_names(void)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *spread;
	struct inode *made;
	char name[16];
	unsigned n;

	CHECK(inode_creation_request_system(INODE_DIR, 0755, 0, 0, 0, &request) == 0);
	for (n = 0; n < DIRS; n++) {
		(void)snprintf(name, sizeof(name), "d%u", n);
		componentname_of(&component, name);
		CHECK(inode_mkdir(volume->m_root, &component, &request, &made) == 0);
		inode_release(made);
	}
	componentname_of(&component, "spread");
	CHECK(inode_mkdir(volume->m_root, &component, &request, &spread) == 0);
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	for (n = 0; n < SPREAD_FILES && !tail_volume; n++) {
		(void)snprintf(name, sizeof(name), "s%u", n);
		componentname_of(&component, name);
		CHECK(inode_create(spread, &component, &request, &made) == 0);
		inode_release(made);
	}
	inode_release(spread);
}

/* Writes an image to a file, sparse where it holds zeroes. */
static void
write_image(
	const char *path,
	const uint8_t *data,
	int clear_mark)
{
	static const uint8_t zero[CHUNK];
	static uint8_t block[CHUNK];
	size_t done;
	size_t amount;
	int fd;

	fd = open(path, 0x241, 0644);
	CHECK(fd >= 0);
	for (done = 0; done < image_bytes; done += amount) {
		amount = image_bytes - done > CHUNK ? CHUNK : image_bytes - done;
		if (kern_memcmp(data + done, zero, amount) == 0 && done + amount < image_bytes) {
			CHECK(lseek(fd, (long)amount, 1) >= 0);
			continue;
		}
		kern_memcpy(block, data + done, amount);
		if (clear_mark && done <= SUPERBLOCK_CLEAN && SUPERBLOCK_CLEAN < done + amount)
			block[SUPERBLOCK_CLEAN - done] = 0;
		CHECK(write(fd, block, amount) == (long)amount);
	}
	(void)close(fd);
}
