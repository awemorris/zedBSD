/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD sysctl userland command.
 */

#include "userland/base/common/command.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <uapi/sysctl.h>
#include <uapi/io-stats.h>
#include <uapi/cache-memory.h>
#include <uapi/writeback.h>
#include <uapi/readahead.h>
#include <uapi/system.h>

#define NAME_MAX 64U

static int show_cputimes(void);
static int show_diskstats(void);
static int show_gputelemetry(void);
static int show_tcpstats(void);
static int show_vm_commit(void);
static void format_tcp_address(char *text, size_t size, uint32_t family, const uint8_t *address, uint16_t port);
static int fetch_value(const char *name, unsigned char **buffer, size_t *length);
static int show_writeback(void);
static int show_readahead(void);
static int set_writeback(const char *value);
static int tcp_switch_name(const char *name);
static int show_all(void);
static int show_name(const char *name);
static int set_name(const char *argument, const char *equal);

/*
 * Runs the sysctl command.
 */
int
main(
	int argc,
	char **argv)
{
	const char *equal;
	int status;
	int error;

	/* Displays all sysctl values when -a is given. */
	if (argc == 2 && strcmp(argv[1], "-a") == 0) {
		status = show_all();
		status = command_finish_output(status);
		if (status != 0)
			return status;

		/* Succeeded: all sysctl values were written. */
		return 0;
	}

	/* Validates the command-line arguments. */
	if (argc != 2) {
		fprintf(stderr, "usage: sysctl name[=value] | sysctl -a\n");

		/* Reports operation failure. */
		return 2;
	}
	equal = strchr(argv[1], '=');

	/* Shows or updates the named sysctl. */
	if (equal == NULL) {
		status = show_name(argv[1]);
		if (status == 0) {
			status = command_finish_output(0);
			if (status != 0)
				return status;

			/* Succeeded: the sysctl value was written. */
			return 0;
		}
		error = errno;
	} else {
		error = set_name(argv[1], equal);
		if (error == 0) {
			status = command_finish_output(0);
			if (status != 0)
				return status;

			/* Succeeded: the sysctl value was updated. */
			return 0;
		}
	}
	fprintf(stderr, "sysctl: %s: %s\n", argv[1], strerror(error));

	/* Reports operation failure. */
	return 1;
}

/* Supports the show all operation. */
static int
show_all(
	void)
{
	static const char *const names[] = {
	    "hw.cputimes",
	    "hw.diskstats",
	    "hw.gputelemetry",
	    "net.tcpstats",
	    "net.tcp.congestion",
	    "net.tcp.rack",
	    "net.tcp.frto",
	    "net.tcp.slow_start_after_idle",
	    "net.tcp.pacing",
	    "net.tcp.hystart",
	    "net.tcp.timestamps",
	    "net.tcp.pmtud",
	    "net.tcp.pmtud_blackhole",
	    "net.tcp.ecn",
	    "net.tcp.syncookies",
	    "net.tcp.fastopen",
	    "kern.abiversion",
	    "kern.ostype",
	    "kern.osrelease",
	    "kern.osversion",
	    "kern.banner",
	    "kern.boot.firmware_partition",
	    "kern.boot.config_partition",
	    "kern.boot.config_matches",
	    "kern.boot.root_image",
	    "kern.boot.login",
	    "kern.boot.kmsg",
	    "vfs.bufcache.max_bytes",
	    "vfs.bufcache.current_bytes",
	    "vfs.bufcache.dirty_bytes",
	    "vfs.bufcache.stats",
	    "vfs.cache_memory.stats",
	    "vfs.cache_memory.target_bytes",
	    "vfs.writeback.stats",
	    "vfs.readahead.stats",
	    "vm.commit",
	};
	unsigned i;
	int failed;

	/*
	 * Shows every name; one that cannot be shown (a kernel without it, or
	 * a value this command cannot read) is reported and the rest still
	 * shown, as the BSDs' sysctl -a goes on.
	 */
	failed = 0;
	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		if (show_name(names[i]) != 0) {
			fprintf(stderr, "sysctl: %s: %s\n", names[i],
				strerror(errno));
			failed = 1;
		}
	}

	/* Fails when any name failed. */
	if (failed)
		return 1;

	/* Succeeded: every name is shown. */
	return 0;
}

/* Supports the show name operation. */
static int
show_name(
	const char *name)
{
	size_t length_local;
	size_t length_local1;
	struct bufcache_stats stats;
	struct io_stats io;
	struct cache_memory_stats cache;
	static const char *const categories[] = {
	    "file_data", "file_metadata", "buffer_data", "buffer_metadata",
	    "io_pool", "dma", "worker"
	};
	struct memory_stats memory;
	unsigned event;
	uint64_t value;
	struct root_image_info root_image;
	size_t root_image_size;

	/* A single bounded record describes one live root/lower/loop observation. */
	if (strcmp(name, "kern.boot.root_image") == 0) {
		root_image_size = sizeof(root_image);
		if (sysctlbyname(name, &root_image, &root_image_size, NULL, 0) != 0)
			return -1;
		if (root_image_size != sizeof(root_image) || root_image.version != ROOT_IMAGE_VERSION) {
			errno = EIO;
			return -1;
		}
		printf("%s: %u:%u:%llu:%llu:%llu:%llu\n", name,
		    root_image.version, root_image.flags,
		    (unsigned long long)root_image.loop_device,
		    (unsigned long long)root_image.backing_device,
		    (unsigned long long)root_image.backing_inode,
		    (unsigned long long)root_image.backing_bytes);
		return 0;
	}

	/*
	 * The system's names, boot selectors and the congestion control's name are strings; the
	 * match count retains numeric rendering.
	 */
	if (strcmp(name, "kern.boot.firmware_partition") == 0 ||
	    strcmp(name, "kern.boot.config_partition") == 0 ||
	    strcmp(name, "kern.boot.login") == 0 ||
	    strcmp(name, "kern.ostype") == 0 ||
	    strcmp(name, "kern.osrelease") == 0 ||
	    strcmp(name, "kern.osversion") == 0 ||
	    strcmp(name, "kern.banner") == 0 ||
	    strcmp(name, "kern.boot.kmsg") == 0 ||
	    strcmp(name, "net.tcp.congestion") == 0) {
		char selector[192];
		size_t size = sizeof(selector);

		if (sysctlbyname(name, selector, &size, NULL, 0) != 0)
			return -1;
		if (size == 0 || size > sizeof(selector) ||
		    selector[size - 1] != '\0') {
			errno = EIO;
			return -1;
		}
		printf("%s: %s\n", name, selector);
		return 0;
	}

	/* Each CPU's ticks by what it was doing, a line a CPU. */
	if (strcmp(name, "hw.cputimes") == 0)
		return show_cputimes();

	/* Each physical disk's work, a line a disk. */
	if (strcmp(name, "hw.diskstats") == 0)
		return show_diskstats();

	/* How far the PowerVR driver has come, or what the VideoCore driver's pool holds: a NUL-terminated text of any length. */
	if (strcmp(name, "hw.gpu.powervr.stages") == 0 ||
	    strcmp(name, "hw.gpu.v3d.pool") == 0) {
		unsigned char *text;
		size_t text_length;

		if (fetch_value(name, &text, &text_length) != 0)
			return -1;
		if (text_length == 0 || text[text_length - 1] != '\0') {
			free(text);
			errno = EIO;
			return -1;
		}
		printf("%s: %s\n", name, (const char *)text);
		free(text);
		return 0;
	}

	/* Each GPU's work as its driver keeps it, a line a GPU. */
	if (strcmp(name, "hw.gputelemetry") == 0)
		return show_gputelemetry();

	/* Each TCP socket's state and counts, a line a socket. */
	if (strcmp(name, "net.tcpstats") == 0)
		return show_tcpstats();

	/* The commit charge against its limit, beside the free physical memory. */
	if (strcmp(name, "vm.commit") == 0)
		return show_vm_commit();

	/* Formats speculative observations separately from ordinary demand I/O.
	 */
	if (strcmp(name, "vfs.readahead.stats") == 0)
		return show_readahead();

	/* Formats the versioned mount policy report. */
	if (strcmp(name, "vfs.writeback.stats") == 0)
		return show_writeback();

	/* Reports shared physical ownership separately from free RAM and soft policy. */
	if (strcmp(name, "vfs.cache_memory.stats") == 0) {
		length_local = sizeof(cache);
		if (sysctlbyname(name, &cache, &length_local, NULL, 0) != 0)
			return -1;
		if (length_local != sizeof(cache) || cache.version != CACHE_MEMORY_VERSION ||
		    cache.count != CACHE_MEMORY_KINDS) {
			errno = EINVAL;
			return -1;
		}
		printf("%s: managed=%llu free=%llu reserve=%llu target=%llu "
		    "resident=%llu pending=%llu reclaimed=%llu refusals=%llu resizing=%u\n",
		    name, (unsigned long long)cache.managed_bytes,
		    (unsigned long long)cache.free_bytes,
		    (unsigned long long)cache.reserve_bytes,
		    (unsigned long long)cache.target_bytes,
		    (unsigned long long)cache.resident_bytes,
		    (unsigned long long)cache.pending_bytes,
		    (unsigned long long)cache.reclaimed_bytes,
		    (unsigned long long)cache.refusals, cache.resizing);
		for (event = 0; event < CACHE_MEMORY_KINDS; event++) {
			printf("%s: %s resident=%llu pending=%llu\n", name, categories[event],
			    (unsigned long long)cache.usage[event].resident_bytes,
			    (unsigned long long)cache.usage[event].pending_bytes);
		}
		return 0;
	}

	/* Reports versioned observations without treating them as scalars. */
	if (strcmp(name, "vfs.io.stats") == 0) {
		length_local = sizeof(io);
		if (sysctlbyname(name, &io, &length_local, NULL, 0) != 0)
			return -1;
		if (length_local != sizeof(io) || io.version != IO_STATS_VERSION ||
		    io.count != IO_STAT_COUNT) {
			errno = EINVAL;
			return -1;
		}
		for (event = 0; event < io.count; event++)
			printf("%s: event=%u calls=%llu bytes=%llu\n", name, event,
			    (unsigned long long)io.events[event].calls,
			    (unsigned long long)io.events[event].bytes);
		return 0;
	}
	if (strcmp(name, "hw.memory.stats") == 0) {
		length_local = sizeof(memory);
		if (sysctlbyname(name, &memory, &length_local, NULL, 0) != 0)
			return -1;
		if (length_local != sizeof(memory) || memory.version != MEMORY_STATS_VERSION) {
			errno = EINVAL;
			return -1;
		}
		printf("%s: ranges_valid=%u ranges=%llu usable=%llu highest_end=%llu "
		    "usable_highest_end=%llu mapped=%llu initial=%llu managed=%llu "
		    "reserved=%llu allocated=%llu free=%llu\n", name,
		    memory.boot_ranges_valid,
		    (unsigned long long)memory.boot_range_count,
		    (unsigned long long)memory.boot_usable_bytes,
		    (unsigned long long)memory.boot_highest_end,
		    (unsigned long long)memory.boot_usable_highest_end,
		    (unsigned long long)memory.direct_mapped_bytes,
		    (unsigned long long)memory.allocator_initial_bytes,
		    (unsigned long long)memory.physical_managed_bytes,
		    (unsigned long long)memory.physical_reserved_bytes,
		    (unsigned long long)memory.physical_allocated_bytes,
		    (unsigned long long)memory.physical_free_bytes);
		printf("%s: source=%u boot_reclaim=%llu metadata=%llu scan_words=%llu max_extent_scan_words=%llu max_irqoff_cycles=%llu\n",
		    name, memory.boot_memory_source, (unsigned long long)memory.boot_reclaim_bytes,
		    (unsigned long long)memory.allocator_metadata_bytes,
		    (unsigned long long)memory.allocator_scan_words,
		    (unsigned long long)memory.allocator_max_extent_scan_words,
		    (unsigned long long)memory.allocator_max_irqoff_cycles);
		return 0;
	}

	/* Selects the matching value. */
	if (strcmp(name, "vfs.bufcache.stats") == 0) {
		length_local = sizeof(stats);

		/* Handles a failed sysctlbyname operation. */
		if (sysctlbyname(name, &stats, &length_local, NULL, 0) != 0)
			return -1;
		printf("%s: buffers=%llu hits=%llu misses=%llu read_bios=%llu "
		       "write_bios=%llu evictions=%llu waits=%llu "
		       "writeback_errors=%llu capacity_failures=%llu physical_failures=%llu\n",
		       name, (unsigned long long)stats.buffers,
		       (unsigned long long)stats.hits,
		       (unsigned long long)stats.misses,
		       (unsigned long long)stats.read_bios,
		       (unsigned long long)stats.write_bios,
		       (unsigned long long)stats.evictions,
		       (unsigned long long)stats.waits,
		       (unsigned long long)stats.writeback_errors,
		       (unsigned long long)stats.capacity_failures,
		       (unsigned long long)stats.physical_failures);

		/* Reports successful completion. */
		return 0;
	} else {
		unsigned char raw[sizeof(uint64_t)];
		uint32_t narrow;
		uint16_t half;

		length_local1 = sizeof(raw);

		/* Handles a failed sysctlbyname operation. */
		if (sysctlbyname(name, raw, &length_local1, NULL, 0) != 0)
			return -1;

		/* A narrower value is read as its own width, so its byte order holds. */
		if (length_local1 == 1U) {
			value = raw[0];
		} else if (length_local1 == sizeof(half)) {
			memcpy(&half, raw, sizeof(half));
			value = half;
		} else if (length_local1 == sizeof(narrow)) {
			memcpy(&narrow, raw, sizeof(narrow));
			value = narrow;
		} else if (length_local1 == sizeof(value)) {
			memcpy(&value, raw, sizeof(value));
		} else {
			errno = EIO;
			return -1;
		}
		printf("%s: %llu\n", name, (unsigned long long)value);

		/* Reports successful completion. */
		return 0;
	}
}

/* Tells whether a name is one of TCP's switches, a uint32_t of 0 or 1 (net.tcp.ecn: 0 to 4; net.tcp.syncookies: 0 to 2; net.tcp.fastopen: bits 1 and 2). */
static int
tcp_switch_name(
	const char *name)
{
	static const char *const switches[] = {
	    "net.tcp.rack",
	    "net.tcp.frto",
	    "net.tcp.slow_start_after_idle",
	    "net.tcp.pacing",
	    "net.tcp.hystart",
	    "net.tcp.timestamps",
	    "net.tcp.pmtud",
	    "net.tcp.pmtud_blackhole",
	    "net.tcp.ecn",
	    "net.tcp.syncookies",
	    "net.tcp.fastopen",
	};
	unsigned i;
	int compare;

	/* Compares the name with each switch's. */
	for (i = 0; i < sizeof(switches) / sizeof(switches[0]); i++) {
		compare = strcmp(name, switches[i]);
		if (compare == 0)
			return 1;
	}

	/* Not a switch. */
	return 0;
}

/* Supports the set name operation. */
static int
set_name(
	const char *argument,
	const char *equal)
{
	int function_result;
	int compare;
	int error;
	char name[NAME_MAX];
	char *end;
	unsigned long long parsed;
	uint64_t value;
	uint32_t switch_value;
	size_t name_length;
	size_t text_length;
	int is_switch;

	name_length = (size_t)(equal - argument);

	/* Handles the name length condition. */
	if (name_length == 0 || name_length >= sizeof(name) || equal[1] == '\0')
		return EINVAL;
	memcpy(name, argument, name_length);
	name[name_length] = '\0';
	if (strcmp(name, "vfs.writeback.control") == 0)
		return set_writeback(equal + 1);

	/* The congestion control new sockets start with is set by its name. */
	compare = strcmp(name, "net.tcp.congestion");
	if (compare == 0) {
		/* Sets the name, without a NUL. */
		text_length = strlen(equal + 1);
		error = sysctlbyname(name, NULL, NULL, equal + 1, text_length);
		if (error != 0)
			return errno;

		/* Shows the name now in force. */
		error = show_name(name);
		if (error != 0)
			return errno;

		/* Succeeded: the name is set and shown. */
		return 0;
	}

	errno = 0;
	parsed = strtoull(equal + 1, &end, 10);

	/* Handles the reported system error. */
	if (errno != 0 || *end != '\0')
		return EINVAL;
	value = (uint64_t)parsed;

	/* TCP's switches take a 32-bit 0 or 1 (net.tcp.ecn 0 to 4, net.tcp.syncookies 0 to 2, net.tcp.fastopen 0 to 3), which the kernel checks. */
	is_switch = tcp_switch_name(name);
	if (is_switch) {
		/* Only a 32-bit value fits a switch. */
		if (parsed > 0xffffffffULL)
			return EINVAL;

		/* Writes the 32-bit value to the switch. */
		switch_value = (uint32_t)parsed;
		error = sysctlbyname(name, NULL, NULL, &switch_value, sizeof(switch_value));
		if (error != 0)
			return errno;

		/* Shows the switch now in force. */
		error = show_name(name);
		if (error != 0)
			return errno;

		/* Succeeded: the switch is set and shown. */
		return 0;
	}

	/* Validates the current value. */
	if ((unsigned long long)value != parsed)
		return ERANGE;

	/* Handles a failed sysctlbyname operation. */
	if (sysctlbyname(name, NULL, NULL, &value, sizeof(value)) != 0)
		return errno;

	/* Computes the function result. */
	function_result = show_name(name) == 0 ? 0 : errno;

	/* Returns the computed result. */
	return function_result;
}

/* Displays shared physical budgets beside each effective mount policy. */
static int
show_writeback(void)
{
	struct writeback_report *report;
	struct writeback_report_header *header;
	struct writeback_mount_info *entry;
	size_t size;
	unsigned index;
	int error;

	/* Keeps the bounded report off the user stack. */
	report = malloc(sizeof(*report));
	if (report == NULL)
		return -1;
	size = sizeof(*report);
	if (sysctlbyname("vfs.writeback.stats", report, &size, NULL, 0) != 0) {
		error = errno;
		free(report);
		errno = error;
		return -1;
	}
	header = &report->header;
	if (size != sizeof(*report) || header->version != WRITEBACK_REPORT_VERSION ||
	    header->count > WRITEBACK_REPORT_MOUNTS) {
		free(report);
		errno = EINVAL;
		return -1;
	}

	/* Reports global admission and reserved worker resources. */
	printf("vfs.writeback.stats: mounts=%u workers=%u busy=%u dirty=%llu reserved=%llu "
	    "tickets=%llu high=%llu low=%llu device_high=%llu memory=%llu passes=%llu errors=%llu last_error=%d\n",
	    header->count, header->workers, header->busy,
	    (unsigned long long)header->dirty, (unsigned long long)header->reserved,
	    (unsigned long long)header->tickets, (unsigned long long)header->high,
	    (unsigned long long)header->low, (unsigned long long)header->device_high,
	    (unsigned long long)header->memory_bytes, (unsigned long long)header->passes,
	    (unsigned long long)header->errors, header->last_error);
	for (index = 0; index < header->count; index++) {
		entry = &report->mounts[index];
		entry->path[sizeof(entry->path) - 1U] = '\0';
		entry->device[sizeof(entry->device) - 1U] = '\0';
		printf("vfs.writeback.stats: path=%s state=%s device=%s device_dirty=%llu "
		    "device_reserved=%llu device_tickets=%llu\n", entry->path,
		    entry->state == WRITEBACK_STATE_LIVE ? "on" : "paused", entry->device,
		    (unsigned long long)entry->device_dirty,
		    (unsigned long long)entry->device_reserved,
		    (unsigned long long)entry->device_tickets);
	}
	free(report);
	return 0;
}

/* Applies an exact mount path and explicit on/off action. */
static int
set_writeback(const char *value)
{
	struct writeback_control request;
	const char *action;
	size_t length;
	int error;

	/* Parses the final delimiter without truncating long mount names. */
	action = strrchr(value, ':');
	if (action == NULL || value[0] != '/')
		return EINVAL;
	length = (size_t)(action - value);
	if (length == 0 || length >= sizeof(request.path))
		return EINVAL;
	memset(&request, 0, sizeof(request));
	request.version = WRITEBACK_REPORT_VERSION;
	if (strcmp(action + 1, "on") == 0)
		request.enabled = 1;
	else if (strcmp(action + 1, "off") != 0)
		return EINVAL;
	memcpy(request.path, value, length);
	if (sysctlbyname("vfs.writeback.control", NULL, NULL, &request, sizeof(request)) != 0)
		return errno;
	error = show_writeback();
	return error == 0 ? 0 : errno;
}

/* Displays confirmed-use bounds without labeling uncredited data as measured waste. */
static int
show_readahead(
	void)
{
	struct readahead_report report;
	size_t size;

	/* Checks the ABI before interpreting cumulative observations. */
	size = sizeof(report);
	if (sysctlbyname("vfs.readahead.stats", &report, &size, NULL, 0) != 0)
		return -1;
	if (size != sizeof(report) || report.version != READAHEAD_REPORT_VERSION) {
		errno = EINVAL;
		return -1;
	}
	printf("vfs.readahead.stats: requested=%llu started=%llu published=%llu "
	    "confirmed_useful=%llu retired_uncredited=%llu discarded_fill=%llu "
	    "errors=%llu queue_refusals=%llu memory=%llu jobs=%u running=%u demand=%u\n",
	    (unsigned long long)report.requested_bytes,
	    (unsigned long long)report.started_bytes,
	    (unsigned long long)report.published_bytes,
	    (unsigned long long)report.confirmed_useful_bytes,
	    (unsigned long long)report.retired_uncredited_bytes,
	    (unsigned long long)report.discarded_fill_bytes,
	    (unsigned long long)report.errors,
	    (unsigned long long)report.queue_refusals,
	    (unsigned long long)report.memory_bytes,
	    report.jobs, report.running, report.demand);
	return 0;
}

/*
 * Prints hw.cputimes: the ticks a second and the CPUs, then
 * a line a CPU with its user, system, idle and other ticks since boot.
 * Returns 0, or -1 with errno set.
 */
static int
show_cputimes(
	void)
{
	const struct cpu_times_header *header;
	const struct cpu_times_entry *entry;
	unsigned char *buffer;
	size_t length;
	uint32_t cpu;
	int status;
	int valid;

	/* The value, whole. */
	status = fetch_value("hw.cputimes", &buffer, &length);
	if (status != 0)
		return -1;

	/* A value of a layout this command does not know. */
	header = (const struct cpu_times_header *)(void *)buffer;
	valid = 1;
	if (length < sizeof(*header)) {
		valid = 0;
	} else if (header->version != CPU_TIMES_VERSION) {
		valid = 0;
	} else if (header->struct_size != sizeof(*header)) {
		valid = 0;
	} else if (header->element_size != sizeof(*entry)) {
		valid = 0;
	} else if (header->struct_size + (size_t)header->count * header->element_size != length) {
		valid = 0;
	}

	/* Refuses what it cannot read. */
	if (!valid) {
		free(buffer);
		errno = EINVAL;
		return -1;
	}

	/* The clock's rate and the CPUs. */
	printf("hw.cputimes: hz=%u cpus=%u\n", header->hz, header->count);

	/* A line a CPU. */
	for (cpu = 0; cpu < header->count; cpu++) {
		entry = (const struct cpu_times_entry *)(void *)(buffer + header->struct_size + (size_t)cpu * header->element_size);
		printf("hw.cputimes: cpu=%u user=%llu system=%llu idle=%llu other=%llu\n", cpu,
		       (unsigned long long)entry->user, (unsigned long long)entry->system,
		       (unsigned long long)entry->idle, (unsigned long long)entry->other);
	}

	/* The value is not needed any more. */
	free(buffer);

	/* Succeeded: every CPU is printed. */
	return 0;
}

/*
 * Prints hw.diskstats: the set's generation and the disks,
 * then a line a disk with its kind, flags, id, generation, work and
 * requests outstanding.  Returns 0, or -1 with errno set.
 */
static int
show_diskstats(
	void)
{
	const struct disk_stats_header *header;
	const struct disk_stats_entry *entry;
	unsigned char *buffer;
	size_t length;
	uint32_t disk;
	int status;
	int valid;

	/* The value, whole. */
	status = fetch_value("hw.diskstats", &buffer, &length);
	if (status != 0)
		return -1;

	/* A value of a layout this command does not know. */
	header = (const struct disk_stats_header *)(void *)buffer;
	valid = 1;
	if (length < sizeof(*header)) {
		valid = 0;
	} else if (header->version != DISK_STATS_VERSION) {
		valid = 0;
	} else if (header->struct_size != sizeof(*header)) {
		valid = 0;
	} else if (header->element_size != sizeof(*entry)) {
		valid = 0;
	} else if (header->struct_size + (size_t)header->count * header->element_size != length) {
		valid = 0;
	}

	/* Refuses what it cannot read. */
	if (!valid) {
		free(buffer);
		errno = EINVAL;
		return -1;
	}

	/* The set of disks. */
	printf("hw.diskstats: generation=%u disks=%u\n", header->generation, header->count);

	/* A line a disk. */
	for (disk = 0; disk < header->count; disk++) {
		entry = (const struct disk_stats_entry *)(void *)(buffer + header->struct_size + (size_t)disk * header->element_size);
		printf("hw.diskstats: name=%.32s kind=%u flags=0x%x id=%llu generation=%llu read_ops=%llu write_ops=%llu "
		       "read_bytes=%llu write_bytes=%llu read_ns=%llu write_ns=%llu busy_ns=%llu inflight=%u\n",
		       entry->name, entry->kind, entry->flags, (unsigned long long)entry->id, (unsigned long long)entry->generation,
		       (unsigned long long)entry->read_ops, (unsigned long long)entry->write_ops,
		       (unsigned long long)entry->read_bytes, (unsigned long long)entry->write_bytes,
		       (unsigned long long)entry->read_ns, (unsigned long long)entry->write_ns,
		       (unsigned long long)entry->busy_ns, entry->inflight);
	}

	/* The value is not needed any more. */
	free(buffer);

	/* Succeeded: every disk is printed. */
	return 0;
}

/*
 * Prints hw.gputelemetry: the GPUs, then a line a GPU with its
 * driver, the fields it filled (valid), its busy time at the driver's
 * clock, its frequencies, its objects' memory, its time asleep and the
 * power domains its driver holds awake.  Returns 0, or -1 with
 * errno set.
 */
static int
show_gputelemetry(
	void)
{
	const struct gpu_telemetry_header *header;
	const struct gpu_telemetry_entry *entry;
	unsigned char *buffer;
	size_t length;
	uint32_t gpu;
	int status;
	int valid;

	/* The value, whole. */
	status = fetch_value("hw.gputelemetry", &buffer, &length);
	if (status != 0)
		return -1;

	/* A value of a layout this command does not know. */
	header = (const struct gpu_telemetry_header *)(void *)buffer;
	valid = 1;
	if (length < sizeof(*header)) {
		valid = 0;
	} else if (header->version != GPU_TELEMETRY_VERSION) {
		valid = 0;
	} else if (header->struct_size != sizeof(*header)) {
		valid = 0;
	} else if (header->element_size != sizeof(*entry)) {
		valid = 0;
	} else if (header->struct_size + (size_t)header->count * header->element_size != length) {
		valid = 0;
	}

	/* Refuses what it cannot read. */
	if (!valid) {
		free(buffer);
		errno = EINVAL;
		return -1;
	}

	/* The GPUs. */
	printf("hw.gputelemetry: gpus=%u\n", header->count);

	/* A line a GPU. */
	for (gpu = 0; gpu < header->count; gpu++) {
		entry = (const struct gpu_telemetry_entry *)(void *)(buffer + header->struct_size + (size_t)gpu * header->element_size);
		printf("hw.gputelemetry: gpu=%u driver=%.16s valid=0x%x time_ns=%llu busy_ns=%llu cur_mhz=%u req_mhz=%u min_mhz=%u max_mhz=%u "
		       "objects_bytes=%llu objects_limit=%llu sleep_ns=%llu awake_holds=%u awake_wakes=%u\n",
		       gpu, entry->driver, entry->valid, (unsigned long long)entry->time_ns, (unsigned long long)entry->busy_ns,
		       entry->cur_mhz, entry->req_mhz, entry->min_mhz, entry->max_mhz,
		       (unsigned long long)entry->objects_bytes, (unsigned long long)entry->objects_limit,
		       (unsigned long long)entry->sleep_ns, entry->awake_holds, entry->awake_wakes);
	}

	/* The value is not needed any more. */
	free(buffer);

	/* Succeeded: every GPU is printed. */
	return 0;
}

/*
 * Prints net.tcpstats: the time of the reading, the sockets
 * and the packet pool's use, then a line a socket with its addresses,
 * state, send and receive sides, retransmission timer and counts, each as
 * name=value after the field of struct tcp_stats_entry.  Returns 0, or -1
 * with errno set.
 */
static int
show_tcpstats(
	void)
{
	struct tcp_stats_header header_copy;
	struct tcp_stats_entry entry_copy;
	const struct tcp_stats_header *header;
	const struct tcp_stats_entry *entry;
	const char *cc_name;
	unsigned char *buffer;
	char local[64];
	char remote[64];
	size_t length;
	size_t entries;
	size_t copied;
	uint32_t index;
	int status;
	int valid;

	/* The value, whole. */
	status = fetch_value("net.tcpstats", &buffer, &length);
	if (status != 0)
		return -1;

	/*
	 * Each version only appends fields, to the header and to an entry,
	 * and says which of the later ones it keeps in an entry's features:
	 * a value of another version is read in the sizes it gives, the
	 * fields this command knows of and the kernel did not write left 0
	 * (and not shown), the ones it does not know of passed over.  An
	 * entry has at least the first version's fields (up to cc).
	 */
	valid = 1;
	header = NULL;
	if (length < offsetof(struct tcp_stats_header, packets_total)) {
		valid = 0;
	} else {
		memset(&header_copy, 0, sizeof(header_copy));
		header = (const struct tcp_stats_header *)(void *)buffer;
		copied = header->struct_size;
		if (copied > sizeof(header_copy))
			copied = sizeof(header_copy);

		/* Keeps the copy within what the buffer holds. */
		if (copied > length)
			copied = length;

		/* Reads the header from the copy. */
		memcpy(&header_copy, buffer, copied);
		header = &header_copy;
	}

	/* The header must be the size this command reads, fit the buffer, and have entries of at least the first version. */
	if (valid &&
	    (header->struct_size < offsetof(struct tcp_stats_header, packets_total) ||
	     header->struct_size > length ||
	     header->element_size < offsetof(struct tcp_stats_entry, cc))) {
		valid = 0;
	}

	/* The entries the header counts must fit in the rest of the buffer. */
	if (valid) {
		entries = (length - header->struct_size) / header->element_size;
		if (header->count > entries)
			valid = 0;
	}

	/* Refuses what it cannot read, saying what it was. */
	if (!valid) {
		if (header != NULL) {
			fprintf(stderr, "sysctl: net.tcpstats: a layout this command cannot read "
				"(version %u, header %u bytes, entry %u bytes; this command reads version %u)\n",
				header->version, header->struct_size, header->element_size, TCP_STATS_VERSION);
		}
		free(buffer);
		errno = EINVAL;
		return -1;
	}

	/* The reading's time, the sockets and the packet pool. */
	printf("net.tcpstats: time_ms=%llu sockets=%u packets_total=%u packets_used=%u packets_used_max=%u "
	       "packet_alloc_failures=%llu jumbo_total=%u jumbo_used=%u jumbo_used_max=%u jumbo_reserve=%u "
	       "jumbo_alloc_failures=%llu\n",
	       (unsigned long long)header->time_ms, header->count, header->packets_total, header->packets_used,
	       header->packets_used_max, (unsigned long long)header->packet_alloc_failures, header->jumbo_total,
	       header->jumbo_used, header->jumbo_used_max, header->jumbo_reserve,
	       (unsigned long long)header->jumbo_alloc_failures);

	/* A line a socket, each entry read in the size the kernel gave. */
	entry = &entry_copy;
	copied = header->element_size;
	if (copied > sizeof(entry_copy))
		copied = sizeof(entry_copy);

	/* Prints each entry of the table. */
	for (index = 0; index < header->count; index++) {
		memset(&entry_copy, 0, sizeof(entry_copy));
		memcpy(&entry_copy, buffer + header->struct_size + (size_t)index * header->element_size, copied);
		format_tcp_address(local, sizeof(local), entry->family, entry->local_address, entry->local_port);
		format_tcp_address(remote, sizeof(remote), entry->family, entry->remote_address, entry->remote_port);
		printf("net.tcpstats: time_ms=%llu local=%s remote=%s state=%u features=0x%x "
		       "send_unacknowledged=%u send_next=%u send_window=%u in_flight_bytes=%u send_segments=%u send_ring=%u "
		       "send_mss=%u cwnd=%u ssthresh=%u srtt_us=%u rttvar_us=%u rtt_samples=%u backoff=%u rto_ms=%u retransmit_in_ms=%u "
		       "receive_next=%u receive_window=%u receive_mss=%u receive_bytes=%u receive_packets=%u "
		       "receive_limit_bytes=%u reorder_segments=%u",
		       (unsigned long long)header->time_ms, local, remote, entry->state, entry->features,
		       entry->send_unacknowledged, entry->send_next, entry->send_window, entry->in_flight_bytes,
		       entry->send_segments, entry->send_ring, entry->send_mss, entry->cwnd, entry->ssthresh,
		       entry->srtt_us, entry->rttvar_us, entry->rtt_samples, entry->backoff, entry->rto_ms, entry->retransmit_in_ms,
		       entry->receive_next, entry->receive_window, entry->receive_mss, entry->receive_bytes,
		       entry->receive_packets, entry->receive_limit_bytes, entry->reorder_segments);
		printf(" segments_out=%llu segments_in=%llu data_segments_out=%llu data_bytes_out=%llu data_bytes_in=%llu "
		       "retransmit_segments=%llu retransmit_bytes=%llu immediate_resends=%llu send_refused=%llu "
		       "send_buffer_sleeps=%llu segment_send_failures=%llu acks_in=%llu duplicate_acks_in=%llu "
		       "acks_outside=%llu zero_windows_in=%llu zero_windows_out=%llu window_updates_out=%llu "
		       "old_segments_in=%llu out_of_order_in=%llu out_of_order_kept=%llu receive_refused=%llu "
		       "fast_retransmits=%llu",
		       (unsigned long long)entry->segments_out, (unsigned long long)entry->segments_in,
		       (unsigned long long)entry->data_segments_out, (unsigned long long)entry->data_bytes_out,
		       (unsigned long long)entry->data_bytes_in, (unsigned long long)entry->retransmit_segments,
		       (unsigned long long)entry->retransmit_bytes, (unsigned long long)entry->immediate_resends,
		       (unsigned long long)entry->send_refused, (unsigned long long)entry->send_buffer_sleeps,
		       (unsigned long long)entry->segment_send_failures, (unsigned long long)entry->acks_in,
		       (unsigned long long)entry->duplicate_acks_in, (unsigned long long)entry->acks_outside,
		       (unsigned long long)entry->zero_windows_in, (unsigned long long)entry->zero_windows_out,
		       (unsigned long long)entry->window_updates_out, (unsigned long long)entry->old_segments_in,
		       (unsigned long long)entry->out_of_order_in, (unsigned long long)entry->out_of_order_kept,
		       (unsigned long long)entry->receive_refused, (unsigned long long)entry->fast_retransmits);

		/* The congestion control, as its name, with CUBIC's memory of the last loss and its window's state. */
		cc_name = "reno";
		if (entry->cc == TCP_STATS_CC_CUBIC)
			cc_name = "cubic";
		else if (entry->cc == TCP_STATS_CC_BBR)
			cc_name = "bbr";

		/* Prints the congestion control state when the entry has it. */
		if ((entry->features & TCP_STATS_HAVE_CC) != 0) {
			printf(" cc=%s cubic_w_max_kb=%u cubic_k_ms=%u cwnd_state=0x%x", cc_name, entry->cubic_w_max_kb,
			       entry->cubic_k_ms, entry->cwnd_state);
		}

		/* The loss recovery counts, on the same line, from a kernel that keeps them. */
		if ((entry->features & TCP_STATS_HAVE_RECOVERY) == 0) {
			printf("\n");
			continue;
		}

		/* Prints the loss recovery counts. */
		printf(" tlp_probes=%llu tlp_repairs=%llu rack_lost=%llu sack_recoveries=%llu undo_events=%llu "
		       "spurious_rtos=%llu dsacks_in=%llu hystart_exits=%llu pacing_waits=%llu paws_drops=%llu "
		       "pmtu_changes=%llu",
		       (unsigned long long)entry->tlp_probes, (unsigned long long)entry->tlp_repairs,
		       (unsigned long long)entry->rack_lost, (unsigned long long)entry->sack_recoveries,
		       (unsigned long long)entry->undo_events, (unsigned long long)entry->spurious_rtos,
		       (unsigned long long)entry->dsacks_in, (unsigned long long)entry->hystart_exits,
		       (unsigned long long)entry->pacing_waits, (unsigned long long)entry->paws_drops,
		       (unsigned long long)entry->pmtu_changes);

		/* ECN's state and counts, from a kernel that keeps them (version 4). */
		if ((entry->features & TCP_STATS_HAVE_ECN) != 0) {
			printf(" ecn_state=%u ce_in=%llu ce_delivered=%llu cwr_out=%llu ecn_cuts=%llu", entry->ecn_state,
			       (unsigned long long)entry->ce_in, (unsigned long long)entry->ce_delivered,
			       (unsigned long long)entry->cwr_out, (unsigned long long)entry->ecn_cuts);
		}

		/* SYN cookies (a listener's), from a kernel that keeps them (version 4). */
		if ((entry->features & TCP_STATS_HAVE_SYNCOOKIES) != 0) {
			printf(" syncookies_sent=%llu syncookies_accepted=%llu syncookies_refused=%llu",
			       (unsigned long long)entry->syncookies_sent, (unsigned long long)entry->syncookies_accepted,
			       (unsigned long long)entry->syncookies_refused);
		}

		/* Fast Open (a connection's), from a kernel that keeps it (version 4). */
		if ((entry->features & TCP_STATS_HAVE_FASTOPEN) != 0) {
			printf(" fastopen_cookies_sent=%llu fastopen_data_accepted=%llu fastopen_fallbacks=%llu",
			       (unsigned long long)entry->fastopen_cookies_sent,
			       (unsigned long long)entry->fastopen_data_accepted,
			       (unsigned long long)entry->fastopen_fallbacks);
		}

		/* The offloads' counts, from a kernel that keeps them (version 4). */
		if ((entry->features & TCP_STATS_HAVE_OFFLOAD) != 0) {
			printf(" tso_frames=%llu gro_merges=%llu", (unsigned long long)entry->tso_frames,
			       (unsigned long long)entry->gro_merges);
		}

		/* BBR's state and model, for a connection under BBR (version 4). */
		if ((entry->features & TCP_STATS_HAVE_BBR) != 0) {
			printf(" bbr_state=%u bbr_bandwidth=%llu bbr_min_rtt_us=%u", entry->bbr_state,
			       (unsigned long long)entry->bbr_bandwidth, entry->bbr_min_rtt_us);
		}

		/* What the devices hold of the connection and the bound on it, from a kernel that keeps them (version 5). */
		if ((entry->features & TCP_STATS_HAVE_TSQ) != 0) {
			printf(" tsq_held=%u tsq_ceiling=%u tsq_rate_shift=%u", entry->tsq_held, entry->tsq_ceiling,
			       entry->tsq_rate_shift);
		}

		/* The line ends. */
		printf("\n");
	}

	/* The value is not needed any more. */
	free(buffer);

	/* Succeeded: every socket is printed. */
	return 0;
}

/*
 * Writes a socket's address and port as text: a.b.c.d:port for IPv4 and
 * [address]:port for IPv6.
 */
static void
format_tcp_address(
	char *text,
	size_t size,
	uint32_t family,
	const uint8_t *address,
	uint16_t port)
{
	char host[INET6_ADDRSTRLEN];
	const char *converted;

	/* An IPv6 address in brackets, so the port after it is not read as part of it. */
	if (family == TCP_STATS_FAMILY_INET6) {
		converted = inet_ntop(AF_INET6, address, host, sizeof(host));
		if (converted == NULL)
			snprintf(host, sizeof(host), "?");
		snprintf(text, size, "[%s]:%u", host, port);
		return;
	}

	/* An IPv4 address, its four bytes in network order. */
	snprintf(text, size, "%u.%u.%u.%u:%u", address[0], address[1], address[2], address[3], port);
}

/*
 * Prints vm.commit: the commit limit, the bytes committed and the bytes
 * still available, with the free and total physical memory and the swap
 * for comparison.  The values come from the system device, not a sysctl
 * name.  Returns 0, or -1 with errno set.
 */
static int
show_vm_commit(
	void)
{
	struct vm_statistics vm;
	struct vm_commit_statistics commit;
	int status;
	int saved;
	int fd;

	/* Opens the system device that reports the statistics. */
	fd = open("/dev/system", O_RDONLY);
	if (fd < 0)
		return -1;

	/* Samples the statistics. */
	status = ioctl(fd, KERN_SYSTEM_GET_VMSTAT, &vm);
	if (status != 0) {
		saved = errno;
		close(fd);
		errno = saved;
		return -1;
	}

	/* Samples the books of the strict commit; a kernel without them leaves the extra line out. */
	status = ioctl(fd, KERN_SYSTEM_GET_COMMIT, &commit);

	close(fd);

	/* Prints the commit charge and the physical memory it is compared with. */
	printf("vm.commit: limit=%llu used=%llu available=%llu "
	       "physical_total=%llu physical_free=%llu swap_total=%llu swap_free=%llu\n",
	       (unsigned long long)vm.vm_commit_limit,
	       (unsigned long long)vm.vm_commit_used,
	       (unsigned long long)vm.vm_commit_available,
	       (unsigned long long)vm.physical_total,
	       (unsigned long long)vm.physical_free,
	       (unsigned long long)vm.swap_total * KERN_SYSTEM_SWAP_PAGE_SIZE,
	       (unsigned long long)vm.swap_free * KERN_SYSTEM_SWAP_PAGE_SIZE);

	/* Prints the pages the kernel holds as page tables, which the checks of the strict commit compare. */
	printf("vm.kern.page_tables: %llu\n", (unsigned long long)vm.kern_page_tables);

	/* Prints the books of the strict commit, which the line above sums up. */
	if (status == 0 && commit.version >= VM_COMMIT_STATISTICS_VERSION) {
		printf("vm.commit.swappable: limit=%llu used=%llu available=%llu "
		       "root_reserve=%llu\n",
		       (unsigned long long)commit.swappable_limit,
		       (unsigned long long)commit.swappable_used,
		       (unsigned long long)commit.swappable_available,
		       (unsigned long long)commit.root_reserve_swappable);
		printf("vm.commit.pinned: limit=%llu used=%llu available=%llu "
		       "root_reserve=%llu working_minimum=%llu\n",
		       (unsigned long long)commit.pinned_limit,
		       (unsigned long long)commit.pinned_used,
		       (unsigned long long)commit.pinned_available,
		       (unsigned long long)commit.root_reserve_pinned,
		       (unsigned long long)commit.working_minimum);
		printf("vm.commit.kinds: kernel=%llu pin=%llu pages=%llu "
		       "metadata=%llu page_tables=%llu threads=%llu exec=%llu "
		       "hal_fixed=%llu\n",
		       (unsigned long long)commit.kernel_used,
		       (unsigned long long)commit.pin_used,
		       (unsigned long long)commit.pages_used,
		       (unsigned long long)commit.metadata_used,
		       (unsigned long long)commit.page_tables_used,
		       (unsigned long long)commit.threads_used,
		       (unsigned long long)commit.exec_used,
		       (unsigned long long)commit.hal_fixed_used);
		printf("vm.commit.floors: free_reserve=%llu floor_frame=%llu "
		       "floor_kernel=%llu io_reserve=%llu io_reserve_used=%llu\n",
		       (unsigned long long)commit.free_reserve,
		       (unsigned long long)commit.floor_frame,
		       (unsigned long long)commit.floor_kernel,
		       (unsigned long long)commit.io_reserve,
		       (unsigned long long)commit.io_reserve_used);
		printf("vm.commit.events: stalls=%llu metadata_overruns=%llu "
		       "forced_after_init=%llu user_refusals=%llu io_overruns=%llu "
		       "io_waits=%llu\n",
		       (unsigned long long)commit.stalls,
		       (unsigned long long)commit.metadata_overruns,
		       (unsigned long long)commit.forced_after_init,
		       (unsigned long long)commit.user_refusals,
		       (unsigned long long)commit.io_overruns,
		       (unsigned long long)commit.io_waits);
	}

	/* Succeeded. */
	return 0;
}

/*
 * Reads a sysctl value whose length the kernel decides (a header and its
 * entries) into a new buffer: the length first, then the value, again
 * with the new length when it grew in between (a CPU or a disk came).
 * Returns 0 with *buffer to free, or -1 with errno set.
 */
static int
fetch_value(
	const char *name,
	unsigned char **buffer,
	size_t *length)
{
	unsigned char *value;
	size_t size;
	int status;
	int attempt;

	/* A few tries: the value may grow between the length and the read. */
	value = NULL;
	size = 0;
	status = -1;
	for (attempt = 0; attempt < 4; attempt++) {
		/* The length the kernel needs now. */
		size = 0;
		status = sysctlbyname(name, NULL, &size, NULL, 0);
		if (status != 0)
			return -1;

		/* A buffer of that length. */
		value = malloc(size);
		if (value == NULL)
			return -1;

		/* The value; one that grew is asked for again. */
		status = sysctlbyname(name, value, &size, NULL, 0);
		if (status == 0)
			break;

		/* Any failure but a grown value ends the tries. */
		free(value);
		value = NULL;
		if (errno != ENOMEM)
			return -1;
	}

	/* Still growing after every try. */
	if (status != 0) {
		errno = EAGAIN;
		return -1;
	}

	/* Succeeded: the value, the caller's to free. */
	*buffer = value;
	*length = size;
	return 0;
}
