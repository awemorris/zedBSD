/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD init userland command.
 */

#include "child-wake.h"
#include "resident.h"
#include "root-check.h"
#include "userland/base/service/service-config.h"
#include "userland/base/service/rcconf.h"
#include "userland/base/service/service-option.h"
#include "userland/base/service/zsv1-server.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <uapi/system.h>
#include <uapi/thermal.h>

#define SERVICE_MAX 32
#define ARGUMENT_MAX 16

/* The record of when this boot started, readied and ended each service, for reading how long the boot took. */
#define TIMELINE_PATH "/var/log/init.log"

/* The boot parameter that chooses the order of the services, as the kernel reports it. */
#define BOOT_KMSG_SYSCTL "kern.boot.kmsg"

/* The room for one boot parameter's value, which is one short word. */
#define BOOT_PARAMETER_MAX 32

/*
 * How long a boot that puts the login first holds the late services back
 * for the desktop to take the display, and how often it looks.  A desktop
 * that is slower than this, or that never comes, has them start anyway.
 */
#define DESKTOP_WAIT_MS 30000U
#define DESKTOP_POLL_MS 100

/*
 * The longest init's loop waits for a request on the control socket or for a
 * child to end (BUG-715).  A request, an end of a child and the signals init
 * takes wake it earlier; this is only the bound, as the second the loop slept
 * before was.
 */
#define MAIN_LOOP_WAIT_MS 1000

/* Requests held while init waits for a service, and how often it looks at the socket and a oneshot then. */
#define DEFERRED_MAX 8
#define ONESHOT_POLL_MS 100

/* How long init waits for a service's readiness before it says so: a boot at its usual speed shows nothing. */
#define READY_NOTICE_MS 3000U

/*
 * How long a stopping process is given: a service after SIGTERM and after
 * SIGKILL, and the processes no service owns after each of the two.  A
 * process stuck in the kernel is left behind after these, so the shutdown
 * still reaches its final action.
 */
#define STOP_GRACE_MS 5000U
#define STOP_POLL_MS 100U

/*
 * The grace of each step once the kernel told init of a thermal emergency
 * with SIGUSR2: the power must go soon, so every process gets two seconds
 * after SIGTERM and two after SIGKILL, also in a shutdown already under
 * way.
 */
#define EMERGENCY_GRACE_MS 2000U

/* The record of the thermal emergencies init was told of, one line each. */
#define EMERGENCY_PATH "/var/log/thermal-emergency"

/*
 * The process states KERN_SYSTEM_GET_PROCESS reports for a process that has
 * already exited (the kernel's PROCESS_ZOMBIE and PROCESS_DEAD).
 */
#define PROCESS_STATE_ZOMBIE 4U
#define PROCESS_STATE_DEAD 5U

/*
 * How the final system action is retried when the kernel refuses it, which
 * it does while the volumes cannot be written out.  The first retries come
 * every few seconds; after them a warning says what is wrong, and the
 * retries go on at a slower pace in case the storage recovers.  The machine
 * is not reset or halted while the kernel refuses the action; how long a
 * volume whose writes keep failing may hold it is the kernel's own limit.
 */
#define ACTION_QUICK_RETRIES 12U
#define ACTION_QUICK_RETRY_SECONDS 5U
#define ACTION_SLOW_RETRY_SECONDS 60U

/* A service that ran this long was up: its end does not count with the ones before. */
#define SERVICE_STEADY_MS 60000U

/* An exit with 127 this soon after the start is a program that could not be run. */
#define SERVICE_UNRUNNABLE_MS 1000U

/* The ends in a row after which a service is given up, or a respawn one is started more slowly. */
#define SERVICE_QUICK_ENDS_MAX 5U

/* The seconds before each of those slower starts. */
#define SERVICE_SLOW_PAUSE_SECONDS 5U

/*
 * How long after a sleep a press of the power button is passed over, in
 * milliseconds.  Some firmware tells the button's release as it tells a press,
 * and the button that woke the machine may be let go only when the screen is
 * lit.
 */
#define WAKE_QUIET_MS 2000U

enum service_type { SERVICE_DAEMON, SERVICE_ONESHOT, SERVICE_RESPAWN };

enum service_state {
	SERVICE_STOPPED,
	SERVICE_STARTING,
	SERVICE_RUNNING,
	SERVICE_COMPLETED,
	SERVICE_FAILED,
	SERVICE_SKIPPED
};

enum init_action {
	INIT_ACTION_NONE,
	INIT_ACTION_HALT,
	INIT_ACTION_POWEROFF,
	INIT_ACTION_REBOOT
};

struct service {
	char name[64];
	char command[256];
	char arguments[512];
	char after[256];
	char
		requires[
		    256];
	enum service_type type;
	enum service_state state;
	pid_t pid;
	int enabled;
	int required;
	int restart_always;
	int restart_failure;
	int notify_fd3;
	unsigned notify_timeout;
	/* The ends in a row that came soon after a start; see note_service_ended(). */
	unsigned failures;
	/* When it was last up, and whether its program could not be run at all. */
	uint64_t up_since;
	int unrunnable;
	/*
	 * The service this one stands in for (replaces=): while
	 * this one is enabled the other is not started; when this one ends and
	 * is not started again, the other is.  The graphical login's greeter
	 * replaces the console's getty this way.
	 */
	char replaces[64];
	/*
	 * Set by late=yes for a service the login does not need at once (the
	 * network, sound, sshd, cron).  A boot that puts the login first
	 * starts it only after the other services have been started, and does
	 * not hold them for it; a debug boot starts it in its usual place.
	 */
	int late;
	/*
	 * Set by desktop=yes for the service that shows the desktop (the
	 * graphical login).  While it runs, a boot that puts the login first
	 * starts the late services only once the desktop has taken the
	 * display (KERN_INIT_DESKTOP_SHOWN) or the wait is over.
	 */
	int desktop;
	/*
	 * Set by last=yes for the console's login.  The boot starts it when
	 * every other service has been started, so that what they say on the
	 * console stands over the prompt and not after it.
	 */
	int last;
	/* Set when the service that stood in for this one ended: a round no longer holds it back for that one. */
	int given_back;
	/*
	 * Set once init has started the service in this boot.  The rounds of
	 * the boot start a service only once: one that ended while init
	 * waited for the desktop (a graphical login that gave the screen to
	 * the console) is not started again by the next round.
	 */
	int started_once;
	/*
	 * Set when the service's process ended while init waited for another
	 * one to stop.  Whether it is started again, or the service it stands
	 * in for is started, is then decided by reap_children; a start or a
	 * stop of the service in the meantime settles it.
	 */
	int end_undecided;
	/* Whether the process that ended in that way exited with success. */
	int end_success;
	/*
	 * How often the service came up since init started.  A held START
	 * compares it with its value when the request came.
	 */
	unsigned starts;
};

static struct service services[SERVICE_MAX];
static size_t service_count;
static volatile sig_atomic_t reload_requested;
static volatile sig_atomic_t action_requested;

/*
 * Set by SIGUSR2, the kernel's word that the machine overheats: the
 * shutdown becomes a power-off with a short grace, and no later request
 * changes that.  emergency_noted says init already wrote it down.
 */
static volatile sig_atomic_t emergency_requested;
static int emergency_noted;

/*
 * /dev/thermal, opened when init starts and kept for its life (-1 when
 * the kernel has no such node).  Init answers the emergency through it at
 * once, so the kernel gives init its two minutes instead of cutting the
 * power after ten seconds; opening it then could wait on a disk.
 */
static int thermal_descriptor = -1;

/*
 * The descriptor of /dev/system that hears the power button, read without
 * waiting; -1 before the boot has started every service, and on a kernel
 * without the events.  Init's loop reads it each time round.  The services
 * do not inherit it.
 */
static int power_button_descriptor = -1;

/*
 * What the events that come with the power button's say of the system's sleep.
 * The first is set from a sleep's beginning to its end.  The second is the
 * time, on the events' own clock, before which a press may still be what is
 * left of the one that woke the machine; zero, which no press comes before,
 * until the first sleep has ended.
 */
static int power_button_sleeping;
static uint64_t power_button_quiet_ns;

/* Set when the system is being stopped: a replaced service is not started then. */
static int services_stopping;

/*
 * The control socket's listener (-1 without one).  It is served while init
 * waits for a service too: a oneshot that asks for the power to be
 * cut, through /sbin/poweroff, waits for init's answer while init waits for it.
 */
static int control_listener = -1;

/*
 * A request that starts or stops services, received while init waited for a
 * service: it is carried out when init is back in its loop, as it was when such a
 * request waited in the listen queue.
 */
struct deferred_request {
	int client;
	struct zsv1_request request;
	/* How often the named service had come up when the request was held. */
	unsigned starts;
};

static struct deferred_request deferred_requests[DEFERRED_MAX];
static size_t deferred_count;

enum dependency_result {
	DEPENDENCIES_WAIT,
	DEPENDENCIES_READY,
	DEPENDENCIES_SKIP
};

/*
 * Which services one round of starting takes.  A boot that puts the login
 * first starts the services that are not late, then all that are left; a
 * debug boot starts all of them in one round.  The ones marked last have
 * the last round of every boot to themselves.
 */
enum start_round {
	START_ROUND_LOGIN,
	START_ROUND_ALL,
	START_ROUND_LAST
};

/*
 * Nonzero when this boot puts the login first: the graphical login starts
 * before the late services and does not wait for them.  Set once before the
 * services start.  The debug
 * boot (kmsg=console, Ctrl at the loader) leaves it 0 and starts the services
 * in the order their dependencies alone give, so the network is up before the
 * login.
 */
static int login_first;

/* Set when the round of the services marked last begins; until then none of them is started. */
static int last_round_begun;

/*
 * The descriptor of the boot's timeline (TIMELINE_PATH), or -1 before the
 * file systems are mounted or when the file cannot be written.  Opened once and
 * kept for init's life; the services do not inherit it.
 */
static int timeline_descriptor = -1;

/* The monotonic time init started at, the timeline's first line once the timeline is open. */
static uint64_t init_started_ms;

static void make_runtime_directories(void);
static struct rcconf_model *load_boot_snapshot(void);
static struct rcconf_model *load_rcconf_snapshot(void);
static void set_configured_hostname(const struct rcconf_model *snapshot);
static void run_startup_command(const char *path, char *name);
static pid_t fork_child(void);
static void discard_standard_output(void);
static int load_services(const struct rcconf_model *snapshot);
static int load_one_service(const char *name, const struct rcconf_model *snapshot);
static void report_unknown_services(const struct rcconf_model *snapshot);
static void report_unknown_settings(const struct rcconf_service *configured);
static int yes(const char *value);
static int on_off(const char *value, int *result);
static int parse_seconds(const char *value, unsigned minimum, unsigned maximum, unsigned *result);
static int open_control_socket(void);
static void start_enabled_services(void);
static void start_round(enum start_round round);
static enum dependency_result dependencies_state(const struct service *service, enum start_round round);
static enum dependency_result order_state(const struct service *service, enum start_round round);
static enum dependency_result requirements_state(const struct service *service);
static int boot_puts_login_first(void);
static int boot_parameter_is(const char *name, const char *expected);
static void wait_for_desktop(void);
static int desktop_running(void);
static void serve_one_request(int milliseconds);
static void timeline_open(void);
static void timeline_record(const char *event, const char *name);
static void timeline_write(uint64_t milliseconds, const char *event, const char *name);
static struct service *find_service(const char *name);
static struct service *replacer_of(const struct service *service);
static void release_replaced(const struct service *service);
static int terminal_state(enum service_state state);
static int spawn_service(struct service *service);
static int wait_for_child(pid_t child, int *status, unsigned milliseconds);
static void end_unready_service(struct service *service);
static void serve_while_waiting(void);
static void handle_deferred_requests(void);
static unsigned service_starts(const char *name);
static int start_already_done(const struct deferred_request *deferred);
static int wait_for_notification(struct service *service, int descriptor);
static uint64_t monotonic_milliseconds(void);
static int valid_failure_record(const char *record);
static int note_service_ended(struct service *service, int status);
static void collect_other_child(pid_t child, int status, void *context);
static void reap_children(void);
static void settle_ended_service(struct service *service, int success);
static void shutdown_system(enum init_action action);
static int stop_service(struct service *service);
static int wait_for_exit(pid_t pid, unsigned milliseconds);
static void stop_other_processes(void);
static unsigned signal_other_processes(int signal_number);
static unsigned wait_for_other_processes(unsigned milliseconds);
static int reload_policy(void);
static void handle_request(int client);
static void refuse_request(int client, int error);
static void dispatch_request(int client, const struct zsv1_request *request);
static int receive_request(int client, struct zsv1_request *request);
static int send_service(int client, const struct service *service);
static enum zsv1_service_state zsv1_state(enum service_state state);
static int send_dependencies(int client, const char *list, enum zsv1_record_type type);
static void install_signals(void);
static void signal_handler(int number);
static unsigned stop_grace_ms(void);
static void note_emergency(void);
static void keep_kernel_log_off_console(void);
static void power_button_open(void);
static int power_button_pressed(void);
static void power_button_follow_sleep(const struct system_event *event);
static int login_on_display(void);
static void answer_power_button(void);

/*
 * Runs the init command.
 */
int
main(
	void)
{
	int client;
	struct rcconf_model *snapshot;

	/* The time init started, which the timeline begins with. */
	init_started_ms = monotonic_milliseconds();

	/* Handles a failed getpid operation. */
	if (getpid() != 1) {
		fprintf(stderr, "init: must run as process 1\n");

		/* Reports operation failure. */
		return 1;
	}

	/* Takes the signals init answers. */
	install_signals();

	/* Stays in memory from before the swap is on, so that the machine can be stopped once the disk is gone. */
	stay_resident();

	/*
	 * An end of a child wakes the loops (BUG-715): the processes handed down
	 * to init are collected at once, not once a second.  Without it the loops
	 * still run, by their timeouts.
	 */
	if (child_wake_open() != 0) {
		fprintf(stderr, "init: SIGCHLD wake: %s\n", strerror(errno));
		(void)signal(SIGCHLD, SIG_DFL);
	}

	/* Keeps the node the thermal emergency is answered through; the services do not inherit it. */
	thermal_descriptor = open("/dev/thermal", O_RDONLY | O_CLOEXEC);

	/* The kernel's messages stay off the console from here on, so that the boot's lines and the login stand. */
	keep_kernel_log_off_console();

	/* A root the kernel could only mount read-only is checked before anything else. */
	root_check();

	make_runtime_directories();
	snapshot = load_boot_snapshot();
	set_configured_hostname(snapshot);
	run_startup_command("/sbin/mount", "mount");
	run_startup_command("/sbin/swapon", "swapon");

	/* The timeline, now that /var/log is where it stays. */
	timeline_open();

	/* Handles a failed load services operation. */
	if (load_services(snapshot) != 0) {
		fprintf(stderr,
			"init: continuing without service definitions\n");
	}
	report_unknown_services(snapshot);
	free(snapshot);

	/* Opens the control socket. */
	control_listener = open_control_socket();

	/* Handles the listener condition. */
	if (control_listener < 0)
		fprintf(stderr, "init: control socket: %s\n", strerror(errno));

	/* The boot parameters choose whether the login comes first. */
	login_first = boot_puts_login_first();

	start_enabled_services();

	printf("init: system running\n");
	timeline_record("system", "running");

	/* The console's login comes under everything the start has written. */
	last_round_begun = 1;
	start_round(START_ROUND_LAST);

	/* From here on the loop hears the power button. */
	power_button_open();

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		reap_children();

		/* A press of the power button turns the power off where no desktop answers it. */
		answer_power_button();

		/* Handles the action requested condition. */
		if (action_requested != 0)
			shutdown_system(action_requested);

		/* Handles the reload requested condition. */
		if (reload_requested) {
			reload_requested = 0;

			/* Handles a failed reload policy operation. */
			if (reload_policy() == 0) {
				/*
 * Runtime instances are deliberately preserved.
				 */
				printf("init: configuration reloaded\n");
			}
		}

		/* Carries out the requests held while init waited for a service. */
		handle_deferred_requests();

		/* Handles the listener condition. */
		if (control_listener < 0) {
			(void)child_wake_wait(-1, MAIN_LOOP_WAIT_MS);
			continue;
		}

		/* Answers the next request. */
		client = accept4(control_listener, NULL, NULL, SOCK_CLOEXEC);
		if (client >= 0) {
			handle_request(client);
			close(client);
			continue;
		}

		/* Waits for a request or for a child to end; the next round collects it. */
		(void)child_wake_wait(control_listener, MAIN_LOOP_WAIT_MS);
	}
}

/* Supports the make runtime directories operation. */
static void
make_runtime_directories(
	void)
{
	(void)mkdir("/var", 0755);
	(void)mkdir("/run", 0755);
	(void)mkdir("/var/log", 0755);

	/* The mark of a desktop shown is this boot's to leave, not the last one's. */
	(void)unlink(KERN_INIT_DESKTOP_SHOWN);

	/* Nor is a session of the last boot: its process IDs are not this boot's. */
	(void)unlink(KERN_SESSION_RUNNING);

	/* The automatic login has its turn once in each boot. */
	(void)unlink(KERN_AUTOLOGIN_DONE);
}

/*
 * The policy the boot starts with.  When /etc/rc.conf cannot be read somebody
 * must still be able to log in and correct it, so the console's login is
 * started with what the release's defaults say.  A reload does not do this.
 */
static struct rcconf_model *
load_boot_snapshot(
	void)
{
	struct rcconf_model *snapshot;

	/* The machine's configuration, as every boot takes it. */
	snapshot = load_rcconf_snapshot();
	if (snapshot != NULL)
		return snapshot;
	fprintf(stderr, "init: cannot load %s: %s\n", RCCONF_PATH, strerror(errno));

	/* The defaults, with the console's login enabled over them. */
	snapshot = malloc(sizeof(*snapshot));
	if (snapshot == NULL)
		return NULL;
	rcconf_load_fallback(RCCONF_DEFAULTS_PATH, "getty_console", snapshot);
	fprintf(stderr, "init: starting only the defaults and the console login; correct %s and restart\n", RCCONF_PATH);

	/* Succeeded: the boot has a login to start. */
	return snapshot;
}

/* Supports the load rcconf snapshot operation. */
static struct rcconf_model *
load_rcconf_snapshot(
	void)
{
	struct rcconf_model *snapshot;
	int error;

	snapshot = malloc(sizeof(*snapshot));

	/* Handles the snapshot availability. */
	if (snapshot == NULL)
		return NULL;

	/* Handles a failed rcconf load operation. */
	if (rcconf_load_system(snapshot) == 0)
		return snapshot;
	error = errno;
	free(snapshot);
	errno = error;

	/* Reports that no result is available. */
	return NULL;
}

/* Supports the set configured hostname operation. */
static void
set_configured_hostname(
	const struct rcconf_model *snapshot)
{
	/* Handles a failed sethostname operation. */
	if (snapshot != NULL && snapshot->hostname[0] != '\0' &&
	    sethostname(snapshot->hostname, strlen(snapshot->hostname)) != 0)
		fprintf(stderr, "init: sethostname: %s\n", strerror(errno));
}

/* Runs filesystem setup in order while retaining console recovery on failure. */
static void
run_startup_command(
	const char *path,
	char *name)
{
	pid_t child;
	pid_t waited;
	int status;
	char *arguments[] = {name, "-a", NULL};

	child = fork_child();
	if (child < 0) {
		fprintf(stderr, "init: %s -a: fork: %s\n", name, strerror(errno));
		return;
	}
	if (child == 0) {
		execv(path, arguments);
		fprintf(stderr, "init: exec %s: %s\n", path,
			strerror(errno));
		_exit(127);
	}

	/* Signals must not let service startup race an unfinished setup command. */
	do {
		waited = waitpid(child, &status, 0);
	} while (waited < 0 && errno == EINTR);
	if (waited != child) {
		fprintf(stderr, "init: %s -a: wait: %s\n", name, strerror(errno));
		return;
	}
	/* Says how it failed: an exit status, or the signal that killed it. */
	if (WIFSIGNALED(status))
		fprintf(stderr, "init: %s -a killed by signal %d\n", name,
			WTERMSIG(status));
	else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		fprintf(stderr, "init: %s -a failed (status %d)\n", name,
			WIFEXITED(status) ? WEXITSTATUS(status) : -1);
}

/*
 * Forks a child that answers signals as any program does.
 *
 * The child would otherwise keep init's own handlers until its exec, and a
 * SIGTERM that came in between would only set a flag of init's copy and be
 * lost.  Every signal is held across the fork, so one that comes in that time
 * is taken with the default action.
 */
static pid_t
fork_child(
	void)
{
	static const int handled[] = {
		SIGHUP, SIGINT, SIGTERM, SIGUSR1, SIGUSR2, SIGCHLD
	};
	sigset_t every;
	sigset_t previous;
	size_t index;
	pid_t child;
	int error;

	/* Holds every signal, in init and in the child that copies its mask. */
	(void)sigfillset(&every);
	(void)sigprocmask(SIG_SETMASK, &every, &previous);

	/* Makes the child, keeping the reason of a failure. */
	child = fork();
	error = errno;

	/* The child gives up init's handlers. */
	if (child == 0) {
		for (index = 0; index < sizeof(handled) / sizeof(handled[0]); index++)
			(void)signal(handled[index], SIG_DFL);
	}

	/* Takes what was held. */
	(void)sigprocmask(SIG_SETMASK, &previous, NULL);
	errno = error;

	/* The child's process id, 0 in the child, or -1 with errno set. */
	return child;
}

/*
 * Sends a service's standard output to /dev/null.
 *
 * Init's own standard streams are the console, where what a service says of
 * its usual work would run into the lines of the boot and the login prompt.
 * Its standard error stays there, so that a reason for a failure is seen.  A
 * program that needs the console, such as getty, opens the device itself.
 * Called in the child, between the fork and the exec.
 */
static void
discard_standard_output(
	void)
{
	int descriptor;

	/* Without the null device the service keeps the console. */
	descriptor = open("/dev/null", O_WRONLY);
	if (descriptor < 0)
		return;

	/* Takes the place of the standard output; the spare descriptor is not the service's. */
	(void)dup2(descriptor, STDOUT_FILENO);
	if (descriptor != STDOUT_FILENO)
		(void)close(descriptor);
}

/* Supports the load services operation. */
static int
load_services(
	const struct rcconf_model *snapshot)
{
	DIR *directory;
	struct dirent *entry;

	service_count = 0;

	directory = opendir("/etc/service.d");

	/* Handles the directory availability. */
	if (directory == NULL) {
		fprintf(stderr, "init: /etc/service.d: %s\n", strerror(errno));

		/* Reports operation failure. */
		return -1;
	}

	while ((entry = readdir(directory)) != NULL) {
		/* Handles the entry condition. */
		if (entry->d_name[0] == '.')
			continue;

		/* Handles a failed load one service operation. */
		if (load_one_service(entry->d_name, snapshot) != 0) {
			fprintf(stderr,
				"init: invalid service definition: %s\n",
				entry->d_name);
		}
	}

	closedir(directory);

	/* Reports successful completion. */
	return 0;
}

/*
 * Supports the report unknown services operation.
 *
 * A configuration that names a service with no definition has usually been
 * written wrongly, and saying so is more use than silence.  One written
 * down as optional is expected to be absent whenever the package that
 * carries it was left out, so that one is passed over without a word.
 * A setting that a loaded service does not declare is said the same way.
 */
static void
report_unknown_services(
	const struct rcconf_model *snapshot)
{
	const struct rcconf_service *configured;
	size_t index;
	size_t loaded;
	int found;

	/* Handles the snapshot availability. */
	if (snapshot == NULL)
		return;

	/* Process each element required by the operation. */
	for (index = 0; index < snapshot->service_count; index++) {
		configured = &snapshot->services[index];
		found = 0;

		/* Process each remaining element. */
		for (loaded = 0; loaded < service_count; loaded++) {
			if (strcmp(services[loaded].name,
			    configured->name) == 0) {
				found = 1;
				break;
			}
		}

		/* The settings of a service that is there are checked against its options. */
		if (found) {
			report_unknown_settings(configured);
			continue;
		}

		/* Says nothing about one that may not be there. */
		if (configured->optional)
			continue;
		fprintf(stderr,
			"init: %s: no definition in /etc/service.d\n",
			configured->name);
	}
}

/* Says which settings of a service its definition does not declare: a misspelt name, or another release's. */
static void
report_unknown_settings(
	const struct rcconf_service *configured)
{
	struct service_option option;
	char path[320];
	size_t index;
	int status;

	/* The definition, as load_one_service names it. */
	(void)snprintf(path, sizeof(path), "/etc/service.d/%s", configured->name);

	/* Looks each setting up among the declared options. */
	for (index = 0; index < configured->setting_count; index++) {
		status = service_option_find(path, configured->settings[index].name, &option);
		if (status != 0 && errno == ENOENT)
			fprintf(stderr, "init: %s: %s is not an option of this service\n", configured->name, configured->settings[index].name);
	}
}

/* Supports the load one service operation. */
static int
load_one_service(
	const char *name,
	const struct rcconf_model *snapshot)
{
	struct service *service;
	char path[320], value[64];
	size_t after_count, requires_count;
	int enabled;
	int replaces_error;

	/* Handles a failed service name valid operation. */
	if (!service_name_valid(name) || service_count == SERVICE_MAX ||
	    snprintf(path, sizeof(path), "/etc/service.d/%s", name) >=
		(int)sizeof(path))

		/* Reports operation failure. */
		return -1;

	service = &services[service_count];
	memset(service, 0, sizeof(*service));
	strcpy(service->name, name);

	/* Handles a failed assignment get operation. */
	if (assignment_get(path, "command", service->command,
			   sizeof(service->command)) != 0 ||
	    service->command[0] != '/')

		/* Reports operation failure. */
		return -1;

	(void)assignment_get(path, "arguments", service->arguments,
			     sizeof(service->arguments));

	/* The service this one stands in for, when it names one. */
	replaces_error = assignment_get(path, "replaces", service->replaces,
					sizeof(service->replaces));
	if (replaces_error != 0)
		service->replaces[0] = '\0';

	/* Handles the reported system error. */
	if ((assignment_get(path, "after", service->after,
			    sizeof(service->after)) != 0 &&
	     errno != ENOENT) ||
	    (assignment_get(path, "requires", service->requires,
			    sizeof(service->requires)) != 0 &&
	     errno != ENOENT) ||
	    zsv1_server_dependency_lists_validate(
		service->after, service->requires, &after_count,
		&requires_count) != 0)

		/* Reports operation failure. */
		return -1;
	service->notify_timeout = 10;

	service->type = SERVICE_DAEMON;

	/* Handles a failed assignment get operation. */
	if (assignment_get(path, "type", value, sizeof(value)) == 0) {
		/* Selects the matching value. */
		if (strcmp(value, "oneshot") == 0)
			service->type = SERVICE_ONESHOT;
		else if (strcmp(value, "respawn") == 0)
			service->type = SERVICE_RESPAWN;
		else if (strcmp(value, "daemon") != 0)

			/* Reports operation failure. */
			return -1;
	}

	/* Handles a failed assignment get operation. */
	if (assignment_get(path, "required", value, sizeof(value)) == 0)
		service->required = yes(value);

	/* A service the login does not need at once, which a boot that puts the login first starts last. */
	if (assignment_get(path, "late", value, sizeof(value)) == 0)
		service->late = yes(value);

	/* The console's login, which every boot starts after the other services. */
	if (assignment_get(path, "last", value, sizeof(value)) == 0)
		service->last = yes(value);

	/* The service that shows the desktop, which the late ones wait for in a boot that puts the login first. */
	if (assignment_get(path, "desktop", value, sizeof(value)) == 0)
		service->desktop = yes(value);

	/* Handles a failed assignment get operation. */
	if (assignment_get(path, "restart", value, sizeof(value)) == 0) {
		service->restart_always = strcmp(value, "always") == 0;
		service->restart_failure = strcmp(value, "on-failure") == 0;
	}

	/* Handles a failed assignment get operation. */
	if (assignment_get(path, "notify-fd3", value, sizeof(value)) == 0 &&
	    on_off(value, &service->notify_fd3) != 0)

		/* Reports operation failure. */
		return -1;

	/* Handles a failed assignment get operation. */
	if (assignment_get(path, "notify-timeout", value, sizeof(value)) == 0 &&
	    parse_seconds(value, 1, 300, &service->notify_timeout) != 0)

		/* Reports operation failure. */
		return -1;

	/* Handles the service condition. */
	if (service->notify_fd3 && service->type == SERVICE_ONESHOT)
		return -1;

	service->enabled =
	    snapshot != NULL &&
	    rcconf_service_enabled(snapshot, name, &enabled) == 0 && enabled;
	service->state = SERVICE_STOPPED;
	service_count++;

	/* Reports successful completion. */
	return 0;
}

/* Supports the yes operation. */
static int
yes(
	const char *value)
{
	int function_result;

	/* Computes the function result. */
	function_result = value != NULL &&
	       (strcmp(value, "YES") == 0 || strcmp(value, "yes") == 0 ||
		strcmp(value, "1") == 0 || strcmp(value, "true") == 0);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the on off operation. */
static int
on_off(
	const char *value,
	int *result)
{
	/* Selects the matching value. */
	if (strcmp(value, "on") == 0) {
		*result = 1;
		/* Reports successful completion. */
		return 0;
	}

	/* Selects the matching value. */
	if (strcmp(value, "off") == 0) {
		*result = 0;
		/* Reports successful completion. */
		return 0;
	}

	/* Reports operation failure. */
	return -1;
}

/* Supports the parse seconds operation. */
static int
parse_seconds(
	const char *value,
	unsigned minimum,
	unsigned maximum,
	unsigned *result)
{
	char *end;
	unsigned long number;

	/* Handles the value availability. */
	if (value == NULL || *value == '\0')
		return -1;
	number = strtoul(value, &end, 10);

	/* Checks the current endpoint. */
	if (*end != '\0' || number < minimum || number > maximum)
		return -1;
	*result = (unsigned)number;
	/* Reports successful completion. */
	return 0;
}

/* Supports the open control socket operation. */
static int
open_control_socket(
	void)
{
	int error;
	struct sockaddr_un address;
	int descriptor;

	descriptor = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);

	/* Checks the file descriptor. */
	if (descriptor < 0)
		return -1;

	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	strcpy(address.sun_path, KERN_INIT_SOCKET);

	(void)unlink(address.sun_path);

	/* Handles a failed bind operation. */
	if (bind(descriptor, (struct sockaddr *)&address, sizeof(address)) !=
		0 ||
	    chmod(address.sun_path, 0600) != 0 || listen(descriptor, 8) != 0) {
		error = errno;

		close(descriptor);
		errno = error;

		/* Reports operation failure. */
		return -1;
	}

	(void)fcntl(descriptor, F_SETFL, O_NONBLOCK);

	/* Returns the computed result. */
	return descriptor;
}

/*
 * Starts the enabled services in the order their dependencies give.
 *
 * A boot that puts the login first starts the services that are not late
 * in a first round, so the graphical login does not wait for the network,
 * sound or sshd, and the late ones in a second round after it.
 */
static void
start_enabled_services(
	void)
{
	size_t index;

	/* The login's round: every service but the late ones. */
	if (login_first) {
		timeline_record("order", "login-first");
		start_round(START_ROUND_LOGIN);
		timeline_record("round", "login-started");

		/* The late services wait for the desktop to take the display, so that they do not slow its start. */
		wait_for_desktop();
	} else {
		timeline_record("order", "dependencies");
	}

	/* A halt, power-off or reboot asked for meanwhile starts nothing more; the loop carries it out. */
	if (action_requested != 0)
		return;

	/* Every service still waiting, the late ones included. */
	start_round(START_ROUND_ALL);
	if (action_requested != 0)
		return;

	/* A service still waiting after every pass waits for itself. */
	for (index = 0; index < service_count; index++) {
		/* Only an enabled service that was never started is in a cycle. */
		if (!services[index].enabled)
			continue;
		if (services[index].state != SERVICE_STOPPED)
			continue;
		if (services[index].started_once)
			continue;

		/* One marked last has its round after this. */
		if (services[index].last)
			continue;

		/* Marks it failed, which is what a service that can never start is. */
		services[index].state = SERVICE_FAILED;
		fprintf(stderr, "init: dependency cycle: %s\n", services[index].name);
		timeline_record("cycle", services[index].name);
	}
}

/*
 * Starts each service of one round whose dependencies are met, pass after
 * pass, so that a service waiting for another starts in the pass after it.
 */
static void
start_round(
	enum start_round round)
{
	struct service *service;
	struct service *replacer;
	enum dependency_result dependencies;
	size_t pass;
	size_t index;

	/* As many passes as there are services: each pass starts at least one, or none is left that can start. */
	for (pass = 0; pass < service_count; pass++) {
		/* Each service not started yet. */
		for (index = 0; index < service_count; index++) {
			service = &services[index];

			/*
			 * Collects the services that ended while the one before was waited
			 * for, so a restart or the login in place of a greeter that gave up
			 * does not wait for the rest of the round.
			 */
			reap_children();

			/* A halt, power-off or reboot asked for meanwhile starts nothing more; the loop carries it out. */
			if (action_requested != 0)
				return;

			/* A disabled service, or one this boot has already dealt with, is passed over. */
			if (!service->enabled)
				continue;
			if (service->state != SERVICE_STOPPED)
				continue;
			if (service->started_once)
				continue;

			/* The login's round leaves the late services for the next. */
			if (round == START_ROUND_LOGIN && service->late)
				continue;

			/* A service another enabled one stands in for waits until that one gives up (replaces=). */
			replacer = NULL;
			if (!service->given_back)
				replacer = replacer_of(service);
			if (replacer != NULL) {
				service->state = SERVICE_SKIPPED;
				fprintf(stderr, "init: %s replaced by %s\n", service->name, replacer->name);
				timeline_record("replaced", service->name);
				continue;
			}

			/* A service marked last is left for its round. */
			if (round != START_ROUND_LAST && service->last)
				continue;

			/* The dependencies decide whether it starts now, later, or not at all. */
			dependencies = dependencies_state(service, round);
			if (dependencies == DEPENDENCIES_READY) {
				(void)spawn_service(service);
			} else if (dependencies == DEPENDENCIES_SKIP) {
				service->state = SERVICE_SKIPPED;
				fprintf(stderr, "init: skipped %s: required dependency failed\n", service->name);
				timeline_record("skipped", service->name);
			}
		}
	}
}

/*
 * Reports whether a service can start now: the services it is ordered after
 * have settled, and the ones it requires are up.
 */
static enum dependency_result
dependencies_state(
	const struct service *service,
	enum start_round round)
{
	enum dependency_result order;
	enum dependency_result requirements;

	/* The services named in after=. */
	order = order_state(service, round);
	if (order != DEPENDENCIES_READY)
		return order;

	/* The services named in requires=. */
	requirements = requirements_state(service);
	if (requirements != DEPENDENCIES_READY)
		return requirements;

	/* Succeeded: the service can start now. */
	return DEPENDENCIES_READY;
}

/*
 * Reports whether the services a service is ordered after (after=) have
 * settled.  While the login's services start, a late service in the list
 * is not waited for: it starts in the next round, after this one.
 */
static enum dependency_result
order_state(
	const struct service *service,
	enum start_round round)
{
	struct service *dependency;
	char copy[256];
	char *name;
	int settled;

	/* A service ordered after nothing can start. */
	if (service->after[0] == '\0')
		return DEPENDENCIES_READY;

	/* Each name of the list. */
	strcpy(copy, service->after);
	for (name = strtok(copy, ",");
	     name != NULL;
	     name = strtok(NULL, ",")) {
		/* A name no definition has is a broken order: the service is not started. */
		dependency = find_service(name);
		if (dependency == NULL)
			return DEPENDENCIES_SKIP;

		/* A late service is not waited for in the login's round. */
		if (round == START_ROUND_LOGIN && dependency->late)
			continue;

		/* A disabled service never starts, so nothing waits for it. */
		if (!dependency->enabled)
			continue;

		/* One still on its way holds the service back. */
		settled = terminal_state(dependency->state);
		if (!settled)
			return DEPENDENCIES_WAIT;
	}

	/* Succeeded: everything it is ordered after has settled. */
	return DEPENDENCIES_READY;
}

/*
 * Reports whether the services a service requires (requires=) are up.  A
 * requirement that is late is not up in the login's round, so the service
 * waits for the next round with it.
 */
static enum dependency_result
requirements_state(
	const struct service *service)
{
	struct service *dependency;
	char copy[256];
	char *name;

	/* A service that requires nothing can start. */
	if (service->requires[0] == '\0')
		return DEPENDENCIES_READY;

	/* Each name of the list. */
	strcpy(copy, service->requires);
	for (name = strtok(copy, ",");
	     name != NULL;
	     name = strtok(NULL, ",")) {
		/* A requirement that is missing or disabled never comes up: the service is not started. */
		dependency = find_service(name);
		if (dependency == NULL)
			return DEPENDENCIES_SKIP;
		if (!dependency->enabled)
			return DEPENDENCIES_SKIP;

		/* A requirement that failed or was not started takes the service with it. */
		if (dependency->state == SERVICE_FAILED)
			return DEPENDENCIES_SKIP;
		if (dependency->state == SERVICE_SKIPPED)
			return DEPENDENCIES_SKIP;

		/* A requirement neither running nor completed is still to come. */
		if (dependency->state != SERVICE_RUNNING && dependency->state != SERVICE_COMPLETED)
			return DEPENDENCIES_WAIT;
	}

	/* Succeeded: everything it requires is up. */
	return DEPENDENCIES_READY;
}

/*
 * Waits, a bounded time, for the desktop to take the display.
 *
 * The wait ends when the mark is there, when no desktop service is running
 * any more (it gave the screen back to the console), when the bound is
 * reached, or when a halt, power-off or reboot is asked for.  Meanwhile the
 * control socket is answered, and the services that ended are collected
 * before the mark and the desktop are looked for, so that what an end calls
 * for is done before the services this wait holds back, also for an end
 * inside the stop a request asked for: a service is started again, and a
 * greeter that gave up lets the console's getty start.
 */
static void
wait_for_desktop(
	void)
{
	uint64_t deadline;
	uint64_t now;
	int running;
	int shown;

	/* The bound, from now. */
	deadline = monotonic_milliseconds() + DESKTOP_WAIT_MS;

	/* Looks until one of the ends comes. */
	for (;;) {
		/* A system action is carried out by the loop. */
		if (action_requested != 0)
			return;

		/* Collects the services that ended, and decides what a stop's wait left to decide. */
		reap_children();

		/* The desktop has taken the display. */
		shown = access(KERN_INIT_DESKTOP_SHOWN, F_OK);
		if (shown == 0) {
			timeline_record("desktop", "shown");
			return;
		}

		/* No desktop runs (none is enabled, or it gave the screen to the console). */
		running = desktop_running();
		if (!running) {
			timeline_record("desktop", "not-running");
			return;
		}

		/* The bound is reached. */
		now = monotonic_milliseconds();
		if (now >= deadline) {
			timeline_record("desktop", "wait-expired");
			return;
		}

		/* Answers a request or waits a little. */
		serve_one_request(DESKTOP_POLL_MS);
	}
}

/* Reports whether a service that shows the desktop is running. */
static int
desktop_running(
	void)
{
	size_t index;

	/* Each enabled desktop service. */
	for (index = 0; index < service_count; index++) {
		/* Only a desktop service that this boot enabled counts. */
		if (!services[index].desktop)
			continue;
		if (!services[index].enabled)
			continue;

		/* One that runs is still on its way to the display. */
		if (services[index].state == SERVICE_RUNNING)
			return 1;
	}

	/* None runs. */
	return 0;
}

/*
 * Answers one request on the control socket, or waits up to the given time
 * for one.  Without a socket it only waits.
 */
static void
serve_one_request(
	int milliseconds)
{
	int client;

	/* Without a socket there is nothing to answer; the end of a child still ends the wait. */
	if (control_listener < 0) {
		(void)child_wake_wait(-1, milliseconds);
		return;
	}

	/* A connection waiting now is answered at once. */
	client = accept4(control_listener, NULL, NULL, SOCK_CLOEXEC);
	if (client >= 0) {
		handle_request(client);
		close(client);
		return;
	}

	/* Otherwise waits a little for one, or for a child to end. */
	(void)child_wake_wait(control_listener, milliseconds);
}

/*
 * Reports whether this boot puts the graphical login first, before the late
 * services.  The console's getty is started last in every boot.
 *
 * Only the debug boot does not: the one that asks for the kernel's messages on
 * the console (kmsg=console, which the loader hands over when Ctrl is held).
 * It starts the network and the others in their usual place, so the network is
 * up by the time the login is.  A boot that names no kmsg= at all, as the
 * Raspberry Pi's command line does, is not a debug boot; nor is the console's
 * login alone (login=console, Shift at the loader).
 */
static int
boot_puts_login_first(
	void)
{
	int debug;

	/* The kernel's messages on the console are the debug boot's. */
	debug = boot_parameter_is(BOOT_KMSG_SYSCTL, "console");
	if (debug)
		return 0;

	/* Succeeded: the login comes first. */
	return 1;
}

/*
 * Reports whether a boot parameter, read through its sysctl, has the given
 * value.  A kernel that cannot say is taken as a boot without it.
 */
static int
boot_parameter_is(
	const char *name,
	const char *expected)
{
	char value[BOOT_PARAMETER_MAX];
	size_t size;
	int error;
	int differs;

	/* Asks the kernel for the parameter. */
	size = sizeof(value);
	error = sysctlbyname(name, value, &size, NULL, 0);
	if (error != 0)
		return 0;

	/* An answer that is not one terminated string is not the value. */
	if (size == 0 || size > sizeof(value))
		return 0;
	if (value[size - 1] != '\0')
		return 0;

	/* Compares it with the value asked about. */
	differs = strcmp(value, expected);
	if (differs != 0)
		return 0;

	/* Succeeded: the parameter has the value. */
	return 1;
}

/*
 * Opens a new timeline for this boot and writes its first lines: when init
 * started and when the file systems were mounted.
 */
static void
timeline_open(
	void)
{
	int descriptor;

	/* Each boot writes its own timeline over the last one. */
	descriptor = open(TIMELINE_PATH, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (descriptor < 0) {
		fprintf(stderr, "init: %s: %s\n", TIMELINE_PATH, strerror(errno));
		return;
	}

	/* The descriptor stays open for the services started later. */
	timeline_descriptor = descriptor;

	/* The start of init, which came before the file could be written, and the mounts. */
	timeline_write(init_started_ms, "init", "started");
	timeline_record("mount", "done");
}

/* Writes one event of the boot into the timeline at the present time. */
static void
timeline_record(
	const char *event,
	const char *name)
{
	uint64_t now;

	/* The time since the kernel started, which the services' own logs also count in. */
	now = monotonic_milliseconds();
	timeline_write(now, event, name);
}

/*
 * Writes one line of the timeline: the seconds since the kernel started,
 * to the millisecond, the event and the service or the step it is about.
 */
static void
timeline_write(
	uint64_t milliseconds,
	const char *event,
	const char *name)
{
	char line[160];
	int length;

	/* Without a timeline there is nothing to write to. */
	if (timeline_descriptor < 0)
		return;

	/* Formats the line; one that does not fit is cut. */
	length = snprintf(line, sizeof(line), "%llu.%03llu %s %s\n",
			  (unsigned long long)(milliseconds / 1000U),
			  (unsigned long long)(milliseconds % 1000U),
			  event,
			  name);
	if (length < 0)
		return;
	if ((size_t)length >= sizeof(line))
		length = (int)sizeof(line) - 1;

	/* Writes it whole; a failed write loses only this line. */
	(void)write(timeline_descriptor, line, (size_t)length);
}

/* Supports the find service operation. */
static struct service *
find_service(
	const char *name)
{
	size_t index;

	/* Process each remaining element. */
	for (index = 0; index < service_count; index++) {
		/* Selects the matching value. */
		if (strcmp(services[index].name, name) == 0)
			return &services[index];
	}

	/* Reports that no result is available. */
	return NULL;
}

/* Finds the enabled service that stands in for a service (replaces=), or NULL. */
static struct service *
replacer_of(
	const struct service *service)
{
	size_t index;
	int same;

	/* Each other enabled service that names this one. */
	for (index = 0; index < service_count; index++) {
		if (&services[index] == service || !services[index].enabled)
			continue;
		if (services[index].replaces[0] == '\0')
			continue;
		same = strcmp(services[index].replaces, service->name);
		if (same == 0)
			return &services[index];
	}

	/* No service stands in for it. */
	return NULL;
}

/* Starts the service an ended one stood in for, unless the system is being stopped. */
static void
release_replaced(
	const struct service *service)
{
	struct service *replaced;

	/* Nothing named, or the system is stopping or about to. */
	if (service->replaces[0] == '\0' || services_stopping || action_requested != 0)
		return;

	/* The service it stood in for, when that one is enabled and was held back. */
	replaced = find_service(service->replaces);
	if (replaced == NULL || !replaced->enabled || replaced->state != SERVICE_SKIPPED)
		return;

	/* Starts it, at once or, for one marked last while the boot is still starting services, in its round. */
	fprintf(stderr, "init: %s ended; starting %s\n", service->name, replaced->name);
	replaced->state = SERVICE_STOPPED;
	replaced->given_back = 1;
	if (!replaced->last || last_round_begun)
		(void)spawn_service(replaced);
}

/* Supports the terminal state operation. */
static int
terminal_state(
	enum service_state state)
{
	/* Returns the computed result. */
	return state == SERVICE_RUNNING || state == SERVICE_COMPLETED ||
	       state == SERVICE_FAILED || state == SERVICE_SKIPPED;
}

/* Supports the spawn service operation. */
static int
spawn_service(
	struct service *service)
{
	int error_local;
	int error_local1;
	int error_local2;
	char argument_copy[512], *argv[ARGUMENT_MAX];
	char *argument;
	int count = 1, status, notify_pipe[2] = {-1, -1};
	int waited;
	pid_t child;

	/* Once a halt, power-off or reboot was asked for, nothing starts any more. */
	if (action_requested != 0) {
		errno = ECANCELED;
		return -1;
	}

	/* Handles the service condition. */
	if (service->state == SERVICE_RUNNING ||
	    service->state == SERVICE_STARTING) {
		errno = EBUSY;

		/* Reports operation failure. */
		return -1;
	}

	/* A start settles an end that was still to be decided. */
	service->end_undecided = 0;

	/*
	 * The program is named to itself by the path it was run from, not by
	 * the name of the service.  A program that re-executes itself has
	 * only this to go on, and one that is handed a bare name cannot find
	 * itself again; it is also what a program prints when it reports its
	 * own name.
	 */
	argv[0] = service->command;

	strcpy(argument_copy, service->arguments);

	/* Process each element required by the operation. */
	for (argument = strtok(argument_copy, " \t"); argument != NULL;
	     argument = strtok(NULL, " \t")) {
		/* Checks the remaining item count. */
		if (count + 1 >= ARGUMENT_MAX) {
			fprintf(stderr, "init: too many arguments for %s\n",
				service->name);
			errno = E2BIG;

			/* Reports operation failure. */
			return -1;
		}
		argv[count++] = argument;
	}

	argv[count] = NULL;

	service->state = SERVICE_STARTING;

	/* Handles a failed pipe2 operation. */
	if (service->notify_fd3 &&
	    pipe2(notify_pipe, O_CLOEXEC | O_NONBLOCK) != 0) {
		service->state = SERVICE_FAILED;

		/* Reports operation failure. */
		return -1;
	}

	child = fork_child();

	/* Checks the child process state. */
	if (child == 0) {
		/* Handles the service condition. */
		if (service->notify_fd3) {
			close(notify_pipe[0]);

			/* Handles a failed dup2 operation. */
			if (dup2(notify_pipe[1], 3) < 0 ||
			    fcntl(3, F_SETFD, 0) != 0 ||
			    setenv("KERN_NOTIFY_FD", "3", 1) != 0)
				_exit(126);

			/* Handles the notify pipe condition. */
			if (notify_pipe[1] != 3)
				close(notify_pipe[1]);
		}

		/* What the service says of its usual work stays off the console. */
		discard_standard_output();
		execv(service->command, argv);
		fprintf(stderr, "init: exec %s: %s\n", service->command,
			strerror(errno));
		_exit(127);
	}

	/* Checks the child process state. */
	if (child < 0) {
		error_local = errno;

		/* Handles the notify pipe condition. */
		if (notify_pipe[0] >= 0)
			close(notify_pipe[0]);

		/* Handles the notify pipe condition. */
		if (notify_pipe[1] >= 0)
			close(notify_pipe[1]);
		service->state = SERVICE_FAILED;
		errno = error_local;

		/* Reports operation failure. */
		return -1;
	}

	service->pid = child;
	service->started_once = 1;
	timeline_record("start", service->name);

	/* Handles the service condition. */
	if (service->notify_fd3) {
		close(notify_pipe[1]);

		/* Handles a failed wait for notification operation. */
		if (wait_for_notification(service, notify_pipe[0]) != 0) {
			error_local1 = errno;

			close(notify_pipe[0]);

			/* A service that broke is ended here; one given up for a system action is left to the shutdown. */
			if (error_local1 != ECANCELED)
				end_unready_service(service);

			/* A system action came first: the process stays on record and is stopped with the others. */
			if (service->pid != 0) {
				printf("init: %s still starting at the system action\n", service->name);
				errno = ECANCELED;
				return -1;
			}

			service->state = SERVICE_FAILED;
			timeline_record("failed", service->name);
			errno = error_local1;

			/* Reports operation failure. */
			return -1;
		}
		close(notify_pipe[0]);
	}

	/* Handles the service condition. */
	if (service->type != SERVICE_ONESHOT) {
		service->state = SERVICE_RUNNING;
		service->starts++;
		service->up_since = monotonic_milliseconds();

		/* The console's login says so itself; the line could come after its prompt. */
		if (!service->last)
			printf("init: started %s pid %ld\n", service->name, (long)child);
		timeline_record("running", service->name);

		/* Reports successful completion. */
		return 0;
	}

	/* Waits for the oneshot, serving the control socket meanwhile. */
	waited = wait_for_child(child, &status, 0);
	if (waited > 0) {
		/* A halt, power-off or reboot was asked for: the service is stopped with the others. */
		printf("init: oneshot %s still running at the system action\n",
		       service->name);

		/* Reports successful completion. */
		return 0;
	}

	/* Handles a failed wait. */
	if (waited < 0) {
		error_local2 = errno;

		service->state = SERVICE_FAILED;
		service->pid = 0;
		fprintf(stderr, "init: oneshot %s wait failed\n",
			service->name);
		errno = error_local2;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles a failed WIFEXITED operation. */
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		service->state = SERVICE_FAILED;
		service->pid = 0;
		fprintf(stderr, "init: oneshot %s failed\n", service->name);
		timeline_record("failed", service->name);
		errno = EIO;

		/* Reports operation failure. */
		return -1;
	}

	service->state = SERVICE_COMPLETED;
	service->pid = 0;
	timeline_record("done", service->name);

	/* Reports successful completion. */
	return 0;
}

/*
 * Waits for a service's process to end while serving the control socket, at
 * most the given time; 0 gives no limit.  Returns 0 when it ended (its status
 * in *status), 1 when a halt, power-off or reboot was asked for first, 2 when
 * the time is up, and -1 when the wait failed (errno).
 */
static int
wait_for_child(
	pid_t child,
	int *status,
	unsigned milliseconds)
{
	struct pollfd listener;
	uint64_t started;
	uint64_t now;
	pid_t reaped;

	/* Looks at the service and the socket until one of them, or the time, ends the wait. */
	started = monotonic_milliseconds();
	for (;;) {
		/* Collects the service when it has ended. */
		reaped = waitpid(child, status, WNOHANG);
		if (reaped == child)
			return 0;

		/* Handles a failed wait. */
		if (reaped < 0 && errno != EINTR)
			return -1;

		/* A system action asked for meanwhile ends the wait: the action stops the service. */
		if (action_requested != 0)
			return 1;

		/* Gives up once the time the caller allowed has passed. */
		if (milliseconds != 0) {
			now = monotonic_milliseconds();
			if (now - started >= milliseconds)
				return 2;
		}

		/* Answers the requests that came. */
		serve_while_waiting();

		/* Waits a little for a connection, or only sleeps without a socket. */
		if (control_listener >= 0) {
			listener.fd = control_listener;
			listener.events = POLLIN;
			listener.revents = 0;
			(void)poll(&listener, 1, ONESHOT_POLL_MS);
		} else {
			(void)usleep(ONESHOT_POLL_MS * 1000);
		}
	}
}

/*
 * Ends a service that never was ready: SIGTERM, a grace period, then SIGKILL,
 * serving the control socket and seeing a system action meanwhile.  Its
 * process stays on record (service->pid) when such an action came first, for
 * the shutdown to stop; one that does not exit even after SIGKILL is left
 * behind so that the boot goes on.
 *
 * Only this child is collected here.  The wait that stops a service collects
 * the others that end meanwhile as well, and leaves what becomes of them to
 * be decided later; nothing here needs that.
 */
static void
end_unready_service(
	struct service *service)
{
	int status;
	int waited;

	/* Asks the service to stop; one that is already gone is collected all the same. */
	(void)kill(service->pid, SIGTERM);
	waited = wait_for_child(service->pid, &status, stop_grace_ms());

	/* Ends one that is still there, and gives the kernel the same time to finish it. */
	if (waited == 2) {
		fprintf(stderr, "init: %s (pid %ld) did not stop; killing it\n",
			service->name, (long)service->pid);
		(void)kill(service->pid, SIGKILL);
		waited = wait_for_child(service->pid, &status, stop_grace_ms());
	}

	/* A system action came first: the process stays on record for the shutdown to stop. */
	if (waited == 1)
		return;

	/* A process stuck in the kernel is reported and left behind. */
	if (waited == 2) {
		fprintf(stderr, "init: %s (pid %ld) did not exit after SIGKILL; leaving it\n",
			service->name, (long)service->pid);
	}

	/* The service has no process of its own any more. */
	service->pid = 0;
}

/*
 * Serves the control socket while init waits for a service: a oneshot to end,
 * a readiness record, the end of one that was never ready, or the pause
 * before a restart.  A system action and the requests that only read are
 * answered at once; one that starts or stops services is held for init's loop
 * (deferred_requests), or refused when too many are held.  Once a system
 * action was asked for, no more connections are taken.
 */
static void
serve_while_waiting(
	void)
{
	struct zsv1_request request;
	int client;
	int received;
	int error;

	/* Takes each connection waiting now. */
	for (;;) {
		/* The action goes ahead: a client that sends nothing is not waited for. */
		if (action_requested != 0)
			return;

		/* Takes the next connection; without one the loop ends. */
		client = accept4(control_listener, NULL, NULL, SOCK_CLOEXEC);
		if (client < 0)
			return;

		/* Reads the request. */
		received = receive_request(client, &request);
		if (received != 0) {
			error = errno;
			refuse_request(client, error);
			close(client);
			continue;
		}

		/* Decides whether the request is answered now. */
		switch (request.command) {
		case ZSV1_COMMAND_HALT:
		case ZSV1_COMMAND_POWEROFF:
		case ZSV1_COMMAND_REBOOT:
		case ZSV1_COMMAND_LIST:
		case ZSV1_COMMAND_SHOW:
		case ZSV1_COMMAND_RELOAD:
			dispatch_request(client, &request);
			close(client);
			break;
		default:
			/* Starting or stopping services waits for init's loop. */
			if (deferred_count < DEFERRED_MAX) {
				deferred_requests[deferred_count].client = client;
				deferred_requests[deferred_count].request = request;
				deferred_requests[deferred_count].starts = service_starts(request.service);
				deferred_count++;
			} else {
				(void)zsv1_server_send_error_end_fd(client, EBUSY, "service-starting");
				close(client);
			}

			break;
		}
	}
}

/* Carries out the requests held while init waited for a service, oldest first. */
static void
handle_deferred_requests(
	void)
{
	struct deferred_request deferred;
	int done;

	/* Takes the oldest each time: carrying one out can hold new ones behind it. */
	while (deferred_count > 0) {
		deferred = deferred_requests[0];
		deferred_count--;
		memmove(&deferred_requests[0], &deferred_requests[1],
			deferred_count * sizeof(deferred_requests[0]));

		/* A start held while the service came up has what it asked for. */
		done = start_already_done(&deferred);
		if (done)
			(void)zsv1_server_send_ok_end_fd(deferred.client, "started");
		else
			dispatch_request(deferred.client, &deferred.request);
		close(deferred.client);
	}
}

/* Tells how often the named service has come up; 0 when there is none by that name. */
static unsigned
service_starts(
	const char *name)
{
	struct service *service;

	/* A request can name a service that is not loaded. */
	service = find_service(name);
	if (service == NULL)
		return 0;

	/* Succeeded: the service's count. */
	return service->starts;
}

/*
 * Says whether a held START has been carried out already: the service came up
 * after the request was held (the boot or a restart started it) and still
 * runs.  Nothing counts once a halt, power-off or reboot was asked for.
 */
static int
start_already_done(
	const struct deferred_request *deferred)
{
	struct service *service;

	/* Only a start can have been carried out by another one. */
	if (deferred->request.command != ZSV1_COMMAND_START)
		return 0;

	/* After a system action every start is refused. */
	if (action_requested != 0)
		return 0;

	/* An unknown name is answered by the dispatch. */
	service = find_service(deferred->request.service);
	if (service == NULL)
		return 0;

	/* One that does not run now is started as asked. */
	if (service->state != SERVICE_RUNNING)
		return 0;

	/* One that has not come up since ran already when the request came: it is busy. */
	if (service->starts == deferred->starts)
		return 0;

	/* Succeeded: the service is up, as the request asked. */
	return 1;
}

/*
 * Waits for a service's readiness record while serving the control socket.
 * Returns 0 when the service is ready, and -1 (errno) when it failed or its
 * time is up, or with ECANCELED when a halt, power-off or reboot was asked for
 * first.
 */
static int
wait_for_notification(
	struct service *service,
	int descriptor)
{
	char *newline;
	ssize_t count;
	char record[513];
	size_t used;
	uint64_t started;
	uint64_t deadline;
	uint64_t now;
	int noticed;

	used = 0;
	noticed = 0;
	started = monotonic_milliseconds();
	deadline = started + (uint64_t)service->notify_timeout * 1000U;

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		/* Continue until the operation reaches a terminal state. */
		for (;;) {
			count = read(descriptor, record + used,
					     sizeof(record) - used - 1U);

			/* Handles the reported system error. */
			if (count < 0 && errno == EINTR)
				continue;

			/* Handles the reported system error. */
			if (count < 0 &&
			    (errno == EAGAIN || errno == EWOULDBLOCK))
				break;

			/* Checks the remaining item count. */
			if (count <= 0) {
				fprintf(stderr,
					"init: %s exited before readiness\n",
					service->name);
				errno = EPIPE;

				/* Reports operation failure. */
				return -1;
			}
			used += (size_t)count;

			/* Checks the current capacity usage. */
			if (used >= sizeof(record) - 1U) {
				fprintf(stderr,
					"init: %s oversized readiness record\n",
					service->name);
				errno = EOVERFLOW;

				/* Reports operation failure. */
				return -1;
			}
			record[used] = '\0';

			newline = strchr(record, '\n');

			/* Handles the newline availability. */
			if (newline == NULL)
				continue;

			/* Handles the newline condition. */
			if (newline[1] != '\0') {
				errno = EINVAL;

				/* Reports operation failure. */
				return -1;
			}
			*newline = '\0';
			/* Selects the matching value. */
			if (strcmp(record, "READY") == 0)
				return 0;

			/* Handles an operation failure. */
			if (valid_failure_record(record)) {
				fprintf(stderr, "init: %s: %s\n",
					service->name, record);
			} else {
				fprintf(stderr,
					"init: %s malformed readiness "
					"record\n",
					service->name);
			}
			errno = EINVAL;

			/* Reports operation failure. */
			return -1;
		}

		/* A system action asked for meanwhile ends the wait. */
		if (action_requested != 0) {
			errno = ECANCELED;
			return -1;
		}

		/* A service that is not ready in its time has failed. */
		now = monotonic_milliseconds();
		if (now >= deadline) {
			errno = ETIMEDOUT;
			fprintf(stderr, "init: %s readiness timeout\n",
				service->name);

			/* Reports operation failure. */
			return -1;
		}

		/* A wait one would take for a hang is said once. */
		if (!noticed && now - started >= READY_NOTICE_MS) {
			fprintf(stderr, "init: waiting for %s to be ready\n",
				service->name);
			noticed = 1;
		}

		/* Answers the requests that came, then waits a little. */
		serve_while_waiting();
		usleep(10000);
	}
}

/* Supports the monotonic milliseconds operation. */
static uint64_t
monotonic_milliseconds(
	void)
{
	struct timespec now;

	/* Handles a failed clock gettime operation. */
	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return 0;

	/* Returns the computed result. */
	return (uint64_t)(uint32_t)now.tv_sec * 1000U +
	       (uint32_t)now.tv_nsec / 1000000U;
}

/* Supports the valid failure record operation. */
static int
valid_failure_record(
	const char *record)
{
	unsigned char character;
	const char *cursor;
	unsigned long code;

	cursor = record + 5;
	code = 0;

	/* Selects the matching prefix. */
	if (strncmp(record, "FAIL ", 5) != 0 || *cursor < '0' || *cursor > '9')
		return 0;

	/* Continue while the operation condition remains true. */
	while (*cursor >= '0' && *cursor <= '9') {
		code = code * 10U + (unsigned)(*cursor++ - '0');

		/* Handles the code condition. */
		if (code > 2147483647UL)
			return 0;
	}

	/* Handles the code condition. */
	if (code == 0 || *cursor++ != ' ' || *cursor == '\0')
		return 0;

	/* Continue while the operation condition remains true. */
	while (*cursor != '\0') {
		character = (unsigned char)*cursor++;

		/* Classifies the current input character. */
		if (character < 32U || character == 127U)
			return 0;
	}

	/* Reports operation failure. */
	return 1;
}

/*
 * Writes down that a service's process ended: it runs no more, and how it
 * ended.  The end of one that ran for a good while starts the count of the
 * quick ends anew.  Reports whether the end was a success.
 */
static int
note_service_ended(
	struct service *service,
	int status)
{
	uint64_t lived;
	int success;

	success = WIFEXITED(status) && WEXITSTATUS(status) == 0;
	service->pid = 0;
	service->state = success ? SERVICE_STOPPED : SERVICE_FAILED;

	lived = monotonic_milliseconds() - service->up_since;
	if (lived >= SERVICE_STEADY_MS)
		service->failures = 0;

	/* A shell can also end with 127, but not at once: a login comes before it. */
	service->unrunnable = WIFEXITED(status) && WEXITSTATUS(status) == 127 &&
	    lived < SERVICE_UNRUNNABLE_MS;

	return success;
}

/*
 * Takes a child that ended while init waited for another to end (BUG-715).
 *
 * A process handed down to init has no record and is only collected.  A
 * service's process is written down as ended, as reap_children does, but it
 * is not started again here: the wait that found it is stopping something,
 * and a restart would make that wait sit out a pause and a readiness.  The
 * service is marked, and reap_children decides once the stop is over.
 */
static void
collect_other_child(
	pid_t child,
	int status,
	void *context)
{
	size_t index;
	int success;

	(void)context;

	/* Looks for the service the child belongs to. */
	for (index = 0; index < service_count; index++) {
		if (services[index].pid != child)
			continue;

		success = note_service_ended(&services[index], status);

		/* Leaves the restart, and the service stood in for, to reap_children. */
		services[index].end_undecided = 1;
		services[index].end_success = success;
		return;
	}
}

/* Supports the reap children operation. */
static void
reap_children(
	void)
{
	struct service *service;
	int success;
	size_t index;
	pid_t child;
	int status;

	/* Continue while the operation condition remains true. */
	while ((child = waitpid(-1, &status, WNOHANG)) > 0) {
		/* Process each remaining element. */
		for (index = 0; index < service_count; index++) {
			service = &services[index];

			/* Handles the service condition. */
			if (service->pid != child)
				continue;

			success = note_service_ended(service, status);

#if 0

			/* Checks the operation status. */
			if (WIFEXITED(status))
				fprintf(stderr, "init: %s exited status=%d\n", service->name, WEXITSTATUS(status));
			else if (WIFSIGNALED(status))
				fprintf(stderr, "init: %s killed signal=%d\n", service->name, WTERMSIG(status));
			else
				fprintf(stderr, "init: %s changed state status=%d\n", service->name, status);
#endif

			/* Starts it again, or the service it stands in for. */
			settle_ended_service(service, success);
			break;
		}
	}

	/* Decides the ends that the wait of a stop collected. */
	for (index = 0; index < service_count; index++) {
		service = &services[index];

		/* Only an end that is still to be decided. */
		if (!service->end_undecided)
			continue;
		service->end_undecided = 0;

		/* A service that has a process again is left as it is. */
		if (service->pid != 0)
			continue;
		settle_ended_service(service, service->end_success);
	}
}

/*
 * Decides what becomes of a service whose process has ended: it is started
 * again after a pause when its restart says so, or else the service it stands
 * in for is started (replaces=).  Nothing is started once a halt, power-off or
 * reboot was asked for.
 *
 * A service that keeps ending soon after its start is given up.  A respawn one,
 * such as the getty of the console, is not: its ends are what people do at the
 * terminal, so it is only started more slowly, unless its program cannot be run.
 */
static void
settle_ended_service(
	struct service *service,
	int success)
{
	unsigned pause_left;
	int given_up;

	given_up = service->failures >= SERVICE_QUICK_ENDS_MAX &&
	    (service->type != SERVICE_RESPAWN || service->unrunnable);

	/* Starts it again after a pause, unless a halt, power-off or reboot was asked for. */
	if (action_requested == 0 &&
	    service->enabled && !given_up &&
	    (service->restart_always ||
	     (service->restart_failure && !success))) {
		pause_left = service->failures < SERVICE_QUICK_ENDS_MAX ? 1U : SERVICE_SLOW_PAUSE_SECONDS;
		service->failures++;

		/* A request that came in the pause is not held behind the restarts. */
		while (pause_left > 0 && action_requested == 0) {
			sleep(1);
			serve_while_waiting();
			pause_left--;
		}
		(void)spawn_service(service);
	} else {
		/* Not started again: the service it stands in for starts now (replaces=). */
		release_replaced(service);
	}
}

/*
 * Stops the system and asks the kernel for the final action.
 *
 * The services are stopped in reverse order, then every other process,
 * so nothing writes after that.  The kernel writes the volumes out before
 * it acts, and refuses the action while that fails; the action is then
 * retried, so data that can still be written is not lost to a reset.  Only
 * when the system's device does not open, so that the kernel cannot be
 * asked, does init ask for the write-out itself with sync().
 */
static void
shutdown_system(
	enum init_action action)
{
	size_t index;
	const char *action_name;
	unsigned retry_seconds;
	unsigned retries;
	int system_descriptor, system_action;
	int status;

	index = service_count;
	services_stopping = 1;

	/* Writes the thermal emergency down before anything else, while the disks still take it. */
	note_emergency();

	printf("init: stopping services\n");

	/* Stops the services, the last started first. */
	while (index > 0)
		(void)stop_service(&services[--index]);

	/* Stops what no service owns: login shells, their children, orphans. */
	stop_other_processes();

	/* A thermal emergency that came during the shutdown makes it a power-off. */
	note_emergency();
	if (emergency_requested)
		action = INIT_ACTION_POWEROFF;

	/* A power-off asks the kernel to cut the power; a halt and a reboot ask for those. */
	if (action == INIT_ACTION_REBOOT) {
		action_name = "reboot";
		system_action = KERN_SYSTEM_REBOOT;
	} else if (action == INIT_ACTION_POWEROFF) {
		action_name = "poweroff";
		system_action = KERN_SYSTEM_POWEROFF;
	} else {
		action_name = "halt";
		system_action = KERN_SYSTEM_HALT;
	}
	printf("init: executing system action %s\n", action_name);
	(void)fflush(stdout);

	/* Keeps the requested action pending while storage can still recover. */
	retries = 0;
	for (;;) {
		system_descriptor = open("/dev/system", O_RDONLY);
		if (system_descriptor >= 0) {
			/* An action the kernel takes does not return here. */
			status = ioctl(system_descriptor, system_action);
			if (status == 0) {
				(void)close(system_descriptor);
				break;
			}

			/* A kernel or a machine that cannot cut its power is halted instead. */
			if (system_action == KERN_SYSTEM_POWEROFF && errno == EOPNOTSUPP) {
				fprintf(stderr, "init: the machine cannot turn its power off; halting\n");
				system_action = KERN_SYSTEM_HALT;
				(void)close(system_descriptor);
				continue;
			}
		}

		/* The first retries come quickly; after them the user is told what is at stake. */
		retries++;
		retry_seconds = ACTION_QUICK_RETRY_SECONDS;
		if (retries > ACTION_QUICK_RETRIES)
			retry_seconds = ACTION_SLOW_RETRY_SECONDS;
		fprintf(stderr, "init: final system action failed: %s; retrying in %u seconds\n",
			strerror(errno), retry_seconds);
		if (retries == ACTION_QUICK_RETRIES) {
			fprintf(stderr, "init: the volumes could not be written out; "
				"turning the power off now loses what was not written (see the kernel log)\n");
		}
		if (system_descriptor >= 0)
			(void)close(system_descriptor);

		/* Waits before the next try. */
		(void)sleep(retry_seconds);

		/* A device that did not open asked the kernel nothing: the volumes are written out here instead. */
		if (system_descriptor < 0)
			sync();

		/* A thermal emergency that came meanwhile asks for the power-off again. */
		note_emergency();
		if (emergency_requested && system_action != KERN_SYSTEM_POWEROFF) {
			action_name = "poweroff";
			system_action = KERN_SYSTEM_POWEROFF;
		}
	}

	/* Continue until the operation reaches a terminal state. */
	for (;;)
		pause();
}

/*
 * Stops one service: SIGTERM, a grace period, then SIGKILL.
 *
 * A process that does not exit even after SIGKILL is stuck in the kernel;
 * it is reported and left behind rather than waited for, so the shutdown
 * still reaches its final action.
 */
static int
stop_service(
	struct service *service)
{
	int exited;
	int status;

	/* A stop settles an end that was still to be decided: the service stays down. */
	service->end_undecided = 0;

	/* A service with no process is already stopped. */
	if (service->pid <= 0) {
		service->state = SERVICE_STOPPED;

		/* Succeeded: nothing was running. */
		return 0;
	}

	/* Asks the service to stop; one that is already gone is waited for all the same. */
	status = kill(service->pid, SIGTERM);
	if (status != 0 && errno != ESRCH)
		return -1;

	/* Gives the service its grace period to exit. */
	exited = wait_for_exit(service->pid, stop_grace_ms());
	if (!exited) {
		/* Ends the service, and gives the kernel the same time to finish it. */
		fprintf(stderr, "init: %s (pid %ld) did not stop; killing it\n",
			service->name, (long)service->pid);
		(void)kill(service->pid, SIGKILL);
		exited = wait_for_exit(service->pid, stop_grace_ms());
		if (!exited) {
			fprintf(stderr, "init: %s (pid %ld) did not exit after SIGKILL; leaving it\n",
				service->name, (long)service->pid);
		}
	}

	service->pid = 0;
	service->state = SERVICE_STOPPED;

	/* Succeeded: the service is stopped or left behind. */
	return 0;
}

/* Reaps one child, waiting at most the given time; reports whether it exited. */
static int
wait_for_exit(
	pid_t pid,
	unsigned milliseconds)
{
	uint64_t started;
	uint64_t now;
	unsigned limit;
	int exited;

	/* Polls the child until it is reaped or the time, which a thermal emergency shortens, is up. */
	started = monotonic_milliseconds();
	for (;;) {
		/*
		 * A child that is reaped, or that is no longer ours, has exited.  The
		 * others that ended are collected on the way: what the child left to
		 * init, which a program that looks for what remains of it counts
		 * until init has collected it (BUG-715).
		 */
		exited = child_wake_reap(pid, collect_other_child, NULL);
		if (exited)
			return 1;

		/* Writes down a thermal emergency that came during the wait. */
		note_emergency();

		/* A child still running when the time is up has not exited. */
		limit = stop_grace_ms();
		if (limit > milliseconds)
			limit = milliseconds;
		now = monotonic_milliseconds();
		if (now - started >= limit)
			return 0;

		/* The end of a child ends the pause. */
		(void)child_wake_wait(-1, STOP_POLL_MS);
	}
}

/*
 * Stops every process that no service owns.
 *
 * A login shell, a program it started, or an orphan would otherwise keep
 * writing after the kernel wrote the volumes out, and what it wrote would
 * be lost to the reset.
 * Each is sent SIGTERM, then SIGKILL after a grace period.
 * Init itself is never signalled.
 */
static void
stop_other_processes(
	void)
{
	unsigned count;

	/* Asks every other process to stop. */
	count = signal_other_processes(SIGTERM);
	if (count == 0)
		return;
	printf("init: stopping %u other processes\n", count);

	/* Gives them their grace period. */
	count = wait_for_other_processes(stop_grace_ms());
	if (count == 0)
		return;

	/* Ends the ones still running, and gives the kernel the time to finish them. */
	printf("init: killing %u processes that did not stop\n", count);
	(void)signal_other_processes(SIGKILL);
	count = wait_for_other_processes(stop_grace_ms());
	if (count != 0)
		fprintf(stderr, "init: %u processes did not exit after SIGKILL; leaving them\n", count);
}

/*
 * Sends a signal to every live process other than init and the kernel.
 *
 * The processes are listed through KERN_SYSTEM_GET_PROCESS rather than
 * reached with kill(-1), so that the same walk also counts the live ones
 * (a zombie is passed over).  A signal number of 0 only counts them.
 * Reports how many processes were live.
 */
static unsigned
signal_other_processes(
	int signal_number)
{
	struct process_info process;
	unsigned count;
	int descriptor;
	int status;

	/* Opens the system's device, which lists the processes. */
	descriptor = open("/dev/system", O_RDONLY);
	if (descriptor < 0)
		return 0;

	/* Asks for each process after the one before, until there is none. */
	count = 0;
	memset(&process, 0, sizeof(process));
	process.pid = -1;
	for (;;) {
		status = ioctl(descriptor, KERN_SYSTEM_GET_PROCESS, &process);
		if (status != 0)
			break;

		/* The kernel, init, and a process that has exited are passed over. */
		if (process.pid <= 1)
			continue;
		if (process.state == PROCESS_STATE_ZOMBIE)
			continue;
		if (process.state == PROCESS_STATE_DEAD)
			continue;

		/* Counts the process and signals it. */
		count++;
		if (signal_number != 0)
			(void)kill((pid_t)process.pid, signal_number);
	}

	(void)close(descriptor);

	/* Succeeded: reports how many processes were live. */
	return count;
}

/*
 * Waits for the other processes to exit, reaping the ones init inherited.
 *
 * Reports how many are still live when the time is up, or 0 once none is.
 */
static unsigned
wait_for_other_processes(
	unsigned milliseconds)
{
	uint64_t started;
	uint64_t now;
	unsigned limit;
	unsigned count;
	pid_t reaped;
	int status;

	/* Polls until no other process is live or the time, which a thermal emergency shortens, is up. */
	started = monotonic_milliseconds();
	for (;;) {
		/* Reaps every child that has exited, orphans included. */
		for (;;) {
			reaped = waitpid(-1, &status, WNOHANG);
			if (reaped <= 0)
				break;
		}

		/* Counts what is still live. */
		count = signal_other_processes(0);
		if (count == 0)
			return 0;

		/* Writes down a thermal emergency that came during the wait. */
		note_emergency();

		/* Reports what is left when the time is up. */
		limit = stop_grace_ms();
		if (limit > milliseconds)
			limit = milliseconds;
		now = monotonic_milliseconds();
		if (now - started >= limit)
			return count;
		/* The end of a child ends the pause. */
		(void)child_wake_wait(-1, STOP_POLL_MS);
	}
}

/* Supports the reload policy operation. */
static int
reload_policy(
	void)
{
	int error;
	int enabled;
	struct rcconf_model *snapshot;
	size_t index;

	snapshot = load_rcconf_snapshot();

	/* Handles the snapshot availability. */
	if (snapshot == NULL) {
		error = errno;

		fprintf(stderr, "init: cannot reload %s: %s\n", RCCONF_PATH,
			strerror(error));
		errno = error;

		/* Reports operation failure. */
		return -1;
	}

	/* Process each remaining element. */
	for (index = 0; index < service_count; index++) {
		services[index].enabled =
		    rcconf_service_enabled(snapshot, services[index].name,
					   &enabled) == 0 &&
		    enabled;
	}
	free(snapshot);

	/* Reports successful completion. */
	return 0;
}

/* Supports the handle request operation. */
static void
handle_request(
	int client)
{
	struct zsv1_request request;
	int received;
	int error;

	/* Handles a failed receive request operation. */
	received = receive_request(client, &request);
	if (received != 0) {
		error = errno;
		refuse_request(client, error);

		/* Returns the computed result. */
		return;
	}

	/* Carries the request out. */
	dispatch_request(client, &request);
}

/* Answers a request that could not be read. */
static void
refuse_request(
	int client,
	int error)
{
	const char *reason;

	/* Names what was wrong with the request. */
	if (error == EPROTONOSUPPORT) {
		reason = "unknown-version";
	} else if (error == EOVERFLOW || error == EMSGSIZE) {
		reason = "request-too-long";
	} else if (error == ETIMEDOUT) {
		reason = "request-timeout";
	} else {
		reason = "malformed-request";
	}

	/* A failure without its own number is reported as an I/O error. */
	if (error <= 0)
		error = EIO;

	/* Answers the client. */
	(void)zsv1_server_send_error_end_fd(client, error, reason);
}

/* Carries out one received request and answers it. */
static void
dispatch_request(
	int client,
	const struct zsv1_request *request)
{
	enum init_action action;
	struct service *service;
	size_t index;
	int error;

	/* Handles the request condition. */
	if (request->command == ZSV1_COMMAND_LIST) {
		/* Process each remaining element. */
		for (index = 0; index < service_count; index++) {
			/* Handles a failed send service operation. */
			if (send_service(client, &services[index]) != 0)
				return;
		}
		(void)zsv1_server_send_end_fd(client);

		/* Returns the computed result. */
		return;
	}

	/* Handles the request condition. */
	if (request->command == ZSV1_COMMAND_RELOAD) {
		/* Handles a failed reload policy operation. */
		if (reload_policy() == 0) {
			(void)zsv1_server_send_ok_end_fd(client, "reloaded");
		} else {
			error = errno;
			(void)zsv1_server_send_error_end_fd(
			    client, error > 0 ? error : EIO, "reload-failed");
		}

		/* Returns the computed result. */
		return;
	}

	/* Handles the request condition. */
	if (request->command == ZSV1_COMMAND_HALT ||
	    request->command == ZSV1_COMMAND_POWEROFF ||
	    request->command == ZSV1_COMMAND_REBOOT) {
		action = request->command == ZSV1_COMMAND_REBOOT ? INIT_ACTION_REBOOT
	    : request->command == ZSV1_COMMAND_POWEROFF
	? INIT_ACTION_POWEROFF
	: INIT_ACTION_HALT;

		/* Answers the client that the action is scheduled. */
		error = zsv1_server_send_ok_end_fd(client, "scheduled");

		/* Schedules the action, unless the thermal emergency's power-off is under way. */
		if (error == 0 && !emergency_requested)
			action_requested = action;

		/* Returns the computed result. */
		return;
	}

	/* Finds the service the request names. */
	service = find_service(request->service);

	/* Handles the service availability. */
	if (service == NULL) {
		(void)zsv1_server_send_error_end_fd(client, ENOENT,
						    "unknown-service");

		/* Returns the computed result. */
		return;
	}

	/* Handles the request condition. */
	if (request->command == ZSV1_COMMAND_SHOW) {
		/* Handles a failed send service operation. */
		if (send_service(client, service) != 0 ||
		    send_dependencies(client, service->after,
				      ZSV1_RECORD_AFTER) != 0 ||
		    send_dependencies(client, service->requires,
				      ZSV1_RECORD_REQUIRES) != 0)

			/* Returns the computed result. */
			return;
		(void)zsv1_server_send_end_fd(client);

		/* Returns the computed result. */
		return;
	}

	/* Handles the request condition. */
	if (request->command == ZSV1_COMMAND_START) {
		/* Handles a failed spawn service operation. */
		if (spawn_service(service) == 0) {
			(void)zsv1_server_send_ok_end_fd(client, "started");

			/* Returns the computed result. */
			return;
		}
		error = errno;
		(void)zsv1_server_send_error_end_fd(
		    client, error > 0 ? error : EIO, "start-failed");

		/* Returns the computed result. */
		return;
	}

	/* Handles the request condition. */
	if (request->command == ZSV1_COMMAND_STOP) {
		/* Handles a failed stop service operation. */
		if (stop_service(service) == 0) {
			(void)zsv1_server_send_ok_end_fd(client, "stopped");

			/* Returns the computed result. */
			return;
		}
		error = errno;
		(void)zsv1_server_send_error_end_fd(
		    client, error > 0 ? error : EIO, "stop-failed");

		/* Returns the computed result. */
		return;
	}

	/* Handles the request condition. */
	if (request->command == ZSV1_COMMAND_RESTART) {
		/* Handles a failed stop service operation. */
		if (stop_service(service) == 0 && spawn_service(service) == 0) {
			(void)zsv1_server_send_ok_end_fd(client, "restarted");

			/* Returns the computed result. */
			return;
		}
		error = errno;
		(void)zsv1_server_send_error_end_fd(
		    client, error > 0 ? error : EIO, "restart-failed");

		/* Returns the computed result. */
		return;
	}

	(void)zsv1_server_send_error_end_fd(client, EINVAL, "unknown-command");
}

/* Supports the receive request operation. */
static int
receive_request(
	int client,
	struct zsv1_request *request)
{
	int function_result;
	struct timespec deadline;

	/* Handles a failed clock gettime operation. */
	if (clock_gettime(CLOCK_MONOTONIC, &deadline) != 0)
		return -1;
	deadline.tv_sec += 5;

	/* Obtains the zsv1 server receive fd result. */
	function_result = zsv1_server_receive_fd(client, request, &deadline);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the send service operation. */
static int
send_service(
	int client,
	const struct service *service)
{
	int function_result;
	struct zsv1_record record;

	memset(&record, 0, sizeof(record));
	record.type = ZSV1_RECORD_SERVICE;
	strcpy(record.service.name, service->name);
	record.service.state = zsv1_state(service->state);
	record.service.enabled = service->enabled;
	record.service.pid = service->pid;

	/* Obtains the zsv1 server send record fd result. */
	function_result = zsv1_server_send_record_fd(client, &record);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the zsv1 state operation. */
static enum zsv1_service_state
zsv1_state(
	enum service_state state)
{
	/* Dispatch the current operation state. */
	switch (state) {
	case SERVICE_STOPPED:
		/* Returns the computed result. */
		return ZSV1_STATE_STOPPED;
	case SERVICE_STARTING:
		/* Returns the computed result. */
		return ZSV1_STATE_STARTING;
	case SERVICE_RUNNING:
		/* Returns the computed result. */
		return ZSV1_STATE_RUNNING;
	case SERVICE_COMPLETED:
		/* Returns the computed result. */
		return ZSV1_STATE_COMPLETED;
	case SERVICE_FAILED:
		/* Returns the computed result. */
		return ZSV1_STATE_FAILED;
	case SERVICE_SKIPPED:
		/* Returns the computed result. */
		return ZSV1_STATE_SKIPPED;
	}

	/* Returns the computed result. */
	return ZSV1_STATE_FAILED;
}

/* Supports the send dependencies operation. */
static int
send_dependencies(
	int client,
	const char *list,
	enum zsv1_record_type type)
{
	struct zsv1_record record;
	char copy[256], *name;

	/* Handles the list condition. */
	if (*list == '\0')
		return 0;
	strcpy(copy, list);

	/* Process each element required by the operation. */
	for (name = strtok(copy, ","); name != NULL; name = strtok(NULL, ",")) {
		memset(&record, 0, sizeof(record));
		record.type = type;
		strcpy(record.name, name);

		/* Handles a failed zsv1 server send record fd operation. */
		if (zsv1_server_send_record_fd(client, &record) != 0)
			return -1;
	}

	/* Reports successful completion. */
	return 0;
}

/* Takes the signals init answers: reload, reboot, halt, power-off and the thermal emergency. */
static void
install_signals(
	void)
{
	struct sigaction action;

	/* One handler reads the signal's number and interrupts blocking waits. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = signal_handler;
	sigemptyset(&action.sa_mask);
	action.sa_flags = 0;
	(void)sigaction(SIGHUP, &action, NULL);
	(void)sigaction(SIGINT, &action, NULL);
	(void)sigaction(SIGTERM, &action, NULL);
	(void)sigaction(SIGUSR1, &action, NULL);
	(void)sigaction(SIGUSR2, &action, NULL);
}

/* Supports the signal handler operation. */
static void
signal_handler(
	int number)
{
	/* The thermal emergency's power-off stands; nothing changes it afterwards. */
	if (number == SIGUSR2) {
		emergency_requested = 1;
		action_requested = INIT_ACTION_POWEROFF;
		return;
	}

	/* Once the emergency began, no other signal changes what init does. */
	if (emergency_requested)
		return;

	/* A reload, a reboot, a halt or a power-off. */
	if (number == SIGHUP)
		reload_requested = 1;
	else if (number == SIGINT)
		action_requested = INIT_ACTION_REBOOT;
	else if (number == SIGTERM)
		action_requested = INIT_ACTION_HALT;
	else if (number == SIGUSR1)
		action_requested = INIT_ACTION_POWEROFF;
}

/*
 * Asks the kernel to keep its messages off the console from here on: they
 * stay in its log, which dmesg reads, and the login prompt is not written
 * over.  A kernel without the request, and a system without /dev/system, are
 * left as they are without a word; the boot goes on whatever happens.
 */
static void
keep_kernel_log_off_console(
	void)
{
	uint32_t off;
	int descriptor;
	int result;
	int error;

	/* Opens the system's device; without one there is nothing to ask. */
	descriptor = open("/dev/system", O_RDONLY | O_CLOEXEC);
	if (descriptor < 0) {
		if (errno != ENOENT)
			fprintf(stderr, "init: kernel messages stay on the console: %s\n", strerror(errno));
		return;
	}

	/* Asks for the messages to be kept off the console. */
	off = KERN_SYSTEM_CONSOLE_LOG_OFF;
	error = 0;
	result = ioctl(descriptor, KERN_SYSTEM_CONSOLE_LOG, &off);
	if (result != 0)
		error = errno;

	/* The device is asked nothing more. */
	(void)close(descriptor);

	/* A kernel that does not know the request answers ENOTTY, which is not worth a line. */
	if (error != 0 && error != ENOTTY)
		fprintf(stderr, "init: kernel messages stay on the console: %s\n", strerror(error));
}

/* The grace a stopping process gets now: shorter once the thermal emergency began. */
static unsigned
stop_grace_ms(
	void)
{
	/* The emergency shortens every grace still to come or under way. */
	if (emergency_requested)
		return EMERGENCY_GRACE_MS;

	/* Succeeded: the ordinary grace. */
	return STOP_GRACE_MS;
}

/*
 * Says once that the kernel reported a thermal emergency: to the kernel,
 * which then gives init its two minutes, on the console and in its record
 * file, written out at once since the power goes soon.
 */
static void
note_emergency(
	void)
{
	char line[128];
	uint64_t since_start;
	time_t now;
	int descriptor;
	int length;

	/* Only once, and only in an emergency. */
	if (!emergency_requested || emergency_noted)
		return;

	/* Marks it written down, so a later call does nothing. */
	emergency_noted = 1;

	/* Tells the kernel first that init stops the machine; it waits ten seconds for the word. */
	if (thermal_descriptor >= 0)
		(void)ioctl(thermal_descriptor, KERN_THERMAL_EMERGENCY_ACK);

	/* Tells the console. */
	fprintf(stderr, "init: thermal emergency: turning the power off\n");
	timeline_record("thermal", "emergency");

	/* The wall time and the time since init started tell the emergency and the boot apart. */
	now = time(NULL);
	since_start = monotonic_milliseconds() - init_started_ms;
	length = snprintf(line, sizeof(line), "thermal emergency at %lld, %llu ms after init started\n",
		(long long)now, (unsigned long long)since_start);
	if (length <= 0 || (size_t)length >= sizeof(line))
		return;

	/* Appends it to the record and writes it out. */
	descriptor = open(EMERGENCY_PATH, O_WRONLY | O_CREAT | O_APPEND, 0644);
	if (descriptor < 0) {
		fprintf(stderr, "init: %s: %s\n", EMERGENCY_PATH, strerror(errno));
		return;
	}

	/* Writes the line out at once, since the power goes soon. */
	(void)write(descriptor, line, (size_t)length);
	(void)fsync(descriptor);
	(void)close(descriptor);
}

/*
 * Starts to hear the power button.  A press before this one is not seen, so
 * nothing the firmware still had to tell from the machine's start turns it
 * off again.  A system without the device or its events has no button to
 * answer, and is left as it is without a word.
 */
static void
power_button_open(
	void)
{
	struct system_event_subscription subscription;
	int result;

	/* The system's device, read without waiting. */
	power_button_descriptor = open("/dev/system", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (power_button_descriptor < 0)
		return;

	/* Only the buttons are asked for. */
	memset(&subscription, 0, sizeof(subscription));
	subscription.classes = KERN_SYSTEM_EVENT_POWER;
	result = ioctl(power_button_descriptor, KERN_SYSTEM_EVENT_SUBSCRIBE, &subscription);
	if (result == 0)
		return;

	/* A kernel without the events. */
	(void)close(power_button_descriptor);
	power_button_descriptor = -1;
}

/*
 * Takes every event waiting, and tells whether the power button was pressed to
 * turn the power off.  The sleep button is passed over, and so is a press that
 * belongs to a sleep: one before the sleep's end, which woke the machine or
 * found it still dark, and one just after, which may be the release of it.
 */
static int
power_button_pressed(
	void)
{
	struct system_event event;
	ssize_t length;
	int differs;
	int pressed;

	/* Each event, until none waits. */
	pressed = 0;
	for (;;) {
		length = read(power_button_descriptor, &event, sizeof(event));
		if (length != (ssize_t)sizeof(event))
			break;

		/* Events were lost, a sleep's end perhaps among them: the button is not left unheard. */
		if (event.class_bit == KERN_SYSTEM_EVENT_OVERFLOW)
			power_button_sleeping = 0;

		/* Only a press counts; the news of a sleep says which ones do. */
		if (event.class_bit != KERN_SYSTEM_EVENT_POWER)
			continue;
		if (event.action != KERN_SYSTEM_EVENT_PRESS) {
			power_button_follow_sleep(&event);
			continue;
		}

		/* And only the power button's. */
		differs = strncmp(event.subject, "power-button", sizeof(event.subject));
		if (differs != 0)
			continue;

		/* One during a sleep woke the machine, or came while it was waking. */
		if (power_button_sleeping)
			continue;

		/* One just after a sleep may be the release of that press. */
		if (event.time_ns < power_button_quiet_ns)
			continue;

		/* A press to turn the power off. */
		pressed = 1;
	}

	/* Succeeded: whether one of them was a press to turn the power off. */
	return pressed;
}

/*
 * Follows the system's sleep by its news: a press between the beginning and
 * the end does not count, nor one just after the end.  The reason the end
 * gives is not looked at, as not every firmware's wake by the button is told
 * from another one.
 */
static void
power_button_follow_sleep(
	const struct system_event *event)
{
	int differs;

	/* The system goes to sleep. */
	differs = strncmp(event->subject, "sleep.begin", sizeof(event->subject));
	if (differs == 0) {
		power_button_sleeping = 1;
		return;
	}

	/* The other news is the sleep's end, or that it was given up: what is left of a press may still come. */
	power_button_sleeping = 0;
	power_button_quiet_ns = event->time_ns + (uint64_t)WAKE_QUIET_MS * 1000000U;
}

/*
 * Tells whether the login screen or a desktop is on the display, which then
 * answers the power button itself.  The mark counts only while the service
 * that keeps it runs: one that was killed leaves its mark behind.
 */
static int
login_on_display(
	void)
{
	int running;
	int error;

	/* Without the graphical login the console has the display. */
	running = desktop_running();
	if (!running)
		return 0;

	/* The mark is there only while something of it is shown. */
	error = access(KERN_LOGIN_SHOWN, F_OK);
	if (error != 0)
		return 0;

	/* Succeeded: the login screen or a desktop is shown. */
	return 1;
}

/*
 * Turns the power off, in order, when the power button was pressed and no
 * desktop is there to answer it: on the text console, and while the
 * graphical login has nothing on the display.
 */
static void
answer_power_button(
	void)
{
	int pressed;
	int shown;

	/* Nothing is heard. */
	if (power_button_descriptor < 0)
		return;

	/* The system is going down already. */
	if (action_requested != 0)
		return;

	/* No press waits. */
	pressed = power_button_pressed();
	if (!pressed)
		return;

	/* The login screen and the desktop have their own answer. */
	shown = login_on_display();
	if (shown)
		return;

	/* Says why the system stops, and asks the loop for it. */
	printf("init: power button: turning the power off\n");
	timeline_record("power-button", "poweroff");
	action_requested = INIT_ACTION_POWEROFF;
}
