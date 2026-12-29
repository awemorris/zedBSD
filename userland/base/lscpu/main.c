/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lscpu command: shows the processors' architecture, identity,
 * topology, rates, flags and caches.
 *
 *	lscpu [-B] [-J] [-e[=LIST] | -p[=LIST] | -C[=LIST]] [--output-all] [-h]
 *
 * The identity (vendor, model, flags, address sizes, caches) comes from the
 * CPUID instruction on x86_64.  The CPUs themselves (how many, their
 * package, core and thread, their rates) come from /dev/thermal, or from
 * hw.ncpu alone when the kernel has no /dev/thermal.
 */

#include "userland/base/common/lstable.h"
#include "userland/base/lscpu/lscpu.h"
#include "userland/base/lscpu/x86-cpuid.h"

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/sysctl.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <uapi/sysctl.h>
#include <uapi/thermal.h>

/* The device the CPUs' places and rates are read from. */
#define THERMAL_DEVICE		"/dev/thermal"

/* The size of the text of one summary line or one cell. */
#define LINE_TEXT_MAX		512U

/* The size of the text of a CPU list ("0-511" and the like). */
#define RANGE_TEXT_MAX		128U

/* The columns of the summary table. */
#define SUMMARY_FIELD		0U
#define SUMMARY_DATA		1U
#define SUMMARY_COLUMN_COUNT	2U

/* The columns of the table of CPUs (-e and -p). */
#define CPU_COLUMN_CPU		0U
#define CPU_COLUMN_SOCKET	1U
#define CPU_COLUMN_CORE		2U
#define CPU_COLUMN_ONLINE	3U
#define CPU_COLUMN_MAXMHZ	4U
#define CPU_COLUMN_MINMHZ	5U
#define CPU_COLUMN_MHZ		6U
#define CPU_COLUMN_CLASS	7U
#define CPU_COLUMN_COUNT	8U

/* The columns of the table of caches (-C). */
#define CACHE_COLUMN_NAME	0U
#define CACHE_COLUMN_ONE_SIZE	1U
#define CACHE_COLUMN_ALL_SIZE	2U
#define CACHE_COLUMN_WAYS	3U
#define CACHE_COLUMN_TYPE	4U
#define CACHE_COLUMN_LEVEL	5U
#define CACHE_COLUMN_SETS	6U
#define CACHE_COLUMN_PHY_LINE	7U
#define CACHE_COLUMN_COHERENCY	8U
#define CACHE_COLUMN_COUNT	9U

/* The columns -p shows when the user names none. */
#define PARSE_DEFAULT_COLUMNS	"CPU,CORE,SOCKET"

/* The exit statuses. */
#define EXIT_USAGE		1

/*
 * What the command is asked to show: the summary, one line per CPU, the
 * same in the form for other programs, or one line per cache.
 */
enum lscpu_mode {
	MODE_SUMMARY,
	MODE_EXTENDED,
	MODE_PARSE,
	MODE_CACHES
};

/*
 * What the command line asked for.
 *
 * list is the argument of -e, -p or -C and NULL when the option had none.
 */
struct lscpu_options {
	enum lscpu_mode mode;
	int modes_given;
	int json;
	int bytes;
	int output_all;
	int help;
	const char *list;
};

/*
 * Everything the command found about the machine: the identity, the CPUs
 * and their counts.  The records belong to main, which frees them.
 */
struct lscpu_machine {
	struct lscpu_identity identity;
	struct lscpu_topology topology;
	struct lscpu_cpu *cpus;
	size_t cpu_count;
	unsigned int ncpu;
	unsigned int ncpu_online;
	char architecture[LINE_TEXT_MAX];
};

/*
 * The lowest rate of each CPU domain, read once per domain while the CPUs
 * are listed.
 */
struct lscpu_domains {
	uint32_t lowest_mhz[KERN_THERMAL_CPU_MAX];
	unsigned char read[KERN_THERMAL_CPU_MAX];
};

/*
 * The summary has two columns, a name and its value, and no headings.
 *
 * Constant data; nothing writes it.
 */
static const struct lstable_column summary_columns[SUMMARY_COLUMN_COUNT] = {
	{ "FIELD", "the name of the information", LSTABLE_COLUMN_DEFAULT },
	{ "DATA", "the information", LSTABLE_COLUMN_DEFAULT }
};

/*
 * The columns of the table of CPUs.
 *
 * Constant data; nothing writes it.
 */
static const struct lstable_column cpu_columns[CPU_COLUMN_COUNT] = {
	{ "CPU", "logical CPU number", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "SOCKET", "the package the CPU is in", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "CORE", "the core the CPU is in", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "ONLINE", "whether the CPU runs", LSTABLE_COLUMN_DEFAULT },
	{ "MAXMHZ", "the highest rate in MHz", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "MINMHZ", "the lowest rate in MHz", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "MHZ", "the rate the CPU ran at lately in MHz", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "CLASS", "P for a performance core, E for an efficiency core", 0 }
};

/*
 * The columns of the table of caches.
 *
 * Constant data; nothing writes it.
 */
static const struct lstable_column cache_columns[CACHE_COLUMN_COUNT] = {
	{ "NAME", "the cache's name (L1d, L1i, L2, L3)", LSTABLE_COLUMN_DEFAULT },
	{ "ONE-SIZE", "the size of one instance", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "ALL-SIZE", "the size of all instances", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "WAYS", "the ways of associativity", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "TYPE", "Data, Instruction or Unified", LSTABLE_COLUMN_DEFAULT },
	{ "LEVEL", "the cache's level", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "SETS", "the number of sets", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "PHY-LINE", "the physical line partitions", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "COHERENCY-SIZE", "the coherency line size in bytes", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT }
};

/*
 * The long options.
 *
 * Constant data; nothing writes it.
 */
static const struct option long_options[] = {
	{ "bytes", no_argument, NULL, 'B' },
	{ "json", no_argument, NULL, 'J' },
	{ "extended", optional_argument, NULL, 'e' },
	{ "parse", optional_argument, NULL, 'p' },
	{ "caches", optional_argument, NULL, 'C' },
	{ "output-all", no_argument, NULL, 'O' },
	{ "help", no_argument, NULL, 'h' },
	{ NULL, 0, NULL, 0 }
};

/* The forward declarations of the static functions. */
static void usage(FILE *stream);
static void fail_memory(void);
static const char *option_list(const char *argument);
static int parse_options(int argc, char **argv, struct lscpu_options *options);
static unsigned int read_hw_count(int item);
static int read_thermal_cpus(struct lscpu_cpu *cpus, size_t capacity, size_t *count);
static void read_domain_rates(int descriptor, struct lscpu_cpu *cpus, size_t count, const uint32_t *domain_of, struct lscpu_domains *domains);
static void read_cpus(struct lscpu_machine *machine);
#if defined(__aarch64__) || (defined(__riscv) && __riscv_xlen == 64)
static void read_fdt_identity(struct lscpu_identity *identity);
#endif
static void read_identity(struct lscpu_identity *identity);
static void read_machine(struct lscpu_machine *machine);
static struct lstable_row *new_row(struct lstable *table);
static void cell_text(struct lstable_row *row, size_t column, const char *text);
static void cell_number(struct lstable_row *row, size_t column, uint64_t number);
static void cell_size(struct lstable_row *row, size_t column, uint64_t bytes);
static void mhz_text(unsigned int mhz, const char *unknown, char *text, size_t size);
static void size_text(int bytes, uint64_t size, char *text, size_t size_of_text);
static void summary_row(struct lstable *table, int json, unsigned int depth, const char *field, const char *data);
static void summary_number_row(struct lstable *table, int json, unsigned int depth, const char *field, unsigned int number);
static void summary_caches(struct lstable *table, const struct lscpu_options *options, const struct lscpu_machine *machine);
static void build_summary(struct lstable *table, const struct lscpu_options *options, const struct lscpu_machine *machine);
static void build_extended(struct lstable *table, const struct lscpu_machine *machine);
static void build_caches(struct lstable *table, const struct lscpu_machine *machine);
static struct lstable *make_table(const struct lstable_column *columns, size_t count, const char *root, const struct lscpu_options *options, int headings);
static int choose_columns_of_table(struct lstable *table, const struct lscpu_options *options);
static int print_table(struct lstable *table);
static int show_table(const struct lstable_column *columns, size_t count, const char *root, const struct lscpu_options *options, const struct lscpu_machine *machine);
static int parse_names(const char *text, size_t length, size_t *chosen, size_t *chosen_count, char *unknown, size_t unknown_size);
static int choose_parse_columns(const struct lscpu_options *options, size_t *chosen, size_t *chosen_count, char *unknown, size_t unknown_size);
static void assign_ids(const struct lscpu_machine *machine, unsigned int *socket_ids, unsigned int *core_ids);
static void parse_cell_text(size_t column, const struct lscpu_cpu *cpu, unsigned int socket_id, unsigned int core_id, char *text, size_t size);
static int show_parse(const struct lscpu_options *options, const struct lscpu_machine *machine);
static int show_help(void);

/*
 * Runs lscpu.
 */
int
main(
	int argc,
	char **argv)
{
	struct lscpu_options options;
	struct lscpu_machine *machine;
	struct lstable *table;
	int status;

	/* Reads the options. */
	status = parse_options(argc, argv, &options);
	if (status != 0)
		return EXIT_USAGE;

	/* Shows the help and ends, before anything is read. */
	if (options.help != 0) {
		status = show_help();
		if (status != 0)
			return EXIT_FAILURE;
		return EXIT_SUCCESS;
	}

	/* Allocates what the machine's description needs. */
	machine = calloc(1U, sizeof(*machine));
	if (machine == NULL) {
		fail_memory();
		return EXIT_FAILURE;
	}

	/* Reads the machine: its CPUs and its identity. */
	read_machine(machine);

	/* Shows what was asked for. */
	if (options.mode == MODE_EXTENDED) {
		status = show_table(cpu_columns, CPU_COLUMN_COUNT, "cpus", &options, machine);
	} else if (options.mode == MODE_CACHES) {
		status = show_table(cache_columns, CACHE_COLUMN_COUNT, "caches", &options, machine);
	} else if (options.mode == MODE_PARSE) {
		status = show_parse(&options, machine);
	} else {
		/* The summary: two columns and no headings. */
		table = make_table(summary_columns, SUMMARY_COLUMN_COUNT, "lscpu", &options, 0);
		build_summary(table, &options, machine);
		status = print_table(table);
		lstable_destroy(table);
	}

	/* Frees the machine's description. */
	free(machine->cpus);
	free(machine);

	/* Reports whether the output was written. */
	if (status != 0)
		return EXIT_FAILURE;

	/* Succeeded: the output is written. */
	return EXIT_SUCCESS;
}

/*
 * Writes the usage to a stream.
 */
static void
usage(
	FILE *stream)
{
	/* The synopsis and what each option means. */
	fprintf(stream, "usage: lscpu [-B] [-J] [-e[=LIST] | -p[=LIST] | -C[=LIST]] [--output-all] [-h]\n");
	fprintf(stream, "  -B, --bytes        show sizes in bytes\n");
	fprintf(stream, "  -J, --json         show in JSON\n");
	fprintf(stream, "  -e, --extended[=LIST]  one line per CPU\n");
	fprintf(stream, "  -p, --parse[=LIST]     one line per CPU for other programs\n");
	fprintf(stream, "  -C, --caches[=LIST]    one line per cache\n");
	fprintf(stream, "      --output-all   show every column of -e, -p or -C\n");
	fprintf(stream, "  -h, --help         show this help\n");
}

/*
 * Says that memory ran out.
 */
static void
fail_memory(
	void)
{
	/* The command cannot go on without the memory it asked for. */
	fprintf(stderr, "lscpu: out of memory\n");
}

/*
 * Gives the list a -e, -p or -C option carries: the text after the option,
 * without a leading '=' (the habit of writing -e=LIST); NULL when the
 * option had none.
 */
static const char *
option_list(
	const char *argument)
{
	/* No argument, no list. */
	if (argument == NULL)
		return NULL;

	/* Skips the '=' that is a habit, not a part of the list. */
	if (argument[0] == '=')
		return argument + 1;

	/* The text as it is. */
	return argument;
}

/*
 * Reads the command line into the options.
 *
 * Returns 0, or 1 after writing the reason and the usage to stderr.
 */
static int
parse_options(
	int argc,
	char **argv,
	struct lscpu_options *options)
{
	int option;

	/* Starts with the summary in the aligned form. */
	memset(options, 0, sizeof(*options));
	options->mode = MODE_SUMMARY;

	/* Reads the options in order. */
	for (;;) {
		option = getopt_long(argc, argv, "BJe::p::C::h", long_options, NULL);
		if (option == -1)
			break;

		/* Takes the option. */
		switch (option) {
		case 'B':
			options->bytes = 1;
			break;
		case 'J':
			options->json = 1;
			break;
		case 'O':
			options->output_all = 1;
			break;
		case 'h':
			options->help = 1;
			break;
		case 'e':
			options->mode = MODE_EXTENDED;
			options->modes_given++;
			options->list = option_list(optarg);
			break;
		case 'p':
			options->mode = MODE_PARSE;
			options->modes_given++;
			options->list = option_list(optarg);
			break;
		case 'C':
			options->mode = MODE_CACHES;
			options->modes_given++;
			options->list = option_list(optarg);
			break;
		default:
			usage(stderr);
			return 1;
		}
	}

	/* Refuses an operand: lscpu reads none. */
	if (optind != argc) {
		fprintf(stderr, "lscpu: unexpected argument: %s\n", argv[optind]);
		usage(stderr);
		return 1;
	}

	/* Refuses two of the three table forms asked for at once. */
	if (options->modes_given > 1) {
		fprintf(stderr, "lscpu: use only one of -e, -p and -C\n");
		usage(stderr);
		return 1;
	}

	/* Succeeded: the options are read. */
	return 0;
}

/*
 * Reads one count of the processors from sysctl (hw.ncpu or
 * hw.ncpuonline); 1 when it cannot be read.
 */
static unsigned int
read_hw_count(
	int item)
{
	int name[2];
	int value;
	size_t length;
	int status;

	/* Asks the kernel. */
	name[0] = CTL_HW;
	name[1] = item;
	length = sizeof(value);
	status = sysctl(name, 2U, &value, &length, NULL, 0U);
	if (status != 0)
		return 1U;

	/* A count below one cannot be right. */
	if (value < 1)
		return 1U;

	/* The count the kernel gave. */
	return (unsigned int)value;
}

/*
 * Reads the lowest rate of the domain of every CPU read so far, one request
 * for each domain.
 *
 * A domain the kernel does not answer for, or one that cannot be controlled,
 * has no known lowest rate.
 */
static void
read_domain_rates(
	int descriptor,
	struct lscpu_cpu *cpus,
	size_t count,
	const uint32_t *domain_of,
	struct lscpu_domains *domains)
{
	struct thermal_cpu_domain domain;
	size_t index;
	uint32_t number;
	int answer;

	/* Gives each CPU the lowest rate of its domain. */
	for (index = 0U; index < count; index++) {
		/* The domain the CPU belongs to; a number the kernel could not have given is left alone. */
		number = domain_of[index];
		if (number >= KERN_THERMAL_CPU_MAX)
			continue;

		/* Asks the kernel about a domain once. */
		if (domains->read[number] == 0U) {
			domains->read[number] = 1U;
			memset(&domain, 0, sizeof(domain));
			domain.domain = number;
			answer = ioctl(descriptor, KERN_THERMAL_GET_CPU_DOMAIN, &domain);
			if (answer == 0) {
				if (domain.kind != KERN_THERMAL_CPU_LEVELS_NONE && domain.step_count > 0U)
					domains->lowest_mhz[number] = domain.step_mhz[0];
			}
		}

		/* Gives the CPU the domain's lowest rate. */
		cpus[index].lowest_mhz = domains->lowest_mhz[number];
	}
}

/*
 * Reads the CPUs from /dev/thermal.
 *
 * Returns 0 and the number of records, or the errno when the device cannot
 * be opened or does not list the CPUs.
 */
static int
read_thermal_cpus(
	struct lscpu_cpu *cpus,
	size_t capacity,
	size_t *count)
{
	struct thermal_cpu_info info;
	struct lscpu_domains *domains;
	uint32_t *domain_numbers;
	size_t index;
	int descriptor;
	int answer;
	int error;

	/* Opens the device for reading. */
	descriptor = open(THERMAL_DEVICE, O_RDONLY | O_CLOEXEC);
	if (descriptor < 0)
		return errno;

	/* Keeps the domain number of each CPU until the rates are read. */
	domain_numbers = calloc(capacity, sizeof(*domain_numbers));
	if (domain_numbers == NULL) {
		close(descriptor);
		return ENOMEM;
	}

	/* Reads the CPUs until the kernel says there are no more. */
	error = 0;
	*count = 0U;
	for (index = 0U; index < capacity; index++) {
		memset(&info, 0, sizeof(info));
		info.cpu = (uint32_t)index;
		answer = ioctl(descriptor, KERN_THERMAL_GET_CPU, &info);
		if (answer != 0) {
			/* The end of the list is the normal end. */
			error = errno;
			if (error == ENOENT)
				error = 0;
			break;
		}

		/* Copies what the record holds. */
		cpus[index].index = (unsigned int)index;
		cpus[index].package = info.package;
		cpus[index].core = info.core;
		cpus[index].thread = info.thread;
		cpus[index].core_class = info.core_class;
		cpus[index].highest_mhz = info.highest_mhz;
		cpus[index].current_mhz = info.delivered_mhz;
		cpus[index].lowest_mhz = 0U;
		cpus[index].online = 1;
		domain_numbers[index] = info.domain;
		*count = index + 1U;
	}

	/* A failure, or a list with no CPU, is no list. */
	if (error != 0 || *count == 0U) {
		free(domain_numbers);
		close(descriptor);
		if (error == 0)
			error = ENOENT;
		return error;
	}

	/* Reads the lowest rate of each CPU's domain. */
	domains = calloc(1U, sizeof(*domains));
	if (domains != NULL) {
		read_domain_rates(descriptor, cpus, *count, domain_numbers, domains);
		free(domains);
	}

	/* Releases what was used. */
	free(domain_numbers);
	close(descriptor);

	/* Succeeded: the CPUs are read. */
	return 0;
}

/*
 * Reads the CPUs: from /dev/thermal when it answers, else one record of an
 * unknown place for each CPU hw.ncpu counts.
 */
static void
read_cpus(
	struct lscpu_machine *machine)
{
	size_t index;
	size_t count;
	int error;

	/* Allocates room for as many CPUs as the kernel's interface can name. */
	machine->cpus = calloc(KERN_THERMAL_CPU_MAX, sizeof(*machine->cpus));
	if (machine->cpus == NULL) {
		fail_memory();
		exit(EXIT_FAILURE);
	}

	/* Asks /dev/thermal. */
	count = 0U;
	error = read_thermal_cpus(machine->cpus, KERN_THERMAL_CPU_MAX, &count);
	if (error == 0) {
		machine->cpu_count = count;
		return;
	}

	/* Without /dev/thermal the CPUs are only counted: their places are not known. */
	count = machine->ncpu;
	if (count > KERN_THERMAL_CPU_MAX)
		count = KERN_THERMAL_CPU_MAX;
	memset(machine->cpus, 0, KERN_THERMAL_CPU_MAX * sizeof(*machine->cpus));
	for (index = 0U; index < count; index++) {
		machine->cpus[index].index = (unsigned int)index;
		machine->cpus[index].package = LSCPU_UNKNOWN;
		machine->cpus[index].core = LSCPU_UNKNOWN;
		machine->cpus[index].thread = LSCPU_UNKNOWN;
		machine->cpus[index].online = 1;
	}
	machine->cpu_count = count;
}

#if defined(__aarch64__) || (defined(__riscv) && __riscv_xlen == 64)
/*
 * Reads the boot device tree from sysctl hw.fdt and fills the FDT-backed
 * fields of identity, leaving op_modes untouched when hw.fdt is absent.
 */
static void
read_fdt_identity(
	struct lscpu_identity *identity)
{
	static const int name[2] = { CTL_HW, HW_FDT };
	void *blob;
	size_t length;
	int status;

	/* Queries the blob length first; absence (ENOENT) is normal on other machines. */
	length = 0U;
	status = sysctl(name, 2U, NULL, &length, NULL, 0U);
	if (status != 0 || length == 0U)
		return;

	/* Reads the sanitized device tree copy into a temporary buffer. */
	blob = malloc(length);
	if (blob == NULL)
		return;

	status = sysctl(name, 2U, blob, &length, NULL, 0U);
	if (status == 0 && length > 0U)
		(void)lscpu_fdt_decode(blob, length, identity);

	free(blob);
}
#endif

/*
 * Reads the identity of the processors from the architecture's own source.
 */
static void
read_identity(
	struct lscpu_identity *identity)
{
	struct lscpu_cpuid_dump *dump;
	int error;

	/* Starts with nothing known. */
	memset(identity, 0, sizeof(*identity));

#if defined(__x86_64__)
	/* Asks the processor through CPUID. */
	dump = malloc(sizeof(*dump));
	if (dump == NULL) {
		fail_memory();
		exit(EXIT_FAILURE);
	}
	error = lscpu_cpuid_capture(dump);
	if (error == 0)
		error = lscpu_cpuid_decode(dump, identity);
	free(dump);
	(void)error;
#else
	/* Another processor has no CPUID. */
	dump = NULL;
	error = 0;
	(void)dump;
	(void)error;
#endif

#if defined(__aarch64__) || (defined(__riscv) && __riscv_xlen == 64)
	/* These processors run 64-bit programs only. */
	identity->op_modes = LSCPU_OP_MODE_64;
	identity->known |= LSCPU_KNOWN_OP_MODES;
	read_fdt_identity(identity);
#endif
}

/*
 * Reads everything the command shows: the counts, the architecture, the
 * CPUs, their summary and the identity.
 */
static void
read_machine(
	struct lscpu_machine *machine)
{
	struct utsname names;
	int status;

	/* Reads how many CPUs there are and how many run. */
	machine->ncpu = read_hw_count(HW_NCPU);
	machine->ncpu_online = read_hw_count(HW_NCPUONLINE);

	/* Reads the architecture's name. */
	status = uname(&names);
	if (status == 0)
		snprintf(machine->architecture, sizeof(machine->architecture), "%s", names.machine);
	else
		snprintf(machine->architecture, sizeof(machine->architecture), "unknown");

	/* Reads the CPUs and works out their summary. */
	read_cpus(machine);
	status = lscpu_topology_summarize(machine->cpus, machine->cpu_count, &machine->topology);
	if (status != 0)
		memset(&machine->topology, 0, sizeof(machine->topology));

	/* Reads the identity. */
	read_identity(&machine->identity);
}

/*
 * Adds a row to a table; ends the command when memory runs out.
 */
static struct lstable_row *
new_row(
	struct lstable *table)
{
	struct lstable_row *row;

	/* Adds the row at the end of the table. */
	row = lstable_add_row(table, NULL);
	if (row == NULL) {
		fail_memory();
		exit(EXIT_FAILURE);
	}

	/* The new row. */
	return row;
}

/*
 * Sets a cell to a text; ends the command when memory runs out.
 */
static void
cell_text(
	struct lstable_row *row,
	size_t column,
	const char *text)
{
	int error;

	/* Copies the text into the cell. */
	error = lstable_set_text(row, column, text);
	if (error != 0) {
		fail_memory();
		exit(EXIT_FAILURE);
	}
}

/*
 * Sets a cell to a number; ends the command when memory runs out.
 */
static void
cell_number(
	struct lstable_row *row,
	size_t column,
	uint64_t number)
{
	int error;

	/* Writes the number into the cell. */
	error = lstable_set_number(row, column, number);
	if (error != 0) {
		fail_memory();
		exit(EXIT_FAILURE);
	}
}

/*
 * Sets a cell to a size in bytes; ends the command when memory runs out.
 */
static void
cell_size(
	struct lstable_row *row,
	size_t column,
	uint64_t bytes)
{
	int error;

	/* Writes the size into the cell. */
	error = lstable_set_size(row, column, bytes);
	if (error != 0) {
		fail_memory();
		exit(EXIT_FAILURE);
	}
}

/*
 * Writes a rate in MHz with four decimals ("3300.0000"), or the text given
 * for a rate that is not known.
 */
static void
mhz_text(
	unsigned int mhz,
	const char *unknown,
	char *text,
	size_t size)
{
	/* A rate of 0 is not known. */
	if (mhz == 0U) {
		snprintf(text, size, "%s", unknown);
		return;
	}

	/* The rate is a whole number of MHz, as the kernel estimates it. */
	snprintf(text, size, "%u.0000", mhz);
}

/*
 * Writes a size as lstable shows it: the short form with a unit, or the
 * number of bytes with -B.
 */
static void
size_text(
	int bytes,
	uint64_t size,
	char *text,
	size_t size_of_text)
{
	int error;

	/* With -B the number of bytes. */
	if (bytes != 0) {
		snprintf(text, size_of_text, "%llu", (unsigned long long)size);
		return;
	}

	/* Without it the short form. */
	error = lstable_format_size(size, text, size_of_text);
	if (error != 0)
		snprintf(text, size_of_text, "%llu", (unsigned long long)size);
}

/*
 * Adds one line of the summary: the name indented by its depth (not in
 * JSON) and ending in a colon, and its value.
 */
static void
summary_row(
	struct lstable *table,
	int json,
	unsigned int depth,
	const char *field,
	const char *data)
{
	struct lstable_row *row;
	char text[LINE_TEXT_MAX];
	size_t indent;

	/* Indents the name by two spaces for each level, in the aligned form only. */
	indent = 0U;
	if (json == 0)
		indent = (size_t)depth * 2U;
	memset(text, ' ', indent);
	snprintf(text + indent, sizeof(text) - indent, "%s:", field);

	/* Adds the line. */
	row = new_row(table);
	cell_text(row, SUMMARY_FIELD, text);
	cell_text(row, SUMMARY_DATA, data);
}

/*
 * Adds one line of the summary whose value is a number.
 */
static void
summary_number_row(
	struct lstable *table,
	int json,
	unsigned int depth,
	const char *field,
	unsigned int number)
{
	char text[32];

	/* Writes the number in decimal and adds the line. */
	snprintf(text, sizeof(text), "%u", number);
	summary_row(table, json, depth, field, text);
}

/*
 * Adds the lines of the caches: a heading and one line for each cache.
 */
static void
summary_caches(
	struct lstable *table,
	const struct lscpu_options *options,
	const struct lscpu_machine *machine)
{
	const struct lscpu_identity *identity;
	char name[LSCPU_CACHE_NAME_MAX];
	char one[LSTABLE_SIZE_TEXT_MAX];
	char all[LSTABLE_SIZE_TEXT_MAX];
	char text[LINE_TEXT_MAX];
	size_t index;
	unsigned int instances;
	int error;

	/* Shows the caches only when the processor described them. */
	identity = &machine->identity;
	if ((identity->known & LSCPU_KNOWN_CACHES) == 0U)
		return;

	/* The heading. */
	summary_row(table, options->json, 0U, "Caches (sum of all)", "");

	/* One line for each cache: all the instances, and how many there are. */
	for (index = 0U; index < identity->cache_count; index++) {
		error = lscpu_cache_name(&identity->caches[index], name, sizeof(name));
		if (error != 0)
			continue;

		/* The size of all instances is the size of one times how many there are. */
		instances = lscpu_cache_instances(&identity->caches[index], machine->ncpu_online);
		size_text(options->bytes, identity->caches[index].size, one, sizeof(one));
		size_text(options->bytes, identity->caches[index].size * instances, all, sizeof(all));
		if (instances == 0U)
			snprintf(text, sizeof(text), "%s", one);
		else if (instances == 1U)
			snprintf(text, sizeof(text), "%s (1 instance)", all);
		else
			snprintf(text, sizeof(text), "%s (%u instances)", all, instances);
		summary_row(table, options->json, 1U, name, text);
	}
}

/*
 * Fills the summary table, one line after another in the order a reader
 * expects them.
 */
static void
build_summary(
	struct lstable *table,
	const struct lscpu_options *options,
	const struct lscpu_machine *machine)
{
	const struct lscpu_identity *identity;
	const struct lscpu_topology *topology;
	char text[LINE_TEXT_MAX];
	uint64_t *mask;
	unsigned int index;
	unsigned int words;
	int json;
	int error;

	/* The identity and the counts the lines show. */
	identity = &machine->identity;
	topology = &machine->topology;
	json = options->json;

	/* The architecture and what the processor can run. */
	summary_row(table, json, 0U, "Architecture", machine->architecture);
	if ((identity->known & LSCPU_KNOWN_OP_MODES) != 0U) {
		if ((identity->op_modes & LSCPU_OP_MODE_32) != 0U && (identity->op_modes & LSCPU_OP_MODE_64) != 0U)
			summary_row(table, json, 1U, "CPU op-mode(s)", "32-bit, 64-bit");
		else if ((identity->op_modes & LSCPU_OP_MODE_64) != 0U)
			summary_row(table, json, 1U, "CPU op-mode(s)", "64-bit");
		else
			summary_row(table, json, 1U, "CPU op-mode(s)", "32-bit");
	}
	if ((identity->known & LSCPU_KNOWN_ADDRESS_SIZES) != 0U) {
		if (identity->physical_bits != 0U && identity->virtual_bits != 0U)
			snprintf(text, sizeof(text), "%u bits physical, %u bits virtual", identity->physical_bits, identity->virtual_bits);
		else if (identity->virtual_bits != 0U)
			snprintf(text, sizeof(text), "%u bits virtual", identity->virtual_bits);
		else
			snprintf(text, sizeof(text), "%u bits physical", identity->physical_bits);
		summary_row(table, json, 1U, "Address sizes", text);
	}

	/* The byte order is what this program was built for. */
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	summary_row(table, json, 1U, "Byte Order", "Big Endian");
#else
	summary_row(table, json, 1U, "Byte Order", "Little Endian");
#endif

	/* How many CPUs there are. */
	summary_number_row(table, json, 0U, "CPU(s)", machine->ncpu);

	/* The list of the online CPUs, when every CPU is online. */
	if (machine->ncpu == machine->ncpu_online) {
		words = (machine->ncpu + 63U) / 64U;
		mask = calloc(words, sizeof(*mask));
		if (mask == NULL) {
			fail_memory();
			exit(EXIT_FAILURE);
		}
		for (index = 0U; index < machine->ncpu; index++)
			mask[index / 64U] |= (uint64_t)1U << (index % 64U);
		error = lscpu_range_text(mask, machine->ncpu, text, sizeof(text));
		free(mask);
		if (error == 0)
			summary_row(table, json, 1U, "On-line CPU(s) list", text);
	}

	/* The vendor and the name. */
	if ((identity->known & LSCPU_KNOWN_VENDOR) != 0U)
		summary_row(table, json, 0U, "Vendor ID", identity->vendor);
	if ((identity->known & LSCPU_KNOWN_MODEL_NAME) != 0U)
		summary_row(table, json, 1U, "Model name", identity->model_name);
	if ((identity->known & LSCPU_KNOWN_SIGNATURE) != 0U) {
		summary_number_row(table, json, 2U, "CPU family", identity->family);
		summary_number_row(table, json, 2U, "Model", identity->model);
	}

	/* The topology, for what is known. */
	if (topology->threads_per_core != 0U)
		summary_number_row(table, json, 2U, "Thread(s) per core", topology->threads_per_core);
	if (topology->cores_per_socket != 0U)
		summary_number_row(table, json, 2U, "Core(s) per socket", topology->cores_per_socket);
	if (topology->sockets != 0U)
		summary_number_row(table, json, 2U, "Socket(s)", topology->sockets);

	/* A hybrid processor's two kinds of core. */
	if (topology->performance_cores != 0U && topology->efficiency_cores != 0U) {
		summary_number_row(table, json, 2U, "Performance core(s)", topology->performance_cores);
		summary_number_row(table, json, 2U, "Efficiency core(s)", topology->efficiency_cores);
	}

	/* The stepping and the rates. */
	if ((identity->known & LSCPU_KNOWN_SIGNATURE) != 0U)
		summary_number_row(table, json, 2U, "Stepping", identity->stepping);
	if (topology->max_mhz != 0U) {
		mhz_text(topology->max_mhz, "", text, sizeof(text));
		summary_row(table, json, 2U, "CPU max MHz", text);
	}
	if (topology->min_mhz != 0U) {
		mhz_text(topology->min_mhz, "", text, sizeof(text));
		summary_row(table, json, 2U, "CPU min MHz", text);
	}

	/* The features. */
	if ((identity->known & LSCPU_KNOWN_FLAGS) != 0U)
		summary_row(table, json, 2U, "Flags", identity->flags);

	/* The virtualization the processor has and the one it runs under. */
	if ((identity->known & (LSCPU_KNOWN_VIRTUALIZATION | LSCPU_KNOWN_HYPERVISOR)) != 0U) {
		summary_row(table, json, 0U, "Virtualization features", "");
		if ((identity->known & LSCPU_KNOWN_VIRTUALIZATION) != 0U)
			summary_row(table, json, 1U, "Virtualization", identity->virtualization);
		if ((identity->known & LSCPU_KNOWN_HYPERVISOR) != 0U) {
			summary_row(table, json, 1U, "Hypervisor vendor", identity->hypervisor);
			summary_row(table, json, 1U, "Virtualization type", "full");
		}
	}

	/* The caches. */
	summary_caches(table, options, machine);
}

/*
 * Fills the table of CPUs, one row for each.
 */
static void
build_extended(
	struct lstable *table,
	const struct lscpu_machine *machine)
{
	const struct lscpu_cpu *cpu;
	struct lstable_row *row;
	char text[LINE_TEXT_MAX];
	size_t index;

	/* Adds a row for each CPU. */
	for (index = 0U; index < machine->cpu_count; index++) {
		cpu = &machine->cpus[index];
		row = new_row(table);
		cell_number(row, CPU_COLUMN_CPU, cpu->index);

		/* The package and core, or a dash where the kernel does not know them. */
		if (cpu->package == LSCPU_UNKNOWN)
			cell_text(row, CPU_COLUMN_SOCKET, "-");
		else
			cell_number(row, CPU_COLUMN_SOCKET, cpu->package);
		if (cpu->core == LSCPU_UNKNOWN)
			cell_text(row, CPU_COLUMN_CORE, "-");
		else
			cell_number(row, CPU_COLUMN_CORE, cpu->core);

		/* Whether the CPU runs. */
		if (cpu->online != 0)
			cell_text(row, CPU_COLUMN_ONLINE, "yes");
		else
			cell_text(row, CPU_COLUMN_ONLINE, "no");

		/* The rates. */
		mhz_text(cpu->highest_mhz, "-", text, sizeof(text));
		cell_text(row, CPU_COLUMN_MAXMHZ, text);
		mhz_text(cpu->lowest_mhz, "-", text, sizeof(text));
		cell_text(row, CPU_COLUMN_MINMHZ, text);
		mhz_text(cpu->current_mhz, "-", text, sizeof(text));
		cell_text(row, CPU_COLUMN_MHZ, text);

		/* The class of the core. */
		if (cpu->core_class == LSCPU_CORE_PERFORMANCE)
			cell_text(row, CPU_COLUMN_CLASS, "P");
		else if (cpu->core_class == LSCPU_CORE_EFFICIENCY)
			cell_text(row, CPU_COLUMN_CLASS, "E");
		else
			cell_text(row, CPU_COLUMN_CLASS, "-");
	}
}

/*
 * Fills the table of caches, one row for each.
 */
static void
build_caches(
	struct lstable *table,
	const struct lscpu_machine *machine)
{
	const struct lscpu_identity *identity;
	const struct lscpu_cache *cache;
	struct lstable_row *row;
	char name[LSCPU_CACHE_NAME_MAX];
	size_t index;
	unsigned int instances;
	int error;

	/* Only the caches the processor described are shown. */
	identity = &machine->identity;
	if ((identity->known & LSCPU_KNOWN_CACHES) == 0U)
		return;

	/* Adds a row for each cache. */
	for (index = 0U; index < identity->cache_count; index++) {
		cache = &identity->caches[index];
		error = lscpu_cache_name(cache, name, sizeof(name));
		if (error != 0)
			continue;
		row = new_row(table);
		cell_text(row, CACHE_COLUMN_NAME, name);

		/* The size of one instance and of all of them; one cache of unknown sharing is just one. */
		instances = lscpu_cache_instances(cache, machine->ncpu_online);
		cell_size(row, CACHE_COLUMN_ONE_SIZE, cache->size);
		if (instances == 0U)
			cell_size(row, CACHE_COLUMN_ALL_SIZE, cache->size);
		else
			cell_size(row, CACHE_COLUMN_ALL_SIZE, cache->size * instances);

		/* The ways; a fully associative cache has none to count. */
		if (cache->ways == 0U)
			cell_text(row, CACHE_COLUMN_WAYS, "-");
		else
			cell_number(row, CACHE_COLUMN_WAYS, cache->ways);

		/* What the cache holds, its level, sets, partitions and line. */
		if (cache->type == LSCPU_CACHE_DATA)
			cell_text(row, CACHE_COLUMN_TYPE, "Data");
		else if (cache->type == LSCPU_CACHE_INSTRUCTION)
			cell_text(row, CACHE_COLUMN_TYPE, "Instruction");
		else
			cell_text(row, CACHE_COLUMN_TYPE, "Unified");
		cell_number(row, CACHE_COLUMN_LEVEL, cache->level);
		cell_number(row, CACHE_COLUMN_SETS, cache->sets);
		cell_number(row, CACHE_COLUMN_PHY_LINE, cache->partitions);
		cell_number(row, CACHE_COLUMN_COHERENCY, cache->line_size);
	}
}

/*
 * Creates a table of the columns in the form the options ask for.
 *
 * headings is 0 for a table that shows none (the summary).
 */
static struct lstable *
make_table(
	const struct lstable_column *columns,
	size_t count,
	const char *root,
	const struct lscpu_options *options,
	int headings)
{
	struct lstable *table;
	unsigned int format;
	unsigned int flags;
	int error;

	/* Creates the table. */
	table = lstable_create(columns, count, root);
	if (table == NULL) {
		fail_memory();
		exit(EXIT_FAILURE);
	}

	/* Chooses the form: JSON or aligned, with exact sizes for -B and no headings for the summary. */
	format = LSTABLE_FORMAT_ALIGNED;
	if (options->json != 0)
		format = LSTABLE_FORMAT_JSON;
	flags = 0U;
	if (options->bytes != 0)
		flags |= LSTABLE_BYTES;
	if (headings == 0)
		flags |= LSTABLE_NO_HEADINGS;
	error = lstable_set_format(table, format, flags);
	if (error != 0) {
		fail_memory();
		exit(EXIT_FAILURE);
	}

	/* The table. */
	return table;
}

/*
 * Applies the user's choice of columns to a table.
 *
 * Returns 0, or 1 after writing the reason to stderr.
 */
static int
choose_columns_of_table(
	struct lstable *table,
	const struct lscpu_options *options)
{
	char unknown[LSTABLE_NAME_MAX];
	int error;

	/* Every column when asked. */
	if (options->output_all != 0) {
		error = lstable_select_all(table);
		if (error != 0) {
			fprintf(stderr, "lscpu: too many columns\n");
			return 1;
		}
		return 0;
	}

	/* The columns the user named, or the default ones when none were. */
	if (options->list == NULL)
		return 0;
	error = lstable_select(table, options->list, unknown, sizeof(unknown));
	if (error == ENOMEM) {
		fail_memory();
		return 1;
	}
	if (error != 0) {
		fprintf(stderr, "lscpu: unknown column: %s\n", unknown);
		return 1;
	}

	/* Succeeded: the choice is made. */
	return 0;
}

/*
 * Prints a table to the standard output.
 *
 * Returns 0, or 1 after writing the reason to stderr.
 */
static int
print_table(
	struct lstable *table)
{
	int error;

	/* Prints. */
	error = lstable_print(table, stdout);
	if (error != 0) {
		fprintf(stderr, "lscpu: write error\n");
		return 1;
	}

	/* Succeeded: the table is written. */
	return 0;
}

/*
 * Shows the table of CPUs (-e) or of caches (-C).
 */
static int
show_table(
	const struct lstable_column *columns,
	size_t count,
	const char *root,
	const struct lscpu_options *options,
	const struct lscpu_machine *machine)
{
	struct lstable *table;
	int status;

	/* Creates the table and applies the choice of columns. */
	table = make_table(columns, count, root, options, 1);
	status = choose_columns_of_table(table, options);
	if (status != 0) {
		lstable_destroy(table);
		return 1;
	}

	/* Fills and prints it. */
	if (options->mode == MODE_EXTENDED)
		build_extended(table, machine);
	else
		build_caches(table, machine);
	status = print_table(table);
	lstable_destroy(table);

	/* Reports whether the table was written. */
	if (status != 0)
		return 1;

	/* Succeeded: the table is written. */
	return 0;
}

/*
 * Reads comma-separated column names of the table of CPUs and appends the
 * indexes of the columns they name.
 *
 * Returns 0, or 1 with the first name that is not a column in unknown.
 */
static int
parse_names(
	const char *text,
	size_t length,
	size_t *chosen,
	size_t *chosen_count,
	char *unknown,
	size_t unknown_size)
{
	size_t start;
	size_t end;
	size_t column;
	size_t name_length;
	int found;

	/* Takes the names one by one. */
	start = 0U;
	for (;;) {
		end = start;
		while (end < length && text[end] != ',')
			end++;

		/* Finds the column the name is. */
		found = 0;
		for (column = 0U; column < CPU_COLUMN_COUNT; column++) {
			name_length = strlen(cpu_columns[column].name);
			if (name_length != end - start)
				continue;
			if (strncasecmp(text + start, cpu_columns[column].name, name_length) != 0)
				continue;
			found = 1;
			break;
		}

		/* A name that is no column ends the choice; so does a choice that is too long. */
		if (found == 0 || *chosen_count >= LSTABLE_SELECTED_MAX) {
			name_length = end - start;
			if (name_length >= unknown_size)
				name_length = unknown_size - 1U;
			memcpy(unknown, text + start, name_length);
			unknown[name_length] = '\0';
			return 1;
		}
		chosen[*chosen_count] = column;
		(*chosen_count)++;

		/* The list ends after the last name. */
		if (end >= length)
			break;
		start = end + 1U;
	}

	/* Succeeded: the names are appended. */
	return 0;
}

/*
 * Works out the columns -p shows, in their order.
 */
static int
choose_parse_columns(
	const struct lscpu_options *options,
	size_t *chosen,
	size_t *chosen_count,
	char *unknown,
	size_t unknown_size)
{
	size_t column;
	int status;

	/* Starts with no column and no unknown name. */
	*chosen_count = 0U;
	unknown[0] = '\0';

	/* Every column when asked. */
	if (options->output_all != 0) {
		for (column = 0U; column < CPU_COLUMN_COUNT; column++) {
			chosen[*chosen_count] = column;
			(*chosen_count)++;
		}
		return 0;
	}

	/* The default columns when no list was given. */
	if (options->list == NULL) {
		status = parse_names(PARSE_DEFAULT_COLUMNS, strlen(PARSE_DEFAULT_COLUMNS), chosen, chosen_count, unknown, unknown_size);
		if (status != 0)
			return status;
		return 0;
	}

	/* A list that begins with '+' adds to the default columns. */
	if (options->list[0] == '+') {
		status = parse_names(PARSE_DEFAULT_COLUMNS, strlen(PARSE_DEFAULT_COLUMNS), chosen, chosen_count, unknown, unknown_size);
		if (status != 0)
			return status;
		status = parse_names(options->list + 1, strlen(options->list + 1), chosen, chosen_count, unknown, unknown_size);
		if (status != 0)
			return status;
		return 0;
	}

	/* Otherwise the columns the user named. */
	status = parse_names(options->list, strlen(options->list), chosen, chosen_count, unknown, unknown_size);
	if (status != 0)
		return status;

	/* Succeeded: the columns are chosen. */
	return 0;
}

/*
 * Numbers the packages and the cores for -p: each different one gets the
 * next number, starting from zero, in the order the CPUs list them.  A CPU
 * whose place is not known gets LSCPU_UNKNOWN.
 */
static void
assign_ids(
	const struct lscpu_machine *machine,
	unsigned int *socket_ids,
	unsigned int *core_ids)
{
	const struct lscpu_cpu *cpus;
	size_t index;
	size_t other;
	unsigned int next_socket;
	unsigned int next_core;
	int socket_found;
	int core_found;

	/* Gives each CPU the number of its package and its core. */
	cpus = machine->cpus;
	next_socket = 0U;
	next_core = 0U;
	for (index = 0U; index < machine->cpu_count; index++) {
		socket_ids[index] = LSCPU_UNKNOWN;
		core_ids[index] = LSCPU_UNKNOWN;
		if (cpus[index].package == LSCPU_UNKNOWN || cpus[index].core == LSCPU_UNKNOWN)
			continue;

		/* An earlier CPU of the same package or core has given its number already. */
		socket_found = 0;
		core_found = 0;
		for (other = 0U; other < index; other++) {
			if (socket_ids[other] == LSCPU_UNKNOWN)
				continue;
			if (cpus[other].package != cpus[index].package)
				continue;
			if (socket_found == 0) {
				socket_ids[index] = socket_ids[other];
				socket_found = 1;
			}
			if (cpus[other].core == cpus[index].core) {
				core_ids[index] = core_ids[other];
				core_found = 1;
				break;
			}
		}

		/* A package or core not seen before takes the next number. */
		if (socket_found == 0) {
			socket_ids[index] = next_socket;
			next_socket++;
		}
		if (core_found == 0) {
			core_ids[index] = next_core;
			next_core++;
		}
	}
}

/*
 * Writes the value of one column of one CPU for -p: empty where nothing is
 * known.
 */
static void
parse_cell_text(
	size_t column,
	const struct lscpu_cpu *cpu,
	unsigned int socket_id,
	unsigned int core_id,
	char *text,
	size_t size)
{
	/* Starts with an empty value. */
	text[0] = '\0';

	/* Takes the value of the column. */
	switch (column) {
	case CPU_COLUMN_CPU:
		snprintf(text, size, "%u", cpu->index);
		break;
	case CPU_COLUMN_SOCKET:
		if (socket_id != LSCPU_UNKNOWN)
			snprintf(text, size, "%u", socket_id);
		break;
	case CPU_COLUMN_CORE:
		if (core_id != LSCPU_UNKNOWN)
			snprintf(text, size, "%u", core_id);
		break;
	case CPU_COLUMN_ONLINE:
		if (cpu->online != 0)
			snprintf(text, size, "yes");
		else
			snprintf(text, size, "no");
		break;
	case CPU_COLUMN_MAXMHZ:
		mhz_text(cpu->highest_mhz, "", text, size);
		break;
	case CPU_COLUMN_MINMHZ:
		mhz_text(cpu->lowest_mhz, "", text, size);
		break;
	case CPU_COLUMN_MHZ:
		mhz_text(cpu->current_mhz, "", text, size);
		break;
	case CPU_COLUMN_CLASS:
		if (cpu->core_class == LSCPU_CORE_PERFORMANCE)
			snprintf(text, size, "P");
		else if (cpu->core_class == LSCPU_CORE_EFFICIENCY)
			snprintf(text, size, "E");
		break;
	default:
		break;
	}
}

/*
 * Shows the CPUs in the form for other programs (-p): a comment with the
 * column names, then one line of comma-separated values for each CPU.
 */
static int
show_parse(
	const struct lscpu_options *options,
	const struct lscpu_machine *machine)
{
	size_t chosen[LSTABLE_SELECTED_MAX];
	size_t chosen_count;
	char unknown[LSTABLE_NAME_MAX];
	char text[LINE_TEXT_MAX];
	unsigned int *socket_ids;
	unsigned int *core_ids;
	size_t index;
	size_t position;
	int status;

	/* Works out the columns. */
	status = choose_parse_columns(options, chosen, &chosen_count, unknown, sizeof(unknown));
	if (status != 0) {
		fprintf(stderr, "lscpu: unknown column: %s\n", unknown);
		return 1;
	}

	/* Numbers the packages and cores. */
	socket_ids = calloc(machine->cpu_count + 1U, sizeof(*socket_ids));
	core_ids = calloc(machine->cpu_count + 1U, sizeof(*core_ids));
	if (socket_ids == NULL || core_ids == NULL) {
		free(socket_ids);
		free(core_ids);
		fail_memory();
		return 1;
	}
	assign_ids(machine, socket_ids, core_ids);

	/* The comment that says what the lines are, and the column names. */
	printf("# The following is the parsable format, which can be fed to other\n");
	printf("# programs. Each different item in every column has an unique ID\n");
	printf("# starting usually from zero.\n");
	printf("# ");
	for (position = 0U; position < chosen_count; position++) {
		if (position != 0U)
			printf(",");
		printf("%s", cpu_columns[chosen[position]].name);
	}
	printf("\n");

	/* One line for each CPU. */
	for (index = 0U; index < machine->cpu_count; index++) {
		for (position = 0U; position < chosen_count; position++) {
			parse_cell_text(chosen[position], &machine->cpus[index], socket_ids[index], core_ids[index], text, sizeof(text));
			if (position != 0U)
				printf(",");
			printf("%s", text);
		}
		printf("\n");
	}
	free(socket_ids);
	free(core_ids);

	/* Reports a write that failed. */
	status = fflush(stdout);
	if (status != 0 || ferror(stdout) != 0) {
		fprintf(stderr, "lscpu: write error\n");
		return 1;
	}

	/* Succeeded: the lines are written. */
	return 0;
}

/*
 * Shows the usage and the columns of -e and -C.
 */
static int
show_help(
	void)
{
	struct lstable *cpu_table;
	struct lstable *cache_table;
	int error;

	/* Creates a table of each kind only to list its columns. */
	cpu_table = lstable_create(cpu_columns, CPU_COLUMN_COUNT, "cpus");
	cache_table = lstable_create(cache_columns, CACHE_COLUMN_COUNT, "caches");
	if (cpu_table == NULL || cache_table == NULL) {
		lstable_destroy(cpu_table);
		lstable_destroy(cache_table);
		fail_memory();
		return 1;
	}

	/* Writes the usage and the two lists. */
	usage(stdout);
	printf("\nColumns of -e and -p:\n");
	error = lstable_list_columns(cpu_table, stdout);
	printf("\nColumns of -C:\n");
	if (error == 0)
		error = lstable_list_columns(cache_table, stdout);
	lstable_destroy(cpu_table);
	lstable_destroy(cache_table);

	/* Reports a write that failed. */
	if (error != 0) {
		fprintf(stderr, "lscpu: write error\n");
		return 1;
	}

	/* Succeeded: the help is written. */
	return 0;
}
