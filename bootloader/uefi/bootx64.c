/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The x64 UEFI loader.
 *
 * It finds the volume on the boot disk that holds zedbsd.cfg, or else the
 * settings that stand in for it, chooses which of those configurations to
 * boot, or else the copy of them kept on the root partition, picks the display
 * mode, shows the first screen and waits a few seconds, in which any key opens
 * the command line, draws the boot logo, reads the kernel the configuration
 * names, places it, builds the bootstrap page tables and the handoff, exits
 * boot services and enters the kernel.
 *
 * A start that fails before boot services are left does not stop there when
 * the screen can show the boot menu: it says why and offers what can be done,
 * for as long as it takes.
 *
 * The progress text is kept back rather than shown, so a usual boot shows the
 * first screen and then only the logo or a black screen.  It is written out
 * when something needs a person to read it: a failure, a screen held for a
 * warning, Ctrl or kmsg=console, or a machine without a screen.
 *
 * A boot that shows the kernel's messages under no logo (no kmsg=quiet, no
 * logo=) keeps the text screen on the display and leaves its characters for
 * the kernel, which goes on writing under them.  With kmsg=console the text
 * kept back is written there too, and the loader's later text follows it; the
 * firmware's serial consoles get the same words.
 */

#include "include/uefi.h"
#include "elf64.h"
#include "framebuffer.h"
#include "video.h"
#include "logo.h"
#include "memory-map.h"
#include "runtime-map.h"
#include "runtime-pages.h"
#include "volume-discovery.h"
#include "zedbsd-config.h"
#include "root-config.h"
#include "boot-settings.h"
#include "root-copy.h"
#include "menu-files.h"
#include "menu-firmware.h"
#include "bootloader/common/ufs-read.h"
#include "boot-keys.h"
#include "menu-keys.h"
#include "menu-wait.h"
#include "text-view.h"
#include "machine-facts.h"
#include "screen.h"
#include "partitions.h"
#include "menu-run.h"
#include "menu-save.h"
#include "disks.h"
#include "disk-directory.h"
#include "boot-entries.h"
#include "bootloader/common/boot-menu-ok.h"
#include "bootloader/common/start-screen.h"
#include "bootloader/common/boot-override.h"
#include "bootloader/common/boot-mark.h"
#include "bootloader/common/gallant-font.h"
#include "bootloader/include/amd64-handoff.h"
#include "bootloader/include/amd64-kernel-image.h"
#include "bootloader/include/boot-parameter-handoff.h"

/* The page size, and the low block of bootstrap pages below 2 MiB. */
#define PAGE_SIZE			4096ULL
#define LOW_BLOCK_PAGES			16U
#define LOW_BLOCK_MAX			0x001fffffULL

/* How every failure of the root partition's reading starts, before its reason. */
#define ROOT_FAILURE_PREFIX		"loader: kernel UFS "

/* The bounds of the normalized memory map and the kernel file. */
#define MAX_MEMORY_RANGES		256U
#define MAX_KERNEL_FILE			0x04000000ULL

/* The progress text kept back, the oldest dropped when it runs out. */
#define CONSOLE_HOLD_BYTES		8192U

/* The most keys one look at the keyboard takes. */
#define TYPED_KEYS_MAX			64U

/* What the keys a look took held: a key at all, and Control-C among them. */
#define TYPED_ANY			0x1U
#define TYPED_CONTROL_C			0x2U

/* The logo= word that keeps the picture the firmware left instead of naming a file. */
#define LOGO_FIRMWARE			"firmware"

/*
 * The room of the name a start's device is told by, and of the words of a
 * failed start, which the command line shows whole.
 */
#define DEVICE_TEXT_SIZE	(sizeof("PARTUUID=") + ZBL_UEFI_PARTUUID_SIZE)
#define FAILURE_TEXT_SIZE	512U

/* The colour of the screen under a boot without a logo. */
#define SCREEN_BLACK			0x000000U

/* The sizes of the loader's file buffers. */
#define BOOT_SECTOR_BUFFER		4096U
#define CONFIG_READ_BUFFER		(ZBL_KERN_CONFIG_FILE_MAX + 1U)
#define FILE_INFO_BUFFER		1024U

/* The GOP mode a boot with a logo asks for: the boot splash's size. */
#define SPLASH_MODE_WIDTH		1920U
#define SPLASH_MODE_HEIGHT		1080U

/* The UTF-16 storage of a file path with its leading backslash and terminator. */
#define KERNEL_PATH_CHAR16_STORAGE	(ZBL_KERN_CONFIG_KERNEL_PATH_STORAGE_SIZE + 1U)

/* The layout of the low block: transition code, page tables, handoff and map. */
#define LOW_TRAMPOLINE_OFFSET		0x0000U
#define LOW_PML4_OFFSET			0x1000U
#define LOW_PDPT_OFFSET			0x2000U
#define LOW_PD_OFFSET			0x3000U
#define HIGH_PDPT_OFFSET		0x4000U
#define HIGH_PD_OFFSET			0x5000U
#define HANDOFF_OFFSET			0x6000U
#define MEMORY_RANGES_OFFSET		0x7000U
#define BOOT_ALLOCATIONS_OFFSET		0xa000U
#define FRAMEBUFFER_PD_OFFSET		0x9000U
#define RUNTIME_DESCRIPTORS_OFFSET	0xb000U
#define TRANSITION_STACK_TOP		0x10000U

/* Kernel placement: candidates retried and map lines printed on failure. */
#define KERNEL_PLACE_ATTEMPTS		8U
#define KERNEL_MAP_DUMP_LIMIT		48U

/* The page table entry bits the bootstrap tables use. */
#define PTE_PRESENT			0x001ULL
#define PTE_WRITE			0x002ULL
#define PTE_LARGE			0x080ULL

/* The geometry of the progress panel in the top-right corner of the screen. */
#define DIAGNOSTIC_BLOCK_WIDTH		24U
#define DIAGNOSTIC_BLOCK_HEIGHT		16U
#define DIAGNOSTIC_BLOCK_GAP		8U
#define DIAGNOSTIC_MARGIN		8U
#define DIAGNOSTIC_PANEL_WIDTH		136U
#define DIAGNOSTIC_PANEL_HEIGHT		40U
#define DIAGNOSTIC_PIXEL		0x00ffffffU

/*
 * The small marks of the runtime step: blocks 8x6 pixels at a pitch of 12,
 * in rows under the progress panel.  The step marks sit in the panel's
 * second row, the reason a step was skipped and the firmware's status below
 * the panel.  An unset bit of the status is a dim block, so it can be told
 * from a block that was never drawn.
 */
#define SMALL_MARK_WIDTH		8U
#define SMALL_MARK_HEIGHT		6U
#define SMALL_MARK_PITCH		12U
#define SMALL_MARK_STEP_ROW		30U
#define SMALL_MARK_REASON_ROW		42U
#define SMALL_MARK_STATUS_ROW		50U
#define SMALL_MARK_DIM_PIXEL		0x00404040U

/*
 * The kernel goes on with the text screen's characters only on a grid of 80
 * columns and at least this many rows; a smaller screen is not handed over.
 */
#define TEXT_SCREEN_MIN_ROWS		24U

/* The most serial consoles that get the text written on the text screen. */
#define CONSOLE_SERIAL_MAX		4U

/* The device path nodes of a serial line (messaging, UART) and of a path's end. */
#define DEVICE_PATH_MESSAGING		0x03U
#define DEVICE_PATH_UART		0x0eU
#define DEVICE_PATH_END_TYPE		0x7fU

/*
 * What every step of the loader needs: the firmware's tables, whether the
 * progress text is kept back, the keyboard and the wait's length.
 *
 * efi_main() owns the one instance for the whole run.
 */
struct loader_context {
	EFI_HANDLE image;
	EFI_SYSTEM_TABLE *system;
	EFI_BOOT_SERVICES *boot;

	/* The progress text is kept back; console_flush() writes it out and lets it flow. */
	int quiet_console;

	/*
	 * The text flows onto the loader's text screen, under what it shows,
	 * instead of to the firmware's combined console, which would draw over
	 * it; the serial consoles in that combined console are written
	 * directly.  The view holds a row's storage while this is 1.
	 */
	int console_screen;
	struct zbl_uefi_text_view console_view;
	EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *serial_consoles[CONSOLE_SERIAL_MAX];
	unsigned serial_count;

	/*
	 * Text or the boot menu was drawn on the screen, so the picture the
	 * firmware left there (logo=firmware) is no longer whole.
	 */
	int screen_used;

	/*
	 * show_chosen() left the text screen on the display for the kernel, and
	 * the record of it written into the bootstrap block, or zero.
	 */
	int text_kept;
	struct zbl6_text_screen *text_record;

	/* The boot keys (Ctrl, Shift) read from the firmware while the loader runs. */
	struct zbl_uefi_boot_keys keys;

	/* The keys as typed, and the milliseconds menu.wait= of the booted configuration asks for. */
	struct zbl_uefi_menu_keys menu_keys;
	unsigned wait_ms;

	/*
	 * Control-C was typed as the loader started, before it read the
	 * settings; it counts only when the first screen is not waited at.
	 */
	int command_line_early;

	/*
	 * How the first screen's wait ended, and whether the menu has looked for
	 * the disk's partitions.
	 */
	enum zbl_uefi_start_end asked;
	int partitions_found;

	/*
	 * The copy of the usual configuration on the root partition was looked
	 * for, and one was found.  It is looked for once a start, and only when
	 * no file of the volume can be booted.
	 */
	int root_copy_sought;
	int root_copy_found;

	/*
	 * What the first screen says besides the machine and what it starts, in
	 * the order it is told, how long it waits for that at least, and why a
	 * rejected zedonce.cfg is not booted.
	 */
	const char *notices[2];
	unsigned notice_seconds;
	char once_notice[ZBL_UEFI_CONFIG_REJECTION_TEXT_SIZE];

	/*
	 * This start is of the one-time configuration, whose text once_settings
	 * holds; 0 again once that failed.
	 */
	int once_used;

	/*
	 * The one-time configuration failed and nobody has touched a key since:
	 * the machine restarts by itself, into the usual settings.
	 */
	int once_failed;

	/*
	 * The boot menu is made once a start and keeps its choices; a one-time
	 * configuration that failed has it made anew.
	 */
	int menu_ready;

	/*
	 * The menu asked to save what it chose, which is written once its
	 * kernel has been read; leave_returns is 1 while the menu was opened
	 * from a failed start's screen, which leaving returns to.
	 */
	int save_asked;
	int leave_returns;

	/* The first screen was drawn, so the command line starts with its rows. */
	int first_shown;

	/*
	 * The pages the temporary runtime page table is built in, allocated
	 * before ExitBootServices; zero when none are held.  A failure before
	 * the exit gives them back with the other allocations.
	 */
	EFI_PHYSICAL_ADDRESS runtime_pool;
	UINTN runtime_pool_pages;
};

/*
 * The volume the boot is from, with the files open on it.
 *
 * Discovery fills it; the configurations and the kernel are read from it and
 * its files are closed before the memory map is taken.  config is the file
 * that marked the volume and is closed before the configurations are read.
 */
struct discovered_volume {
	struct kern_boot_provenance provenance;
	EFI_HANDLE handle;
	EFI_FILE_PROTOCOL *root;
	EFI_FILE_PROTOCOL *config;
	struct zbl_uefi_fat_info fat;
	struct zbl_uefi_partition_path path;
	char uuid[ZBL_UEFI_FAT_UUID_SIZE];
	size_t order;
	size_t match_count;

	/* The loader's own volume, taken because no volume holds a configuration. */
	int unmarked;

	/* Which files the booted configuration puts on the root partition (kernel=rootpart:...). */
	struct zbl_uefi_root_config root_files;
};

/* What marks the volume to boot from, in the order the disk is searched for it. */
enum volume_marker {
	VOLUME_MARKER_CONFIGURATION = 0,
	VOLUME_MARKER_BACKUP,

	/* The loader's own volume, taken when no volume has a configuration: nothing marks it. */
	VOLUME_MARKER_NONE
};

/* Why the start failed: a step's failure, or a configuration that cannot be used. */
enum start_failure {
	START_OK = 0,
	START_NO_CONFIGURATION,
	START_BAD_CONFIGURATION,
	START_UNREADABLE_CONFIGURATION,
	START_NO_VIDEO_MODE,
	START_NO_KERNEL
};

/*
 * The UFS root partition the kernel or the logo is read from.
 *
 * It is opened on first use, when zedbsd.cfg puts a file on it, and read
 * through the firmware's block device until the kernel is loaded.  partuuid
 * names the partition it was opened on, so a file on another one opens that
 * one instead.
 */
struct root_volume {
	int mounted;
	uint8_t partuuid[16];

	/* The partition's number on its disk; 0 when it is not known. */
	uint32_t partition_number;
	EFI_BLOCK_IO_PROTOCOL *block;
	UINT32 media_id;
	UINT32 block_size;
	struct zbl_ufs_volume ufs;
};

/*
 * A file the loader reads: on the FAT volume that holds zedbsd.cfg, or on
 * the UFS root partition.
 *
 * Exactly one of fat and on_root describes it; size is its length.
 */
struct boot_file {
	EFI_FILE_PROTOCOL *fat;
	int on_root;
	struct zbl_ufs_file ufs;
	UINT64 size;
};

/*
 * Why the loader could not go on: the operation, as the console tells it, and
 * the status it returned.
 */
struct loader_failure {
	char operation[80];
	EFI_STATUS status;
};

/*
 * Where the kernel image goes.  The default ("auto") is the linked address
 * when the firmware still has it free, otherwise the lowest 2 MiB-aligned run
 * of conventional memory below one GiB that holds the whole image.  The
 * kernel_phys= boot parameter overrides it: "link" insists on the linked
 * address (the historical behaviour), "auto" is the default, and a
 * hexadecimal address places the image there or fails.
 */
struct kernel_placement_policy {
	int link_only;
	uint64_t fixed;
};

/* The copied transition code, entered with the CR3, stack, handoff and kernel entry. */
typedef void(EFIAPI *transition_fn)(uint64_t, uint64_t, uint64_t, uint64_t) __attribute__((noreturn));

/* The bounds of the transition code in transition.S, copied into the low block. */
extern uint8_t zbl_transition_start[];
extern uint8_t zbl_transition_quiet[];
extern uint8_t zbl_transition_end[];

/*
 * The buffer a candidate volume's boot sector is read into.
 *
 * It is aligned to its size so it meets any block device's I/O alignment up
 * to that size; it is reused for every candidate.
 */
static uint8_t boot_sector[BOOT_SECTOR_BUFFER] __attribute__((aligned(BOOT_SECTOR_BUFFER)));

/*
 * The buffer the one-time configuration (zedonce.cfg) is read into, one byte
 * larger than the parser takes so a longer file is seen.
 */
static uint8_t once_buffer[CONFIG_READ_BUFFER];

/* The one-time configuration's text, for its menu.wait= and for the boot menu to start. */
static struct zbl_config once_settings;

/* The configuration as parsed, before any boot key rewrote it. */
static struct zbl_uefi_kern_config unchanged_configuration;

/*
 * The files on the root partition and the text of the configuration the start
 * began with, put back with it when the failure screen is left.
 */
static struct zbl_uefi_root_config unchanged_root_files;
static struct zbl_config unchanged_tried;

/*
 * The text the configuration last parsed came from, which the failure screen
 * shows as what was tried; tried_known is 0 until one parses.
 */
static struct zbl_config tried_configuration;
static int tried_known;

/*
 * The configuration and the files on the root partition as they were when
 * the menu opened, put back when what the menu chose cannot be started.
 */
static struct zbl_uefi_kern_config started_configuration;
static struct zbl_uefi_root_config started_root_files;

/* The progress text kept back: a ring whose oldest byte is at held_start. */
static char held_text[CONSOLE_HOLD_BYTES];
static UINTN held_start;
static UINTN held_length;

/* The configurations of the chosen volume and the one to boot. */
static struct zbl_uefi_settings boot_settings;

/* The copy of the usual configuration found on the root partition, when one was. */
static struct zbl_config root_copy;

/* The room the checks of a configuration take; the stack is too small for it. */
static struct zbl_config_workspace config_workspace;

/*
 * The UFS reader's block and indirect-block storage.
 *
 * Page alignment meets any block device's IoAlign, so the firmware reads
 * straight into it.  It is used only while the root partition is read.
 */
static struct zbl_ufs_work root_work __attribute__((aligned(4096)));

/* The root partition, opened when zedbsd.cfg first needs a file on it. */
static struct root_volume root_partition;

/*
 * What the menu lists and the command line holds: the command line's state,
 * the files listed, the rows the command line starts with and the banner, and
 * the rows it has on the screen.  It is too large for the loader's file, so
 * its pages are taken when a menu is first opened and kept until the kernel
 * takes the memory.
 */
struct menu_storage {
	struct zbl_ok ok;
	struct zbl_boot_list list;
	struct zbl_start_screen start;
	struct zbl_start_screen banner;
	struct zbl_ok_view drawn[ZBL_OK_ROWS_MAX];

	/* The disks of the command line, and the directory it lists with the name read last. */
	struct zbl_uefi_disks disks;
	struct zbl_uefi_directory directory;
	struct zbl_uefi_directory_item item;
	int directory_open;
};

/* The pages the menu's storage takes. */
#define MENU_STORAGE_PAGES ((sizeof(struct menu_storage) + PAGE_SIZE - 1U) / PAGE_SIZE)

/*
 * The boot menu, what it lists and what it runs on; they are too large for
 * the stack, and the menu's result points into the menu.
 */
static struct zbl_menu boot_menu;
static struct menu_storage *menu_storage;
static struct zbl_uefi_partitions boot_partitions;
static struct zbl_menu_machine boot_machine;
static struct zbl_uefi_entries boot_entries;
static char boot_partuuid[ZBL_UEFI_PARTUUID_SIZE];

/* The first screen's rows and what the machine says of itself; they are too large for the stack. */
static struct zbl_start_screen first_rows;
static struct zbl_uefi_machine_facts first_facts;

/* The settings a plain boot of the command line starts, parsed, to tell what another start changes. */
static struct zbl_uefi_kern_config usual_configuration;

/* Why the usual settings are not the ones started; the first screen and the boot menu say it. */
static const char notice_backup[] = "zedbsd.cfg cannot be used. The settings before it are used.";
static const char notice_trial_unused[] = "The settings saved before did not start zedBSD. The usual ones are used.";
static const char notice_root_copy[] = "zedbsd.cfg cannot be used. Its copy on the zedBSD partition is used.";

/* What the menu's reading of the disk works on. */
struct menu_reading {
	struct loader_context *context;
	struct discovered_volume *discovered;
};

/* The buffer GetInfo fills with a file's information. */
static uint8_t file_info_buffer[FILE_INFO_BUFFER] __attribute__((aligned(8)));

/* The path of the configuration file on a volume, in UTF-16. */
static const CHAR16 kern_config_path[] = {
	'\\', 'Z', 'E', 'D', 'B', 'S', 'D', '.', 'C', 'F', 'G', 0
};

/*
 * The path of the one-time configuration beside zedbsd.cfg, in UTF-16.
 *
 * A short (8.3) name, so every FAT driver finds it without long names.
 */
static const CHAR16 once_config_path[] = {
	'\\', 'Z', 'E', 'D', 'O', 'N', 'C', 'E', '.', 'C', 'F', 'G', 0
};

static void byte_zero(void *pointer, UINTN size);
static void byte_copy(void *destination, const void *source, UINTN size);
static int bytes_equal(const void *left, const void *right, UINTN size);
static int guid_equal(const EFI_GUID *left, const EFI_GUID *right);
static uint64_t find_acpi_rsdp(const EFI_SYSTEM_TABLE *system);
static void console_ascii(struct loader_context *context, const char *string);
static void console_output(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *output, const char *string);
static int console_screen_open(struct loader_context *context, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop);
static void console_screen_close(struct loader_context *context);
static void console_serial_find(struct loader_context *context);
static int console_path_is_serial(const EFI_DEVICE_PATH_PROTOCOL *path);
static void console_hold(const char *string);
static void console_flush(struct loader_context *context);
static void console_clear_drawn(struct loader_context *context);
static unsigned read_typed_keys(struct loader_context *context);
static EFI_STATUS prepare_screen(struct loader_context *context, struct discovered_volume *discovered, const struct zbl_uefi_kern_config *configuration, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, struct zbl6_framebuffer *framebuffer, struct zbl_uefi_framebuffer_mapping *mapping);
static unsigned first_screen(struct loader_context *context, struct discovered_volume *discovered, struct zbl_uefi_kern_config *configuration, const struct zbl_uefi_kern_config *unchanged, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, struct zbl6_framebuffer *framebuffer, struct zbl_uefi_framebuffer_mapping *mapping, unsigned held, int command_line_typed);
static enum zbl_uefi_start_end first_screen_wait(struct loader_context *context, struct discovered_volume *discovered, const struct zbl_uefi_kern_config *configuration, const struct zbl_uefi_kern_config *unchanged, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, int command_line_typed);
static void first_screen_finish(struct loader_context *context, const struct discovered_volume *discovered, const struct zbl_uefi_kern_config *configuration, const struct zbl_uefi_kern_config *unchanged, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop);
static void machine_facts(struct zbl_start_facts *facts);
static void start_device_text(const struct discovered_volume *discovered, int on_root, char *device, UINTN size);
static void menu_rows_make(struct loader_context *context, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop);
static int console_start(const struct loader_context *context);
static void first_screen_rows(struct loader_context *context, const struct discovered_volume *discovered, const struct zbl_uefi_kern_config *configuration, const struct zbl_uefi_kern_config *unchanged, unsigned columns, int started);
static int start_is_usual(const struct loader_context *context, const struct zbl_uefi_kern_config *configuration, const struct zbl_uefi_kern_config *unchanged);
static int usual_parse(struct loader_context *context, const struct discovered_volume *discovered, struct zbl_uefi_kern_config *usual);
static void first_screen_draw(struct zbl_uefi_text_view *view, unsigned from, unsigned end, int cursor_row);
static void console_hex64(struct loader_context *context, const char *label, uint64_t value);
static void start_kernel(struct loader_context *context, struct discovered_volume *discovered, struct zbl_uefi_kern_config *configuration, enum start_failure kind, struct loader_failure *failure, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, struct zbl6_framebuffer *framebuffer, struct zbl_uefi_framebuffer_mapping *mapping, int framebuffer_present, struct zbl_elf64_plan *plan, EFI_PHYSICAL_ADDRESS *kernel_address, UINTN *kernel_pages);
static enum start_failure usual_start(struct loader_context *context, struct discovered_volume *discovered, struct zbl_uefi_kern_config *configuration, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, struct zbl6_framebuffer *framebuffer, struct zbl_uefi_framebuffer_mapping *mapping, int framebuffer_present, unsigned *held, int command_line_typed, int again, struct loader_failure *failure);
static void show_chosen(struct loader_context *context, struct discovered_volume *discovered, const struct zbl_uefi_kern_config *configuration, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, const struct zbl6_framebuffer *framebuffer, int framebuffer_present);
static int text_screen_keep(struct loader_context *context, const struct zbl_uefi_kern_config *configuration, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, const struct zbl6_framebuffer *framebuffer);
static void text_screen_record(struct loader_context *context, uint64_t low_base, const struct zbl6_framebuffer *framebuffer);
static void text_screen_cells(const struct zbl_uefi_text_screen *screen, struct zbl6_text_screen *record);
static void text_screen_cursor(const struct zbl_uefi_text_screen *screen, struct zbl6_text_screen *record);
static int once_tried(const struct loader_context *context);
static enum start_failure configuration_failure(void);
static void failure_text(const struct loader_context *context, enum start_failure kind, const struct loader_failure *failure, const struct discovered_volume *discovered, const struct zbl_uefi_kern_config *configuration, char *text, UINTN size);
static void kernel_failure_text(const struct loader_context *context, const struct loader_failure *failure, const struct discovered_volume *discovered, const struct zbl_uefi_kern_config *configuration, char *text, UINTN size, UINTN *at);
static void text_append(char *text, UINTN size, UINTN *at, const char *string);
static void text_append_number(char *text, UINTN size, UINTN *at, unsigned number);
static const char *text_after(const char *text, const char *prefix);
static enum zbl_menu_action run_menu(struct loader_context *context, struct discovered_volume *discovered, struct zbl_uefi_kern_config *configuration, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, struct zbl6_framebuffer *framebuffer, struct zbl_uefi_framebuffer_mapping *mapping, const char *reason, const struct zbl_config *tried, int command_line);
static void machine_fill(struct loader_context *context, const struct discovered_volume *discovered, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop);
static int read_menu_list(void *context);
static void read_menu_disks(void *context, int probe);
static void read_menu_directory(void *context, unsigned partition, struct zbl_ok_text path, struct zbl_menu_directory_item *item);
static void close_menu_directory(void *context);
static enum zbl_menu_directory_end menu_directory_end(enum zbl_uefi_directory_result result);
static int start_chosen(struct loader_context *context, struct discovered_volume *discovered, struct zbl_uefi_kern_config *configuration, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, struct zbl6_framebuffer *framebuffer, struct zbl_uefi_framebuffer_mapping *mapping);
static void menu_console_fit(const EFI_GRAPHICS_OUTPUT_PROTOCOL *gop);
static void save_fill(const struct loader_context *context, const struct discovered_volume *discovered, struct zbl_uefi_save *save);
static const char *save_asked_settings(struct loader_context *context, const struct discovered_volume *discovered);
static void tell_booted(struct loader_context *context, const struct discovered_volume *discovered, const struct zbl_uefi_kern_config *configuration);
static void connect_controllers(struct loader_context *context);
static void framebuffer_stage(const struct zbl6_framebuffer *framebuffer, unsigned stage);
static void framebuffer_map_error(const struct zbl6_framebuffer *framebuffer, enum zbl_memory_result result);
static void framebuffer_small_mark(const struct zbl6_framebuffer *framebuffer, unsigned row_y, unsigned index, uint32_t pixel);
static void framebuffer_runtime_reason(const struct zbl6_framebuffer *framebuffer, uint32_t status);
static void __attribute__((noreturn)) halt(void);
static void console_status(struct loader_context *context, const char *operation, EFI_STATUS status);
static void __attribute__((noreturn)) fail_status(struct loader_context *context, const char *operation, EFI_STATUS status);
static void failure_set(struct loader_failure *failure, const char *operation, EFI_STATUS status);
static void failure_set_root(struct loader_failure *failure, const char *reason);
static EFI_STATUS read_exact(EFI_FILE_PROTOCOL *file, UINT64 position, void *buffer, UINTN size);
static EFI_STATUS close_file(EFI_FILE_PROTOCOL *file);
static EFI_STATUS close_file_pair(EFI_FILE_PROTOCOL *file, EFI_FILE_PROTOCOL *root);
static EFI_STATUS release_selection(struct zbl_uefi_volume_selection *selection);
static EFI_STATUS discovery_abort(struct zbl_uefi_volume_selection *selection, EFI_STATUS status);
static EFI_STATUS regular_file_size(EFI_FILE_PROTOCOL *file, UINT64 *file_size);
static EFI_STATUS probe_readable_file(EFI_FILE_PROTOCOL *file);
static EFI_STATUS read_bounded_file(EFI_FILE_PROTOCOL *file, void *buffer, UINTN capacity, UINTN *size);
static int kernel_path_utf16(const char *source, CHAR16 output[KERNEL_PATH_CHAR16_STORAGE]);
static void console_candidate_result(struct loader_context *context, const char *label, UINTN order, const char *result);
static int block_media_usable(const EFI_BLOCK_IO_MEDIA *media);
static EFI_STATUS open_marker_file(EFI_FILE_PROTOCOL *root, const CHAR16 *path, EFI_FILE_PROTOCOL **file);
static EFI_FILE_PROTOCOL *open_confirmed_trial(EFI_FILE_PROTOCOL *root);
static EFI_STATUS open_volume_marker(EFI_FILE_PROTOCOL *root, enum volume_marker marker, EFI_FILE_PROTOCOL **file);
static EFI_STATUS examine_candidate(struct loader_context *context, EFI_HANDLE handle, size_t order, enum volume_marker marker, const struct zbl_uefi_partition_path *loaded_path, struct zbl_uefi_volume_selection *selection, struct zbl_uefi_partition_path *selected_path);
static EFI_STATUS search_volumes(struct loader_context *context, void *const *handles, size_t count, enum volume_marker marker, const struct zbl_uefi_partition_path *loaded_path, struct zbl_uefi_volume_selection *selection, struct zbl_uefi_partition_path *selected_path);
static EFI_STATUS discover_config_volume(struct loader_context *context, const EFI_LOADED_IMAGE_PROTOCOL *loaded, struct discovered_volume *discovered);
static EFI_STATUS discover_own_volume(struct loader_context *context, const EFI_LOADED_IMAGE_PROTOCOL *loaded, struct discovered_volume *discovered);
static EFI_STATUS publish_volume(struct loader_context *context, const struct zbl_uefi_partition_path *loaded_path, const struct zbl_uefi_partition_path *selected_path, struct zbl_uefi_volume_selection *selection, struct discovered_volume *discovered);
static EFI_STATUS close_discovered_volume(struct discovered_volume *discovered);
static void __attribute__((noreturn)) fail_discovered(struct loader_context *context, struct discovered_volume *discovered, const char *operation, EFI_STATUS status);
static int take_once_configuration(struct loader_context *context, struct discovered_volume *discovered, UINTN *size);
static EFI_STATUS parse_configuration(struct loader_context *context, struct discovered_volume *discovered, enum zbl_uefi_config_file file, const uint8_t *bytes, UINTN size, struct zbl_uefi_kern_config *configuration, unsigned *hold_seconds);
static void hold_screen(struct loader_context *context, unsigned seconds);
static void tell_usual_refused(struct loader_context *context);
static EFI_STATUS stop_without_configuration(struct loader_context *context);
static void tell_choice(struct loader_context *context);
static const struct zbl_config *root_copy_settings(struct loader_context *context, struct discovered_volume *discovered);
static void find_partitions(struct loader_context *context, struct discovered_volume *discovered);
static EFI_STATUS use_chosen_configuration(struct loader_context *context, struct discovered_volume *discovered, struct zbl_uefi_kern_config *configuration);
static EFI_STATUS load_selected_configuration(struct loader_context *context, struct discovered_volume *discovered, struct zbl_uefi_kern_config *configuration);
static EFI_STATUS free_pages(EFI_BOOT_SERVICES *boot, EFI_PHYSICAL_ADDRESS address, UINTN pages);
static EFI_STATUS free_pool(EFI_BOOT_SERVICES *boot, void *pool);
static void release_kernel(struct loader_context *context, EFI_FILE_PROTOCOL *kernel, EFI_PHYSICAL_ADDRESS kernel_address, UINTN kernel_pages, int pages_allocated);
static void __attribute__((noreturn)) fail_boot_allocations(struct loader_context *context, const char *operation, EFI_STATUS status, void *pool, int pool_allocated, EFI_PHYSICAL_ADDRESS low_address, UINTN low_pages, int low_pages_allocated, EFI_PHYSICAL_ADDRESS kernel_address, UINTN kernel_pages);
static int framebuffer_from_gop(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, struct zbl6_framebuffer *framebuffer, struct zbl_uefi_framebuffer_mapping *mapping);
static int token_is(const char *text, size_t length, const char *literal);
static int kernel_placement_parse(const char *text, size_t length, struct kernel_placement_policy *policy);
static int logo_is_firmware(const char *path);
static int show_logo(struct loader_context *context, struct discovered_volume *discovered, const struct zbl_uefi_kern_config *configuration, const struct zbl6_framebuffer *framebuffer);
static EFI_STATUS apply_boot_keys(struct loader_context *context, struct zbl_uefi_kern_config *configuration, unsigned held);
static void notice_boot_keys(struct loader_context *context, const struct zbl_uefi_kern_config *configuration, unsigned held);
static void console_map_entry(struct loader_context *context, const EFI_MEMORY_DESCRIPTOR *descriptor);
static void console_kernel_map(struct loader_context *context, const EFI_MEMORY_DESCRIPTOR *map, UINTN map_size, UINTN descriptor_size);
static EFI_STATUS allocate_kernel_at(EFI_BOOT_SERVICES *boot, EFI_PHYSICAL_ADDRESS wanted, UINTN pages);
static EFI_STATUS place_kernel_at(struct loader_context *context, struct zbl_elf64_plan *plan, EFI_PHYSICAL_ADDRESS wanted, UINTN pages);
static EFI_STATUS place_kernel(struct loader_context *context, struct zbl_elf64_plan *plan, const struct kernel_placement_policy *policy, EFI_PHYSICAL_ADDRESS *address, UINTN pages);
static void give_runtime_addresses(const EFI_SYSTEM_TABLE *system, const uint8_t *map, UINTN map_size, UINTN descriptor_size, UINT32 descriptor_version, uint64_t low_base, struct zbl6_handoff_v8_uefi *handoff, struct zbl_page_pool *pool, const struct zbl6_framebuffer *marks, int runtime_off);
static void report_runtime_plan(struct loader_context *context, const uint8_t *map, UINTN map_size, UINTN descriptor_size);
static void build_bootstrap(struct loader_context *context, uint64_t low_base, const struct zbl_elf64_plan *plan, const struct zbl6_framebuffer *framebuffer, const struct zbl_uefi_framebuffer_mapping *framebuffer_mapping, uint32_t boot_volume_serial, uint8_t partition_scheme, const struct kern_boot_parameter_record *parameters, const struct kern_boot_provenance *provenance);
static int root_block_read(void *device_context, uint64_t block, uint32_t count, void *buffer);
static void close_root_volume(void);
static EFI_STATUS open_root_volume(struct loader_context *context, struct discovered_volume *discovered, struct loader_failure *failure);
static EFI_STATUS boot_file_open(struct loader_context *context, struct discovered_volume *discovered, const char *path, int on_root, struct boot_file *file, struct loader_failure *failure);
static EFI_STATUS boot_file_read(struct boot_file *file, UINT64 position, void *buffer, UINTN size);
static EFI_STATUS load_kernel(struct loader_context *context, struct discovered_volume *discovered, const struct zbl_uefi_kern_config *configuration, struct zbl_elf64_plan *plan, EFI_PHYSICAL_ADDRESS *kernel_address, UINTN *kernel_pages, struct loader_failure *failure);

/*
 * Loads the configured kernel and enters it.
 *
 * A failure to find or read a configuration or a kernel is put on the failure
 * screen, where another start can be chosen; on a machine that cannot show it,
 * and on any other failure before ExitBootServices, the reason is told on the
 * console and the machine stops.  The function does not return to the
 * firmware once the loader's own volume has been taken.
 */
EFI_STATUS EFIAPI
efi_main(
	EFI_HANDLE image,
	EFI_SYSTEM_TABLE *system)
{
	static struct discovered_volume discovered;
	static struct zbl_uefi_kern_config configuration;
	struct loader_context context;
	EFI_LOADED_IMAGE_PROTOCOL *loaded;
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop;
	EFI_BOOT_SERVICES *boot;
	EFI_STATUS status;
	EFI_STATUS reported;
	struct zbl_elf64_plan plan;
	EFI_PHYSICAL_ADDRESS kernel_address;
	EFI_PHYSICAL_ADDRESS low_address;
	UINTN kernel_pages;
	UINTN map_size;
	UINTN map_capacity;
	UINTN map_key;
	UINTN descriptor_size;
	UINT32 descriptor_version;
	EFI_MEMORY_DESCRIPTOR *map;
	struct zbl6_handoff_v8_uefi *handoff;
	struct zbl6_handoff_v3 *handoff_common;
	struct zbl6_framebuffer framebuffer;
	struct zbl_uefi_framebuffer_mapping framebuffer_mapping;
	const struct zbl6_framebuffer *handed_framebuffer;
	const struct zbl_uefi_framebuffer_mapping *handed_mapping;
	struct zbl6_memory_range_v6 *ranges;
	struct zbl6_boot_allocation *allocations;
	transition_fn enter;
	uint64_t entry_offset;
	uint64_t cr4;
	uint32_t range_count;
	enum zbl_memory_result map_result;
	int low_pages_allocated;
	int map_allocated;
	int quiet_boot;
	int runtime_off;
	struct zbl_page_pool table_pool;
	EFI_PHYSICAL_ADDRESS pool_address;
	const struct zbl6_framebuffer *marks;
	int usable;
	int framebuffer_present;
	unsigned attempt;
	enum start_failure kind;
	struct loader_failure failure;

	/* Nothing has been allocated yet. */
	map = 0;
	low_pages_allocated = 0;
	map_allocated = 0;
	quiet_boot = 0;
	runtime_off = 0;
	table_pool.base = 0;
	table_pool.pages = 0;
	table_pool.used = 0;

	/* Refuses a system table without boot services. */
	if (system == 0 || system->BootServices == 0)
		return EFI_INVALID_PARAMETER;

	/* Starts the loader's context with the progress text kept back. */
	context.image = image;
	context.system = system;
	context.boot = system->BootServices;
	context.quiet_console = 1;
	context.console_screen = 0;
	context.serial_count = 0U;
	context.screen_used = 0;
	context.text_kept = 0;
	context.text_record = 0;
	context.wait_ms = ZBL_CONFIG_WAIT_DEFAULT_MS;
	context.runtime_pool = 0;
	context.runtime_pool_pages = 0;
	context.asked = ZBL_UEFI_START_TIME;
	context.notices[0] = 0;
	context.notices[1] = 0;
	context.notice_seconds = 0U;
	context.once_notice[0] = 0;
	context.partitions_found = 0;
	context.root_copy_sought = 0;
	context.root_copy_found = 0;
	context.menu_ready = 0;
	context.first_shown = 0;
	context.once_used = 0;
	context.once_failed = 0;
	context.save_asked = 0;
	context.leave_returns = 0;
	tried_known = 0;
	boot = context.boot;
	console_ascii(&context, "loader: starting the UEFI loader\n");

	/*
	 * Asks the firmware for the boot keys as early as possible and reads
	 * what is queued already, keeping that Control-C was among it.
	 */
	zbl_uefi_boot_keys_open(&context.keys, system);
	zbl_uefi_menu_keys_open(&context.menu_keys, &context.keys, system);
	context.command_line_early = (read_typed_keys(&context) & TYPED_CONTROL_C) != 0U;

	/*
	 * A warm reset can leave the mark of a trial boot behind; this boot
	 * sets none, so it is removed.  A firmware that refuses is ignored.
	 */
	(void)zbl_uefi_try_variable_clear(system);

	/* No framebuffer is known until a GOP with a usable mode is found. */
	byte_zero(&framebuffer, sizeof(framebuffer));
	byte_zero(&framebuffer_mapping, sizeof(framebuffer_mapping));
	framebuffer_present = 0;

	/*
	 * Finds the GOP whose framebuffer the kernel receives.  A firmware
	 * that drives no display, as on a machine without a monitor, may have
	 * none: the boot then goes on without a framebuffer.
	 */
	status = boot->LocateProtocol(&EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID, 0, (void **)&gop);
	if (EFI_ERROR(status)) {
		console_status(&context, "loader: Locate GOP", status);
		gop = 0;
	}

	/* A GOP whose framebuffer the kernel cannot use is left alone, as if there were none. */
	if (gop != 0) {
		usable = framebuffer_from_gop(gop, &framebuffer, &framebuffer_mapping);
		if (usable) {
			framebuffer_present = 1;
		} else {
			console_ascii(&context, "loader: the GOP is unusable\n");
			gop = 0;
		}
	}

	/* Without a screen the text flows from here; the boot goes on with no video mode or logo. */
	if (!framebuffer_present) {
		console_flush(&context);
		console_ascii(&context, "loader: no GOP; booting without a framebuffer\n");
	}

	/* Finds the loader's own image and the device it was loaded from. */
	status = boot->HandleProtocol(image, &EFI_LOADED_IMAGE_PROTOCOL_GUID, (void **)&loaded);
	if (EFI_ERROR(status))
		fail_status(&context, "LoadedImage", status);

	/* Stops on an image without a device. */
	if (loaded == 0 || loaded->DeviceHandle == 0)
		fail_status(&context, "Validate LoadedImage", EFI_INVALID_PARAMETER);

	/* The configuration comes from zedbsd.cfg, never from the load options. */
	if (loaded->LoadOptionsSize != 0U)
		console_ascii(&context, "loader: LoadOptions are ignored\n");

	/*
	 * Finds the volume on the boot disk that holds the configuration.  A
	 * disk with none leaves the loader's own volume, for the failure screen
	 * to start from.
	 */
	status = discover_config_volume(&context, loaded, &discovered);
	if (status == EFI_NOT_FOUND) {
		reported = discover_own_volume(&context, loaded, &discovered);
		if (!EFI_ERROR(reported))
			status = EFI_SUCCESS;
	}

	/* A disk with no volume to take stops the boot. */
	if (EFI_ERROR(status))
		fail_status(&context, "Discover zedbsd.cfg", status);

	/*
	 * Reads the volume's configurations and parses the chosen one.  Files
	 * that were never read, because the volume's marker could not be closed,
	 * count as unreadable.
	 */
	kind = START_OK;
	boot_settings.files.zedbsd = ZBL_BOOT_FILE_UNREADABLE;
	status = load_selected_configuration(&context, &discovered, &configuration);
	if (EFI_ERROR(status)) {
		kind = configuration_failure();

		/* A machine that cannot show the failure screen stops with these words. */
		if (discovered.unmarked)
			failure_set(&failure, "Discover zedbsd.cfg", EFI_NOT_FOUND);
		else
			failure_set(&failure, "Load zedbsd.cfg", status);
	}

	/* Takes the start to a kernel in its home. */
	start_kernel(&context,
		     &discovered,
		     &configuration,
		     kind,
		     &failure,
		     gop,
		     &framebuffer,
		     &framebuffer_mapping,
		     framebuffer_present,
		     &plan,
		     &kernel_address,
		     &kernel_pages);

	/*
	 * A quiet boot (kmsg=quiet) draws no progress blocks.  Neither does a
	 * boot without a framebuffer, which has nowhere to draw them.
	 */
	quiet_boot = zbl_parameter_present(configuration.parameter_record.text,
					   configuration.parameter_record.length,
					   "kmsg=quiet");
	if (!framebuffer_present)
		quiet_boot = 1;

	/* uefi-runtime=off keeps the firmware's runtime services where they are: nothing of the move runs. */
	runtime_off = zbl_parameter_present(configuration.parameter_record.text,
					    configuration.parameter_record.length,
					    "uefi-runtime=off");

	/* Closes the volume; nothing more is read from it. */
	status = close_discovered_volume(&discovered);
	if (EFI_ERROR(status)) {
		release_kernel(&context, 0, kernel_address, kernel_pages, 1);
		fail_status(&context, "Close kernel volume", status);
	}

	console_ascii(&context, "loader: the kernel is an ELF image\n");

	/* Allocates the low block for the bootstrap page tables, the handoff and the transition. */
	low_address = LOW_BLOCK_MAX;
	status = boot->AllocatePages(AllocateMaxAddress, EfiLoaderData, LOW_BLOCK_PAGES, &low_address);
	if (EFI_ERROR(status) ||
	    low_address < 0x00010000ULL ||
	    low_address + LOW_BLOCK_PAGES * PAGE_SIZE > 0x00200000ULL) {
		/* Reports the firmware's error, or a block outside the window the transition needs. */
		reported = EFI_LOAD_ERROR;
		if (EFI_ERROR(status))
			reported = status;

		fail_boot_allocations(&context,
				      "Allocate bootstrap",
				      reported,
				      0,
				      0,
				      low_address,
				      LOW_BLOCK_PAGES,
				      !EFI_ERROR(status),
				      kernel_address,
				      kernel_pages);
	}

	/* Hands the framebuffer to the bootstrap only when there is one. */
	handed_framebuffer = 0;
	handed_mapping = 0;
	if (framebuffer_present) {
		handed_framebuffer = &framebuffer;
		handed_mapping = &framebuffer_mapping;
	}

	/* Builds the bootstrap page tables and the handoff in the low block. */
	low_pages_allocated = 1;
	build_bootstrap(&context,
			low_address,
			&plan,
			handed_framebuffer,
			handed_mapping,
			discovered.fat.volume_serial,
			(uint8_t)discovered.path.style,
			&configuration.parameter_record,
			&discovered.provenance);

	/* Finds the handoff and the memory ranges in the low block. */
	handoff = (void *)(uintptr_t)(low_address + HANDOFF_OFFSET);
	handoff_common = &handoff->prefix.common.common;
	ranges = (void *)(uintptr_t)(low_address + MEMORY_RANGES_OFFSET);

	/* Stops on a firmware without an ACPI RSDP, which the kernel needs. */
	handoff_common->rsdp = find_acpi_rsdp(system);
	if (handoff_common->rsdp == 0) {
		fail_boot_allocations(&context,
				      "Locate ACPI RSDP",
				      EFI_NOT_FOUND,
				      0,
				      0,
				      low_address,
				      LOW_BLOCK_PAGES,
				      low_pages_allocated,
				      kernel_address,
				      kernel_pages);
	}

	/* Marks the RSDP in the handoff and reports the addresses the kernel will see. */
	handoff_common->flags |= ZBL6_HANDOFF_FLAG_ACPI_RSDP;
	console_hex64(&context, "loader: ACPI RSDP at ", handoff_common->rsdp);
	console_hex64(&context, "loader: GOP framebuffer at ", framebuffer.physical_base);
	console_hex64(&context, "loader: low memory at ", low_address);

	/* Reports CR4 as the firmware left it. */
	__asm__ volatile("movq %%cr4,%0" : "=r"(cr4));
	console_hex64(&context, "loader: CR4 is ", cr4);

	/*
	 * Takes the pages of the temporary page table SetVirtualAddressMap
	 * runs on, below 4 GiB so the firmware's identity map reaches them.
	 * Failing to get them does not stop the boot: the runtime services
	 * stay where they are.  It happens before the memory map is sized,
	 * because the allocation changes the map.
	 */
	if (!runtime_off) {
		pool_address = 0xffffffffULL;
		status = boot->AllocatePages(AllocateMaxAddress,
					     EfiLoaderData,
					     ZBL_UEFI_RUNTIME_PAGES_MAX,
					     &pool_address);
		if (!EFI_ERROR(status)) {
			context.runtime_pool = pool_address;
			context.runtime_pool_pages = ZBL_UEFI_RUNTIME_PAGES_MAX;
			table_pool.base = (uint8_t *)(uintptr_t)pool_address;
			table_pool.pages = ZBL_UEFI_RUNTIME_PAGES_MAX;
			table_pool.used = 0;
		}
	}

	/* Asks the firmware for the size of its memory map. */
	map_size = 0;
	status = boot->GetMemoryMap(&map_size, 0, &map_key, &descriptor_size, &descriptor_version);
	if (status != EFI_BUFFER_TOO_SMALL || descriptor_size == 0) {
		fail_boot_allocations(&context,
				      "Size memory map",
				      status,
				      0,
				      0,
				      low_address,
				      LOW_BLOCK_PAGES,
				      low_pages_allocated,
				      kernel_address,
				      kernel_pages);
	}

	/* Stops on a map size whose buffer, with room to grow, does not fit. */
	if (descriptor_size > (UINTPTR_MAX - PAGE_SIZE * 4U) / 64U ||
	    map_size > UINTPTR_MAX - descriptor_size * 64U - PAGE_SIZE * 4U) {
		fail_boot_allocations(&context,
				      "Bound memory map",
				      EFI_BAD_BUFFER_SIZE,
				      0,
				      0,
				      low_address,
				      LOW_BLOCK_PAGES,
				      low_pages_allocated,
				      kernel_address,
				      kernel_pages);
	}

	/* Allocates the map buffer with room for the descriptors the allocation itself adds. */
	map_capacity = map_size + descriptor_size * 64U + PAGE_SIZE * 4U;
	status = boot->AllocatePool(EfiLoaderData, map_capacity, (void **)&map);
	if (EFI_ERROR(status)) {
		fail_boot_allocations(&context,
				      "Allocate memory map",
				      status,
				      0,
				      0,
				      low_address,
				      LOW_BLOCK_PAGES,
				      low_pages_allocated,
				      kernel_address,
				      kernel_pages);
	}

	/* Describes the kernel image, which the kernel keeps. */
	map_allocated = 1;
	allocations = (void *)(uintptr_t)(low_address + BOOT_ALLOCATIONS_OFFSET);
	allocations[0].base = plan.physical_start;
	allocations[0].size = (plan.physical_end + PAGE_SIZE - 1U) / PAGE_SIZE * PAGE_SIZE - plan.physical_start;
	allocations[0].owner = ZBL6_BOOT_OWNER_KERNEL;
	allocations[0].lifetime = ZBL6_BOOT_KEEP;

	/* Describes the low block, which the kernel may reuse after init. */
	allocations[1].base = low_address;
	allocations[1].size = LOW_BLOCK_PAGES * PAGE_SIZE;
	allocations[1].owner = ZBL6_BOOT_OWNER_BOOTSTRAP;
	allocations[1].lifetime = ZBL6_BOOT_AFTER_INIT;

	/* Stops on a loader image whose page-rounded extent does not fit. */
	allocations[2].base = (uintptr_t)loaded->ImageBase & ~(uint64_t)(PAGE_SIZE - 1U);
	if ((uintptr_t)loaded->ImageBase > UINT64_MAX - (PAGE_SIZE - 1U) ||
	    loaded->ImageSize > UINT64_MAX - (uintptr_t)loaded->ImageBase - (PAGE_SIZE - 1U)) {
		fail_boot_allocations(&context,
				      "Loaded image extent",
				      EFI_LOAD_ERROR,
				      map,
				      map_allocated,
				      low_address,
				      LOW_BLOCK_PAGES,
				      low_pages_allocated,
				      kernel_address,
				      kernel_pages);
	}

	/* Describes the loader image, which the kernel may reuse after init. */
	allocations[2].size = ((uintptr_t)loaded->ImageBase + loaded->ImageSize + PAGE_SIZE - 1U) / PAGE_SIZE * PAGE_SIZE - allocations[2].base;
	allocations[2].owner = ZBL6_BOOT_OWNER_LOADER;
	allocations[2].lifetime = ZBL6_BOOT_AFTER_INIT;

	/* Stops on a map buffer whose page-rounded extent does not fit. */
	allocations[3].base = (uintptr_t)map & ~(uint64_t)(PAGE_SIZE - 1U);
	if ((uintptr_t)map > UINT64_MAX - (PAGE_SIZE - 1U) ||
	    map_capacity > UINT64_MAX - (uintptr_t)map - (PAGE_SIZE - 1U)) {
		fail_boot_allocations(&context,
				      "Map buffer extent",
				      EFI_LOAD_ERROR,
				      map,
				      map_allocated,
				      low_address,
				      LOW_BLOCK_PAGES,
				      low_pages_allocated,
				      kernel_address,
				      kernel_pages);
	}

	/* Describes the map buffer, which the kernel may reuse after init. */
	allocations[3].size = ((uintptr_t)map + map_capacity + PAGE_SIZE - 1U) / PAGE_SIZE * PAGE_SIZE - allocations[3].base;
	allocations[3].owner = ZBL6_BOOT_OWNER_MEMORY_MAP;
	allocations[3].lifetime = ZBL6_BOOT_AFTER_INIT;

	/* Fills the memory envelope of the handoff; the range count follows the final map. */
	handoff->memory.source = ZBL6_MEMORY_SOURCE_UEFI;
	handoff->memory.flags = ZBL6_MEMORY_MAP_COMPLETE;
	handoff->memory.range_entry_size = sizeof(*ranges);
	handoff->memory.ranges = handoff_common->memory_ranges;
	handoff->memory.allocation_count = 4;
	handoff->memory.allocation_entry_size = sizeof(*allocations);
	handoff->memory.allocations = low_address + BOOT_ALLOCATIONS_OFFSET;
	handoff->memory.bootstrap_cr3 = handoff_common->bootstrap_cr3;
	handoff->memory.kernel_phys_start = plan.physical_start;
	handoff->memory.kernel_phys_end = plan.physical_end;

	/*
	 * Validate a non-final snapshot while console and failure reporting are
	 * still available.  The final snapshot is normalized only after boot
	 * services have exited so its map key is consumed immediately.
	 */
	map_size = map_capacity;
	status = boot->GetMemoryMap(&map_size, map, &map_key, &descriptor_size, &descriptor_version);
	if (EFI_ERROR(status)) {
		fail_boot_allocations(&context,
				      "Preflight memory map",
				      status,
				      map,
				      map_allocated,
				      low_address,
				      LOW_BLOCK_PAGES,
				      low_pages_allocated,
				      kernel_address,
				      kernel_pages);
	}

	/* Stops on a map the normalizer refuses, while the refusal can still be shown. */
	map_result = zbl_uefi_normalize_memory_map_v6(map, map_size, descriptor_size, ranges, MAX_MEMORY_RANGES, &range_count);
	if (map_result != ZBL_MEMORY_OK) {
		console_ascii(&context, "UEFI map rejected: ");
		console_hex64(&context, "code ", map_result);
		console_ascii(&context, "\n");
		fail_boot_allocations(&context,
				      "Normalize memory map",
				      EFI_LOAD_ERROR,
				      map,
				      map_allocated,
				      low_address,
				      LOW_BLOCK_PAGES,
				      low_pages_allocated,
				      kernel_address,
				      kernel_pages);
	}

	/* Says now when the firmware's runtime ranges will not fit the kernel's window. */
	report_runtime_plan(&context, (const uint8_t *)map, map_size, descriptor_size);

	/* Reports the map and the meaning of the progress blocks. */
	console_hex64(&context, "loader: memory map size ", map_size);
	console_hex64(&context, "loader: descriptor size ", descriptor_size);
	console_hex64(&context, "loader: descriptor version ", descriptor_version);
	console_hex64(&context, "loader: memory ranges ", range_count);
	console_ascii(&context, "loader: stage marks 1=EBS 2=MAP 3=CR3 4=KERN\n");
	console_ascii(&context, "loader: ready to start the kernel\n");

	/* Records the booted kernel path in volatile UEFI variable ZedbsdBootKernel. */
	if (system->RuntimeServices != 0 && system->RuntimeServices->SetVariable != 0) {
		static const EFI_GUID zedbsd_boot_guid = {
			0x7a656442U, 0x5344U, 0x4b65U,
			{ 0x72U, 0x6eU, 0x65U, 0x6cU, 0x30U, 0x31U, 0x00U, 0x01U }
		};
		static CHAR16 var_name[] = {
			'Z', 'e', 'd', 'b', 's', 'd', 'B', 'o', 'o', 't',
			'K', 'e', 'r', 'n', 'e', 'l', 0
		};
		UINTN klen = 0U;

		while (configuration.kernel_path[klen] != '\0')
			klen++;
		(void)system->RuntimeServices->SetVariable(
		    var_name,
		    &zedbsd_boot_guid,
		    EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
		    klen,
		    configuration.kernel_path);
	}

	/* Leaves the text screen's characters for the kernel; nothing more is drawn as text. */
	text_screen_record(&context, low_address, handed_framebuffer);

	/* Takes the final map and exits boot services, retrying when the map changed in between. */
	for (attempt = 0; attempt < 3U; attempt++) {
		/* Takes the map whose key ExitBootServices consumes. */
		map_size = map_capacity;
		status = boot->GetMemoryMap(&map_size, map, &map_key, &descriptor_size, &descriptor_version);
		if (EFI_ERROR(status)) {
			fail_boot_allocations(&context,
					      "Final memory map",
					      status,
					      map,
					      map_allocated,
					      low_address,
					      LOW_BLOCK_PAGES,
					      low_pages_allocated,
					      kernel_address,
					      kernel_pages);
		}

		/* Exits boot services; a stale key is retried. */
		status = boot->ExitBootServices(image, map_key);
		if (status == EFI_SUCCESS)
			break;

		/* Any failure other than a stale key stops the boot. */
		if (status != EFI_INVALID_PARAMETER) {
			fail_boot_allocations(&context,
					      "ExitBootServices",
					      status,
					      map,
					      map_allocated,
					      low_address,
					      LOW_BLOCK_PAGES,
					      low_pages_allocated,
					      kernel_address,
					      kernel_pages);
		}
	}

	/* Stops when every retry found the map changed. */
	if (status != EFI_SUCCESS) {
		fail_boot_allocations(&context,
				      "ExitBootServices retries",
				      status,
				      map,
				      map_allocated,
				      low_address,
				      LOW_BLOCK_PAGES,
				      low_pages_allocated,
				      kernel_address,
				      kernel_pages);
	}

	/* Draws the first progress block, not on a quiet boot's logo. */
	if (!quiet_boot)
		framebuffer_stage(&framebuffer, 1U);

	/* Normalizes the final map; a refusal now can only be shown in the progress panel. */
	map_result = zbl_uefi_normalize_memory_map_v6(map, map_size, descriptor_size, ranges, MAX_MEMORY_RANGES, &range_count);
	if (map_result != ZBL_MEMORY_OK) {
		/* Only a boot with a framebuffer has a panel to show the refusal in. */
		if (framebuffer_present)
			framebuffer_map_error(&framebuffer, map_result);

		halt();
	}

	/* Draws the second progress block, not on a quiet boot's logo. */
	if (!quiet_boot)
		framebuffer_stage(&framebuffer, 2U);

	/* Publishes the final range count. */
	handoff_common->memory_range_count = range_count;
	handoff->memory.range_count = range_count;

	/* Moves the firmware's runtime services into the kernel's runtime window, when they fit. */
	marks = 0;
	if (!quiet_boot)
		marks = &framebuffer;
	give_runtime_addresses(system,
			       (const uint8_t *)map,
			       map_size,
			       descriptor_size,
			       descriptor_version,
			       low_address,
			       handoff,
			       &table_pool,
			       marks,
			       runtime_off);

	/* Chooses the transition: a quiet boot enters past the third progress block. */
	entry_offset = LOW_TRAMPOLINE_OFFSET;
	if (quiet_boot)
		entry_offset += (uint64_t)(zbl_transition_quiet - zbl_transition_start);

	/* Enters the kernel through the copied transition; it does not return. */
	enter = (transition_fn)(uintptr_t)(low_address + entry_offset);
	enter(handoff_common->bootstrap_cr3, low_address + TRANSITION_STACK_TOP, low_address + HANDOFF_OFFSET, plan.entry);
}

/*
 * Reads the keys typed so far, gathering the modifiers held.  Reports
 * TYPED_ANY when there was a key and TYPED_CONTROL_C when Control-C was among
 * them.  A modifier held alone is no key, and nor is the tap of Space with one
 * that only carries it.
 */
static unsigned
read_typed_keys(
	struct loader_context *context)
{
	struct zbl_menu_key key;
	unsigned typed;
	unsigned count;
	int interrupted;
	int got;
	int tap;

	/* Empties the queue, a bounded number of keys at most. */
	typed = 0U;
	for (count = 0U; count < TYPED_KEYS_MAX; count++) {
		got = zbl_uefi_menu_keys_read(&context->menu_keys, &key);
		if (!got)
			break;

		tap = zbl_uefi_menu_key_boot_tap(&key);
		if (tap)
			continue;

		typed |= TYPED_ANY;
		interrupted = zbl_uefi_menu_key_control_c(&key);
		if (interrupted)
			typed |= TYPED_CONTROL_C;
	}

	/* Reports what was typed. */
	return typed;
}

/*
 * Sets the display mode the configuration asks for and takes its
 * framebuffer; gop is 0 on a machine without a usable screen.  Returns the
 * error of a mode the screen does not have, which is left as it was.
 *
 * When there is no video=, a boot wishes for the monitor's own size from its
 * EDID, and, when the firmware has no EDID or no mode that fits, a boot with
 * a logo file (logo=PATH) for the GOP's 1920x1080, the boot splash's size.
 * logo=firmware asks for no size, as changing the mode would clear the
 * firmware's picture.  A boot with Ctrl held chooses the same way: the boot
 * keys have only rewritten the parameters this reads (they drop logo=).
 */
static EFI_STATUS
prepare_screen(
	struct loader_context *context,
	struct discovered_volume *discovered,
	const struct zbl_uefi_kern_config *configuration,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	struct zbl6_framebuffer *framebuffer,
	struct zbl_uefi_framebuffer_mapping *mapping)
{
	char logo_path[ZBL_LOGO_PATH_MAX + 1U];
	EFI_STATUS status;
	UINT32 wish_width;
	UINT32 wish_height;
	UINT32 monitor_width;
	UINT32 monitor_height;
	int monitor_known;
	int logo_named;
	int firmware_logo;
	int gop_vertical;
	int usable;
	UINT32 mode_before;

	logo_named = zbl_logo_path(configuration->parameter_record.text,
				   configuration->parameter_record.length,
				   logo_path,
				   sizeof(logo_path));

	/* A logo file is what asks for the splash's size. */
	firmware_logo = 0;
	if (logo_named > 0)
		firmware_logo = logo_is_firmware(logo_path);

	/* Chooses the mode to wish for when video= names none. */
	monitor_width = 0U;
	monitor_height = 0U;
	if (logo_named > 0 && !firmware_logo) {
		gop_vertical = (gop != 0 && gop->Mode != 0 && gop->Mode->Info != 0 &&
				gop->Mode->Info->VerticalResolution > gop->Mode->Info->HorizontalResolution);
		if (gop_vertical) {
			wish_width = 1080U;
			wish_height = 1920U;
		} else {
			/* The splash fills the screen at its own size. */
			wish_width = SPLASH_MODE_WIDTH;
			wish_height = SPLASH_MODE_HEIGHT;
		}
	} else {
		/* The current mode stays. */
		wish_width = 0U;
		wish_height = 0U;
	}

	/* A machine without a screen has no mode to set; video= is ignored there. */
	if (gop == 0)
		return EFI_SUCCESS;

	/* The monitor's EDID names the size that suits it best. */
	monitor_known = zbl_uefi_video_monitor_size(context->boot, gop, &monitor_width, &monitor_height);
	if (!monitor_known) {
		monitor_width = 0U;
		monitor_height = 0U;
	}

	/*
	 * Sets the mode video= names, else the monitor's, else the wished one
	 * when the firmware has it.
	 */
	mode_before = 0U;
	if (gop->Mode != 0)
		mode_before = gop->Mode->Mode;
	status = zbl_uefi_video_select(context->boot,
				       gop,
				       configuration->parameter_record.text,
				       configuration->parameter_record.length,
				       monitor_width,
				       monitor_height,
				       wish_width,
				       wish_height);

	/* Another mode clears the display, the text screen with it. */
	if (gop->Mode != 0 && gop->Mode->Mode != mode_before)
		zbl_uefi_text_view_forget();
	if (EFI_ERROR(status))
		return status;

	/* SetMode can replace the framebuffer base, size, stride, and pixel format. */
	usable = framebuffer_from_gop(gop, framebuffer, mapping);
	if (!usable)
		fail_discovered(context, discovered, "Validate selected GOP", EFI_UNSUPPORTED);

	/* Succeeded: the mode is set and its framebuffer taken. */
	return EFI_SUCCESS;
}

/*
 * Shows the first screen, waits as menu.wait= asks and takes the boot keys seen
 * by the end; returns them.  context->asked says whether the time ran out or a
 * key asked for the command line.
 *
 * A boot key that appears meanwhile rewrites the configuration as parsed, so
 * the result is the same as if it had been held from the start.  The key that
 * asks for the command line brings no boot key of its own.  A boot on a screen
 * that cannot show the boot menu only goes on.
 */
static unsigned
first_screen(
	struct loader_context *context,
	struct discovered_volume *discovered,
	struct zbl_uefi_kern_config *configuration,
	const struct zbl_uefi_kern_config *unchanged,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	struct zbl6_framebuffer *framebuffer,
	struct zbl_uefi_framebuffer_mapping *mapping,
	unsigned held,
	int command_line_typed)
{
	enum zbl_uefi_start_end asked;
	EFI_STATUS status;
	unsigned now;
	int usable;

	/* Shows the screen and waits, as far as this boot does. */
	asked = first_screen_wait(context, discovered, configuration, unchanged, gop, command_line_typed);

	/* Takes the keys left and the modifiers held at the end. */
	(void)read_typed_keys(context);
	now = context->keys.held;

	/* The command line needs a screen and Stall. */
	usable = zbl_uefi_screen_usable(gop);
	if (!usable || context->boot->Stall == 0)
		asked = ZBL_UEFI_START_TIME;
	context->asked = asked;
	if (asked == ZBL_UEFI_START_KEY)
		now = held;

	/* Applies every modifier seen to the configuration as it was parsed. */
	if (now != held) {
		byte_copy(configuration, unchanged, sizeof(*configuration));
		status = apply_boot_keys(context, configuration, now);
		if (status != EFI_SUCCESS)
			fail_discovered(context, discovered, "Override parameters", status);

		/*
		 * A Ctrl that came late, or one taken back, chooses the mode
		 * again, as it changes whether a logo names the size.
		 */
		if (((now ^ held) & ZBL_BOOT_OVERRIDE_KMSG) != 0U) {
			status = prepare_screen(context, discovered, configuration, gop, framebuffer, mapping);
			if (EFI_ERROR(status))
				fail_discovered(context, discovered, "Select configured video mode", status);
		}
	}

	/* The first screen, and the rows the command line starts with, say what happens next. */
	first_screen_finish(context, discovered, configuration, unchanged, gop);

	/* Reports the modifiers the boot goes on with. */
	return now;
}

/*
 * Shows the first screen and waits, as long as menu.wait= or a notice asks
 * for; a key typed during the wait asks for the command line.
 *
 * A key typed before the screen is drawn whole counts for nothing, as it may
 * be left from the firmware's own menu.  With a wait of 0 seconds the screen
 * is shown and nothing is waited for, but logo=firmware keeps the firmware's
 * picture, and only there does a Control-C typed already open the command
 * line.  A screen that cannot show it holds a notice for its time.
 */
static enum zbl_uefi_start_end
first_screen_wait(
	struct loader_context *context,
	struct discovered_volume *discovered,
	const struct zbl_uefi_kern_config *configuration,
	const struct zbl_uefi_kern_config *unchanged,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	int command_line_typed)
{
	struct zbl_uefi_text_view view;
	struct zbl_uefi_wait wait;
	struct loader_failure failure;
	enum zbl_uefi_start_end asked;
	char logo_path[ZBL_LOGO_PATH_MAX + 1U];
	unsigned wait_ms;
	unsigned typed;
	int usable;
	int shown;
	int named;
	int kept;
	int cursor;

	/* A screen that cannot show it, or a firmware that cannot wait. */
	usable = zbl_uefi_screen_usable(gop);
	if (!usable || context->boot->Stall == 0) {
		if (context->notice_seconds != 0U)
			hold_screen(context, context->notice_seconds);
		return ZBL_UEFI_START_TIME;
	}

	/* The configuration's wait, or a notice's when that is longer. */
	wait_ms = context->wait_ms;
	if (context->notice_seconds * 1000U > wait_ms)
		wait_ms = context->notice_seconds * 1000U;
	if (wait_ms == 0U) {
		/* Control-C typed while the loader ran needs no screen. */
		if (command_line_typed)
			return ZBL_UEFI_START_KEY;

		/* The firmware's picture is not drawn over. */
		kept = 0;
		named = zbl_logo_path(configuration->parameter_record.text,
				      configuration->parameter_record.length,
				      logo_path,
				      sizeof(logo_path));
		if (named > 0)
			kept = logo_is_firmware(logo_path);
		if (kept)
			return ZBL_UEFI_START_TIME;
	}

	/* The banner first, as reading the root partition may take a while; without the storage nothing is drawn. */
	shown = zbl_uefi_text_view_open(&view, context->boot, gop);
	if (shown) {
		context->screen_used = 1;
		zbl_uefi_facts_read(context->system, &first_facts);
		first_screen_rows(context, discovered, configuration, unchanged, view.layout.columns, 0);
		first_screen_draw(&view, 0U, first_rows.count, ZBL_TEXT_NO_CURSOR);

		/* The root's number is what names the device; what keeps it shut is told when the kernel is read. */
		if (discovered->root_files.kernel_on_root)
			(void)open_root_volume(context, discovered, &failure);
		zbl_uefi_facts_ethernet(context->boot, &first_facts);
		first_screen_rows(context, discovered, configuration, unchanged, view.layout.columns, 1);

		/* The cursor waits after the line of what is started; with nothing to wait for there is none. */
		cursor = ZBL_TEXT_NO_CURSOR;
		if (wait_ms != 0U)
			cursor = (int)first_rows.count - 1;
		first_screen_draw(&view, ZBL_START_BANNER, first_rows.count, cursor);
		zbl_uefi_text_view_close(&view);
		context->first_shown = 1;
	}
	if (wait_ms == 0U)
		return ZBL_UEFI_START_TIME;

	/* Drops every key typed before the screen was drawn whole. */
	(void)read_typed_keys(context);

	/* A key in the wait, one typed at its end included, asks for the command line. */
	zbl_uefi_wait_open(&wait, context->boot, &context->menu_keys);
	asked = zbl_uefi_start_wait(&wait, wait_ms);
	typed = read_typed_keys(context);
	if (typed != 0U)
		asked = ZBL_UEFI_START_KEY;

	/* Reports how the wait ended. */
	return asked;
}

/*
 * Words the first screen's rows again for the screen and the configuration as
 * they are now, and adds what happens next: an empty row before the command
 * line's prompt, or the line that says the start, which is drawn where the
 * first screen is on the display.
 */
static void
first_screen_finish(
	struct loader_context *context,
	const struct discovered_volume *discovered,
	const struct zbl_uefi_kern_config *configuration,
	const struct zbl_uefi_kern_config *unchanged,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop)
{
	const struct zbl_uefi_text_screen *screen;
	const struct zbl_uefi_kern_config *usual;
	struct zbl_uefi_text_view view;
	struct zbl_text_layout layout;
	char line[ZBL_TEXT_COLUMNS + 1U];
	unsigned before;
	unsigned end;
	int parsed;
	int opened;

	/* Rows that were never drawn are worded when the command line is made. */
	if (!context->first_shown)
		return;

	before = first_rows.count;
	zbl_text_layout_make(&layout, gop->Mode->Info->HorizontalResolution, gop->Mode->Info->VerticalResolution);
	first_screen_rows(context, discovered, configuration, unchanged, layout.columns, 1);

	/* The command line draws the rows itself, its prompt under an empty row. */
	if (context->asked == ZBL_UEFI_START_KEY) {
		zbl_start_screen_add(&first_rows, "", layout.columns);
		return;
	}

	/* The line that says what the start is, as the command line would be told it. */
	parsed = usual_parse(context, discovered, &usual_configuration);
	usual = parsed ? &usual_configuration : unchanged;
	zbl_start_evaluating_line(line,
				  sizeof(line),
				  configuration->kernel_path,
				  configuration->parameter_record.text,
				  usual->kernel_path,
				  usual->parameter_record.text);
	zbl_start_screen_add(&first_rows, line, layout.columns);

	/* A screen drawn over or cleared by another mode is written on a white one. */
	screen = zbl_uefi_text_view_screen();
	if (screen == 0)
		opened = zbl_uefi_text_view_open(&view, context->boot, gop);
	else
		opened = zbl_uefi_text_view_console(&view, context->boot, gop);
	if (!opened)
		return;

	/* Every row again, and those left over from longer lines, without the cursor. */
	end = first_rows.count;
	if (before > end)
		end = before;
	first_screen_draw(&view, 0U, end, ZBL_TEXT_NO_CURSOR);
	zbl_uefi_text_view_close(&view);
}

/*
 * Words the first screen's rows for a screen of the columns; only the banner
 * unless started says to add the notices and what is started.  A start of the
 * settings as a plain boot takes them names no file and no parameters.
 */
static void
first_screen_rows(
	struct loader_context *context,
	const struct discovered_volume *discovered,
	const struct zbl_uefi_kern_config *configuration,
	const struct zbl_uefi_kern_config *unchanged,
	unsigned columns,
	int started)
{
	struct zbl_start_facts facts;
	char device[DEVICE_TEXT_SIZE];
	char file[ZBL_KERN_CONFIG_KERNEL_PATH_STORAGE_SIZE + 2U];
	UINTN at;
	int usual;

	/* What the machine says of itself. */
	machine_facts(&facts);
	if (!started) {
		zbl_start_screen_make(&first_rows, &facts, columns);
		return;
	}
	facts.notices[0] = context->notices[0];
	facts.notices[1] = context->notices[1];

	/* The disk and the partition the kernel is on, or a root that did not open by its PARTUUID. */
	start_device_text(discovered, discovered->root_files.kernel_on_root, device, sizeof(device));

	/* The kernel's path from the top of its volume. */
	at = 0U;
	if (configuration->kernel_path[0] != '/')
		text_append(file, sizeof(file), &at, "/");
	text_append(file, sizeof(file), &at, configuration->kernel_path);

	/* The rows, with what is started; only an unusual start names what it takes. */
	facts.device = device;
	usual = start_is_usual(context, configuration, unchanged);
	if (!usual) {
		facts.file = file;
		facts.args = configuration->parameter_record.text;
	}
	zbl_start_screen_make(&first_rows, &facts, columns);
}

/*
 * Reports whether the start is the usual one: zedbsd.cfg as it was chosen,
 * with nothing changed by a boot key and no settings for one start only.
 */
static int
start_is_usual(
	const struct loader_context *context,
	const struct zbl_uefi_kern_config *configuration,
	const struct zbl_uefi_kern_config *unchanged)
{
	const struct kern_boot_parameter_record *record;
	const struct kern_boot_parameter_record *first;
	int same;

	/* Settings of one start, the settings before and a trial are not usual. */
	if (context->once_used || boot_settings.choice.source != ZBL_BOOT_SOURCE_ZEDBSD)
		return 0;

	/* A boot key changes the parameters or the kernel read from them. */
	same = bytes_equal(configuration->kernel_path, unchanged->kernel_path, sizeof(configuration->kernel_path));
	if (!same)
		return 0;
	record = &configuration->parameter_record;
	first = &unchanged->parameter_record;
	if (record->length != first->length)
		return 0;
	same = bytes_equal(record->text, first->text, record->length);
	if (!same)
		return 0;

	/* Succeeded: a plain boot of the command line starts the same. */
	return 1;
}

/*
 * Puts the settings a plain boot of the command line starts into usual: the
 * ones chosen among the volume's files, or the root's copy.  Returns 0 when
 * there are none or they cannot be parsed.
 */
static int
usual_parse(
	struct loader_context *context,
	const struct discovered_volume *discovered,
	struct zbl_uefi_kern_config *usual)
{
	const struct zbl_config *chosen;
	struct zbl_config_report report;
	int usable;

	chosen = zbl_uefi_settings_chosen(&boot_settings);
	if (chosen == 0 && context->root_copy_found)
		chosen = &root_copy;
	if (chosen == 0)
		return 0;

	usable = zbl_config_check(chosen->text,
				  chosen->size,
				  ZBL_CONFIG_FOR_BOOT,
				  discovered->uuid,
				  &config_workspace,
				  &report);
	if (!usable)
		return 0;
	byte_copy(usual, &config_workspace.configuration, sizeof(*usual));

	/* Succeeded: the settings are parsed. */
	return 1;
}

/* Puts what the machine says of itself into the facts; nothing that could not be read. */
static void
machine_facts(
	struct zbl_start_facts *facts)
{
	byte_zero(facts, sizeof(*facts));
	facts->maker = first_facts.smbios.maker;
	facts->product = first_facts.smbios.product;
	facts->cpu = first_facts.cpu;
	facts->version = ZEDBSD_VERSION;
	facts->memory_megabytes = first_facts.smbios.memory_megabytes;
	if (first_facts.ethernet_known)
		facts->ethernet = first_facts.ethernet;
}

/*
 * Names the device a start's kernel is on as "disk0" or "disk0:N": the root
 * partition when on_root, else the loader's.  A root partition that is not
 * open is named by its PARTUUID.
 */
static void
start_device_text(
	const struct discovered_volume *discovered,
	int on_root,
	char *device,
	UINTN size)
{
	char partuuid[ZBL_UEFI_PARTUUID_SIZE];
	uint32_t number;
	UINTN at;

	number = discovered->path.partition_number;
	if (on_root)
		number = root_partition.partition_number;
	at = 0U;
	if (on_root && !root_partition.mounted) {
		zbl_uefi_partuuid_text(discovered->root_files.partuuid, partuuid);
		text_append(device, size, &at, "PARTUUID=");
		text_append(device, size, &at, partuuid);
		return;
	}
	text_append(device, size, &at, "disk0");
	if (number != 0U) {
		text_append(device, size, &at, ":");
		text_append_number(device, size, &at, number);
	}
}

/*
 * Draws the first screen's rows from one to another, the mark beside the
 * banner and the cursor after the text of the row cursor_row, when it is one.
 */
static void
first_screen_draw(
	struct zbl_uefi_text_view *view,
	unsigned from,
	unsigned end,
	int cursor_row)
{
	const char *text;
	size_t length;
	unsigned row;
	int mark_row;
	int cursor;

	/* Each row asked for; the rows past the last are empty. */
	for (row = from; row < end && row < ZBL_START_ROWS; row++) {
		/* The mark's rows are the one above the banner and the banner's own. */
		mark_row = ZBL_TEXT_NO_MARK;
		if (row >= ZBL_START_BANNER - 1U && row <= ZBL_START_BANNER + 3U)
			mark_row = (int)row - (int)ZBL_START_BANNER;

		text = first_rows.lines[row];
		for (length = 0U; text[length] != '\0'; length++)
			continue;

		/* The cursor stands after the text, a space after a colon that ends it, and inside the row. */
		cursor = ZBL_TEXT_NO_CURSOR;
		if ((int)row == cursor_row) {
			cursor = (int)length;
			if (length != 0U && text[length - 1U] == ':')
				cursor++;
			if (cursor >= (int)view->layout.columns)
				cursor = (int)view->layout.columns - 1;
		}
		zbl_uefi_text_view_row(view, row, text, length, cursor, mark_row);
	}
}

/*
 * Takes the start to a kernel in its home: the usual start after the first
 * screen, and after a failure the screen that offers what can be done, for as
 * long as it takes.  kind is what the configurations left and failure the
 * words a machine that cannot show that screen stops with.
 */
static void
start_kernel(
	struct loader_context *context,
	struct discovered_volume *discovered,
	struct zbl_uefi_kern_config *configuration,
	enum start_failure kind,
	struct loader_failure *failure,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	struct zbl6_framebuffer *framebuffer,
	struct zbl_uefi_framebuffer_mapping *mapping,
	int framebuffer_present,
	struct zbl_elf64_plan *plan,
	EFI_PHYSICAL_ADDRESS *kernel_address,
	UINTN *kernel_pages)
{
	char reason[FAILURE_TEXT_SIZE];
	const struct zbl_config *tried;
	const char *refusal;
	enum start_failure shown;
	enum zbl_menu_action action;
	EFI_STATUS status;
	unsigned held;
	int configured;
	int command_line_typed;
	int again;
	int usual;
	int refused;

	/*
	 * With settings to start from, the keys typed so far tell whether Control-C
	 * was among them and which modifiers are held, and the settings are kept as
	 * they are now.  Without them the failure is worded at once.
	 */
	held = 0U;
	command_line_typed = 0;
	configured = 0;
	reason[0] = '\0';
	if (kind == START_OK) {
		configured = 1;
		command_line_typed = (read_typed_keys(context) & TYPED_CONTROL_C) != 0U;
		if (context->command_line_early)
			command_line_typed = 1;
		held = context->keys.held;
		byte_copy(&unchanged_configuration, configuration, sizeof(unchanged_configuration));
		byte_copy(&unchanged_root_files, &discovered->root_files, sizeof(unchanged_root_files));
		byte_copy(&unchanged_tried, &tried_configuration, sizeof(unchanged_tried));
	} else {
		failure_text(context, kind, failure, discovered, configuration, reason, sizeof(reason));
	}

	/* Starts, and shows the failure screen for as long as nothing loads. */
	usual = configured;
	again = 0;
	refused = 0;
	shown = kind;
	for (;;) {
		/* The start from the settings, after the first screen. */
		if (usual) {
			usual = 0;
			kind = usual_start(context,
					   discovered,
					   configuration,
					   gop,
					   framebuffer,
					   mapping,
					   framebuffer_present,
					   &held,
					   command_line_typed,
					   again,
					   failure);
			if (kind != START_OK)
				failure_text(context, kind, failure, discovered, configuration, reason, sizeof(reason));
		}

		/* Reads the kernel of what was settled on, telling which boot keys were seen. */
		if (kind == START_OK) {
			notice_boot_keys(context, configuration, held);
			status = load_kernel(context, discovered, configuration, plan, kernel_address, kernel_pages, failure);
			if (!EFI_ERROR(status)) {
				/* A save that was asked for is written now that its kernel is known to be read. */
				refusal = save_asked_settings(context, discovered);
				if (refusal == 0)
					return;

				/* A save that fails starts nothing: the kernel is given back and the menu says why. */
				release_kernel(context, 0, *kernel_address, *kernel_pages, 1);
				close_root_volume();
				zbl_menu_refuse(&boot_menu, refusal);
				refused = 1;
			} else {
				/* Worded while the root partition is as the failure left it. */
				kind = START_NO_KERNEL;
				failure_text(context, kind, failure, discovered, configuration, reason, sizeof(reason));
			}
		}

		/* A save asked for with a kernel that is not read is not made. */
		context->save_asked = 0;

		/* Keys typed before the screen appears are not meant for it. */
		(void)read_typed_keys(context);

		/* After a save that failed the menu comes back as it was left, on its saving screen. */
		if (refused) {
			refused = 0;
			failure_set(failure, "Save the boot settings", EFI_DEVICE_ERROR);
			menu_console_fit(gop);
			action = run_menu(context, discovered, configuration, gop, framebuffer, mapping, 0, 0, 0);
			if (action == ZBL_MENU_NONE)
				fail_discovered(context, discovered, failure->operation, failure->status);

			/* What was chosen starts as a menu's choice does. */
			if (action == ZBL_MENU_BOOT) {
				show_chosen(context, discovered, configuration, gop, framebuffer, framebuffer_present);
				held = 0U;
				kind = START_OK;
				continue;
			}

			/* Leaving a menu opened from a failed start's screen goes back as that screen's leaving does. */
			kind = shown;
			if (configured) {
				usual = 1;
				again = 1;
				command_line_typed = 0;
			}
			continue;
		}

		/* Shows why and what can be done; a machine that cannot stops. */
		shown = kind;
		tried = 0;
		if (tried_known)
			tried = &tried_configuration;

		/*
		 * A one-time configuration that failed is not tried again: the menu
		 * and leaving it go on from the usual settings, when they can be used.
		 */
		context->once_failed = once_tried(context);
		if (context->once_failed) {
			tried = &once_settings;
			context->once_used = 0;
			context->menu_ready = 0;
			status = use_chosen_configuration(context, discovered, configuration);
			configured = 0;
			if (!EFI_ERROR(status)) {
				configured = 1;
				byte_copy(&unchanged_configuration, configuration, sizeof(unchanged_configuration));
				byte_copy(&unchanged_root_files, &discovered->root_files, sizeof(unchanged_root_files));
				byte_copy(&unchanged_tried, &tried_configuration, sizeof(unchanged_tried));
			}
		}
		context->leave_returns = 1;
		action = run_menu(context, discovered, configuration, gop, framebuffer, mapping, reason, tried, 0);
		if (action == ZBL_MENU_NONE)
			fail_discovered(context, discovered, failure->operation, failure->status);

		/* Somebody is there: the menu ends only by a key. */
		context->once_failed = 0;

		/* What was chosen starts as a menu's choice does. */
		if (action == ZBL_MENU_BOOT) {
			show_chosen(context, discovered, configuration, gop, framebuffer, framebuffer_present);
			held = 0U;
			kind = START_OK;
			continue;
		}

		/* Leaving goes back to the usual start when there is one, else to this screen. */
		if (configured) {
			usual = 1;
			again = 1;
			command_line_typed = 0;
		}
	}
}

/*
 * Starts from the settings the loader read: their screen, the first screen, the
 * command line when a key asks for it, and the logo.  Returns START_OK with
 * the configuration to load, or why the start cannot go on.  held holds the
 * boot keys so far; command_line_typed is 1 when Control-C was typed before the
 * first screen, which counts only when nothing is waited for; again is 1 when
 * the failure screen was just left, which opens the command line.
 */
static enum start_failure
usual_start(
	struct loader_context *context,
	struct discovered_volume *discovered,
	struct zbl_uefi_kern_config *configuration,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	struct zbl6_framebuffer *framebuffer,
	struct zbl_uefi_framebuffer_mapping *mapping,
	int framebuffer_present,
	unsigned *held,
	int command_line_typed,
	int again,
	struct loader_failure *failure)
{
	enum zbl_menu_action action;
	EFI_STATUS status;
	int usable;

	/* The settings as they were at first, with the boot keys seen since. */
	byte_copy(configuration, &unchanged_configuration, sizeof(*configuration));
	byte_copy(&discovered->root_files, &unchanged_root_files, sizeof(discovered->root_files));
	byte_copy(&tried_configuration, &unchanged_tried, sizeof(tried_configuration));
	tried_known = 1;

	/*
	 * The Ctrl of a Control-C typed already is no boot key when it opens the
	 * command line, which it does only with nothing to wait for.
	 */
	usable = zbl_uefi_screen_usable(gop);
	if (command_line_typed && usable && context->boot->Stall != 0 &&
	    context->wait_ms == 0U && context->notice_seconds == 0U)
		*held &= ~(unsigned)ZBL_BOOT_OVERRIDE_KMSG;

	/* The menu clears the modifiers held, which the start keeps. */
	context->keys.held = *held;

	/*
	 * The modifiers choose the console's kernel messages (Ctrl) and the
	 * console login (Shift), before anything reads the parameters for the
	 * logo and the video mode.
	 */
	status = apply_boot_keys(context, configuration, *held);
	if (status != EFI_SUCCESS)
		fail_discovered(context, discovered, "Override parameters", status);

	/* Applies the optional display request before retaining framebuffer addresses. */
	status = prepare_screen(context, discovered, configuration, gop, framebuffer, mapping);
	if (EFI_ERROR(status)) {
		failure_set(failure, "Select configured video mode", status);
		return START_NO_VIDEO_MODE;
	}

	/*
	 * Shows the first screen and waits; a modifier seen meanwhile counts as if
	 * seen before.  Leaving the failure screen asks for the command line.
	 */
	if (!again) {
		*held = first_screen(context,
				     discovered,
				     configuration,
				     &unchanged_configuration,
				     gop,
				     framebuffer,
				     mapping,
				     *held,
				     command_line_typed);
	} else {
		context->asked = ZBL_UEFI_START_KEY;
	}

	/* A key opens the command line; the time that ran out goes on. */
	if (context->asked == ZBL_UEFI_START_KEY) {
		context->leave_returns = 0;
		action = run_menu(context, discovered, configuration, gop, framebuffer, mapping, 0, 0, 1);
		if (action == ZBL_MENU_BOOT)
			*held = 0U;
	}

	/* What is started shows its logo, or its text. */
	show_chosen(context, discovered, configuration, gop, framebuffer, framebuffer_present);

	/* Succeeded: the configuration is ready to load. */
	return START_OK;
}

/*
 * Shows the logo, or the text, of the configuration to start, over a black
 * screen.  A screen nothing was drawn on keeps the firmware's picture when that
 * is the logo.  The text screen stays instead, without its cursor, when the
 * kernel can go on writing under it; with kmsg=console the text kept back is
 * written under it first.
 */
static void
show_chosen(
	struct loader_context *context,
	struct discovered_volume *discovered,
	const struct zbl_uefi_kern_config *configuration,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	const struct zbl6_framebuffer *framebuffer,
	int framebuffer_present)
{
	int console_asked;
	int logo_shown;
	int drawn;

	console_asked = zbl_parameter_present(configuration->parameter_record.text,
					      configuration->parameter_record.length,
					      "kmsg=console");

	/* A text screen the kernel goes on with is neither cleared nor covered. */
	context->text_kept = text_screen_keep(context, configuration, gop, framebuffer_present ? framebuffer : 0);
	if (context->text_kept) {
		if (!console_asked)
			return;

		/* kmsg=console goes on under it; without the storage it goes as below. */
		if (console_screen_open(context, gop))
			return;
		context->text_kept = 0;
	}
	zbl_uefi_text_view_forget();

	/* The first screen's or the menu's picture goes before the logo. */
	drawn = context->screen_used;
	if (drawn && gop != 0)
		(void)zbl_uefi_screen_fill(gop, SCREEN_BLACK);
	logo_shown = 0;
	if (framebuffer_present)
		logo_shown = show_logo(context, discovered, configuration, framebuffer);
	if (!drawn && !logo_shown && gop != 0)
		(void)zbl_uefi_screen_fill(gop, SCREEN_BLACK);

	/* kmsg=console without a logo to cover shows the text kept back. */
	if (console_asked && !logo_shown)
		console_flush(context);
}

/*
 * Reports whether the text screen on the display is left for the kernel, and
 * takes its cursor away when it is.  That needs a boot that shows the kernel's
 * messages (no kmsg=quiet) with no logo=, and a screen that still shows the
 * text the loader drew, on a grid the kernel draws the same characters on.
 * framebuffer is null on a boot without one.
 */
static int
text_screen_keep(
	struct loader_context *context,
	const struct zbl_uefi_kern_config *configuration,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	const struct zbl6_framebuffer *framebuffer)
{
	const struct zbl_uefi_text_screen *screen;
	char logo_path[ZBL_LOGO_PATH_MAX + 1U];
	int quiet;
	int logo_named;
	int hidden;

	/* A display without the loader's text on it, or without a framebuffer. */
	screen = zbl_uefi_text_view_screen();
	if (screen == 0 || gop == 0 || framebuffer == 0)
		return 0;

	/* The text was drawn for the framebuffer the kernel receives. */
	if (screen->width != framebuffer->width || screen->height != framebuffer->height)
		return 0;

	/* A screen too small for the kernel to write the same characters on. */
	if (screen->layout.columns != ZBL6_TEXT_SCREEN_COLUMNS || screen->layout.rows < TEXT_SCREEN_MIN_ROWS)
		return 0;

	/* A quiet boot shows a black screen or its logo. */
	quiet = zbl_parameter_present(configuration->parameter_record.text,
				      configuration->parameter_record.length,
				      "kmsg=quiet");
	if (quiet)
		return 0;

	/* A logo that is named, readable or not, covers the screen. */
	logo_named = zbl_logo_path(configuration->parameter_record.text,
				   configuration->parameter_record.length,
				   logo_path,
				   sizeof(logo_path));
	if (logo_named != 0)
		return 0;

	/* The cursor goes, as the kernel shows its own. */
	hidden = zbl_uefi_text_view_cursor_hide(context->boot, gop);
	if (!hidden)
		return 0;

	/* Succeeded: the text screen stays for the kernel. */
	return 1;
}

/*
 * Writes the record of the text screen into the bootstrap block, when
 * show_chosen() kept the screen and nothing was drawn on it since.  framebuffer
 * is null on a boot without one.
 */
static void
text_screen_record(
	struct loader_context *context,
	uint64_t low_base,
	const struct zbl6_framebuffer *framebuffer)
{
	const struct zbl_uefi_text_screen *screen;
	struct zbl6_text_screen *record;
	const uint8_t *bytes;
	uint32_t sum;
	UINTN index;

	/*
	 * Text that filled the screen leaves its bottom row free, as the
	 * kernel's first message does not begin a line of its own.
	 */
	if (context->console_screen)
		(void)zbl_uefi_text_view_line_end(&context->console_view);

	/* Only a text screen that stays on the display is described. */
	screen = zbl_uefi_text_view_screen();
	if (!context->text_kept || screen == 0 || framebuffer == 0)
		return;
	record = (void *)(uintptr_t)(low_base + ZBL6_TEXT_SCREEN_OFFSET);
	byte_zero(record, sizeof(*record));

	/* The record's identity, and the grid on the framebuffer. */
	record->magic = ZBL6_TEXT_SCREEN_MAGIC;
	record->version = ZBL6_TEXT_SCREEN_VERSION;
	record->size = sizeof(*record);
	record->scale = screen->layout.scale;
	record->columns = screen->layout.columns;
	record->rows = screen->layout.rows;
	record->left = (uint32_t)screen->layout.left;
	record->top = (uint32_t)screen->layout.top;
	record->framebuffer_base = framebuffer->physical_base;
	record->width = framebuffer->width;
	record->height = framebuffer->height;
	record->stride = framebuffer->stride;
	record->format = framebuffer->format;

	/* The characters, and where the kernel's next one goes. */
	text_screen_cells(screen, record);
	text_screen_cursor(screen, record);

	/* The checksum brings the sum of the record's bytes to 0 modulo 256. */
	bytes = (const uint8_t *)record;
	sum = 0U;
	for (index = 0U; index < sizeof(*record); index++)
		sum += bytes[index];
	record->checksum = (0U - sum) & 0xffU;
	context->text_record = record;
}

/*
 * Puts the characters into the record.  A space in a cell the mark's picture
 * covers becomes 0, so that the kernel does not draw over the picture until
 * the text moves.
 */
static void
text_screen_cells(
	const struct zbl_uefi_text_screen *screen,
	struct zbl6_text_screen *record)
{
	unsigned cell_width;
	unsigned covered;
	unsigned row;
	unsigned column;

	/* The columns the mark's picture reaches into. */
	cell_width = ZBL_GALLANT_WIDTH * screen->layout.scale;
	covered = (zbl_boot_marks[screen->layout.scale - 1U].size + cell_width - 1U) / cell_width;

	/* Each cell of each row. */
	for (row = 0U; row < ZBL6_TEXT_SCREEN_ROWS; row++) {
		for (column = 0U; column < ZBL6_TEXT_SCREEN_COLUMNS; column++) {
			record->text[row][column] = screen->text[row][column];
			if (column < covered &&
			    screen->mark_rows[row] != ZBL_TEXT_NO_MARK &&
			    screen->text[row][column] == ' ')
				record->text[row][column] = 0U;
		}
	}
}

/*
 * Puts the cursor into the record: at the start of the row under the last one
 * that holds a character or a part of the mark, or after that row's last
 * character when it is the screen's last.
 */
static void
text_screen_cursor(
	const struct zbl_uefi_text_screen *screen,
	struct zbl6_text_screen *record)
{
	unsigned row;
	unsigned column;
	unsigned end;
	unsigned last_row;
	unsigned last_end;
	int used;

	/* The last row in use, and the column after its last character. */
	used = 0;
	last_row = 0U;
	last_end = 0U;
	for (row = 0U; row < screen->layout.rows; row++) {
		end = 0U;
		for (column = 0U; column < screen->layout.columns; column++) {
			if (screen->text[row][column] != ' ')
				end = column + 1U;
		}
		if (end == 0U && screen->mark_rows[row] == ZBL_TEXT_NO_MARK)
			continue;
		used = 1;
		last_row = row;
		last_end = end;
	}

	/* An empty screen starts at its first cell. */
	record->cursor_row = 0U;
	record->cursor_column = 0U;
	if (!used)
		return;

	/* The row under it, or its end where there is no row under it. */
	if (last_row + 1U < screen->layout.rows) {
		record->cursor_row = last_row + 1U;
		return;
	}
	if (last_end >= screen->layout.columns)
		last_end = screen->layout.columns - 1U;
	record->cursor_row = last_row;
	record->cursor_column = last_end;
}

/* Reports whether what was tried is the one-time configuration this start is of. */
static int
once_tried(
	const struct loader_context *context)
{
	uint64_t tried;
	uint64_t once;

	/* Any other start has none. */
	if (!context->once_used)
		return 0;

	/* Compares the texts by their hashes; the menu may have started another one. */
	tried = zbl_boot_hash(tried_configuration.text, tried_configuration.size);
	once = zbl_boot_hash(once_settings.text, once_settings.size);
	if (tried != once)
		return 0;

	/* It is the one-time configuration. */
	return 1;
}

/*
 * Whether a start that failed was asked for on the command line and goes back
 * to it; the menu made anew after a one-time configuration does not.
 */
static int
console_start(
	const struct loader_context *context)
{
	int started;
	int once;

	if (!context->menu_ready)
		return 0;
	started = zbl_menu_console_started(&boot_menu);
	if (!started)
		return 0;
	once = once_tried(context);
	if (once)
		return 0;

	/* The command line takes the failure. */
	return 1;
}

/* Tells which failure the configuration files left the start in, by what zedbsd.cfg was found to be. */
static enum start_failure
configuration_failure(
	void)
{
	/* The medium reported an error. */
	if (boot_settings.files.zedbsd == ZBL_BOOT_FILE_UNREADABLE)
		return START_UNREADABLE_CONFIGURATION;

	/* There is no such file. */
	if (boot_settings.files.zedbsd == ZBL_BOOT_FILE_ABSENT)
		return START_NO_CONFIGURATION;

	/* There is one, and nothing could be started from the volume's files. */
	return START_BAD_CONFIGURATION;
}

/* Words the failure for the person, in one sentence. */
static void
failure_text(
	const struct loader_context *context,
	enum start_failure kind,
	const struct loader_failure *failure,
	const struct discovered_volume *discovered,
	const struct zbl_uefi_kern_config *configuration,
	char *text,
	UINTN size)
{
	UINTN at;

	/* Starts with nothing said. */
	at = 0U;
	text[0] = '\0';

	/* Each kind has its own sentence. */
	switch (kind) {
	case START_NO_CONFIGURATION:
		text_append(text, size, &at, "There is no zedbsd.cfg on the boot disk.");
		break;
	case START_BAD_CONFIGURATION:
		/* The reason and line of a rejected zedbsd.cfg are told. */
		text_append(text, size, &at, "zedbsd.cfg cannot be used");
		if (boot_settings.files.zedbsd == ZBL_BOOT_FILE_REJECTED) {
			text_append(text, size, &at, ": ");
			text_append(text, size, &at, boot_settings.zedbsd_report.reason);
			if (boot_settings.zedbsd_report.line != 0U) {
				text_append(text, size, &at, ", line ");
				text_append_number(text, size, &at, boot_settings.zedbsd_report.line);
			}
		}

		text_append(text, size, &at, ".");
		break;
	case START_UNREADABLE_CONFIGURATION:
		text_append(text, size, &at, "zedbsd.cfg cannot be read.");
		break;
	case START_NO_VIDEO_MODE:
		text_append(text, size, &at, "This screen has no mode of the size video= names.");
		break;
	case START_NO_KERNEL:
		kernel_failure_text(context, failure, discovered, configuration, text, size, &at);
		break;
	case START_OK:
		break;
	}
}

/* Words a failure to load the kernel, or to read the partition it is on. */
static void
kernel_failure_text(
	const struct loader_context *context,
	const struct loader_failure *failure,
	const struct discovered_volume *discovered,
	const struct zbl_uefi_kern_config *configuration,
	char *text,
	UINTN size,
	UINTN *at)
{
	const char *reason;
	const char *detail;
	const char *opened;
	char device[DEVICE_TEXT_SIZE];
	int missing;
	int console;

	/* The root partition's failures carry their reason after a fixed start. */
	reason = text_after(failure->operation, ROOT_FAILURE_PREFIX);
	console = console_start(context);

	/* A partition that could not be opened is the cause, not the kernel. */
	if (reason != 0 && !root_partition.mounted) {
		text_append(text, size, at, "The zedBSD partition cannot be used: ");
		text_append(text, size, at, reason);
		text_append(text, size, at, ".");
		if (console)
			text_append(text, size, at, "\n\nCan't open boot device");
		return;
	}

	/* A file that is not there is told apart from one that cannot be used. */
	missing = 0;
	detail = failure->operation;
	if (reason != 0) {
		detail = reason;
		opened = text_after(reason, "not found");
		if (opened != 0)
			missing = 1;
	} else if (failure->status == EFI_NOT_FOUND) {
		opened = text_after(failure->operation, "Open configured kernel");
		if (opened != 0)
			missing = 1;
	}

	/* Names the kernel by its path from the top of its partition. */
	text_append(text, size, at, "The kernel /");
	text_append(text, size, at, configuration->kernel_path);
	if (!missing) {
		text_append(text, size, at, " cannot be used: ");
		text_append(text, size, at, detail);
		text_append(text, size, at, ".");
		if (console)
			text_append(text, size, at, "\n\nCan't open boot file");
		return;
	}

	/* Says where it was looked for, on the command line by the device's name. */
	text_append(text, size, at, " was not found on ");
	if (console) {
		start_device_text(discovered, discovered->root_files.kernel_on_root, device, sizeof(device));
		text_append(text, size, at, device);
		text_append(text, size, at, ".\n\nCan't open boot file");
		return;
	}
	if (discovered->root_files.kernel_on_root)
		text_append(text, size, at, "the zedBSD partition.");
	else
		text_append(text, size, at, "the EFI partition.");
}

/* Appends a string to a text of size bytes at *at, cutting what does not fit. */
static void
text_append(
	char *text,
	UINTN size,
	UINTN *at,
	const char *string)
{
	/* Takes each byte while it and the ending still fit. */
	while (*string != 0 && *at + 1U < size) {
		text[*at] = *string;
		(*at)++;
		string++;
	}

	/* The text stays terminated. */
	text[*at] = 0;
}

/* Appends a number in decimal. */
static void
text_append_number(
	char *text,
	UINTN size,
	UINTN *at,
	unsigned number)
{
	char digits[12];
	UINTN first;

	/* Writes the digits from the last one back. */
	first = sizeof(digits) - 1U;
	digits[first] = 0;
	do {
		first--;
		digits[first] = (char)('0' + number % 10U);
		number /= 10U;
	} while (number != 0U);

	/* Appends them. */
	text_append(text, size, at, digits + first);
}

/* Gives what follows a prefix in a text, or 0 when it does not start with it. */
static const char *
text_after(
	const char *text,
	const char *prefix)
{
	/* Compares the bytes of the prefix. */
	while (*prefix != 0) {
		if (*text != *prefix)
			return 0;
		text++;
		prefix++;
	}

	/* Succeeded: the rest of the text. */
	return text;
}

/*
 * Shows the boot menu, after a key or, with a reason, on the screen of a
 * failed start.  Returns BOOT with the chosen configuration parsed into
 * configuration and its screen set, LEAVE, or NONE when the menu could not be
 * shown.  tried is what failed, and may be NULL.  A save that was asked for
 * returns BOOT with save_asked set; one that would certainly be dropped is
 * refused on the menu.
 *
 * With command_line the menu opens at its command line.  It is made once a
 * start from the settings of the disk as they were read, and keeps its choices.
 * Leaving it opens the command line, but leaving a menu opened from the screen
 * of a failed start returns.
 */
static enum zbl_menu_action
run_menu(
	struct loader_context *context,
	struct discovered_volume *discovered,
	struct zbl_uefi_kern_config *configuration,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	struct zbl6_framebuffer *framebuffer,
	struct zbl_uefi_framebuffer_mapping *mapping,
	const char *reason,
	const struct zbl_config *tried,
	int command_line)
{
	struct zbl_uefi_menu_run run;
	struct zbl_uefi_wait wait;
	struct menu_reading reading;
	struct zbl_uefi_save save;
	const char *refusal;
	enum zbl_menu_action action;
	EFI_PHYSICAL_ADDRESS address;
	EFI_STATUS status;
	int chosen;
	int saving;
	int kept;
	int usable;
	int console;

	/* A screen that cannot show the menu, or a firmware that cannot wait, has none. */
	usable = zbl_uefi_screen_usable(gop);
	if (!usable || context->boot->Stall == 0)
		return ZBL_MENU_NONE;

	/* Text printed while the menu is up would draw over it. */
	kept = context->quiet_console;
	context->quiet_console = 1;
	console_screen_close(context);

	/* The menu's storage is taken with the first menu and kept; without it there is no menu. */
	if (menu_storage == 0) {
		address = 0U;
		status = context->boot->AllocatePages(AllocateAnyPages, EfiLoaderData, MENU_STORAGE_PAGES, &address);
		if (EFI_ERROR(status)) {
			/* The reason is shown at once, with the text held before it. */
			console_flush(context);
			console_ascii(context, "loader: no memory for the menu\n");
			context->quiet_console = kept;
			return ZBL_MENU_NONE;
		}
		menu_storage = (struct menu_storage *)(uintptr_t)address;
		byte_zero(menu_storage, sizeof(*menu_storage));
	}
	context->screen_used = 1;
	byte_copy(&started_configuration, configuration, sizeof(*configuration));
	byte_copy(&started_root_files, &discovered->root_files, sizeof(started_root_files));

	/* The disk's partitions, which a start from the root's copy may have found already. */
	find_partitions(context, discovered);

	/* Makes the menu from what the disk holds, once. */
	if (!context->menu_ready) {
		machine_fill(context, discovered, gop);
		zbl_boot_list_init(&menu_storage->list);
		zbl_menu_init(&boot_menu, &boot_machine);
		context->menu_ready = 1;
	}

	/* Stops the watchdog while the menu waits. */
	zbl_uefi_watchdog_off(context->system);
	zbl_uefi_wait_open(&wait, context->boot, &context->menu_keys);
	reading.context = context;
	reading.discovered = discovered;
	run.system = context->system;
	run.gop = gop;
	run.wait = &wait;
	run.menu = &boot_menu;
	run.read_list = read_menu_list;
	run.read_disks = read_menu_disks;
	run.read_directory = read_menu_directory;
	run.close_directory = close_menu_directory;
	run.context = &reading;
	run.drawn = menu_storage->drawn;

	/* The failed start's screen is shown first when there is one, else the command line when asked for. */
	action = ZBL_MENU_DRAW;
	context->save_asked = 0;
	if (reason != 0) {
		/*
		 * The command line's rows are sized to the screen the failed start
		 * left, so the reason told on them stays when it is drawn.
		 */
		menu_console_fit(gop);
		action = zbl_menu_fail(&boot_menu, reason, tried);
	}
	else if (command_line) {
		action = zbl_menu_open_cli(&boot_menu);
	}
	if (context->once_failed)
		zbl_menu_restart_count(&boot_menu);

	/* Shows it until what it chose can be started, or it is left. */
	for (;;) {
		action = zbl_uefi_menu_run(&run, action);
		if (action == ZBL_MENU_LEAVE && reason == 0 && !context->leave_returns) {
			action = zbl_menu_open_cli(&boot_menu);
			continue;
		}
		if (action != ZBL_MENU_BOOT && action != ZBL_MENU_SAVE_AND_BOOT)
			break;

		/* A save that would certainly be dropped is refused before anything is read. */
		saving = 0;
		if (action == ZBL_MENU_SAVE_AND_BOOT) {
			saving = 1;
			save_fill(context, discovered, &save);
			refusal = zbl_uefi_save_refusal(&save, zbl_menu_result(&boot_menu));
			if (refusal != 0) {
				zbl_menu_refuse(&boot_menu, refusal);
				action = ZBL_MENU_DRAW;
				continue;
			}
		}

		/* What was chosen is parsed as a file's text is; what cannot be started keeps the menu up. */
		chosen = start_chosen(context, discovered, configuration, gop, framebuffer, mapping);
		if (chosen) {
			context->save_asked = saving;
			action = ZBL_MENU_BOOT;
			break;
		}
		action = ZBL_MENU_DRAW;
	}

	/* A firmware that gave no picture has no menu; the reason is shown at once. */
	if (action == ZBL_MENU_NONE) {
		console_flush(context);
		console_ascii(context, "loader: no memory for the menu\n");
		context->quiet_console = kept;
	}

	/* A menu that ended on a picture covered the text screen. */
	console = zbl_menu_console(&boot_menu);
	if (!console)
		zbl_uefi_text_view_forget();

	/* The keys and modifiers typed in the menu are not boot keys. */
	(void)read_typed_keys(context);
	context->keys.held = 0U;

	/* Reports how the menu ended. */
	return action;
}

/* Sizes the command line's rows to the screen, once it has been used. */
static void
menu_console_fit(
	const EFI_GRAPHICS_OUTPUT_PROTOCOL *gop)
{
	struct zbl_text_layout layout;
	int console;

	/* A command line not used yet is sized when it opens. */
	console = zbl_menu_console_started(&boot_menu);
	if (!console)
		return;

	/* The same size keeps what the command line shows. */
	zbl_text_layout_make(&layout, gop->Mode->Info->HorizontalResolution, gop->Mode->Info->VerticalResolution);
	zbl_menu_console_size(&boot_menu, layout.columns, layout.rows);
}

/* Gives a save what the loader read from the volume it boots from. */
static void
save_fill(
	const struct loader_context *context,
	const struct discovered_volume *discovered,
	struct zbl_uefi_save *save)
{
	/* The firmware, the volume's root and names, and the configurations as they were read. */
	save->system = context->system;
	save->root = discovered->root;
	save->uuid = discovered->uuid;
	save->partuuid = boot_machine.partuuid;
	save->settings = &boot_settings;
	save->workspace = &config_workspace;
}

/*
 * Writes the trial of the text parsed last, when the menu asked to save it.
 * Gives 0 when nothing was asked or the trial was written, else why not.
 */
static const char *
save_asked_settings(
	struct loader_context *context,
	const struct discovered_volume *discovered)
{
	struct zbl_uefi_save save;
	const char *refusal;

	/* Nothing was asked. */
	if (!context->save_asked)
		return 0;
	context->save_asked = 0;

	/* The trial holds exactly the bytes the kernel's parameters came from. */
	save_fill(context, discovered, &save);
	refusal = zbl_uefi_save_trial(&save, &tried_configuration);

	/* Reports how the write ended. */
	return refusal;
}

/* Describes the machine to the boot menu. */
static void
machine_fill(
	struct loader_context *context,
	const struct discovered_volume *discovered,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop)
{
	const struct zbl_config *saved;
	const struct zbl_config *started;
	const struct zbl_config *before;
	const char *notice;

	/*
	 * The usual settings of the start, which are the root's copy when it was
	 * the only thing to boot; else the usual file's text when it was refused.
	 */
	saved = zbl_uefi_settings_chosen(&boot_settings);
	if (saved == 0 && context->root_copy_found)
		saved = &root_copy;
	if (saved == 0 && boot_settings.files.zedbsd == ZBL_BOOT_FILE_REJECTED)
		saved = &boot_settings.zedbsd;
	if (saved != 0 && saved->size > ZBL_KERN_CONFIG_FILE_MAX)
		saved = 0;

	/* The settings before, when they can be read whole. */
	before = 0;
	if (boot_settings.files.backup == ZBL_BOOT_FILE_GOOD && boot_settings.backup.size <= ZBL_KERN_CONFIG_FILE_MAX)
		before = &boot_settings.backup;

	/* Why the usual settings are not the ones started. */
	notice = 0;
	if (boot_settings.choice.source == ZBL_BOOT_SOURCE_BACKUP)
		notice = notice_backup;
	else if (boot_settings.choice.source == ZBL_BOOT_SOURCE_NONE && context->root_copy_found)
		notice = notice_root_copy;
	else if (boot_settings.choice.trial_unused)
		notice = notice_trial_unused;

	/*
	 * A one-time configuration, whose file is gone already, is what this
	 * start is of.  The choices are still made from the usual settings, so
	 * that it is never saved as them.
	 */
	started = 0;
	if (context->once_used) {
		started = &once_settings;
		notice = "zedonce.cfg is used this time. Start zedBSD uses it.";
	}

	/* The boot partition's own PARTUUID, when it has one. */
	boot_machine.partuuid = 0;
	if (discovered->path.style == ZBL_UEFI_PARTITION_GPT) {
		zbl_uefi_partuuid_text(discovered->path.bytes + discovered->path.partition_offset + 24U, boot_partuuid);
		boot_machine.partuuid = boot_partuuid;
	}

	/* The menu writes to the disk only a save's trial, once its kernel is read. */
	boot_machine.disk = zbl_uefi_disk_name((const EFI_DEVICE_PATH_PROTOCOL *)discovered->path.bytes, discovered->path.path_size);
	boot_machine.uuid = discovered->uuid;
	boot_machine.notice = notice;
	boot_machine.saved = saved;
	boot_machine.started = started;
	boot_machine.before = before;
	boot_machine.usual = boot_settings.files.zedbsd;
	boot_machine.list = &menu_storage->list;
	boot_machine.devices = &menu_storage->disks.devices;
	boot_machine.partitions = boot_partitions.table;
	boot_machine.partition_count = boot_partitions.count;
	boot_machine.year = 0U;
	boot_machine.may_save = 1;
	boot_machine.may_open_firmware = zbl_uefi_settings_supported(context->system);

	/* The command line: its storage, the rows it starts with and the partition the loader is on. */
	menu_rows_make(context, gop);
	boot_machine.boot_partition = (uint16_t)discovered->path.partition_number;
	boot_machine.ok = &menu_storage->ok;
	boot_machine.start = &menu_storage->start;
	boot_machine.banner = &menu_storage->banner;

	/* The firmware's other systems, which the menu only reads. */
	zbl_uefi_entries_find(context->system, context->image, &boot_entries);
	boot_machine.others = boot_entries.table;
	boot_machine.other_count = boot_entries.count;
	boot_machine.others_cut = boot_entries.cut;
}

/*
 * Words the banner of the command line and the rows it starts with: the first
 * screen's when that was drawn, else the banner.
 */
static void
menu_rows_make(
	struct loader_context *context,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop)
{
	const struct zbl_start_screen *start;
	struct zbl_start_facts facts;
	struct zbl_text_layout layout;

	/* What the machine says of itself, read now when no first screen did. */
	if (!context->first_shown) {
		zbl_uefi_facts_read(context->system, &first_facts);
		zbl_uefi_facts_ethernet(context->boot, &first_facts);
	}

	/* The banner for the screen the menu is on. */
	zbl_text_layout_make(&layout, gop->Mode->Info->HorizontalResolution, gop->Mode->Info->VerticalResolution);
	machine_facts(&facts);
	zbl_start_screen_make(&menu_storage->banner, &facts, layout.columns);

	/* The rows the command line starts with. */
	start = &menu_storage->banner;
	if (context->first_shown)
		start = &first_rows;
	byte_copy(&menu_storage->start, start, sizeof(menu_storage->start));
}

/*
 * Reads the kernels and images of the boot volume and the partitions' /boot
 * into the menu's list, sorted; returns whether the list is whole.
 */
static int
read_menu_list(
	void *context)
{
	struct menu_reading *reading;
	EFI_STATUS status;
	int complete;
	int listed;

	/* The boot volume first, then each partition; the root volume is not kept open. */
	reading = context;
	complete = 1;
	zbl_boot_list_init(&menu_storage->list);
	status = zbl_uefi_files_list(reading->discovered->root, &menu_storage->list);
	if (EFI_ERROR(status))
		complete = 0;
	close_root_volume();
	listed = zbl_uefi_partitions_list(&boot_partitions, &root_work, &menu_storage->list);
	close_root_volume();
	zbl_boot_list_sort(&menu_storage->list);

	/* A partition that was not read or files left out make it not whole. */
	if (!listed || boot_partitions.incomplete || menu_storage->list.truncated)
		complete = 0;

	/* Reports whether it is whole. */
	return complete;
}

/*
 * Reads the menu's table of disks again, first connecting a driver to every
 * device when probe says so; nothing is sent to a disk to do it.
 */
static void
read_menu_disks(
	void *context,
	int probe)
{
	struct menu_reading *reading;

	/* A device without a driver, as a disk just put in, is found only then. */
	reading = context;
	if (probe)
		connect_controllers(reading->context);

	zbl_uefi_disks_find(reading->context->boot, &reading->discovered->path, &menu_storage->disks);
}

/*
 * Gives the next name of a directory of a partition of the menu's table,
 * opening it when none is open.
 */
static void
read_menu_directory(
	void *context,
	unsigned partition,
	struct zbl_ok_text path,
	struct zbl_menu_directory_item *item)
{
	struct menu_reading *reading;
	enum zbl_uefi_directory_result result;

	/* The UFS reader's storage is the root's too, so the root is closed first. */
	reading = context;
	if (!menu_storage->directory_open) {
		close_root_volume();
		(void)zbl_uefi_directory_open(reading->context->boot, menu_storage->disks.partition_handles[partition], path, &root_work, &menu_storage->list.cache, &menu_storage->directory);
		menu_storage->directory_open = 1;
	}

	/* A directory that did not open gives why it did not. */
	result = zbl_uefi_directory_next(&menu_storage->directory, &menu_storage->item);
	item->ended = menu_directory_end(result);
	item->name = menu_storage->item.name;
	item->size = menu_storage->item.size;
	item->modified = menu_storage->item.modified;
	item->is_directory = menu_storage->item.is_directory;
}

/* Closes the menu's directory, if one is open. */
static void
close_menu_directory(
	void *context)
{
	/* The directory is kept in the menu's storage, not in the context. */
	(void)context;
	if (menu_storage == 0 || !menu_storage->directory_open)
		return;

	zbl_uefi_directory_close(&menu_storage->directory);
	menu_storage->directory_open = 0;
}

/* Says what a reading of a directory came to as the menu words it. */
static enum zbl_menu_directory_end
menu_directory_end(
	enum zbl_uefi_directory_result result)
{
	enum zbl_menu_directory_end end;

	/* Each result of the reading has its word; any other is a failed read. */
	switch (result) {
	case ZBL_UEFI_DIRECTORY_OK:
		end = ZBL_MENU_DIRECTORY_MORE;
		break;
	case ZBL_UEFI_DIRECTORY_END:
		end = ZBL_MENU_DIRECTORY_ALL;
		break;
	case ZBL_UEFI_DIRECTORY_NOT_FOUND:
		end = ZBL_MENU_DIRECTORY_NOT_FOUND;
		break;
	case ZBL_UEFI_DIRECTORY_NOT_DIRECTORY:
		end = ZBL_MENU_DIRECTORY_NOT_DIRECTORY;
		break;
	case ZBL_UEFI_DIRECTORY_NO_FILE_SYSTEM:
		end = ZBL_MENU_DIRECTORY_NO_FILE_SYSTEM;
		break;
	default:
		end = ZBL_MENU_DIRECTORY_IO;
		break;
	}

	/* Reports the end. */
	return end;
}

/*
 * Parses the configuration the menu chose, as a configuration file is, and
 * sets its screen.  Returns 0, with the menu telling why and the started
 * configuration back, when it cannot be started.
 */
static int
start_chosen(
	struct loader_context *context,
	struct discovered_volume *discovered,
	struct zbl_uefi_kern_config *configuration,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	struct zbl6_framebuffer *framebuffer,
	struct zbl_uefi_framebuffer_mapping *mapping)
{
	const struct zbl_config *chosen;
	const char *refusal;
	EFI_STATUS status;
	unsigned hold_seconds;

	/* The text the menu made goes the way a file's text goes. */
	chosen = zbl_menu_result(&boot_menu);
	refusal = "These settings cannot be used.";
	status = EFI_LOAD_ERROR;
	if (chosen != 0)
		status = parse_configuration(context,
					     discovered,
					     ZBL_UEFI_CONFIG_FILE_ZEDBSD,
					     chosen->text,
					     chosen->size,
					     configuration,
					     &hold_seconds);

	/* Its video mode; the menu's boot takes no boot key. */
	if (!EFI_ERROR(status)) {
		refusal = "This screen has no mode of that size.";
		status = prepare_screen(context, discovered, configuration, gop, framebuffer, mapping);
	}

	/* What cannot be started leaves the menu up. */
	if (EFI_ERROR(status)) {
		byte_copy(configuration, &started_configuration, sizeof(*configuration));
		byte_copy(&discovered->root_files, &started_root_files, sizeof(discovered->root_files));
		zbl_menu_refuse(&boot_menu, refusal);
		return 0;
	}

	/* Succeeded: this configuration is booted. */
	tell_booted(context, discovered, configuration);
	return 1;
}

/* Clears bytes without the C library. */
static void
byte_zero(
	void *pointer,
	UINTN size)
{
	uint8_t *bytes;

	/* Clears the bytes one at a time. */
	bytes = pointer;
	while (size != 0) {
		*bytes = 0;
		bytes++;
		size--;
	}
}

/* Copies bytes without the C library. */
static void
byte_copy(
	void *destination,
	const void *source,
	UINTN size)
{
	uint8_t *out;
	const uint8_t *in;

	/* Copies the bytes one at a time, front to back. */
	out = destination;
	in = source;
	while (size != 0) {
		*out = *in;
		out++;
		in++;
		size--;
	}
}

/* Reports whether two pieces of memory hold the same bytes. */
static int
bytes_equal(
	const void *left,
	const void *right,
	UINTN size)
{
	const uint8_t *one;
	const uint8_t *other;
	UINTN index;

	/* Each byte. */
	one = left;
	other = right;
	for (index = 0U; index < size; index++) {
		if (one[index] != other[index])
			return 0;
	}

	/* Succeeded: they are the same. */
	return 1;
}

/* Reports whether two GUIDs are equal. */
static int
guid_equal(
	const EFI_GUID *left,
	const EFI_GUID *right)
{
	const uint8_t *a;
	const uint8_t *b;
	UINTN index;

	/* Compares the GUIDs byte by byte. */
	a = (const void *)left;
	b = (const void *)right;
	for (index = 0; index < sizeof(*left); index++) {
		if (a[index] != b[index])
			return 0;
	}

	/* Succeeded: the GUIDs are equal. */
	return 1;
}

/* Finds the ACPI RSDP among the firmware's configuration tables, preferring ACPI 2.0's. */
static uint64_t
find_acpi_rsdp(
	const EFI_SYSTEM_TABLE *system)
{
	const EFI_CONFIGURATION_TABLE *entry;
	UINTN index;
	void *acpi10;
	int is_acpi20;
	int is_acpi10;

	/* No ACPI 1.0 table seen yet. */
	acpi10 = 0;

	/* Refuses a missing or unbounded table list. */
	if (system->ConfigurationTable == 0 ||
	    system->NumberOfTableEntries > 1024U)
		return 0;

	/* Looks at each configuration table. */
	for (index = 0; index < system->NumberOfTableEntries; index++) {
		/* The ACPI 2.0 RSDP is taken at once. */
		entry = &system->ConfigurationTable[index];
		is_acpi20 = guid_equal(&entry->VendorGuid, &EFI_ACPI_20_TABLE_GUID);
		if (is_acpi20)
			return (uint64_t)(uintptr_t)entry->VendorTable;

		/* An ACPI 1.0 RSDP is kept in case no 2.0 one comes. */
		is_acpi10 = guid_equal(&entry->VendorGuid, &EFI_ACPI_TABLE_GUID);
		if (is_acpi10)
			acpi10 = entry->VendorTable;
	}

	/* Reports the ACPI 1.0 RSDP, or zero when there is none. */
	return (uint64_t)(uintptr_t)acpi10;
}

/*
 * Writes an ASCII string to the console, or keeps it back.  The console is the
 * loader's text screen with the serial consoles while kmsg=console goes on
 * under it, else the firmware's.
 */
static void
console_ascii(
	struct loader_context *context,
	const char *string)
{
	unsigned index;
	int written;

	/* Kept back until something needs the text read. */
	if (context->quiet_console) {
		console_hold(string);
		return;
	}

	if (context->console_screen) {
		written = zbl_uefi_text_view_write(&context->console_view, string);
		if (written) {
			/* A serial console that fails or refuses the words is not retried. */
			for (index = 0U; index < context->serial_count; index++)
				console_output(context->serial_consoles[index], string);
			context->screen_used = 1;
			return;
		}

		/* A screen that cannot be written any more: the firmware's console takes over. */
		console_screen_close(context);
	}

	/* A firmware without a text console shows nothing. */
	if (context->system->ConOut == 0 ||
	    context->system->ConOut->OutputString == 0)
		return;

	/* The text draws over what is on the screen. */
	context->screen_used = 1;
	zbl_uefi_text_view_forget();
	console_output(context->system->ConOut, string);
}

/* Writes a string to one of the firmware's text outputs, in UTF-16 with CRLF line ends. */
static void
console_output(
	EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *output,
	const char *string)
{
	CHAR16 buffer[128];
	UINTN used;

	used = 0;

	/* Converts the string, writing out each full buffer. */
	while (*string != 0) {
		/* A line feed is preceded by a carriage return. */
		if (*string == '\n' && used + 2U < 128U) {
			buffer[used] = '\r';
			used++;
		}

		/* Takes the character. */
		buffer[used] = (uint8_t)*string;
		used++;
		string++;

		/*
		 * Writes out a full buffer.  A carriage return can carry the count
		 * past 126 to 127, so the test is not for equality; the terminator
		 * then still fits at index 127.
		 */
		if (used >= 126U) {
			buffer[used] = 0;
			output->OutputString(output, buffer);
			used = 0;
		}
	}

	/* Writes out the rest. */
	buffer[used] = 0;
	output->OutputString(output, buffer);
}

/*
 * Turns the text to the loader's text screen, under what it shows, and writes
 * out what was kept back.  Returns 0, changing nothing, when the screen cannot
 * be written.
 */
static int
console_screen_open(
	struct loader_context *context,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop)
{
	int opened;

	/* A row's storage, taken before the memory map so that it stays in it. */
	opened = zbl_uefi_text_view_console(&context->console_view, context->boot, gop);
	if (!opened)
		return 0;

	console_serial_find(context);
	context->console_screen = 1;
	console_flush(context);

	/* Succeeded: the text goes on the screen. */
	return 1;
}

/* Turns the text back to the firmware's console; the screen stays as it is. */
static void
console_screen_close(
	struct loader_context *context)
{
	if (!context->console_screen)
		return;

	zbl_uefi_text_view_close(&context->console_view);
	context->console_screen = 0;
}

/*
 * Takes the serial consoles that the firmware's combined console writes to:
 * the text outputs that carry its mark and sit on a serial line.  A firmware
 * that marks none gets the text on the screen only.
 */
static void
console_serial_find(
	struct loader_context *context)
{
	EFI_BOOT_SERVICES *boot;
	EFI_HANDLE *handles;
	EFI_STATUS status;
	void *interface;
	UINTN count;
	UINTN index;

	boot = context->boot;
	context->serial_count = 0U;

	/* Every text output; without one, or without a way to ask, there is none. */
	if (boot->LocateHandleBuffer == 0 || boot->HandleProtocol == 0)
		return;
	handles = 0;
	count = 0U;
	status = boot->LocateHandleBuffer(ByProtocol, &EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_GUID, 0, &count, &handles);
	if (EFI_ERROR(status) || handles == 0)
		return;

	for (index = 0U; index < count && context->serial_count < CONSOLE_SERIAL_MAX; index++) {
		/* One the combined console does not write to is left alone. */
		status = boot->HandleProtocol(handles[index], &EFI_CONSOLE_OUT_DEVICE_GUID, &interface);
		if (EFI_ERROR(status))
			continue;

		/* A screen's console is not a serial line. */
		status = boot->HandleProtocol(handles[index], &EFI_DEVICE_PATH_PROTOCOL_GUID, &interface);
		if (EFI_ERROR(status) || !console_path_is_serial(interface))
			continue;

		status = boot->HandleProtocol(handles[index], &EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_GUID, &interface);
		if (EFI_ERROR(status) || interface == 0)
			continue;
		context->serial_consoles[context->serial_count] = interface;
		context->serial_count++;
	}

	/* The list of handles is the loader's to give back. */
	(void)boot->FreePool(handles);
}

/* Reports whether a device path goes through a serial line. */
static int
console_path_is_serial(
	const EFI_DEVICE_PATH_PROTOCOL *path)
{
	const uint8_t *node;
	UINTN length;
	unsigned seen;

	if (path == 0)
		return 0;

	/* Node by node to the end node; the count bounds a path that never ends. */
	node = (const uint8_t *)path;
	for (seen = 0U; seen < 32U; seen++) {
		path = (const EFI_DEVICE_PATH_PROTOCOL *)(const void *)node;
		if (path->Type == DEVICE_PATH_END_TYPE)
			return 0;
		if (path->Type == DEVICE_PATH_MESSAGING && path->SubType == DEVICE_PATH_UART)
			return 1;
		length = (UINTN)path->Length[0] | (UINTN)path->Length[1] << 8;
		if (length < sizeof(*path))
			return 0;
		node += length;
	}
	return 0;
}

/* Keeps a string back, dropping the oldest bytes when there is no room. */
static void
console_hold(
	const char *string)
{
	UINTN at;

	for (; *string != 0; string++) {
		/* A full ring gives up its oldest byte. */
		if (held_length == CONSOLE_HOLD_BYTES) {
			held_start = (held_start + 1U) % CONSOLE_HOLD_BYTES;
			held_length--;
		}

		at = (held_start + held_length) % CONSOLE_HOLD_BYTES;
		held_text[at] = *string;
		held_length++;
	}
}

/* Writes out the text kept back and lets the console flow from now on. */
static void
console_flush(
	struct loader_context *context)
{
	char chunk[128];
	UINTN used;

	/* Flows first, so writing the chunks does not keep them again. */
	context->quiet_console = 0;

	used = 0;
	while (held_length != 0U) {
		chunk[used] = held_text[held_start];
		used++;
		held_start = (held_start + 1U) % CONSOLE_HOLD_BYTES;
		held_length--;
		if (used == sizeof(chunk) - 1U || held_length == 0U) {
			chunk[used] = 0;
			console_ascii(context, chunk);
			used = 0;
		}
	}
}

/*
 * Clears the display for the firmware's text when the loader's own text screen
 * is on it, which the firmware would write over.  Text the firmware has already
 * written stays, and so does everything when it cannot clear.  Where the
 * loader's text was flowing on the screen, the rows it showed are written again
 * on the firmware's console, so that what led to the failure can be read.
 */
static void
console_clear_drawn(
	struct loader_context *context)
{
	const struct zbl_uefi_text_screen *screen;
	char line[ZBL_TEXT_COLUMNS + 2U];
	unsigned row;
	unsigned column;
	unsigned end;
	unsigned rows;

	/* Only the loader's text screen is in the way. */
	screen = zbl_uefi_text_view_screen();
	if (screen == 0)
		return;

	/* A firmware without a way to clear writes over the screen. */
	if (context->system->ConOut == 0 || context->system->ConOut->ClearScreen == 0)
		return;

	/* The result is not looked at: the text is written either way. */
	(void)context->system->ConOut->ClearScreen(context->system->ConOut);
	zbl_uefi_text_view_forget();
	if (!context->console_screen)
		return;
	console_screen_close(context);

	/* The rows down to the last one that holds a character. */
	rows = 0U;
	for (row = 0U; row < screen->layout.rows; row++) {
		for (column = 0U; column < screen->layout.columns; column++) {
			if (screen->text[row][column] != ' ')
				rows = row + 1U;
		}
	}

	/* Each row without the spaces at its end. */
	for (row = 0U; row < rows; row++) {
		end = 0U;
		for (column = 0U; column < screen->layout.columns; column++) {
			line[column] = (char)screen->text[row][column];
			if (line[column] != ' ')
				end = column + 1U;
		}
		line[end] = '\n';
		line[end + 1U] = 0;
		console_ascii(context, line);
	}
}

/* Writes a label and a 64-bit value in hexadecimal on its own line. */
static void
console_hex64(
	struct loader_context *context,
	const char *label,
	uint64_t value)
{
	/* The hexadecimal digits. */
	static const char digits[] = "0123456789abcdef";
	char message[64];
	UINTN used;
	int shift;

	/* Copies the label. */
	used = 0;
	while (*label != 0 && used + 1U < sizeof(message)) {
		message[used] = *label;
		used++;
		label++;
	}

	/* Stops on a label too long to leave room for the value. */
	if (used + 20U >= sizeof(message)) {
		console_flush(context);
		halt();
	}

	/* Appends 0x and the sixteen digits. */
	message[used] = '0';
	used++;
	message[used] = 'x';
	used++;
	for (shift = 60; shift >= 0; shift -= 4) {
		message[used] = digits[(value >> shift) & 15U];
		used++;
	}

	/* Ends the line. */
	message[used] = '\n';
	used++;
	message[used] = 0;

	/* Writes the message. */
	console_ascii(context, message);
}

/*
 * Leave a firmware-independent, photographable progress code in the GOP
 * framebuffer.  Stage one clears the panel and every stage adds one white
 * block.  Later code duplicates this exact geometry after the CR3 switch and
 * at the first kernel instruction.
 */
static void
framebuffer_stage(
	const struct zbl6_framebuffer *framebuffer,
	unsigned stage)
{
	volatile uint32_t *pixels;
	unsigned block;
	unsigned origin_x;
	unsigned x;
	unsigned y;

	/* Views the framebuffer as pixels. */
	pixels = (volatile uint32_t *)(uintptr_t)framebuffer->physical_base;

	/* Stops on a stage beyond the four blocks or a screen smaller than the panel. */
	if (stage == 0 ||
	    stage > 4U ||
	    framebuffer->width < DIAGNOSTIC_PANEL_WIDTH ||
	    framebuffer->height < DIAGNOSTIC_PANEL_HEIGHT)
		halt();

	/* The first stage clears the panel in the top-right corner. */
	origin_x = framebuffer->width - DIAGNOSTIC_PANEL_WIDTH;
	if (stage == 1U) {
		for (y = 0; y < DIAGNOSTIC_PANEL_HEIGHT; y++) {
			for (x = 0; x < DIAGNOSTIC_PANEL_WIDTH; x++) {
				pixels[(uint64_t)y * framebuffer->stride + origin_x + x] = 0;
			}
		}
	}

	/* Draws the stage's white block. */
	block = stage - 1U;
	for (y = 0; y < DIAGNOSTIC_BLOCK_HEIGHT; y++) {
		for (x = 0; x < DIAGNOSTIC_BLOCK_WIDTH; x++) {
			pixels[(uint64_t)(y + DIAGNOSTIC_MARGIN) * framebuffer->stride +
			       origin_x +
			       DIAGNOSTIC_MARGIN +
			       block * (DIAGNOSTIC_BLOCK_WIDTH + DIAGNOSTIC_BLOCK_GAP) +
			       x] = DIAGNOSTIC_PIXEL;
		}
	}

	/* Makes the stores visible before anything else happens. */
	__asm__ volatile("sfence" : : : "memory");
}

/* Shows a memory map refusal after ExitBootServices as small blocks, one for each step of the result code. */
static void
framebuffer_map_error(
	const struct zbl6_framebuffer *framebuffer,
	enum zbl_memory_result result)
{
	volatile uint32_t *pixels;
	unsigned block;
	unsigned origin_x;
	unsigned x;
	unsigned y;

	/* Views the framebuffer as pixels. */
	pixels = (volatile uint32_t *)(uintptr_t)framebuffer->physical_base;

	/* A code outside the known refusals is shown as an invalid map. */
	if (result <= ZBL_MEMORY_OK || result > ZBL_MEMORY_OVERLAP)
		result = ZBL_MEMORY_INVALID;

	/* Draws one small block for each step of the code under the progress blocks. */
	origin_x = framebuffer->width - DIAGNOSTIC_PANEL_WIDTH;
	for (block = 0; block < (unsigned)result; block++) {
		for (y = 0; y < 6U; y++) {
			for (x = 0; x < 8U; x++) {
				pixels[(uint64_t)(y + 30U) * framebuffer->stride +
				       origin_x + DIAGNOSTIC_MARGIN +
				       block * 12U + x] = DIAGNOSTIC_PIXEL;
			}
		}
	}

	/* Makes the stores visible before the machine stops. */
	__asm__ volatile("sfence" : : : "memory");
}

/*
 * Draws one small block of a row under the progress panel.
 *
 * The runtime step reports each point it passes this way, so a photograph
 * of a machine that stopped shows how far the step got.  The screen is
 * written where the firmware mapped it, which is also true on the
 * temporary page table.
 */
static void
framebuffer_small_mark(
	const struct zbl6_framebuffer *framebuffer,
	unsigned row_y,
	unsigned index,
	uint32_t pixel)
{
	volatile uint32_t *pixels;
	unsigned origin_x;
	unsigned x;
	unsigned y;

	/* Leaves a screen too small for the panel alone, as the progress blocks do. */
	if (framebuffer->width < DIAGNOSTIC_PANEL_WIDTH ||
	    framebuffer->height < SMALL_MARK_STATUS_ROW + SMALL_MARK_HEIGHT)
		return;

	/* Views the framebuffer as pixels. */
	pixels = (volatile uint32_t *)(uintptr_t)framebuffer->physical_base;

	/* Draws the block in its place in the row. */
	origin_x = framebuffer->width - DIAGNOSTIC_PANEL_WIDTH;
	for (y = 0; y < SMALL_MARK_HEIGHT; y++) {
		for (x = 0; x < SMALL_MARK_WIDTH; x++) {
			pixels[(uint64_t)(y + row_y) * framebuffer->stride +
			       origin_x + DIAGNOSTIC_MARGIN +
			       index * SMALL_MARK_PITCH + x] = pixel;
		}
	}

	/* Makes the stores visible before anything else happens. */
	__asm__ volatile("sfence" : : : "memory");
}

/*
 * Shows why the runtime services were not moved.
 *
 * One block for each step of the reason code goes under the panel; a
 * firmware refusal also shows the low eight bits of its status, bit zero
 * first, a lit block for a set bit and a dim one for a clear bit.
 */
static void
framebuffer_runtime_reason(
	const struct zbl6_framebuffer *framebuffer,
	uint32_t status)
{
	uint32_t code;
	uint32_t detail;
	unsigned index;

	/* Draws one block for each step of the reason code. */
	code = ZBL6_UEFI_RUNTIME_STATUS_CODE(status);
	for (index = 0; index < code; index++)
		framebuffer_small_mark(framebuffer, SMALL_MARK_REASON_ROW, index, DIAGNOSTIC_PIXEL);

	/* Only a refusal by the firmware carries a status to show. */
	if (code != ZBL6_UEFI_RUNTIME_STATUS_REFUSED)
		return;

	/* Draws the low eight bits of the firmware's status. */
	detail = ZBL6_UEFI_RUNTIME_STATUS_DETAIL(status);
	for (index = 0; index < 8U; index++) {
		if (((detail >> index) & 1U) != 0U)
			framebuffer_small_mark(framebuffer, SMALL_MARK_STATUS_ROW, index, DIAGNOSTIC_PIXEL);
		else
			framebuffer_small_mark(framebuffer, SMALL_MARK_STATUS_ROW, index, SMALL_MARK_DIM_PIXEL);
	}
}

/* Stops the machine. */
static void __attribute__((noreturn))
halt(
	void)
{
	/* Halts with interrupts off, again after any NMI. */
	for (;;) {
		__asm__ volatile("cli; hlt");
	}
}

/* Writes an operation's name and the status it returned. */
static void
console_status(
	struct loader_context *context,
	const char *operation,
	EFI_STATUS status)
{
	char message[96];
	/* The hexadecimal digits. */
	static const char digits[] = "0123456789abcdef";
	UINTN index;
	int shift;

	/* Copies the operation's name. */
	index = 0;
	while (*operation != 0 && index + 1U < sizeof(message)) {
		message[index] = *operation;
		index++;
		operation++;
	}

	/* Appends ": 0x" and the status when there is room. */
	if (index + 20U < sizeof(message)) {
		message[index] = ':';
		index++;
		message[index] = ' ';
		index++;
		message[index] = '0';
		index++;
		message[index] = 'x';
		index++;
		for (shift = 60; shift >= 0; shift -= 4) {
			message[index] = digits[(status >> shift) & 15U];
			index++;
		}

		message[index] = '\n';
		index++;
	}

	/* Writes the message. */
	message[index] = 0;
	console_ascii(context, message);
}

/*
 * Reports the operation that failed and stops the machine.  A start of the
 * one-time configuration restarts it after a time to read the words, since
 * its next start is a usual one.
 */
static void __attribute__((noreturn))
fail_status(
	struct loader_context *context,
	const char *operation,
	EFI_STATUS status)
{
	/* What was kept back is shown before the error that stops the boot, over the logo too. */
	console_clear_drawn(context);
	console_flush(context);
	console_status(context, operation, status);
	if (context->once_used || context->once_failed) {
		console_ascii(context, "loader: restarting with the usual settings in 60 seconds\n");
		hold_screen(context, ZBL_MENU_SECONDS);
		zbl_uefi_reset_system(context->system, ZBL_UEFI_RESET_RESTART);
	}

	/* Nothing else can be done. */
	halt();
}

/* Keeps why a step failed, cutting the operation's name to fit. */
static void
failure_set(
	struct loader_failure *failure,
	const char *operation,
	EFI_STATUS status)
{
	UINTN index;

	/* Copies the operation's name, as much of it as fits. */
	for (index = 0; operation[index] != 0 && index + 1U < sizeof(failure->operation); index++)
		failure->operation[index] = operation[index];

	/* Ends the name and keeps the status. */
	failure->operation[index] = 0;
	failure->status = status;
}

/* Keeps why the root partition cannot be read. */
static void
failure_set_root(
	struct loader_failure *failure,
	const char *reason)
{
	UINTN index;

	/* Starts with the prefix of the message. */
	failure_set(failure, ROOT_FAILURE_PREFIX, EFI_LOAD_ERROR);
	for (index = 0; failure->operation[index] != 0; index++)
		;

	/* Appends the reason, as much of it as fits. */
	while (*reason != 0 && index + 1U < sizeof(failure->operation)) {
		failure->operation[index] = *reason;
		index++;
		reason++;
	}

	/* Ends the message. */
	failure->operation[index] = 0;
}

/* Reads exactly size bytes of a file from a position. */
static EFI_STATUS
read_exact(
	EFI_FILE_PROTOCOL *file,
	UINT64 position,
	void *buffer,
	UINTN size)
{
	EFI_STATUS status;
	uint8_t *cursor;
	UINTN amount;

	/* Moves to the position. */
	cursor = buffer;
	status = file->SetPosition(file, position);
	if (EFI_ERROR(status))
		return status;

	/* Reads until every byte is in, refusing a short or long read. */
	while (size != 0) {
		/* Reads as much as remains. */
		amount = size;
		status = file->Read(file, &amount, cursor);
		if (EFI_ERROR(status))
			return status;

		/* Refuses the end of the file before the bytes, and a firmware that read more than asked. */
		if (amount == 0 || amount > size)
			return EFI_LOAD_ERROR;

		/* Moves past what was read. */
		cursor += amount;
		size -= amount;
	}

	/* Succeeded: the buffer holds the bytes. */
	return EFI_SUCCESS;
}

/* Closes one file, refusing a protocol without Close. */
static EFI_STATUS
close_file(
	EFI_FILE_PROTOCOL *file)
{
	EFI_STATUS status;

	/* A protocol without Close cannot release the file. */
	if (file->Close == 0)
		return EFI_INVALID_PARAMETER;

	/* Closes the file. */
	status = file->Close(file);
	if (EFI_ERROR(status))
		return status;

	/* Succeeded: the file is closed. */
	return EFI_SUCCESS;
}

/* Closes a file and its volume's root, reporting the first failure. */
static EFI_STATUS
close_file_pair(
	EFI_FILE_PROTOCOL *file,
	EFI_FILE_PROTOCOL *root)
{
	EFI_STATUS first;
	EFI_STATUS status;

	/* Closes the file first. */
	first = EFI_SUCCESS;
	if (file != 0) {
		status = close_file(file);
		if (EFI_ERROR(status))
			first = status;
	}

	/* Closes the root even when the file failed, keeping the first failure. */
	if (root != 0) {
		status = close_file(root);
		if (!EFI_ERROR(first) && EFI_ERROR(status))
			first = status;
	}

	/* Reports the first failure. */
	if (EFI_ERROR(first))
		return first;

	/* Succeeded: both are closed. */
	return EFI_SUCCESS;
}

/* Closes the files the selection still holds. */
static EFI_STATUS
release_selection(
	struct zbl_uefi_volume_selection *selection)
{
	struct zbl_uefi_volume_match match;
	EFI_STATUS status;
	int taken;

	/* A selection without a match holds nothing. */
	taken = zbl_uefi_volume_selection_take(selection, &match);
	if (!taken)
		return EFI_SUCCESS;

	/* Closes the match's configuration file and root. */
	status = close_file_pair((EFI_FILE_PROTOCOL *)match.config, (EFI_FILE_PROTOCOL *)match.root);
	if (EFI_ERROR(status))
		return status;

	/* Succeeded: the selection holds nothing. */
	return EFI_SUCCESS;
}

/* Releases the selection and reports why discovery stopped, or the cleanup's failure. */
static EFI_STATUS
discovery_abort(
	struct zbl_uefi_volume_selection *selection,
	EFI_STATUS status)
{
	EFI_STATUS cleanup;

	/* Reports a failed cleanup in place of the reason. */
	cleanup = release_selection(selection);
	if (EFI_ERROR(cleanup))
		return cleanup;

	/* Reports the reason discovery stopped. */
	return status;
}

/* Reports a regular file's size, refusing a directory. */
static EFI_STATUS
regular_file_size(
	EFI_FILE_PROTOCOL *file,
	UINT64 *file_size)
{
	EFI_FILE_INFO *info;
	const UINTN minimum = __builtin_offsetof(EFI_FILE_INFO, FileName) + sizeof(CHAR16);
	EFI_STATUS status;
	UINTN required;

	/* Views the shared buffer as the file's information. */
	info = (EFI_FILE_INFO *)(void *)file_info_buffer;
	required = 0U;

	/* Refuses a missing file, protocol or result. */
	if (file == 0 || file->GetInfo == 0 || file_size == 0)
		return EFI_INVALID_PARAMETER;

	/* Asks how large the information is; a firmware that answers otherwise is refused. */
	status = file->GetInfo(file, &EFI_FILE_INFO_ID, &required, 0);
	if (status != EFI_BUFFER_TOO_SMALL || required < minimum) {
		if (EFI_ERROR(status))
			return status;

		return EFI_DEVICE_ERROR;
	}

	/* Refuses information larger than the buffer. */
	if (required > sizeof(file_info_buffer))
		return EFI_BAD_BUFFER_SIZE;

	/* Reads the information into the cleared buffer. */
	byte_zero(file_info_buffer, required);
	status = file->GetInfo(file, &EFI_FILE_INFO_ID, &required, file_info_buffer);
	if (EFI_ERROR(status))
		return status;

	/* Refuses information whose sizes disagree. */
	if (required < minimum ||
	    info->Size < minimum ||
	    info->Size > required)
		return EFI_DEVICE_ERROR;

	/* Refuses a directory. */
	if ((info->Attribute & EFI_FILE_DIRECTORY) != 0U)
		return EFI_UNSUPPORTED;

	/* Publishes the size. */
	*file_size = info->FileSize;

	/* Succeeded: the file is a regular file of that size. */
	return EFI_SUCCESS;
}

/* Reports whether a file can be sized and read, leaving it at its start. */
static EFI_STATUS
probe_readable_file(
	EFI_FILE_PROTOCOL *file)
{
	EFI_STATUS status;
	UINTN amount;
	UINT64 file_size;
	uint8_t byte;

	/* Reads at most one byte. */
	amount = 1U;

	/* Refuses a protocol without the services the loader uses. */
	if (file == 0 ||
	    file->Read == 0 ||
	    file->SetPosition == 0 ||
	    file->Close == 0)
		return EFI_INVALID_PARAMETER;

	/* Refuses a directory and a file whose size cannot be read. */
	status = regular_file_size(file, &file_size);
	if (EFI_ERROR(status))
		return status;

	/* Only the check matters here, not the size. */
	(void)file_size;

	/* Moves to the start. */
	status = file->SetPosition(file, 0U);
	if (EFI_ERROR(status))
		return status;

	/* Reads the first byte. */
	status = file->Read(file, &amount, &byte);
	if (EFI_ERROR(status))
		return status;

	/* Refuses a firmware that read more than asked. */
	if (amount > 1U)
		return EFI_DEVICE_ERROR;

	/* Moves back to the start for the real read. */
	status = file->SetPosition(file, 0U);
	if (EFI_ERROR(status))
		return status;

	/* Succeeded: the file is readable. */
	return EFI_SUCCESS;
}

/* Reads a whole file into a buffer, stopping when the buffer is full. */
static EFI_STATUS
read_bounded_file(
	EFI_FILE_PROTOCOL *file,
	void *buffer,
	UINTN capacity,
	UINTN *size)
{
	EFI_STATUS status;
	uint8_t *bytes;
	UINTN used;
	UINTN amount;

	/* Views the buffer as bytes. */
	bytes = buffer;
	used = 0U;

	/* Refuses missing services and buffers. */
	if (file == 0 ||
	    file->Read == 0 ||
	    file->SetPosition == 0 ||
	    buffer == 0 ||
	    capacity == 0U ||
	    size == 0)
		return EFI_INVALID_PARAMETER;

	/* Moves to the start. */
	*size = 0U;
	status = file->SetPosition(file, 0U);
	if (EFI_ERROR(status))
		return status;

	/* Reads until the end of the file or a full buffer. */
	while (used < capacity) {
		/* Reads as much as the buffer has room for. */
		amount = capacity - used;
		status = file->Read(file, &amount, bytes + used);
		if (EFI_ERROR(status))
			return status;

		/* Refuses a firmware that read more than asked. */
		if (amount > capacity - used)
			return EFI_DEVICE_ERROR;

		/* The end of the file. */
		if (amount == 0U)
			break;

		used += amount;
	}

	/* Publishes the size read. */
	*size = used;

	/* Succeeded: the buffer holds the file, or its first capacity bytes. */
	return EFI_SUCCESS;
}

/* Converts a relative slash path to a UTF-16 backslash path from the volume's root. */
static int
kernel_path_utf16(
	const char *source,
	CHAR16 output[KERNEL_PATH_CHAR16_STORAGE])
{
	UINTN length;

	/* Starts at the volume's root. */
	length = 0U;

	/* Refuses a missing path or output. */
	if (source == 0 || output == 0)
		return 0;

	/* Copies each character after the leading backslash, turning slashes into backslashes. */
	output[0] = '\\';
	while (source[length] != 0) {
		/* Refuses a path too long for the output. */
		if (length >= ZBL_KERN_CONFIG_KERNEL_PATH_MAX)
			return 0;

		/* A slash separates directories as a backslash does on the firmware. */
		if (source[length] == '/')
			output[length + 1U] = '\\';
		else
			output[length + 1U] = (uint8_t)source[length];

		length++;
	}

	/* Refuses an empty path. */
	if (length == 0U)
		return 0;

	/* Terminates the path. */
	output[length + 1U] = 0;

	/* Succeeded: the output holds the path. */
	return 1;
}

/* Writes why a candidate volume was passed over. */
static void
console_candidate_result(
	struct loader_context *context,
	const char *label,
	UINTN order,
	const char *result)
{
	/* Writes the candidate's place in the order and the result's name. */
	console_hex64(context, label, order);
	console_ascii(context, "loader: config detail: ");
	console_ascii(context, result);
	console_ascii(context, "\n");
}

/* Reports whether a candidate's medium has a block size and alignment the boot sector buffer meets. */
static int
block_media_usable(
	const EFI_BLOCK_IO_MEDIA *media)
{
	/* The block size is zero or larger than the buffer, or the medium has no last block. */
	if (media->BlockSize == 0U ||
	    media->BlockSize > sizeof(boot_sector) ||
	    media->LastBlock == UINT64_MAX)
		return 0;

	/* An alignment requirement must be a power of two the buffer meets. */
	if (media->IoAlign > 1U &&
	    ((media->IoAlign & (media->IoAlign - 1U)) != 0U ||
	     media->IoAlign > BOOT_SECTOR_BUFFER ||
	     ((uintptr_t)boot_sector & (media->IoAlign - 1U)) != 0U))
		return 0;

	/* Succeeded: the boot sector can be read into the buffer. */
	return 1;
}

/*
 * Opens one marker file of a volume and checks that it can be read.
 *
 * *file is the open file when the open succeeded, whether or not the check
 * did, and 0 when it did not.
 */
static EFI_STATUS
open_marker_file(
	EFI_FILE_PROTOCOL *root,
	const CHAR16 *path,
	EFI_FILE_PROTOCOL **file)
{
	EFI_FILE_PROTOCOL *opened;
	EFI_STATUS status;

	/* Asks for the file. */
	*file = 0;
	opened = 0;
	status = root->Open(root, &opened, path, EFI_FILE_MODE_READ, 0U);
	if (EFI_ERROR(status) || opened == 0) {
		/* A handle given with an error is closed here: nothing was opened for the caller. */
		if (opened != 0)
			(void)close_file(opened);

		/* A success without a file is a failure of the firmware. */
		if (!EFI_ERROR(status))
			status = EFI_INVALID_PARAMETER;

		return status;
	}

	/* The file is the caller's to close from here on. */
	*file = opened;

	/* A directory or a file that cannot be read marks nothing. */
	status = probe_readable_file(opened);
	if (EFI_ERROR(status))
		return status;

	/* Succeeded: the file is there and can be read. */
	return EFI_SUCCESS;
}

/*
 * Opens zedtry.cfg of a volume that also has zedtry.ok: settings that were
 * confirmed, whose copy to zedbsd.cfg was cut short.  Returns 0 when either
 * is missing.
 */
static EFI_FILE_PROTOCOL *
open_confirmed_trial(
	EFI_FILE_PROTOCOL *root)
{
	EFI_FILE_PROTOCOL *mark;
	EFI_FILE_PROTOCOL *trial;
	EFI_STATUS status;

	/* The mark has to be there. */
	mark = 0;
	status = root->Open(root, &mark, zbl_uefi_mark_path, EFI_FILE_MODE_READ, 0U);
	if (EFI_ERROR(status) || mark == 0) {
		if (mark != 0)
			(void)close_file(mark);
		return 0;
	}

	/* And so does the trial; the mark is not needed open any longer. */
	trial = 0;
	status = root->Open(root, &trial, zbl_uefi_trial_path, EFI_FILE_MODE_READ, 0U);
	(void)close_file(mark);
	if (EFI_ERROR(status) || trial == 0) {
		if (trial != 0)
			(void)close_file(trial);
		return 0;
	}

	/* Succeeded: the trial marks the volume. */
	return trial;
}

/*
 * Opens the file that marks a volume as the one to boot from.
 *
 * The first search takes zedbsd.cfg, or else zedtry.cfg beside zedtry.ok;
 * the second takes zedbsd.bak.  On a failure the status is that of the
 * configuration asked for first, and *file is its open file when it opened
 * but cannot be read, 0 otherwise.
 */
static EFI_STATUS
open_volume_marker(
	EFI_FILE_PROTOCOL *root,
	enum volume_marker marker,
	EFI_FILE_PROTOCOL **file)
{
	EFI_FILE_PROTOCOL *trial;
	EFI_STATUS status;

	/* The second search looks for the backup alone. */
	if (marker == VOLUME_MARKER_BACKUP) {
		status = open_marker_file(root, zbl_uefi_backup_path, file);
		return status;
	}

	/* The configuration marks the volume when it can be read. */
	status = open_marker_file(root, kern_config_path, file);
	if (!EFI_ERROR(status))
		return status;

	/* Confirmed settings mark it when it cannot. */
	trial = open_confirmed_trial(root);
	if (trial == 0)
		return status;

	/* The unreadable configuration is not kept open. */
	if (*file != 0)
		(void)close_file(*file);
	*file = trial;

	/* Succeeded: the confirmed trial marks the volume. */
	return EFI_SUCCESS;
}

/*
 * Examines one candidate volume and records it when it holds the marker of
 * this search.
 *
 * A candidate that is not usable is reported and passed over with
 * EFI_SUCCESS.  Only a failure that ends the whole discovery is returned as
 * an error, after the selection has been released.
 */
static EFI_STATUS
examine_candidate(
	struct loader_context *context,
	EFI_HANDLE handle,
	size_t order,
	enum volume_marker marker,
	const struct zbl_uefi_partition_path *loaded_path,
	struct zbl_uefi_volume_selection *selection,
	struct zbl_uefi_partition_path *selected_path)
{
	EFI_BOOT_SERVICES *boot;
	EFI_DEVICE_PATH_PROTOCOL *device_path;
	EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *filesystem;
	EFI_BLOCK_IO_PROTOCOL *block;
	EFI_BLOCK_IO_MEDIA *media;
	EFI_FILE_PROTOCOL *root;
	EFI_FILE_PROTOCOL *config;
	struct zbl_uefi_partition_path path;
	struct zbl_uefi_fat_info fat;
	EFI_STATUS status;
	EFI_STATUS close_status;
	EFI_STATUS reported;
	enum zbl_uefi_device_path_result path_result;
	enum zbl_uefi_fat_result fat_result;
	enum zbl_uefi_volume_match_action action;
	const char *operation;
	int same_disk;
	int usable;
	int opened;

	/* Nothing is open on the candidate yet. */
	boot = context->boot;
	device_path = 0;
	filesystem = 0;
	block = 0;
	root = 0;
	config = 0;

	/* Reads the candidate's device path. */
	status = boot->HandleProtocol(handle, &EFI_DEVICE_PATH_PROTOCOL_GUID, (void **)&device_path);
	if (EFI_ERROR(status)) {
		console_status(context, "loader: config DevicePath", status);
		return EFI_SUCCESS;
	}

	/* Passes over a candidate whose path does not name one partition. */
	path_result = zbl_uefi_partition_path_parse(device_path, ZBL_UEFI_DEVICE_PATH_MAX_BYTES, &path);
	if (path_result != ZBL_UEFI_DEVICE_PATH_OK) {
		console_candidate_result(context, "loader: config path ", order, zbl_uefi_device_path_result_name(path_result));
		return EFI_SUCCESS;
	}

	/* Passes over a partition of another disk. */
	same_disk = zbl_uefi_partition_paths_same_disk(loaded_path, &path);
	if (!same_disk) {
		console_hex64(context, "loader: config on another disk ", order);
		return EFI_SUCCESS;
	}

	/* Finds the candidate's block device. */
	status = boot->HandleProtocol(handle, &EFI_BLOCK_IO_PROTOCOL_GUID, (void **)&block);
	if (EFI_ERROR(status)) {
		console_status(context, "loader: config BlockIO", status);
		return EFI_SUCCESS;
	}

	/* Passes over a block device without a medium or a read service. */
	if (block == 0 || block->Media == 0 || block->ReadBlocks == 0) {
		console_hex64(context, "loader: config invalid block ", order);
		return EFI_SUCCESS;
	}

	/* Passes over an empty drive. */
	media = block->Media;
	if (!media->MediaPresent) {
		console_hex64(context, "loader: config has no media ", order);
		return EFI_SUCCESS;
	}

	/* Passes over a whole disk: only a partition holds the configuration. */
	if (!media->LogicalPartition) {
		console_hex64(context, "loader: config is not a partition ", order);
		return EFI_SUCCESS;
	}

	/* Passes over a medium whose blocks the boot sector buffer cannot take. */
	usable = block_media_usable(media);
	if (!usable) {
		console_hex64(context, "loader: config block bounds ", order);
		return EFI_SUCCESS;
	}

	/* Reads the partition's boot sector. */
	status = block->ReadBlocks(block, media->MediaId, 0U, media->BlockSize, boot_sector);
	if (EFI_ERROR(status)) {
		/* A changed medium is told apart from a failed read. */
		if (status == EFI_MEDIA_CHANGED)
			operation = "loader: config media changed";
		else
			operation = "loader: config read BPB";

		console_status(context, operation, status);
		return EFI_SUCCESS;
	}

	/* Passes over a volume that is not FAT16 or FAT32 with a serial. */
	fat_result = zbl_uefi_fat_bpb_parse(boot_sector, media->BlockSize, media->BlockSize, media->LastBlock + 1U, &fat);
	if (fat_result != ZBL_UEFI_FAT_OK) {
		console_candidate_result(context, "loader: config FAT ", order, zbl_uefi_fat_result_name(fat_result));
		return EFI_SUCCESS;
	}

	/* Finds the volume's file system. */
	status = boot->HandleProtocol(handle, &EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID, (void **)&filesystem);
	if (EFI_ERROR(status) ||
	    filesystem == 0 ||
	    filesystem->OpenVolume == 0) {
		/* Reports the firmware's error, or a file system without OpenVolume. */
		reported = EFI_INVALID_PARAMETER;
		if (EFI_ERROR(status))
			reported = status;

		console_status(context, "loader: config SimpleFS", reported);
		return EFI_SUCCESS;
	}

	/* Opens the volume's root directory. */
	status = filesystem->OpenVolume(filesystem, &root);
	if (EFI_ERROR(status) ||
	    root == 0 ||
	    root->Open == 0 ||
	    root->Close == 0) {
		/* A root that cannot be closed ends the discovery. */
		close_status = close_file_pair(0, root);
		if (EFI_ERROR(close_status)) {
			status = discovery_abort(selection, close_status);
			return status;
		}

		/* Reports the firmware's error, or a root without Open or Close. */
		reported = EFI_INVALID_PARAMETER;
		if (EFI_ERROR(status))
			reported = status;

		console_status(context, "loader: config OpenVolume", reported);
		return EFI_SUCCESS;
	}

	/*
	 * Opens the file that marks the volume to boot from.  Where nothing marks
	 * it, a second top of the volume stands in for the file.
	 */
	if (marker == VOLUME_MARKER_NONE) {
		status = filesystem->OpenVolume(filesystem, &config);
		if (!EFI_ERROR(status) && config == 0)
			status = EFI_INVALID_PARAMETER;
	} else {
		status = open_volume_marker(root, marker, &config);
	}

	/* A candidate without its mark is passed over. */
	if (EFI_ERROR(status)) {
		/* Files that cannot be closed end the discovery. */
		opened = (config != 0);
		close_status = close_file_pair(config, root);
		if (EFI_ERROR(close_status)) {
			status = discovery_abort(selection, close_status);
			return status;
		}

		/* The second search, for a backup alone, is silent about what it misses. */
		if (marker != VOLUME_MARKER_CONFIGURATION)
			return EFI_SUCCESS;

		/* An unreadable file is told apart from a missing one and a failed open. */
		if (opened)
			console_status(context, "loader: config is unreadable", status);
		else if (status == EFI_NOT_FOUND)
			console_hex64(context, "loader: config is missing ", order);
		else
			console_status(context, "loader: config open marker", status);

		return EFI_SUCCESS;
	}

	/* Records the match; an inconsistent selection ends the discovery. */
	action = zbl_uefi_volume_selection_record_match(selection, handle, order, &fat, root, config);
	if (action == ZBL_UEFI_VOLUME_MATCH_INVALID) {
		/* Reports a failed close in place of the inconsistency. */
		close_status = close_file_pair(config, root);
		reported = EFI_LOAD_ERROR;
		if (EFI_ERROR(close_status))
			reported = close_status;

		status = discovery_abort(selection, reported);
		return status;
	}

	/* The first match keeps its files open; a later one closes them. */
	console_hex64(context, "loader: config matches ", order);
	if (action == ZBL_UEFI_VOLUME_MATCH_KEEP) {
		*selected_path = path;
	} else {
		/* Files that cannot be closed end the discovery. */
		close_status = close_file_pair(config, root);
		if (EFI_ERROR(close_status)) {
			status = discovery_abort(selection, close_status);
			return status;
		}
	}

	/* Succeeded: the candidate was examined. */
	return EFI_SUCCESS;
}

/* Examines every candidate, in order, for one kind of marker. */
static EFI_STATUS
search_volumes(
	struct loader_context *context,
	void *const *handles,
	size_t count,
	enum volume_marker marker,
	const struct zbl_uefi_partition_path *loaded_path,
	struct zbl_uefi_volume_selection *selection,
	struct zbl_uefi_partition_path *selected_path)
{
	EFI_STATUS status;
	size_t order;

	/* Each search counts its own matches, in ascending order. */
	zbl_uefi_volume_selection_init(selection);

	/* Examines each candidate. */
	for (order = 0U; order < count; order++) {
		status = examine_candidate(context, handles[order], order, marker, loaded_path, selection, selected_path);
		if (EFI_ERROR(status))
			return status;
	}

	/* Succeeded: every candidate was examined. */
	return EFI_SUCCESS;
}

/*
 * Finds the volume on the boot disk to boot from.
 *
 * The loader's own volume is examined first, then every other volume in the
 * firmware's order.  A volume with zedbsd.cfg, or with confirmed settings in
 * its place, is taken; only when the disk has none is one with zedbsd.bak,
 * so that a volume holding an old backup never wins over one with the
 * configuration.  When several hold the marker, the first one is used.
 */
static EFI_STATUS
discover_config_volume(
	struct loader_context *context,
	const EFI_LOADED_IMAGE_PROTOCOL *loaded,
	struct discovered_volume *discovered)
{
	EFI_BOOT_SERVICES *boot;
	EFI_DEVICE_PATH_PROTOCOL *loaded_device_path;
	struct zbl_uefi_partition_path loaded_path;
	struct zbl_uefi_partition_path selected_path;
	struct zbl_uefi_volume_selection selection;
	EFI_HANDLE *firmware_handles;
	EFI_HANDLE ordered_handles[ZBL_UEFI_VOLUME_MAX_HANDLES];
	UINTN firmware_handle_count;
	size_t ordered_count;
	EFI_STATUS status;
	EFI_STATUS close_status;
	enum zbl_uefi_device_path_result path_result;
	enum zbl_uefi_handle_order_result order_result;
	enum zbl_uefi_volume_selection_result selection_result;

	/* Nothing has been asked of the firmware yet. */
	boot = context->boot;
	loaded_device_path = 0;
	firmware_handles = 0;
	firmware_handle_count = 0U;
	ordered_count = 0U;

	/* Refuses a missing image or result, and boot services without the calls discovery uses. */
	if (loaded == 0 ||
	    discovered == 0 ||
	    loaded->DeviceHandle == 0 ||
	    boot->HandleProtocol == 0 ||
	    boot->LocateHandleBuffer == 0 ||
	    boot->FreePool == 0)
		return EFI_INVALID_PARAMETER;

	/* Starts with an empty result and selection. */
	byte_zero(discovered, sizeof(*discovered));
	byte_zero(&selected_path, sizeof(selected_path));

	/* Reads the device path of the volume the loader was loaded from. */
	status = boot->HandleProtocol(loaded->DeviceHandle, &EFI_DEVICE_PATH_PROTOCOL_GUID, (void **)&loaded_device_path);
	if (EFI_ERROR(status))
		return status;

	/* Refuses a loader that was not loaded from a partition. */
	path_result = zbl_uefi_partition_path_parse(loaded_device_path, ZBL_UEFI_DEVICE_PATH_MAX_BYTES, &loaded_path);
	if (path_result != ZBL_UEFI_DEVICE_PATH_OK) {
		console_ascii(context, "loader: the loaded device path is rejected: ");
		console_ascii(context, zbl_uefi_device_path_result_name(path_result));
		console_ascii(context, "\n");
		return EFI_UNSUPPORTED;
	}

	/* Asks for every volume with a file system; none at all leaves only the loader's own. */
	status = boot->LocateHandleBuffer(ByProtocol,
					  &EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID,
					  0,
					  &firmware_handle_count,
					  &firmware_handles);
	if (status == EFI_NOT_FOUND) {
		/* Gives back a buffer the firmware returned anyway. */
		if (firmware_handles != 0) {
			close_status = boot->FreePool(firmware_handles);
			firmware_handles = 0;
			if (EFI_ERROR(close_status))
				return close_status;
		}

		firmware_handle_count = 0U;
		status = EFI_SUCCESS;
	}

	/* Refuses a failed search, giving back any buffer it returned. */
	if (EFI_ERROR(status)) {
		if (firmware_handles != 0) {
			close_status = boot->FreePool(firmware_handles);
			firmware_handles = 0;
			if (EFI_ERROR(close_status))
				return close_status;
		}

		return status;
	}

	/* Refuses a count without a buffer. */
	if (firmware_handle_count != 0U && firmware_handles == 0)
		return EFI_DEVICE_ERROR;

	/* Orders the handles with the loader's own first. */
	order_result = zbl_uefi_volume_order_handles(loaded->DeviceHandle,
						     (void *const *)firmware_handles,
						     firmware_handle_count,
						     ordered_handles,
						     ZBL_UEFI_VOLUME_MAX_HANDLES,
						     &ordered_count);

	/* Gives back the firmware's buffer. */
	if (firmware_handles != 0) {
		status = boot->FreePool(firmware_handles);
		firmware_handles = 0;
		if (EFI_ERROR(status))
			return status;
	}

	/* Refuses an order that could not be built: a bad list, or too many handles. */
	if (order_result != ZBL_UEFI_HANDLE_ORDER_OK) {
		if (order_result == ZBL_UEFI_HANDLE_ORDER_INVALID_ARGUMENT)
			return EFI_DEVICE_ERROR;

		return EFI_BAD_BUFFER_SIZE;
	}

	/* Looks for the configuration, or confirmed settings, on the disk. */
	status = search_volumes(context, ordered_handles, ordered_count, VOLUME_MARKER_CONFIGURATION, &loaded_path, &selection, &selected_path);
	if (EFI_ERROR(status))
		return status;

	/* Only when no volume has one, looks for a backup. */
	selection_result = zbl_uefi_volume_selection_finish(&selection);
	if (selection_result == ZBL_UEFI_VOLUME_SELECTION_NOT_FOUND) {
		status = search_volumes(context, ordered_handles, ordered_count, VOLUME_MARKER_BACKUP, &loaded_path, &selection, &selected_path);
		if (EFI_ERROR(status))
			return status;

		selection_result = zbl_uefi_volume_selection_finish(&selection);
	}

	/* Refuses a disk without zedbsd.cfg. */
	if (selection_result == ZBL_UEFI_VOLUME_SELECTION_NOT_FOUND) {
		console_ascii(context, "zedbsd.cfg was not found on the boot disk\n");
		return EFI_NOT_FOUND;
	}

	/* Refuses an inconsistent selection. */
	if (selection_result == ZBL_UEFI_VOLUME_SELECTION_INVALID_ARGUMENT) {
		status = discovery_abort(&selection, EFI_LOAD_ERROR);
		return status;
	}

	/* Warns that the first of several files is used. */
	if (selection_result == ZBL_UEFI_VOLUME_SELECTION_MULTIPLE) {
		console_ascii(context, "WARNING: multiple zedbsd.cfg files on the boot disk; using the first\n");
		console_hex64(context, "loader: config match count ", selection.match_count);
	}

	/* Takes the selected volume. */
	status = publish_volume(context, &loaded_path, &selected_path, &selection, discovered);
	if (EFI_ERROR(status))
		return status;

	/* Succeeded: the volume and its files are the caller's. */
	return EFI_SUCCESS;
}

/*
 * Takes the loader's own volume when no volume of the disk has a
 * configuration, so that the failure screen has a volume to read from.  The
 * rules are those of the search for one: the boot disk, FAT16 or FAT32.
 */
static EFI_STATUS
discover_own_volume(
	struct loader_context *context,
	const EFI_LOADED_IMAGE_PROTOCOL *loaded,
	struct discovered_volume *discovered)
{
	EFI_BOOT_SERVICES *boot;
	EFI_DEVICE_PATH_PROTOCOL *loaded_device_path;
	struct zbl_uefi_partition_path loaded_path;
	struct zbl_uefi_partition_path selected_path;
	struct zbl_uefi_volume_selection selection;
	EFI_HANDLE handle;
	EFI_STATUS status;
	enum zbl_uefi_device_path_result path_result;
	enum zbl_uefi_volume_selection_result selection_result;

	/* Starts with an empty result and selection. */
	boot = context->boot;
	loaded_device_path = 0;
	byte_zero(discovered, sizeof(*discovered));
	byte_zero(&selected_path, sizeof(selected_path));

	/* Reads the device path of the volume the loader was loaded from. */
	handle = loaded->DeviceHandle;
	status = boot->HandleProtocol(handle, &EFI_DEVICE_PATH_PROTOCOL_GUID, (void **)&loaded_device_path);
	if (EFI_ERROR(status))
		return status;

	/* Refuses a loader that was not loaded from a partition. */
	path_result = zbl_uefi_partition_path_parse(loaded_device_path, ZBL_UEFI_DEVICE_PATH_MAX_BYTES, &loaded_path);
	if (path_result != ZBL_UEFI_DEVICE_PATH_OK)
		return EFI_UNSUPPORTED;

	/* Examines that volume alone. */
	status = search_volumes(context, &handle, 1U, VOLUME_MARKER_NONE, &loaded_path, &selection, &selected_path);
	if (EFI_ERROR(status))
		return status;

	/* A volume the loader cannot read from is not taken. */
	selection_result = zbl_uefi_volume_selection_finish(&selection);
	if (selection_result == ZBL_UEFI_VOLUME_SELECTION_NOT_FOUND)
		return EFI_NOT_FOUND;

	/* Refuses an inconsistent selection. */
	if (selection_result != ZBL_UEFI_VOLUME_SELECTION_ONE) {
		status = discovery_abort(&selection, EFI_LOAD_ERROR);
		return status;
	}

	/* Takes the volume. */
	status = publish_volume(context, &loaded_path, &selected_path, &selection, discovered);
	if (EFI_ERROR(status))
		return status;
	discovered->unmarked = 1;

	/* Succeeded: the volume is the caller's. */
	return EFI_SUCCESS;
}

/*
 * Records where the loader came from and where the selected volume is, and
 * takes the volume with its open files out of the selection.
 */
static EFI_STATUS
publish_volume(
	struct loader_context *context,
	const struct zbl_uefi_partition_path *loaded_path,
	const struct zbl_uefi_partition_path *selected_path,
	struct zbl_uefi_volume_selection *selection,
	struct discovered_volume *discovered)
{
	struct zbl_uefi_volume_match selected;
	size_t index;
	EFI_STATUS status;
	int copied;
	int taken;

	/* Records where the loader came from and where the configuration was found. */
	discovered->provenance.version = KERN_BOOT_PROVENANCE_VERSION;
	discovered->provenance.config_matches = (uint32_t)selection->match_count;
	copied = zbl_uefi_partition_identity_copy(loaded_path, &discovered->provenance.firmware);
	if (!copied) {
		status = discovery_abort(selection, EFI_LOAD_ERROR);
		return status;
	}

	/* Records the configuration's partition. */
	copied = zbl_uefi_partition_identity_copy(selected_path, &discovered->provenance.configuration);
	if (!copied) {
		status = discovery_abort(selection, EFI_LOAD_ERROR);
		return status;
	}

	/* Takes the selected volume and its open files out of the selection. */
	discovered->match_count = selection->match_count;
	taken = zbl_uefi_volume_selection_take(selection, &selected);
	if (!taken) {
		status = discovery_abort(selection, EFI_LOAD_ERROR);
		return status;
	}

	/* Publishes the selected volume. */
	discovered->handle = selected.handle;
	discovered->root = selected.root;
	discovered->config = selected.config;
	discovered->fat = selected.fat;
	discovered->path = *selected_path;
	discovered->order = selected.order;
	for (index = 0U; index < sizeof(discovered->uuid); index++)
		discovered->uuid[index] = selected.uuid[index];

	/* Reports the selected volume. */
	console_hex64(context, "loader: config selected ", discovered->order);
	console_ascii(context, "loader: config UUID ");
	console_ascii(context, discovered->uuid);
	console_ascii(context, "\n");

	/* Succeeded: the volume and its files are the caller's. */
	return EFI_SUCCESS;
}

/* Closes the files still open on the selected volume. */
static EFI_STATUS
close_discovered_volume(
	struct discovered_volume *discovered)
{
	EFI_STATUS status;

	/* There is no volume. */
	if (discovered == 0)
		return EFI_INVALID_PARAMETER;

	/* Closes the configuration file and the root; they are gone either way. */
	status = close_file_pair(discovered->config, discovered->root);
	discovered->config = 0;
	discovered->root = 0;
	if (EFI_ERROR(status))
		return status;

	/* Succeeded: nothing is open on the volume. */
	return EFI_SUCCESS;
}

/* Closes the selected volume, then reports the operation that failed and stops. */
static void __attribute__((noreturn))
fail_discovered(
	struct loader_context *context,
	struct discovered_volume *discovered,
	const char *operation,
	EFI_STATUS status)
{
	EFI_STATUS cleanup;

	/* Reports a failed close before the failure itself. */
	cleanup = close_discovered_volume(discovered);
	if (EFI_ERROR(cleanup))
		console_status(context, "Close selected volume", cleanup);

	fail_status(context, operation, status);
}

/*
 * Reads the one-time configuration beside zedbsd.cfg and deletes it.
 *
 * The file is deleted whatever its read gave, so a broken one is met only
 * once.  It counts only when the firmware deleted it: a file that stays
 * would be booted at every start, so then the boot keeps the chosen
 * configuration.
 * Returns 1 when once_buffer holds the file, 0 otherwise.
 */
static int
take_once_configuration(
	struct loader_context *context,
	struct discovered_volume *discovered,
	UINTN *size)
{
	EFI_FILE_PROTOCOL *root;
	EFI_FILE_PROTOCOL *once;
	EFI_STATUS status;
	EFI_STATUS read_status;

	/* Starts with nothing read. */
	*size = 0U;
	root = discovered->root;
	if (root == 0 || root->Open == 0)
		return 0;

	/* Opens the file for writing, which Delete needs; most boots have none. */
	once = 0;
	status = root->Open(root,
			    &once,
			    once_config_path,
			    EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE,
			    0U);
	if (status == EFI_NOT_FOUND)
		return 0;
	if (EFI_ERROR(status) || once == 0) {
		if (!EFI_ERROR(status))
			status = EFI_INVALID_PARAMETER;
		console_status(context, "loader: one-time config open", status);
		return 0;
	}

	/* Reads the file; a firmware without Delete keeps the chosen configuration. */
	read_status = read_bounded_file(once, once_buffer, sizeof(once_buffer), size);
	if (once->Delete == 0) {
		(void)close_file(once);
		console_status(context, "loader: one-time config delete", EFI_UNSUPPORTED);
		return 0;
	}

	/*
	 * Deletes the file, which also closes it.  Anything but success,
	 * the warning that the file could not be deleted included, keeps
	 * the chosen configuration.
	 */
	status = once->Delete(once);
	if (status != EFI_SUCCESS) {
		console_status(context, "loader: one-time config delete", status);
		return 0;
	}

	/* Writes the volume's directory out; a failed flush still leaves the file deleted. */
	if (root->Flush != 0) {
		status = root->Flush(root);
		if (EFI_ERROR(status))
			console_status(context, "loader: one-time config flush", status);
	}

	/* A file that could not be read is gone and the chosen configuration is booted. */
	if (EFI_ERROR(read_status)) {
		console_status(context, "loader: one-time config read", read_status);
		*size = 0U;
		return 0;
	}

	/* Succeeded: the file is read and deleted. */
	return 1;
}

/*
 * Parses one configuration file's bytes against the selected volume, without
 * the menu. lines the loader reads alone.
 *
 * A rejection is shown on the console with the file's name and the failing
 * line, and the seconds the screen should be held for are put in
 * hold_seconds (0 when none).
 */
static EFI_STATUS
parse_configuration(
	struct loader_context *context,
	struct discovered_volume *discovered,
	enum zbl_uefi_config_file file,
	const uint8_t *bytes,
	UINTN size,
	struct zbl_uefi_kern_config *configuration,
	unsigned *hold_seconds)
{
	struct zbl_config_report report;
	struct zbl_uefi_config_rejection rejection;
	UINTN at;
	int usable;

	/* Starts with nothing to hold the screen for. */
	*hold_seconds = 0U;

	/* Takes the rootpart: prefixes off and parses against the selected volume's UUID. */
	usable = zbl_config_check(bytes,
				  size,
				  ZBL_CONFIG_FOR_BOOT,
				  discovered->uuid,
				  &config_workspace,
				  &report);
	if (!usable) {
		zbl_uefi_config_rejection_describe(&rejection, file, report.reason, report.line);
		console_ascii(context, rejection.text);
		*hold_seconds = rejection.hold_seconds;

		/* The first line of a rejected zedonce.cfg's text is what the first screen says. */
		if (file == ZBL_UEFI_CONFIG_FILE_ZEDONCE) {
			for (at = 0U; rejection.text[at] != 0 && rejection.text[at] != '\n' &&
			     at + 1U < sizeof(context->once_notice); at++)
				context->once_notice[at] = rejection.text[at];
			context->once_notice[at] = 0;
		}
		return EFI_LOAD_ERROR;
	}

	/* Takes the result, and which files it puts on the root partition. */
	byte_copy(configuration, &config_workspace.configuration, sizeof(*configuration));
	byte_copy(&discovered->root_files, &config_workspace.root, sizeof(discovered->root_files));

	/* Keeps the text, for the failure screen to show what was tried. */
	if (size <= sizeof(tried_configuration.text)) {
		byte_copy(tried_configuration.text, bytes, size);
		tried_configuration.size = size;
		tried_known = 1;
	}

	/* Succeeded: the configuration is parsed. */
	return EFI_SUCCESS;
}

/*
 * Holds the screen for a number of seconds, so a message on it can be read;
 * the text kept back is shown first and kept back again after.
 */
static void
hold_screen(
	struct loader_context *context,
	unsigned seconds)
{
	unsigned second;
	int kept;

	/* Nothing to hold the screen for. */
	if (seconds == 0U)
		return;

	kept = context->quiet_console;
	console_flush(context);

	/* Waits one second at a time, as firmware may bound one wait; without Stall it cannot wait. */
	if (context->boot->Stall != 0) {
		for (second = 0U; second < seconds; second++)
			(void)context->boot->Stall(1000000U);
	}

	context->quiet_console = kept;
}

/* Tells why zedbsd.cfg is not booted; nothing when it is merely doubtful. */
static void
tell_usual_refused(
	struct loader_context *context)
{
	struct zbl_uefi_config_rejection rejection;

	/* A file that was read tells its reason and line. */
	if (boot_settings.files.zedbsd == ZBL_BOOT_FILE_REJECTED) {
		zbl_uefi_config_rejection_describe(&rejection,
						   ZBL_UEFI_CONFIG_FILE_ZEDBSD,
						   boot_settings.zedbsd_report.reason,
						   boot_settings.zedbsd_report.line);
		console_ascii(context, rejection.text);
		return;
	}

	/* A file that is not there, or cannot be read. */
	if (boot_settings.files.zedbsd == ZBL_BOOT_FILE_ABSENT)
		console_ascii(context, "loader: zedbsd.cfg is missing\n");
	else if (boot_settings.files.zedbsd == ZBL_BOOT_FILE_UNREADABLE)
		console_ascii(context, "loader: zedbsd.cfg cannot be read\n");
}

/*
 * Stops a boot with no configuration to use, for the reason zedbsd.cfg is
 * not used.  A read error is told by the status alone.
 */
static EFI_STATUS
stop_without_configuration(
	struct loader_context *context)
{
	/* The medium's error is the reason. */
	if (boot_settings.files.zedbsd == ZBL_BOOT_FILE_UNREADABLE)
		return EFI_DEVICE_ERROR;

	tell_usual_refused(context);

	/* A missing file is not a rejected one. */
	if (boot_settings.files.zedbsd == ZBL_BOOT_FILE_ABSENT)
		return EFI_NOT_FOUND;

	return EFI_LOAD_ERROR;
}

/*
 * Tells what stands in for zedbsd.cfg, or that newer settings are being
 * passed over.  Nothing is told for a usual boot of zedbsd.cfg.
 */
static void
tell_choice(
	struct loader_context *context)
{
	enum zbl_boot_source source;

	source = boot_settings.choice.source;

	/* The root's copy, which stands in when no file of the volume can be booted. */
	if (source == ZBL_BOOT_SOURCE_NONE) {
		tell_usual_refused(context);
		console_ascii(context, "loader: the copy on the zedBSD partition is booted\n");
		context->notices[1] = notice_root_copy;
		context->notice_seconds = ZBL_UEFI_CONFIG_ONCE_HOLD_SECONDS;
		return;
	}

	/* The backup: the reason, and the first screen waits long enough to read it. */
	if (source == ZBL_BOOT_SOURCE_BACKUP) {
		tell_usual_refused(context);
		console_ascii(context, "loader: zedbsd.bak is booted\n");
		context->notices[1] = notice_backup;
		context->notice_seconds = ZBL_UEFI_CONFIG_ONCE_HOLD_SECONDS;
		return;
	}

	/* Confirmed settings whose copy to zedbsd.cfg was cut short. */
	if (source == ZBL_BOOT_SOURCE_TRIAL) {
		console_ascii(context, "loader: zedtry.cfg is booted; it is becoming zedbsd.cfg\n");
		return;
	}

	/* Settings saved that never reached the login are left unused. */
	if (boot_settings.choice.trial_unused) {
		console_ascii(context, "loader: the settings saved before did not reach the login; zedbsd.cfg is booted\n");
		context->notices[1] = notice_trial_unused;
	}
}

/* Parses the configuration chosen among the volume's files. */
static EFI_STATUS
use_chosen_configuration(
	struct loader_context *context,
	struct discovered_volume *discovered,
	struct zbl_uefi_kern_config *configuration)
{
	const struct zbl_config *chosen;
	EFI_STATUS status;
	unsigned hold_seconds;

	/* Without a valid file, the root's copy is the last thing to try; without it the boot stops. */
	chosen = zbl_uefi_settings_chosen(&boot_settings);
	if (chosen == 0)
		chosen = root_copy_settings(context, discovered);
	if (chosen == 0) {
		status = stop_without_configuration(context);
		return status;
	}

	/* Says which file it is, then parses it; it passed these parsers already. */
	tell_choice(context);
	status = parse_configuration(context,
				     discovered,
				     ZBL_UEFI_CONFIG_FILE_ZEDBSD,
				     chosen->text,
				     chosen->size,
				     configuration,
				     &hold_seconds);
	if (EFI_ERROR(status))
		return status;

	/* The wait the chosen file asks for. */
	context->wait_ms = zbl_config_wait(chosen);

	/* Succeeded: the chosen configuration is parsed. */
	return EFI_SUCCESS;
}

/*
 * Gives the copy of the usual configuration on the root partition, or 0 when
 * there is no single one.  The disk is searched at the first call only.
 */
static const struct zbl_config *
root_copy_settings(
	struct loader_context *context,
	struct discovered_volume *discovered)
{
	/* The partitions are read through the storage an open root uses. */
	if (!context->root_copy_sought) {
		context->root_copy_sought = 1;
		find_partitions(context, discovered);
		context->root_copy_found = zbl_uefi_root_copy_find(&boot_partitions,
								   discovered->uuid,
								   &root_work,
								   &config_workspace,
								   &root_copy);
		close_root_volume();
	}

	/* Nothing to boot when there is not exactly one. */
	if (!context->root_copy_found)
		return 0;

	/* Reports the copy kept. */
	return &root_copy;
}

/*
 * Looks for the zedBSD partitions of the boot disk, once a start, with every
 * controller connected.  An open root partition is closed, as the search reads
 * through its storage.
 */
static void
find_partitions(
	struct loader_context *context,
	struct discovered_volume *discovered)
{
	close_root_volume();
	if (context->partitions_found)
		return;

	connect_controllers(context);
	zbl_uefi_partitions_find(context->boot, &discovered->path, &root_work, &boot_partitions);
	close_root_volume();
	context->partitions_found = 1;
}

/*
 * Reads the configurations of the selected volume, chooses one and parses it.
 *
 * A one-time configuration (zedonce.cfg) beside them, which the loader
 * deletes before it parses anything else, takes the chosen one's place for
 * this boot when it parses.  Nothing else on the volume is written.
 */
static EFI_STATUS
load_selected_configuration(
	struct loader_context *context,
	struct discovered_volume *discovered,
	struct zbl_uefi_kern_config *configuration)
{
	EFI_STATUS close_status;
	EFI_STATUS status;
	UINTN once_size;
	unsigned hold_seconds;
	int once;
	int usual_next;

	/* Refuses a volume without the open file that marked it. */
	if (discovered == 0 || discovered->config == 0 || configuration == 0)
		return EFI_INVALID_PARAMETER;

	/* Closes the marker; the configurations are read by name. */
	close_status = close_file_pair(discovered->config, 0);
	discovered->config = 0;
	if (EFI_ERROR(close_status))
		return close_status;

	/* Reads the volume's configurations and chooses one; this writes nothing. */
	zbl_uefi_settings_read(discovered->root, discovered->uuid, &config_workspace, &boot_settings);

	/*
	 * The one-time configuration, read and deleted, comes first.  It counts
	 * only on a volume that holds a configuration: nothing is written to the
	 * loader's own volume when there is none.
	 */
	status = EFI_LOAD_ERROR;
	once = 0;
	once_size = 0U;
	if (!discovered->unmarked)
		once = take_once_configuration(context, discovered, &once_size);
	if (once) {
		status = parse_configuration(context,
					     discovered,
					     ZBL_UEFI_CONFIG_FILE_ZEDONCE,
					     once_buffer,
					     once_size,
					     configuration,
					     &hold_seconds);
		if (EFI_ERROR(status)) {
			/* zedbsd.cfg is named only when it is what comes next. */
			usual_next = (boot_settings.choice.source != ZBL_BOOT_SOURCE_BACKUP &&
				      boot_settings.choice.source != ZBL_BOOT_SOURCE_TRIAL &&
				      boot_settings.files.zedbsd != ZBL_BOOT_FILE_ABSENT);
			if (usual_next)
				console_ascii(context, "loader: the one-time config is rejected; zedbsd.cfg is booted\n");
			else
				console_ascii(context, "loader: the one-time config is rejected\n");

			/* The first screen says why, and waits long enough to read it. */
			context->notices[0] = context->once_notice;
			context->notice_seconds = hold_seconds;
		} else {
			/* The wait the one-time file asks for, and its text for the boot menu. */
			if (zbl_config_load(&once_settings, once_buffer, once_size) == ZBL_CONFIG_OK) {
				context->wait_ms = zbl_config_wait(&once_settings);
				context->once_used = 1;
			}

			console_ascii(context, "loader: zedonce.cfg is booted this time\n");
		}
	}

	/* Without a usable one-time configuration, the chosen one is booted. */
	if (EFI_ERROR(status)) {
		status = use_chosen_configuration(context, discovered, configuration);
		if (EFI_ERROR(status))
			return status;
	}

	/* Reports the kernel path, its volume and the parameters. */
	tell_booted(context, discovered, configuration);

	/* Succeeded: the configuration is parsed. */
	return EFI_SUCCESS;
}

/* Tells the kernel path, its volume and the parameters of the configuration to boot. */
static void
tell_booted(
	struct loader_context *context,
	const struct discovered_volume *discovered,
	const struct zbl_uefi_kern_config *configuration)
{
	console_ascii(context, "loader: kernel path ");
	if (discovered->root_files.kernel_on_root)
		console_ascii(context, "rootpart:/");
	console_ascii(context, configuration->kernel_path);
	console_ascii(context, "\n");
	console_ascii(context, "loader: parameters ");
	console_ascii(context, configuration->parameter_record.text);
	console_ascii(context, "\n");
}

/* Gives pages back to the firmware, refusing boot services without FreePages. */
static EFI_STATUS
free_pages(
	EFI_BOOT_SERVICES *boot,
	EFI_PHYSICAL_ADDRESS address,
	UINTN pages)
{
	EFI_STATUS status;

	/* Boot services without FreePages cannot give the pages back. */
	if (boot->FreePages == 0)
		return EFI_INVALID_PARAMETER;

	/* Gives the pages back. */
	status = boot->FreePages(address, pages);
	if (EFI_ERROR(status))
		return status;

	/* Succeeded: the pages are the firmware's again. */
	return EFI_SUCCESS;
}

/* Gives pool storage back to the firmware, refusing boot services without FreePool. */
static EFI_STATUS
free_pool(
	EFI_BOOT_SERVICES *boot,
	void *pool)
{
	EFI_STATUS status;

	/* Boot services without FreePool cannot give the storage back. */
	if (boot->FreePool == 0)
		return EFI_INVALID_PARAMETER;

	/* Gives the storage back. */
	status = boot->FreePool(pool);
	if (EFI_ERROR(status))
		return status;

	/* Succeeded: the storage is the firmware's again. */
	return EFI_SUCCESS;
}

/* Closes the kernel's file and frees the kernel's pages, telling what could not be. */
static void
release_kernel(
	struct loader_context *context,
	EFI_FILE_PROTOCOL *kernel,
	EFI_PHYSICAL_ADDRESS kernel_address,
	UINTN kernel_pages,
	int pages_allocated)
{
	EFI_STATUS cleanup;

	/* Closes the kernel; the volume's root stays open. */
	cleanup = close_file_pair(kernel, 0);
	if (EFI_ERROR(cleanup))
		console_status(context, "Close kernel volume", cleanup);

	/* Gives the kernel's pages back when they were allocated. */
	if (pages_allocated) {
		cleanup = free_pages(context->boot, kernel_address, kernel_pages);
		if (EFI_ERROR(cleanup))
			console_status(context, "Free kernel pages", cleanup);
	}
}

/* Frees the loader's pool, the low block and the kernel's pages, then reports the failure and stops. */
static void __attribute__((noreturn))
fail_boot_allocations(
	struct loader_context *context,
	const char *operation,
	EFI_STATUS status,
	void *pool,
	int pool_allocated,
	EFI_PHYSICAL_ADDRESS low_address,
	UINTN low_pages,
	int low_pages_allocated,
	EFI_PHYSICAL_ADDRESS kernel_address,
	UINTN kernel_pages)
{
	EFI_STATUS cleanup;

	/* Gives the runtime page table's pages back when they were allocated. */
	if (context->runtime_pool_pages != 0) {
		cleanup = free_pages(context->boot, context->runtime_pool, context->runtime_pool_pages);
		if (EFI_ERROR(cleanup))
			console_status(context, "Free runtime page table", cleanup);
	}

	/* Gives the pool storage back when it was allocated. */
	if (pool_allocated) {
		cleanup = free_pool(context->boot, pool);
		if (EFI_ERROR(cleanup))
			console_status(context, "Free loader pool", cleanup);
	}

	/* A record written for a kernel that does not start is not left behind. */
	if (context->text_record != 0) {
		byte_zero(context->text_record, sizeof(*context->text_record));
		context->text_record = 0;
	}

	/* Gives the low block back when it was allocated. */
	if (low_pages_allocated) {
		cleanup = free_pages(context->boot, low_address, low_pages);
		if (EFI_ERROR(cleanup))
			console_status(context, "Free bootstrap pages", cleanup);
	}

	/* Gives the kernel's pages back. */
	cleanup = free_pages(context->boot, kernel_address, kernel_pages);
	if (EFI_ERROR(cleanup))
		console_status(context, "Free kernel pages", cleanup);

	fail_status(context, operation, status);
}

/* Takes the framebuffer of the GOP's active mode, when the kernel can use it. */
static int
framebuffer_from_gop(
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
	struct zbl6_framebuffer *framebuffer,
	struct zbl_uefi_framebuffer_mapping *mapping)
{
	EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE *mode;
	EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info;
	int planned;

	/* Refuses a GOP without an active mode. */
	if (gop == 0 || gop->Mode == 0 || gop->Mode->Info == 0 || mapping == 0)
		return 0;

	/* Refuses a mode description shorter than the structure. */
	mode = gop->Mode;
	if (mode->SizeOfInfo < sizeof(*info))
		return 0;

	/* Refuses an empty mode, rows narrower than the width, and a pixel layout the kernel does not take. */
	info = mode->Info;
	if (info->HorizontalResolution == 0 ||
	    info->VerticalResolution == 0 ||
	    info->PixelsPerScanLine < info->HorizontalResolution ||
	    (info->PixelFormat != PixelRedGreenBlueReserved8BitPerColor &&
	     info->PixelFormat != PixelBlueGreenRedReserved8BitPerColor))
		return 0;

	/* Refuses a framebuffer the bootstrap tables cannot map. */
	planned = zbl_uefi_framebuffer_mapping_plan(mode->FrameBufferBase,
						    mode->FrameBufferSize,
						    info->HorizontalResolution,
						    info->VerticalResolution,
						    info->PixelsPerScanLine,
						    4U,
						    mapping);
	if (!planned)
		return 0;

	/* Describes the framebuffer. */
	framebuffer->physical_base = mode->FrameBufferBase;
	framebuffer->size = mode->FrameBufferSize;
	framebuffer->width = info->HorizontalResolution;
	framebuffer->height = info->VerticalResolution;
	framebuffer->stride = info->PixelsPerScanLine;

	/* Names the pixel layout: red or blue in the low byte. */
	if (info->PixelFormat == PixelRedGreenBlueReserved8BitPerColor)
		framebuffer->format = ZBL6_FRAMEBUFFER_RGBX8888;
	else
		framebuffer->format = ZBL6_FRAMEBUFFER_BGRX8888;

	/* Succeeded: the framebuffer is described. */
	return 1;
}

/* Reports whether a text of a length is exactly a literal. */
static int
token_is(
	const char *text,
	size_t length,
	const char *literal)
{
	size_t index;

	/* Compares the text with the literal; a literal that ends early differs. */
	for (index = 0; index < length; index++) {
		if (literal[index] == 0 || text[index] != literal[index])
			return 0;
	}

	/* A literal that goes on past the text differs. */
	if (literal[length] != 0)
		return 0;

	/* Succeeded: the text is the literal. */
	return 1;
}

/* Parses at most one optional kernel_phys token from bounded parameter text. */
static int
kernel_placement_parse(
	const char *text,
	size_t length,
	struct kernel_placement_policy *policy)
{
	/* The token's name. */
	static const char prefix[] = "kernel_phys=";
	size_t prefix_length;
	size_t position;
	size_t start;
	size_t end;
	uint64_t value;
	unsigned digit;
	char byte;
	int found;
	int matches;

	/* Starts with the default placement. */
	prefix_length = sizeof(prefix) - 1U;
	policy->link_only = 0;
	policy->fixed = 0;

	/* Refuses a text that is unbounded or not terminated where its length says. */
	if (text == 0 ||
	    length > KERN_BOOT_PARAMETERS_TEXT_MAX ||
	    text[length] != '\0')
		return -1;

	/* Looks at each space-separated token. */
	position = 0;
	found = 0;
	while (position < length) {
		/* Finds the end of the token, refusing a blank or non-ASCII byte. */
		start = position;
		while (position < length && text[position] != ' ') {
			if ((unsigned char)text[position] < 33 ||
			    (unsigned char)text[position] > 126)
				return -1;

			position++;
		}

		/* Moves past the separating space. */
		end = position;
		if (position < length)
			position++;

		/* A token too short to carry a value is not kernel_phys=. */
		if (end - start <= prefix_length)
			continue;

		/* A token of another name belongs to someone else. */
		matches = token_is(text + start, prefix_length, prefix);
		if (!matches)
			continue;

		/* Refuses a second kernel_phys= token. */
		if (found)
			return -1;

		/* "auto" keeps the default. */
		found = 1;
		start += prefix_length;
		matches = token_is(text + start, end - start, "auto");
		if (matches)
			continue;

		/* "link" insists on the linked address. */
		matches = token_is(text + start, end - start, "link");
		if (matches) {
			policy->link_only = 1;
			continue;
		}

		/* An explicit home: 0x followed by up to 16 hexadecimal digits. */
		if (end - start < 3U ||
		    end - start > 18U ||
		    text[start] != '0' ||
		    (text[start + 1] != 'x' && text[start + 1] != 'X'))
			return -1;

		/* Reads the digits. */
		value = 0;
		for (start += 2U; start < end; start++) {
			/* Decodes the digit, refusing anything that is not one. */
			byte = text[start];
			if (byte >= '0' && byte <= '9')
				digit = (unsigned)(byte - '0');
			else if (byte >= 'a' && byte <= 'f')
				digit = (unsigned)(byte - 'a') + 10U;
			else if (byte >= 'A' && byte <= 'F')
				digit = (unsigned)(byte - 'A') + 10U;
			else
				return -1;

			value = (value << 4) | digit;
		}

		/* Refuses an address that is zero, unaligned, below the link address or outside the window. */
		if (value == 0 ||
		    (value & (AMD64_KERNEL_PHYS_ALIGN - 1U)) != 0 ||
		    value < AMD64_KERNEL_LINK_PHYS_START ||
		    value >= AMD64_KERNEL_PHYS_LIMIT)
			return -1;

		/* The kernel goes at the address. */
		policy->fixed = value;
	}

	/* Succeeded: reports whether the text names a placement. */
	return found;
}

/*
 * Draws the boot logo zedbsd.cfg names (logo=PATH on the selected volume).
 *
 * Returns 1 when the logo is on the screen.  A missing or unreadable logo
 * is not an error: the boot goes on without it.  logo=firmware reads no
 * file: the firmware's own picture is the logo while nothing else has been
 * drawn over it.
 */
static int
show_logo(
	struct loader_context *context,
	struct discovered_volume *discovered,
	const struct zbl_uefi_kern_config *configuration,
	const struct zbl6_framebuffer *framebuffer)
{
	char path[ZBL_LOGO_PATH_MAX + 1U];
	struct boot_file file;
	EFI_STATUS status;
	UINT64 size;
	void *buffer;
	int found;
	int drawn;
	int failed;
	int is_vertical;
	const char *preferred;
	const char *fallback;
	struct loader_failure failure;

	/* The logo's path, when zedbsd.cfg names one. */
	found = zbl_logo_path(configuration->parameter_record.text,
			      configuration->parameter_record.length,
			      path,
			      sizeof(path));
	if (found < 0)
		console_ascii(context, "loader: the logo is rejected\n");

	/* There is no logo to draw. */
	if (found <= 0)
		return 0;

	/* The firmware's picture is already there, unless something was drawn over it. */
	if (logo_is_firmware(path))
		return !context->screen_used;

	/*
	 * Selects logovert.ppm for a portrait (vertical) display, or logo.ppm
	 * for landscape, falling back to the other if the preferred file is missing.
	 */
	is_vertical = (framebuffer != 0 && framebuffer->height > framebuffer->width);
	preferred = is_vertical ? "logovert.ppm" : path;
	fallback = is_vertical ? path : "logovert.ppm";

	/* Opens the logo file, on the FAT volume or on the root partition. */
	status = boot_file_open(context, discovered, preferred, discovered->root_files.logo_on_root, &file, &failure);
	if (EFI_ERROR(status) && fallback != 0 && fallback[0] != '\0') {
		status = boot_file_open(context, discovered, fallback, discovered->root_files.logo_on_root, &file, &failure);
	}
	failed = EFI_ERROR(status);
	if (failed) {
		/* A root partition that could not be read tells why first. */
		if (discovered->root_files.logo_on_root)
			console_status(context, failure.operation, failure.status);

		console_ascii(context, "loader: the logo is missing\n");
		return 0;
	}

	/* Its size, bounded. */
	size = file.size;
	if (size == 0U || size > ZBL_UEFI_LOGO_FILE_MAX) {
		(void)close_file_pair(file.fat, 0);
		return 0;
	}

	/* Its bytes, in pool storage given back before the memory map is taken. */
	buffer = 0;
	status = context->boot->AllocatePool(EfiLoaderData, (UINTN)size, &buffer);
	failed = EFI_ERROR(status);
	if (failed || buffer == 0) {
		(void)close_file_pair(file.fat, 0);
		return 0;
	}

	/* The logo on the screen when the whole file was read. */
	status = boot_file_read(&file, 0U, buffer, (UINTN)size);
	failed = EFI_ERROR(status);
	(void)close_file_pair(file.fat, 0);
	drawn = 0;
	if (!failed)
		drawn = zbl_uefi_logo_draw(buffer, (size_t)size, framebuffer);

	/* Gives the storage back. */
	(void)context->boot->FreePool(buffer);

	/* Reports whether the logo is on the screen. */
	return drawn;
}

/* Reports whether a logo= path is the word that keeps the firmware's picture. */
static int
logo_is_firmware(
	const char *path)
{
	size_t length;
	int same;

	/* Measures the path, which zbl_logo_path() ended with a NUL. */
	length = 0U;
	while (path[length] != '\0')
		length++;

	/* Compares it with the reserved word. */
	same = token_is(path, length, LOGO_FIRMWARE);
	return same;
}

/* Rewrites the boot parameters for the boot keys held so far. */
static EFI_STATUS
apply_boot_keys(
	struct loader_context *context,
	struct zbl_uefi_kern_config *configuration,
	unsigned held)
{
	int rewritten;

	/* No boot key: the parameters stay exactly as zedbsd.cfg made them. */
	if (held == 0U)
		return EFI_SUCCESS;

	/* Alt replaces /boot/vmunix with /boot/vmunix.old when it fits. */
	if ((held & ZBL_BOOT_OVERRIDE_ALT) != 0U) {
		size_t klen = 0U;
		while (configuration->kernel_path[klen] != '\0')
			klen++;
		if (klen + 4U < sizeof(configuration->kernel_path) &&
		    (klen < 4U ||
		     configuration->kernel_path[klen - 4U] != '.' ||
		     configuration->kernel_path[klen - 3U] != 'o' ||
		     configuration->kernel_path[klen - 2U] != 'l' ||
		     configuration->kernel_path[klen - 1U] != 'd')) {
			configuration->kernel_path[klen] = '.';
			configuration->kernel_path[klen + 1U] = 'o';
			configuration->kernel_path[klen + 2U] = 'l';
			configuration->kernel_path[klen + 3U] = 'd';
			configuration->kernel_path[klen + 4U] = '\0';
		}
	}

	/*
	 * Ctrl replaces kmsg= with kmsg=console and drops logo=; Shift
	 * replaces login= with login=console.
	 */
	if ((held & (ZBL_BOOT_OVERRIDE_KMSG | ZBL_BOOT_OVERRIDE_LOGIN)) == 0U)
		return EFI_SUCCESS;
	rewritten = zbl_boot_override_apply(&configuration->parameter_record, held);
	if (rewritten != 0) {
		console_ascii(context, "loader: the parameter override is rejected\n");
		return EFI_INVALID_PARAMETER;
	}

	/* Succeeded: the record the kernel will receive carries the keys' choices. */
	return EFI_SUCCESS;
}

/* Tells which boot keys changed the boot, and the parameters the kernel gets. */
static void
notice_boot_keys(
	struct loader_context *context,
	const struct zbl_uefi_kern_config *configuration,
	unsigned held)
{
	/* Nothing to tell when no boot key was held. */
	if (held == 0U)
		return;

	/* Ctrl: the kernel messages are shown on the console. */
	if ((held & ZBL_BOOT_OVERRIDE_KMSG) != 0U)
		console_ascii(context, "Boot: kernel messages (Ctrl)\n");

	/* Shift: the login is on the console. */
	if ((held & ZBL_BOOT_OVERRIDE_LOGIN) != 0U)
		console_ascii(context, "Boot: console login (Shift)\n");

	/* Alt: the previous kernel is booted. */
	if ((held & ZBL_BOOT_OVERRIDE_ALT) != 0U)
		console_ascii(context, "Boot: previous kernel (Alt)\n");

	/* The rewritten parameters, beside the parameters line of zedbsd.cfg's. */
	console_ascii(context, "loader: parameter override ");
	console_ascii(context, configuration->parameter_record.text);
	console_ascii(context, "\n");
}

/* Prints one firmware descriptor as "type start pages" for placement diagnosis. */
static void
console_map_entry(
	struct loader_context *context,
	const EFI_MEMORY_DESCRIPTOR *descriptor)
{
	/* The hexadecimal digits and the line's label. */
	static const char digits[] = "0123456789abcdef";
	static const char label[] = "loader: kernel map t=";
	char message[64];
	UINTN used;
	UINTN index;
	uint64_t values[2];
	unsigned value;
	int shift;

	/* Copies the label. */
	used = 0;
	for (index = 0; label[index] != 0; index++) {
		message[used] = label[index];
		used++;
	}

	/* Appends the type in two digits. */
	message[used] = digits[(descriptor->Type >> 4) & 15U];
	used++;
	message[used] = digits[descriptor->Type & 15U];
	used++;

	/* Appends the start and, after a plus sign, the page count, in twelve digits each. */
	values[0] = descriptor->PhysicalStart;
	values[1] = descriptor->NumberOfPages;
	for (value = 0; value < 2; value++) {
		message[used] = ' ';
		used++;
		if (value == 1) {
			message[used] = '+';
			used++;
		}

		/* Appends the value's digits. */
		for (shift = 44; shift >= 0; shift -= 4) {
			message[used] = digits[(values[value] >> shift) & 15U];
			used++;
		}
	}

	/* Ends the line and writes it. */
	message[used] = '\n';
	used++;
	message[used] = 0;
	console_ascii(context, message);
}

/* Reports the firmware map below the bootstrap window when placement fails. */
static void
console_kernel_map(
	struct loader_context *context,
	const EFI_MEMORY_DESCRIPTOR *map,
	UINTN map_size,
	UINTN descriptor_size)
{
	const EFI_MEMORY_DESCRIPTOR *descriptor;
	UINTN offset;
	unsigned printed;

	/* Prints each descriptor below the window, up to the limit. */
	printed = 0;
	for (offset = 0;
	     offset + descriptor_size <= map_size;
	     offset += descriptor_size) {
		/* A descriptor above the window does not matter for the placement. */
		descriptor = (const void *)((const uint8_t *)map + offset);
		if (descriptor->PhysicalStart >= AMD64_KERNEL_PHYS_LIMIT)
			continue;

		/* Stops at the limit, saying more were left out. */
		if (printed == KERNEL_MAP_DUMP_LIMIT) {
			console_ascii(context, "loader: kernel map ...\n");
			break;
		}

		/* Prints the descriptor. */
		printed++;
		console_map_entry(context, descriptor);
	}
}

/* Owns exactly the requested pages at the requested address, or nothing. */
static EFI_STATUS
allocate_kernel_at(
	EFI_BOOT_SERVICES *boot,
	EFI_PHYSICAL_ADDRESS wanted,
	UINTN pages)
{
	EFI_PHYSICAL_ADDRESS address;
	EFI_STATUS status;

	/* Asks for the pages at the address. */
	address = wanted;
	status = boot->AllocatePages(AllocateAddress, EfiLoaderData, pages, &address);
	if (EFI_ERROR(status))
		return status;

	/* Gives back pages a firmware put elsewhere. */
	if (address != wanted) {
		(void)boot->FreePages(address, pages);
		return EFI_LOAD_ERROR;
	}

	/* Succeeded: the pages at the address are the loader's. */
	return EFI_SUCCESS;
}

/* Rebases the plan onto pages already allocated at an address, giving them back when it cannot. */
static EFI_STATUS
place_kernel_at(
	struct loader_context *context,
	struct zbl_elf64_plan *plan,
	EFI_PHYSICAL_ADDRESS wanted,
	UINTN pages)
{
	int placed;

	/* Refuses an address the plan cannot be rebased onto. */
	placed = zbl_elf64_place(plan, wanted);
	if (!placed) {
		(void)context->boot->FreePages(wanted, pages);
		return EFI_LOAD_ERROR;
	}

	/* Reports the kernel's home. */
	console_hex64(context, "loader: kernel load ", wanted);

	/* Succeeded: the plan is rebased onto the pages. */
	return EFI_SUCCESS;
}

/*
 * Allocates the physical home of the kernel image and rebases the plan onto
 * it.  On success *address owns `pages` pages; on failure nothing is owned.
 */
static EFI_STATUS
place_kernel(
	struct loader_context *context,
	struct zbl_elf64_plan *plan,
	const struct kernel_placement_policy *policy,
	EFI_PHYSICAL_ADDRESS *address,
	UINTN pages)
{
	EFI_BOOT_SERVICES *boot;
	EFI_MEMORY_DESCRIPTOR *map;
	const EFI_MEMORY_DESCRIPTOR *descriptor;
	EFI_STATUS status;
	UINTN map_size;
	UINTN map_key;
	UINTN descriptor_size;
	UINTN capacity;
	UINTN offset;
	UINTN best_offset;
	UINTN skipped[KERNEL_PLACE_ATTEMPTS];
	UINT32 descriptor_version;
	uint64_t bytes;
	uint64_t wanted;
	uint64_t best;
	uint64_t start;
	uint64_t end;
	unsigned attempt;
	unsigned skip;
	unsigned skip_count;
	const char *operation;
	int busy;

	/* Reports the linked extent. */
	boot = context->boot;
	map = 0;
	bytes = (uint64_t)pages * PAGE_SIZE;
	console_hex64(context, "loader: kernel link ", plan->link_physical_start);
	console_hex64(context, "loader: kernel size ", plan->link_physical_end - plan->link_physical_start);

	/* The linked address (or an explicit one) is tried first. */
	if (policy->fixed != 0)
		wanted = policy->fixed;
	else
		wanted = plan->link_physical_start;

	/* Takes the address when the firmware has it free. */
	status = allocate_kernel_at(boot, wanted, pages);
	if (!EFI_ERROR(status)) {
		status = place_kernel_at(context, plan, wanted, pages);
		if (EFI_ERROR(status))
			return status;

		*address = wanted;
		return EFI_SUCCESS;
	}

	/* Reports which address was refused. */
	if (policy->fixed != 0)
		operation = "Allocate kernel at kernel_phys";
	else
		operation = "Allocate kernel at linked address";

	console_status(context, operation, status);

	/* An explicit or linked-only placement has no other address to try. */
	if (policy->fixed != 0 || policy->link_only)
		return status;

	/* Otherwise the lowest aligned run of conventional memory is used. */
	map_size = 0;
	status = boot->GetMemoryMap(&map_size, 0, &map_key, &descriptor_size, &descriptor_version);
	if (status != EFI_BUFFER_TOO_SMALL ||
	    descriptor_size == 0 ||
	    map_size > UINTPTR_MAX - descriptor_size * 8U) {
		/* Reports the firmware's error, or an answer the loader cannot use. */
		if (EFI_ERROR(status))
			return status;

		return EFI_LOAD_ERROR;
	}

	/* Allocates the map with room for the descriptors the allocation adds. */
	capacity = map_size + descriptor_size * 8U;
	status = boot->AllocatePool(EfiLoaderData, capacity, (void **)&map);
	if (EFI_ERROR(status))
		return status;

	/* Reads the map. */
	map_size = capacity;
	status = boot->GetMemoryMap(&map_size, map, &map_key, &descriptor_size, &descriptor_version);
	if (EFI_ERROR(status)) {
		(void)boot->FreePool(map);
		return status;
	}

	/* Tries the lowest fitting run, then the next, skipping runs the firmware refused. */
	skip_count = 0;
	for (attempt = 0; attempt < KERNEL_PLACE_ATTEMPTS; attempt++) {
		/* Finds the lowest aligned start of conventional memory that holds the image. */
		best = UINT64_MAX;
		best_offset = 0;
		for (offset = 0;
		     offset + descriptor_size <= map_size;
		     offset += descriptor_size) {
			/* Only conventional memory can take the kernel. */
			descriptor = (const void *)((const uint8_t *)map + offset);
			busy = 0;
			if (descriptor->Type != EfiConventionalMemory)
				continue;

			/* A run refused before is skipped. */
			for (skip = 0; skip < skip_count; skip++) {
				if (skipped[skip] == offset)
					busy = 1;
			}

			if (busy)
				continue;

			/* A run whose end does not fit is skipped. */
			start = descriptor->PhysicalStart;
			if (descriptor->NumberOfPages > (UINT64_MAX - start) / PAGE_SIZE)
				continue;

			/* Cuts the run to the bootstrap window above the linked address. */
			end = start + descriptor->NumberOfPages * PAGE_SIZE;
			if (end > AMD64_KERNEL_PHYS_LIMIT)
				end = AMD64_KERNEL_PHYS_LIMIT;
			if (start < AMD64_KERNEL_LINK_PHYS_START)
				start = AMD64_KERNEL_LINK_PHYS_START;

			/* A run whose aligned start leaves too little room is skipped. */
			start = (start + AMD64_KERNEL_PHYS_ALIGN - 1U) & ~(AMD64_KERNEL_PHYS_ALIGN - 1U);
			if (start >= end || end - start < bytes)
				continue;

			/* The lowest start so far is the best. */
			if (start < best) {
				best = start;
				best_offset = offset;
			}
		}

		/* No run holds the image. */
		if (best == UINT64_MAX)
			break;

		/* Takes the best run when the firmware gives it. */
		status = allocate_kernel_at(boot, best, pages);
		if (!EFI_ERROR(status)) {
			(void)boot->FreePool(map);
			status = place_kernel_at(context, plan, best, pages);
			if (EFI_ERROR(status))
				return status;

			*address = best;
			console_ascii(context, "loader: the kernel is relocated away from the linked address\n");
			return EFI_SUCCESS;
		}

		/* Skips the refused run in the next attempt. */
		console_hex64(context, "loader: kernel candidate refused ", best);
		skipped[skip_count] = best_offset;
		skip_count++;
	}

	/* Reports that nothing fits, with the map below the window. */
	console_ascii(context, "loader: no free 2 MiB-aligned run below 1 GiB holds the kernel image\n");
	console_kernel_map(context, map, map_size, descriptor_size);
	(void)boot->FreePool(map);

	/* Reports that no home was found. */
	return EFI_NOT_FOUND;
}

/*
 * Builds the bootstrap page tables, copies the transition and fills the
 * handoff in the low block.  framebuffer and framebuffer_mapping are both
 * null on a boot without a framebuffer.
 */
static void
build_bootstrap(
	struct loader_context *context,
	uint64_t low_base,
	const struct zbl_elf64_plan *plan,
	const struct zbl6_framebuffer *framebuffer,
	const struct zbl_uefi_framebuffer_mapping *framebuffer_mapping,
	uint32_t boot_volume_serial,
	uint8_t partition_scheme,
	const struct kern_boot_parameter_record *parameters,
	const struct kern_boot_provenance *provenance)
{
	uint8_t *low;
	uint64_t *pml4;
	uint64_t *low_pdpt;
	uint64_t *low_pd;
	uint64_t *high_pdpt;
	uint64_t *high_pd;
	uint64_t *framebuffer_pd;
	struct zbl6_handoff_v8_uefi *handoff;
	struct zbl6_handoff_v3 *common;
	UINTN transition_size;
	unsigned index;
	unsigned first_slot;
	unsigned slot_count;
	uint64_t entry;
	uint64_t framebuffer_aligned;
	unsigned framebuffer_pages;

	/* Finds the tables and the handoff in the low block. */
	low = (void *)(uintptr_t)low_base;
	pml4 = (void *)(low + LOW_PML4_OFFSET);
	low_pdpt = (void *)(low + LOW_PDPT_OFFSET);
	low_pd = (void *)(low + LOW_PD_OFFSET);
	high_pdpt = (void *)(low + HIGH_PDPT_OFFSET);
	high_pd = (void *)(low + HIGH_PD_OFFSET);
	framebuffer_pd = (void *)(low + FRAMEBUFFER_PD_OFFSET);
	handoff = (void *)(low + HANDOFF_OFFSET);
	common = &handoff->prefix.common.common;
	transition_size = (UINTN)(zbl_transition_end - zbl_transition_start);

	/* Clears the low block. */
	byte_zero(low, LOW_BLOCK_PAGES * PAGE_SIZE);

	/* Stops on a transition larger than its page. */
	if (transition_size == 0 || transition_size > PAGE_SIZE) {
		console_flush(context);
		halt();
	}

	/* Stops on a partition scheme the handoff does not name. */
	if (partition_scheme != ZBL6_PARTITION_SCHEME_MBR &&
	    partition_scheme != ZBL6_PARTITION_SCHEME_GPT) {
		console_flush(context);
		halt();
	}

	/* Copies the transition code to the start of the block. */
	byte_copy(low + LOW_TRAMPOLINE_OFFSET, zbl_transition_start, transition_size);

	/* Links the identity window at 0 and the kernel window at -2 GiB. */
	pml4[0] = (low_base + LOW_PDPT_OFFSET) | PTE_PRESENT | PTE_WRITE;
	low_pdpt[0] = (low_base + LOW_PD_OFFSET) | PTE_PRESENT | PTE_WRITE;
	pml4[511] = (low_base + HIGH_PDPT_OFFSET) | PTE_PRESENT | PTE_WRITE;
	high_pdpt[510] = (low_base + HIGH_PD_OFFSET) | PTE_PRESENT | PTE_WRITE;

	/* Maps the first GiB with large pages in both windows. */
	for (index = 0; index < 512; index++) {
		entry = (uint64_t)index * 0x200000ULL | PTE_PRESENT | PTE_WRITE | PTE_LARGE;
		low_pd[index] = entry;
		high_pd[index] = entry;
	}

	/*
	 * The slots of the linked virtual range show the image's actual home.
	 * Both extents are 2 MiB aligned, so whole large pages move; with the
	 * linked placement this rewrites the identity entries unchanged.
	 */
	first_slot = (unsigned)(plan->link_physical_start / 0x200000ULL);
	slot_count = (unsigned)((plan->link_physical_end + 0x1fffffULL) / 0x200000ULL) - first_slot;
	if (first_slot + slot_count > 512U) {
		console_flush(context);
		halt();
	}

	/* Points each slot of the linked range at the image's home. */
	for (index = 0; index < slot_count; index++) {
		high_pd[first_slot + index] =
		    (plan->physical_start + (uint64_t)index * 0x200000ULL) |
		    PTE_PRESENT | PTE_WRITE | PTE_LARGE;
	}

	/* Stops on a framebuffer without its checked mapping, or a mapping without its framebuffer. */
	if ((framebuffer == 0 && framebuffer_mapping != 0) ||
	    (framebuffer != 0 && framebuffer_mapping == 0)) {
		console_flush(context);
		halt();
	}

	/* Maps the framebuffer, when there is one, at the top of the kernel window, from PD entry 16. */
	if (framebuffer_mapping != 0) {
		framebuffer_aligned = framebuffer_mapping->aligned_base;
		framebuffer_pages = framebuffer_mapping->large_page_count;
		high_pdpt[511] = (low_base + FRAMEBUFFER_PD_OFFSET) | PTE_PRESENT | PTE_WRITE;
		for (index = 0; index < framebuffer_pages; index++) {
			framebuffer_pd[16U + index] =
			    (framebuffer_aligned + (uint64_t)index * 0x200000ULL) |
			    PTE_PRESENT | PTE_WRITE | PTE_LARGE;
		}
	}

	/* Fills the handoff's identity and what it carries. */
	common->magic = ZBL6_HANDOFF_MAGIC;
	common->version = ZBL6_HANDOFF_V8_VERSION;
	common->size = sizeof(*handoff);
	common->flags = ZBL6_HANDOFF_FLAG_UEFI |
			ZBL6_HANDOFF_FLAG_MEMORY_MAP |
			ZBL6_HANDOFF_FLAG_BOOT_UUID |
			ZBL6_HANDOFF_FLAG_BOOT_PARAMETERS |
			ZBL6_HANDOFF_FLAG_BOOT_ALLOCATIONS;

	/* Fills the boot device: the partition is named by UUID, not by index. */
	common->boot_drive = 0x80;
	common->root_partition_scheme = partition_scheme;
	common->root_partition_index = ZBL6_PARTITION_INDEX_UNKNOWN;
	common->loader_partition_index = ZBL6_PARTITION_INDEX_UNKNOWN;

	/* Fills the memory map's place, the kernel's extent and the bootstrap CR3. */
	common->memory_range_entry_size = sizeof(struct zbl6_memory_range_v6);
	common->memory_ranges = low_base + MEMORY_RANGES_OFFSET;
	common->kernel_phys_start = plan->physical_start;
	common->kernel_phys_end = plan->physical_end;
	common->bootstrap_cr3 = low_base + LOW_PML4_OFFSET;

	/*
	 * Fills the framebuffer, when there is one.  Without one the flag
	 * stays clear and the cleared block leaves every field zero.
	 */
	if (framebuffer != 0) {
		common->flags |= ZBL6_HANDOFF_FLAG_FRAMEBUFFER;
		common->framebuffer_base = framebuffer->physical_base;
		common->framebuffer_size = framebuffer->size;
		common->framebuffer_width = framebuffer->width;
		common->framebuffer_height = framebuffer->height;
		common->framebuffer_stride = framebuffer->stride;
		common->framebuffer_format = framebuffer->format;
	}

	/* Fills the boot volume, the parameters and where they came from. */
	handoff->prefix.common.boot_volume_serial = boot_volume_serial;
	byte_copy(&handoff->prefix.parameters, parameters, sizeof(*parameters));
	byte_copy(&handoff->provenance, provenance, sizeof(*provenance));
}

/*
 * Gives the firmware's runtime services their addresses in the kernel's
 * runtime window and describes them in the handoff.
 *
 * It runs after ExitBootServices, where UEFI allows the one
 * SetVirtualAddressMap call of the boot.  The runtime descriptors are copied
 * to the low block and given consecutive parts of the window in map order.
 * The call is made on a copy of the firmware's page table that also maps
 * the window, with interrupts off, because firmware may touch the new
 * addresses while it converts its pointers; the firmware's own table is
 * loaded again afterwards.  When the ranges do not fit the window or the
 * copy, the temporary table cannot be built, uefi-runtime=off was given, or
 * the firmware refuses the map, the handoff carries no runtime services and
 * says why in its status, and the boot goes on without them.
 *
 * Procedure referenced: Linux 7.2 arch/x86/platform/efi/efi_64.c
 * (efi_map_region, efi_set_virtual_address_map) and efi.c
 * (__efi_enter_virtual_mode): both the physical and the new addresses are
 * mapped, and the call is made with interrupts off.
 *
 * marks, when not null, is the screen the step draws its progress marks on.
 */
static void
give_runtime_addresses(
	const EFI_SYSTEM_TABLE *system,
	const uint8_t *map,
	UINTN map_size,
	UINTN descriptor_size,
	UINT32 descriptor_version,
	uint64_t low_base,
	struct zbl6_handoff_v8_uefi *handoff,
	struct zbl_page_pool *pool,
	const struct zbl6_framebuffer *marks,
	int runtime_off)
{
	EFI_RUNTIME_SERVICES *runtime;
	enum zbl_uefi_runtime_result result;
	enum zbl_uefi_runtime_pages_result pages_result;
	uint8_t *copies;
	UINTN copied_bytes;
	uint64_t needed;
	uint64_t cr3_firmware;
	uint64_t cr3_runtime;
	uint64_t cr4;
	uint32_t count;
	uint32_t detail;
	uint32_t code;
	EFI_STATUS status;

	/* Leaves the services where they are when the boot parameters ask for it. */
	if (runtime_off) {
		handoff->runtime.status = ZBL6_UEFI_RUNTIME_STATUS_MAKE(ZBL6_UEFI_RUNTIME_STATUS_DISABLED, 0);
		if (marks != 0)
			framebuffer_runtime_reason(marks, handoff->runtime.status);
		return;
	}

	/* Refuses a firmware whose runtime services cannot be moved. */
	runtime = system->RuntimeServices;
	if (runtime == 0 || runtime->SetVirtualAddressMap == 0) {
		handoff->runtime.status = ZBL6_UEFI_RUNTIME_STATUS_MAKE(ZBL6_UEFI_RUNTIME_STATUS_NO_SERVICES, 0);
		if (marks != 0)
			framebuffer_runtime_reason(marks, handoff->runtime.status);
		return;
	}

	/* Copies each runtime descriptor and gives it the next free part of the window. */
	copies = (uint8_t *)(uintptr_t)(low_base + RUNTIME_DESCRIPTORS_OFFSET);
	result = zbl_uefi_runtime_plan(map,
				       map_size,
				       descriptor_size,
				       copies,
				       ZBL6_UEFI_RUNTIME_MAP_MAX_BYTES,
				       ZBL6_UEFI_RUNTIME_VIRTUAL_SIZE,
				       &count,
				       &copied_bytes,
				       &needed);
	if (result != ZBL_UEFI_RUNTIME_OK) {
		/* Names the reason, and for a window too small the MiB the ranges need. */
		detail = 0;
		if (result == ZBL_UEFI_RUNTIME_WINDOW)
			detail = zbl_uefi_runtime_mib(needed);
		handoff->runtime.status = ZBL6_UEFI_RUNTIME_STATUS_MAKE((uint32_t)result, detail);
		if (marks != 0)
			framebuffer_runtime_reason(marks, handoff->runtime.status);
		return;
	}

	/* Reads the firmware's page table root and paging mode, which the temporary table copies. */
	__asm__ volatile("movq %%cr3,%0" : "=r"(cr3_firmware));
	__asm__ volatile("movq %%cr4,%0" : "=r"(cr4));

	/* Builds the temporary page table; without it the call is not made. */
	pages_result = ZBL_UEFI_RUNTIME_PAGES_POOL;
	cr3_runtime = 0;
	if (pool->base != 0) {
		pages_result = zbl_uefi_runtime_pages_build(cr3_firmware,
							    cr4,
							    copies,
							    copied_bytes,
							    descriptor_size,
							    pool,
							    &cr3_runtime);
	}
	if (pages_result != ZBL_UEFI_RUNTIME_PAGES_OK) {
		handoff->runtime.status = ZBL6_UEFI_RUNTIME_STATUS_MAKE(ZBL6_UEFI_RUNTIME_STATUS_PAGE_TABLE, (uint32_t)pages_result);
		if (marks != 0)
			framebuffer_runtime_reason(marks, handoff->runtime.status);
		return;
	}

	/* Marks that the temporary page table is built. */
	if (marks != 0)
		framebuffer_small_mark(marks, SMALL_MARK_STEP_ROW, 0U, DIAGNOSTIC_PIXEL);

	/*
	 * Switches to the temporary page table with interrupts off, so no
	 * handler runs on a table the firmware's interrupt code does not
	 * know.  The interrupt flag is not restored: the transition to the
	 * kernel clears it again.
	 */
	__asm__ volatile("cli" : : : "memory");
	__asm__ volatile("movq %0,%%cr3" : : "r"(cr3_runtime) : "memory");

	/* Marks that the screen still draws on the temporary table. */
	if (marks != 0)
		framebuffer_small_mark(marks, SMALL_MARK_STEP_ROW, 1U, DIAGNOSTIC_PIXEL);

	/* Marks that the firmware is about to be called. */
	if (marks != 0)
		framebuffer_small_mark(marks, SMALL_MARK_STEP_ROW, 2U, DIAGNOSTIC_PIXEL);

	/* Moves the runtime services; after a refusal the kernel does not call them. */
	status = runtime->SetVirtualAddressMap(copied_bytes,
					       descriptor_size,
					       descriptor_version,
					       (EFI_MEMORY_DESCRIPTOR *)copies);

	/* Marks that the firmware returned, whatever it said. */
	if (marks != 0)
		framebuffer_small_mark(marks, SMALL_MARK_STEP_ROW, 3U, DIAGNOSTIC_PIXEL);

	/* Goes back to the firmware's own page table, which the rest of the loader runs on. */
	__asm__ volatile("movq %0,%%cr3" : : "r"(cr3_firmware) : "memory");

	/* Marks that the firmware's page table is back. */
	if (marks != 0)
		framebuffer_small_mark(marks, SMALL_MARK_STEP_ROW, 4U, DIAGNOSTIC_PIXEL);

	/* Records a refusal; the kernel then does not call the services. */
	if (status != EFI_SUCCESS) {
		code = ZBL6_UEFI_RUNTIME_STATUS_REFUSED;
		handoff->runtime.status = ZBL6_UEFI_RUNTIME_STATUS_MAKE(code, (uint32_t)(status & 0xffffffU));
		if (marks != 0)
			framebuffer_runtime_reason(marks, handoff->runtime.status);
		return;
	}

	/* Describes the moved services; the system table keeps its physical address. */
	handoff->runtime.system_table = (uintptr_t)system;
	handoff->runtime.descriptors = low_base + RUNTIME_DESCRIPTORS_OFFSET;
	handoff->runtime.descriptor_count = count;
	handoff->runtime.descriptor_size = (uint32_t)descriptor_size;
	handoff->runtime.descriptor_version = descriptor_version;

	/* Tells the HAL the runtime part of the handoff is filled. */
	handoff->prefix.common.common.flags |= ZBL6_HANDOFF_FLAG_UEFI_RUNTIME;
}

/*
 * Plans the runtime window on a snapshot of the memory map, and says on
 * the console when the firmware's runtime ranges will not fit.
 *
 * The final map, taken at ExitBootServices, decides; this is the one
 * moment the reason can still be shown.
 */
static void
report_runtime_plan(
	struct loader_context *context,
	const uint8_t *map,
	UINTN map_size,
	UINTN descriptor_size)
{
	enum zbl_uefi_runtime_result result;
	uint64_t needed;
	UINTN copied_bytes;
	uint32_t count;
	uint32_t status;
	char message[128];

	/* Plans the window without copying anything. */
	result = zbl_uefi_runtime_plan(map,
				       map_size,
				       descriptor_size,
				       0,
				       0,
				       ZBL6_UEFI_RUNTIME_VIRTUAL_SIZE,
				       &count,
				       &copied_bytes,
				       &needed);
	if (result == ZBL_UEFI_RUNTIME_OK)
		return;

	/* Says why the services would stay where they are. */
	status = ZBL6_UEFI_RUNTIME_STATUS_MAKE((uint32_t)result,
					       result == ZBL_UEFI_RUNTIME_WINDOW ? zbl_uefi_runtime_mib(needed) : 0U);
	(void)zbl_uefi_runtime_message(status, ZBL6_UEFI_RUNTIME_VIRTUAL_SIZE, message, sizeof(message));
	console_ascii(context, message);
}

/*
 * Reads the configured kernel into its physical home.
 *
 * On success the plan is placed, the kernel's pages are allocated and the
 * kernel's file is closed.  On failure the reason is in failure, and
 * everything taken here has been given back.  The volume stays open either
 * way, so the load can be tried again.
 */
static EFI_STATUS
load_kernel(
	struct loader_context *context,
	struct discovered_volume *discovered,
	const struct zbl_uefi_kern_config *configuration,
	struct zbl_elf64_plan *plan,
	EFI_PHYSICAL_ADDRESS *kernel_address,
	UINTN *kernel_pages,
	struct loader_failure *failure)
{
	static uint8_t first_sector[ZBL_ELF_HEADER_BYTES];
	static struct boot_file kernel_file;
	const struct zbl_elf64_segment *segment;
	struct kernel_placement_policy placement;
	EFI_FILE_PROTOCOL *kernel;
	EFI_STATUS status;
	UINT64 kernel_file_size;
	unsigned index;
	int planned;
	int parsed;

	/* Opens the kernel on the selected volume or on the root partition. */
	status = boot_file_open(context,
				discovered,
				configuration->kernel_path,
				discovered->root_files.kernel_on_root,
				&kernel_file,
				failure);
	if (EFI_ERROR(status))
		return status;
	kernel = kernel_file.fat;

	/* Refuses a kernel file shorter than its headers or larger than the bound. */
	kernel_file_size = kernel_file.size;
	if (kernel_file_size < sizeof(first_sector) || kernel_file_size > MAX_KERNEL_FILE) {
		release_kernel(context, kernel, 0U, 0U, 0);
		failure_set(failure, "Validate kernel file", EFI_BAD_BUFFER_SIZE);
		return EFI_BAD_BUFFER_SIZE;
	}

	/* Reads the headers. */
	status = boot_file_read(&kernel_file, 0, first_sector, sizeof(first_sector));
	if (EFI_ERROR(status)) {
		release_kernel(context, kernel, 0U, 0U, 0);
		failure_set(failure, "Read ELF header", status);
		return status;
	}

	/* Refuses a kernel that is not an ELF64 image the loader can place. */
	planned = zbl_elf64_plan(first_sector, kernel_file_size, plan);
	if (!planned) {
		release_kernel(context, kernel, 0U, 0U, 0);
		failure_set(failure, "Validate ELF64", EFI_LOAD_ERROR);
		return EFI_LOAD_ERROR;
	}

	/* Refuses a malformed kernel_phys= parameter. */
	parsed = kernel_placement_parse(configuration->parameter_record.text,
					configuration->parameter_record.length,
					&placement);
	if (parsed < 0) {
		release_kernel(context, kernel, 0U, 0U, 0);
		failure_set(failure, "Parse kernel_phys", EFI_INVALID_PARAMETER);
		return EFI_INVALID_PARAMETER;
	}

	/* Allocates the kernel's home and rebases the plan onto it. */
	*kernel_pages = (UINTN)((plan->link_physical_end - plan->link_physical_start + PAGE_SIZE - 1U) / PAGE_SIZE);
	*kernel_address = 0;
	status = place_kernel(context, plan, &placement, kernel_address, *kernel_pages);
	if (EFI_ERROR(status)) {
		release_kernel(context, kernel, 0U, 0U, 0);
		failure_set(failure, "Place kernel", status);
		return status;
	}

	/* Clears the home, so every byte past a segment's file part is zero. */
	byte_zero((void *)(uintptr_t)*kernel_address, *kernel_pages * (UINTN)PAGE_SIZE);

	/* Reads each segment's file part into its place. */
	for (index = 0; index < plan->segment_count; index++) {
		segment = &plan->segment[index];
		status = boot_file_read(&kernel_file, segment->offset, (void *)(uintptr_t)segment->physical, (UINTN)segment->file_size);
		if (EFI_ERROR(status)) {
			release_kernel(context, kernel, *kernel_address, *kernel_pages, 1);
			failure_set(failure, "Read ELF segment", status);
			return status;
		}
	}

	/* Closes the kernel; nothing more is read from it. */
	status = close_file_pair(kernel, 0);
	if (EFI_ERROR(status)) {
		release_kernel(context, 0, *kernel_address, *kernel_pages, 1);
		failure_set(failure, "Close kernel volume", status);
		return status;
	}

	/* Succeeded: the kernel is in its home. */
	return EFI_SUCCESS;
}

/* Reads blocks of the root partition through the firmware; 0 on success. */
static int
root_block_read(
	void *device_context,
	uint64_t block,
	uint32_t count,
	void *buffer)
{
	struct root_volume *root;
	EFI_STATUS status;

	/* Reads the blocks with the medium the partition was opened on. */
	root = device_context;
	status = root->block->ReadBlocks(root->block, root->media_id, block, (UINTN)count * root->block_size, buffer);
	if (EFI_ERROR(status))
		return 1;

	/* Succeeded: the buffer holds the blocks. */
	return 0;
}

/* Connects every controller, so that each disk's partitions have block devices. */
static void
connect_controllers(
	struct loader_context *context)
{
	EFI_BOOT_SERVICES *boot;
	EFI_HANDLE *handles;
	EFI_STATUS status;
	UINTN handle_count;
	UINTN index;
	int connect;

	/* Asks for every handle; without the list or the service nothing is connected. */
	boot = context->boot;
	handles = 0;
	handle_count = 0;
	status = boot->LocateHandleBuffer(AllHandles, 0, 0, &handle_count, &handles);
	connect = 1;
	if (EFI_ERROR(status))
		connect = 0;
	if (handles == 0)
		connect = 0;
	if (boot->ConnectController == 0)
		connect = 0;
	if (connect) {
		for (index = 0; index < handle_count; index++)
			(void)boot->ConnectController(handles[index], 0, 0, 1);
	}

	/* Releases the list of every handle. */
	if (handles != 0)
		(void)boot->FreePool(handles);
}

/*
 * Forgets the root partition, so the next file on it opens it again.  The
 * firmware's block device holds nothing that has to be closed.
 */
static void
close_root_volume(
	void)
{
	/* The next open searches for the partition anew. */
	root_partition.mounted = 0;
}

/*
 * Finds the root partition zedbsd.cfg names and checks its UFS volume.
 *
 * The partition is the one GPT partition of the boot disk whose PARTUUID
 * is rootpart=PARTUUID=.  No other disk may have a partition of the same
 * PARTUUID: the kernel would then refuse to mount the root, so the loader
 * fails first and says why.  There is no fallback to a kernel on the FAT
 * volume: the configuration names the root, and a boot from somewhere else
 * would hide the fault.  An open root of the same PARTUUID is used again.
 */
static EFI_STATUS
open_root_volume(
	struct loader_context *context,
	struct discovered_volume *discovered,
	struct loader_failure *failure)
{
	struct zbl_uefi_partition_path path;
	struct zbl_ufs_device device;
	EFI_BOOT_SERVICES *boot;
	EFI_DEVICE_PATH_PROTOCOL *device_path;
	EFI_BLOCK_IO_PROTOCOL *block;
	EFI_BLOCK_IO_MEDIA *media;
	EFI_HANDLE *handles;
	EFI_HANDLE found;
	EFI_STATUS status;
	UINTN handle_count;
	UINTN index;
	UINTN byte;
	enum zbl_uefi_device_path_result path_result;
	enum zbl_ufs_result mounted;
	const char *mount_reason;
	unsigned same_disk_matches;
	unsigned other_disk_matches;
	uint32_t number;
	int same_disk;
	int equal;
	int usable;

	/* An open root is used again when it is the one asked for; another is closed. */
	if (root_partition.mounted) {
		equal = 1;
		for (byte = 0; byte < sizeof(root_partition.partuuid); byte++) {
			if (root_partition.partuuid[byte] != discovered->root_files.partuuid[byte])
				equal = 0;
		}

		if (equal)
			return EFI_SUCCESS;

		close_root_volume();
	}

	/*
	 * Connects every controller, so that each disk's partitions have block
	 * devices: a firmware that connected only the boot disk would hide a
	 * second disk that carries the same PARTUUID.
	 */
	connect_controllers(context);
	boot = context->boot;

	/* Asks for every block device: the firmware puts no file system on UFS. */
	handles = 0;
	handle_count = 0;
	status = boot->LocateHandleBuffer(ByProtocol, &EFI_BLOCK_IO_PROTOCOL_GUID, 0, &handle_count, &handles);
	if (EFI_ERROR(status) || handles == 0) {
		failure_set_root(failure, "no block devices");
		return EFI_LOAD_ERROR;
	}

	/* Compares each GPT partition's PARTUUID with the root's. */
	found = 0;
	same_disk_matches = 0;
	other_disk_matches = 0;
	number = 0U;
	for (index = 0; index < handle_count; index++) {
		/* Reads the handle's device path; one that names no partition is passed over. */
		device_path = 0;
		status = boot->HandleProtocol(handles[index], &EFI_DEVICE_PATH_PROTOCOL_GUID, (void **)&device_path);
		if (EFI_ERROR(status) || device_path == 0)
			continue;
		path_result = zbl_uefi_partition_path_parse(device_path, ZBL_UEFI_DEVICE_PATH_MAX_BYTES, &path);
		if (path_result != ZBL_UEFI_DEVICE_PATH_OK)
			continue;
		if (path.style != ZBL_UEFI_PARTITION_GPT)
			continue;

		/* Compares the HD() node's signature, which is the PARTUUID. */
		equal = 1;
		for (byte = 0; byte < sizeof(discovered->root_files.partuuid); byte++) {
			if (path.bytes[path.partition_offset + 24U + byte] != discovered->root_files.partuuid[byte]) {
				equal = 0;
				break;
			}
		}

		/* Passes over a partition with another PARTUUID. */
		if (!equal)
			continue;

		/* Counts the match on the boot disk apart from one on another disk. */
		same_disk = zbl_uefi_partition_paths_same_disk(&discovered->path, &path);
		if (same_disk) {
			same_disk_matches++;
			found = handles[index];
			number = path.partition_number;
		} else {
			other_disk_matches++;
		}
	}

	/* Releases the list of block devices. */
	(void)boot->FreePool(handles);

	/* Requires exactly one root on the boot disk and none elsewhere. */
	if (other_disk_matches != 0) {
		failure_set_root(failure, "duplicate PARTUUID");
		return EFI_LOAD_ERROR;
	}

	/* The boot disk has no such partition. */
	if (same_disk_matches == 0) {
		failure_set_root(failure, "root partition not found");
		return EFI_LOAD_ERROR;
	}

	/* The boot disk has more than one. */
	if (same_disk_matches > 1) {
		failure_set_root(failure, "duplicate PARTUUID");
		return EFI_LOAD_ERROR;
	}

	/* Takes the partition's block device, which has to hold a medium of usable blocks. */
	block = 0;
	status = boot->HandleProtocol(found, &EFI_BLOCK_IO_PROTOCOL_GUID, (void **)&block);
	usable = 1;
	if (EFI_ERROR(status))
		usable = 0;
	else if (block == 0)
		usable = 0;
	else if (block->Media == 0)
		usable = 0;
	else if (block->ReadBlocks == 0)
		usable = 0;
	if (!usable) {
		failure_set_root(failure, "no block device");
		return EFI_LOAD_ERROR;
	}

	/* The medium has to be a partition's. */
	media = block->Media;
	if (!media->MediaPresent || !media->LogicalPartition) {
		failure_set_root(failure, "no partition medium");
		return EFI_LOAD_ERROR;
	}

	/* The reader takes blocks of 512 or 4096 bytes. */
	if (media->BlockSize != 512U && media->BlockSize != 4096U) {
		failure_set_root(failure, "unsupported block size");
		return EFI_LOAD_ERROR;
	}

	/* The work storage is page aligned, which bounds the alignment. */
	if (media->IoAlign > 4096U) {
		failure_set_root(failure, "unsupported alignment");
		return EFI_LOAD_ERROR;
	}

	/* The block count must be countable. */
	if (media->LastBlock == UINT64_MAX) {
		failure_set_root(failure, "unsupported size");
		return EFI_LOAD_ERROR;
	}

	/* Checks the UFS volume on it. */
	root_partition.block = block;
	root_partition.media_id = media->MediaId;
	root_partition.block_size = media->BlockSize;
	device.context = &root_partition;
	device.block_size = media->BlockSize;
	device.block_count = media->LastBlock + 1U;
	device.read = root_block_read;
	mounted = zbl_ufs_mount(&root_partition.ufs, &device, &root_work);
	if (mounted != ZBL_UFS_OK) {
		mount_reason = zbl_ufs_result_name(mounted);
		failure_set_root(failure, mount_reason);
		return EFI_LOAD_ERROR;
	}

	/* Succeeded: the root partition is open for reads. */
	byte_copy(root_partition.partuuid, discovered->root_files.partuuid, sizeof(root_partition.partuuid));
	root_partition.partition_number = number;
	root_partition.mounted = 1;
	console_ascii(context, "loader: the root is UFS\n");
	return EFI_SUCCESS;
}

/*
 * Opens a file the configuration names, on the FAT volume or the root.
 *
 * A path on the root is absolute there; the parser gives the kernel's
 * without its leading slash, which is put back.  A file that cannot be
 * opened leaves its reason in failure.
 */
static EFI_STATUS
boot_file_open(
	struct loader_context *context,
	struct discovered_volume *discovered,
	const char *path,
	int on_root,
	struct boot_file *file,
	struct loader_failure *failure)
{
	static CHAR16 wide[KERNEL_PATH_CHAR16_STORAGE];
	static char absolute[ZBL_KERN_CONFIG_KERNEL_PATH_STORAGE_SIZE + 1U];
	enum zbl_ufs_result looked_up;
	const char *lookup_reason;
	EFI_STATUS status;
	UINTN index;
	UINTN at;
	int converted;

	/* Starts with no file. */
	file->fat = 0;
	file->on_root = on_root;
	file->size = 0;

	/* Opens a file on the FAT volume through the firmware. */
	if (!on_root) {
		converted = kernel_path_utf16(path, wide);
		if (!converted || discovered->root == 0) {
			failure_set(failure, "Open configured kernel", EFI_INVALID_PARAMETER);
			return EFI_INVALID_PARAMETER;
		}

		/* Opens the file the path names. */
		status = discovered->root->Open(discovered->root, &file->fat, wide, EFI_FILE_MODE_READ, 0U);
		if (EFI_ERROR(status)) {
			failure_set(failure, "Open configured kernel", status);
			return status;
		}

		/* A firmware that gives no file and no error is refused. */
		if (file->fat == 0) {
			failure_set(failure, "Open configured kernel", EFI_INVALID_PARAMETER);
			return EFI_INVALID_PARAMETER;
		}

		/* Takes the file's size, closing a file that has none. */
		status = regular_file_size(file->fat, &file->size);
		if (EFI_ERROR(status)) {
			(void)close_file(file->fat);
			file->fat = 0;
			failure_set(failure, "Open configured kernel", status);
			return status;
		}

		/* Succeeded: the FAT file is open. */
		return EFI_SUCCESS;
	}

	/* Makes the path absolute on the root. */
	at = 0;
	if (path[0] != '/') {
		absolute[at] = '/';
		at++;
	}

	/* Copies the path, as much of it as fits. */
	for (index = 0; path[index] != 0 && at + 1U < sizeof(absolute); index++) {
		absolute[at] = path[index];
		at++;
	}

	/* Ends the path. */
	absolute[at] = 0;

	/* Finds the file on the root partition. */
	status = open_root_volume(context, discovered, failure);
	if (EFI_ERROR(status))
		return status;
	looked_up = zbl_ufs_lookup(&root_partition.ufs, absolute, &file->ufs);
	if (looked_up != ZBL_UFS_OK) {
		lookup_reason = zbl_ufs_result_name(looked_up);
		failure_set_root(failure, lookup_reason);
		return EFI_LOAD_ERROR;
	}

	/* Succeeded: the file on the root is found. */
	file->size = file->ufs.size;
	return EFI_SUCCESS;
}

/* Reads exactly size bytes of a boot file from a position. */
static EFI_STATUS
boot_file_read(
	struct boot_file *file,
	UINT64 position,
	void *buffer,
	UINTN size)
{
	enum zbl_ufs_result read_result;
	EFI_STATUS status;

	/* Reads a FAT file through the firmware. */
	if (!file->on_root) {
		status = read_exact(file->fat, position, buffer, size);
		if (EFI_ERROR(status))
			return status;
		return EFI_SUCCESS;
	}

	/* Reads a file of the root through the UFS reader. */
	read_result = zbl_ufs_read(&root_partition.ufs, &file->ufs, position, buffer, size);
	if (read_result != ZBL_UFS_OK)
		return EFI_DEVICE_ERROR;

	/* Succeeded: the buffer holds the bytes. */
	return EFI_SUCCESS;
}

/*
 * The runtime descriptors sit above the boot allocations and leave the top
 * of the low block to the transition stack.
 */
_Static_assert(RUNTIME_DESCRIPTORS_OFFSET >= BOOT_ALLOCATIONS_OFFSET + ZBL6_MAX_BOOT_ALLOCATIONS * ZBL6_BOOT_ALLOCATION_SIZE &&
	       RUNTIME_DESCRIPTORS_OFFSET + ZBL6_UEFI_RUNTIME_MAP_MAX_BYTES + 0x2000U <= TRANSITION_STACK_TOP,
	       "UEFI runtime descriptors must fit their low-memory slot");

/* The text screen's record sits between the boot allocations and the runtime descriptors. */
_Static_assert(BOOT_ALLOCATIONS_OFFSET + ZBL6_MAX_BOOT_ALLOCATIONS * ZBL6_BOOT_ALLOCATION_SIZE <= ZBL6_TEXT_SCREEN_OFFSET &&
	       ZBL6_TEXT_SCREEN_OFFSET + sizeof(struct zbl6_text_screen) <= RUNTIME_DESCRIPTORS_OFFSET,
	       "the text screen record must fit its low-memory slot");

/* The record holds the whole grid of the loader's text screen. */
_Static_assert(ZBL6_TEXT_SCREEN_COLUMNS == ZBL_TEXT_COLUMNS && ZBL6_TEXT_SCREEN_ROWS == ZBL_TEXT_ROWS,
	       "the text screen record and the text screen must agree");

/* The HAL paints over the progress marks by these sizes. */
_Static_assert(ZBL6_PROGRESS_MARKS_WIDTH == DIAGNOSTIC_PANEL_WIDTH &&
	       ZBL6_PROGRESS_MARKS_HEIGHT == SMALL_MARK_STATUS_ROW + SMALL_MARK_HEIGHT,
	       "the progress marks must lie in the area the HAL paints");

/* The handoff must fit between its offset and the memory ranges in the low block. */
_Static_assert(ZBL6_HANDOFF_V8_UEFI_SIZE <= MEMORY_RANGES_OFFSET - HANDOFF_OFFSET,
	       "UEFI parameter handoff must fit its low-memory slot");

/* The discovery's partition styles are the handoff's partition schemes. */
_Static_assert(ZBL_UEFI_PARTITION_MBR == ZBL6_PARTITION_SCHEME_MBR,
	       "MBR discovery and handoff values must match");
_Static_assert(ZBL_UEFI_PARTITION_GPT == ZBL6_PARTITION_SCHEME_GPT,
	       "GPT discovery and handoff values must match");
