/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * User authentication via /usr/sbin/passkey and isolated headless Wayland
 * session spawning for rdpd.
 */

#include "rdpd.h"
#include "userland/desktop/sessiond/runtime-dir.h"
#include "userland/desktop/wayland/rdp-headless.h"

#include <crypto/crypto.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <syslog.h>
#include <unistd.h>

static int write_str_fd(int fd, const char *s, size_t len);
static int rdp_sock_connect(void);
static int extend_reply_hash(const char *resp, uint8_t out_nt_hash[16]);
static int hex_val(char c);
static int session_place_fds(int *rdp_fd, int control_fd, int seat_fd);
static int drop_privileges(uid_t uid, gid_t gid, const char *user);
static void session_environment(const char *user, const char *home, const char *shell, const char *runtime_dir);
static void session_claim_seat(uint32_t event_dev, int *out_owner_fd, int *out_seat_fd);
static void session_claim_control(uid_t uid, int *out_control_fd);

/*
 * Asks sessiond for the NT hash of an extended display's one-time user.
 *
 * Returns 0 with the 16 bytes in out_nt_hash, or -1 when sessiond does not
 * know the user or cannot be reached.
 */
int
rdpd_extend_lookup(
	const char *user,
	uint8_t out_nt_hash[16])
{
	char req[96];
	char resp[96];
	ssize_t n;
	int fd;
	int error;
	size_t length;

	/* There is nothing to look up without a name and room for the hash. */
	if (user == NULL || user[0] == '\0' || out_nt_hash == NULL)
		return -1;

	/* Reaches sessiond's RDP socket. */
	fd = rdp_sock_connect();
	if (fd < 0)
		return -1;

	/* Sends the request line. */
	(void)snprintf(req, sizeof(req), "RDP_EXTEND_LOOKUP %s\n", user);
	length = strlen(req);
	error = write_str_fd(fd, req, length);
	if (error != 0) {
		close(fd);
		return -1;
	}

	/* Takes the one-line reply. */
	n = read(fd, resp, sizeof(resp) - 1U);
	close(fd);
	if (n <= 0)
		return -1;

	/* Ends the reply so it can be read as a string. */
	resp[n] = '\0';

	/* Takes the hash, and erases the reply whether it was a good one or not. */
	error = extend_reply_hash(resp, out_nt_hash);
	OPENSSL_cleanse(resp, sizeof(resp));
	if (error != 0) {
		/* A reply that broke off leaves no part of a hash behind. */
		OPENSSL_cleanse(out_nt_hash, 16U);
		return -1;
	}

	/* Succeeded: the hash is out. */
	return 0;
}

/*
 * Asks sessiond to add an extended display of the given size to the
 * compositor that is running.
 *
 * Returns 0 with the compositor's channel in *out_rdp_fd, or -1.
 */
int
rdpd_extend_attach(
	const char *user,
	uint32_t width,
	uint32_t height,
	int *out_rdp_fd)
{
	char req[128];
	char resp[32];
	union {
		struct cmsghdr header;
		char space[CMSG_SPACE(sizeof(int))];
	} control;
	struct msghdr msg;
	struct iovec vec;
	struct cmsghdr *cmsg;
	ssize_t n;
	size_t length;
	int order;
	int error;
	int fd;

	/* There is nothing to attach without a name and a place for the channel. */
	if (user == NULL || out_rdp_fd == NULL)
		return -1;

	/* Reaches sessiond's RDP socket. */
	*out_rdp_fd = -1;
	fd = rdp_sock_connect();
	if (fd < 0)
		return -1;

	/* Sends the request line. */
	(void)snprintf(req, sizeof(req), "RDP_EXTEND %s %u %u\n",
		       user, (unsigned)width, (unsigned)height);
	length = strlen(req);
	error = write_str_fd(fd, req, length);
	if (error != 0) {
		close(fd);
		return -1;
	}

	/* Takes the reply, with room for the descriptor it carries. */
	memset(&msg, 0, sizeof(msg));
	memset(&control, 0, sizeof(control));
	vec.iov_base = resp;
	vec.iov_len = sizeof(resp) - 1U;
	msg.msg_iov = &vec;
	msg.msg_iovlen = 1;
	msg.msg_control = control.space;
	msg.msg_controllen = sizeof(control.space);
	n = recvmsg(fd, &msg, 0);
	close(fd);
	if (n <= 0)
		return -1;

	/* Ends the reply so it can be read as a string. */
	resp[n] = '\0';

	/* Anything but "OK" is a refusal. */
	order = strncmp(resp, "OK", 2U);
	if (order != 0)
		return -1;

	/* Takes the first descriptor the reply passed. */
	for (cmsg = CMSG_FIRSTHDR(&msg); cmsg != NULL; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
		if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS &&
		    cmsg->cmsg_len >= CMSG_LEN(sizeof(int))) {
			memcpy(out_rdp_fd, CMSG_DATA(cmsg), sizeof(int));
			break;
		}
	}

	/* A reply without a descriptor gave no channel. */
	if (*out_rdp_fd < 0)
		return -1;

	/* Succeeded: the channel is the caller's. */
	return 0;
}

/*
 * Authenticates user/password via /usr/sbin/passkey and returns account info.
 */
int
rdpd_auth_user(
	const char *user,
	const char *password,
	uid_t *out_uid,
	gid_t *out_gid,
	char *out_home,
	size_t home_cap,
	char *out_shell,
	size_t shell_cap)
{
	struct passwd pwd;
	struct passwd *res;
	char buf[2048];
	int in_pipe[2];
	int out_pipe[2];
	pid_t pid;
	char reply[128];
	ssize_t n;
	size_t length;
	int status;
	int rc;
	int d1;
	int d2;
	char *argv[2];
	pid_t wp;
	int exited;
	int exit_code;

	/* There is nothing to check without a name and a password. */
	if (user == NULL || user[0] == '\0' || password == NULL)
		return EINVAL;

	/* The account must exist. */
	res = NULL;
	rc = getpwnam_r(user, &pwd, buf, sizeof(buf), &res);
	if (rc != 0 || res == NULL)
		return EACCES;

	/* The pipe passkey reads the request from. */
	rc = pipe(in_pipe);
	if (rc != 0)
		return errno;

	/* The pipe passkey replies on. */
	rc = pipe(out_pipe);
	if (rc != 0) {
		close(in_pipe[0]);
		close(in_pipe[1]);
		return errno;
	}

	/* Spawns passkey to verify the password. */
	pid = fork();
	if (pid < 0) {
		close(in_pipe[0]);
		close(in_pipe[1]);
		close(out_pipe[0]);
		close(out_pipe[1]);
		return errno;
	}

	/* Child executes passkey check. */
	if (pid == 0) {
		close(in_pipe[1]);
		close(out_pipe[0]);
		d1 = dup2(in_pipe[0], STDIN_FILENO);
		d2 = dup2(out_pipe[1], STDOUT_FILENO);
		if (d1 < 0 || d2 < 0)
			_exit(127);

		/* The originals are closed once they are standard input and output. */
		close(in_pipe[0]);
		close(out_pipe[1]);
		argv[0] = (char *)RDPD_PASSKEY_PATH;
		argv[1] = NULL;
		execv(RDPD_PASSKEY_PATH, argv);
		_exit(127);
	}

	/* Sends 4-line passkey auth request and waits for exit code. */
	close(in_pipe[0]);
	close(out_pipe[1]);
	(void)write_str_fd(in_pipe[1], "auth\n", 5U);
	length = strlen(user);
	(void)write_str_fd(in_pipe[1], user, length);
	(void)write_str_fd(in_pipe[1], "\npassword\n", 10U);
	length = strlen(password);
	(void)write_str_fd(in_pipe[1], password, length);
	(void)write_str_fd(in_pipe[1], "\n", 1U);
	close(in_pipe[1]);

	/* Takes the reply so passkey does not block on writing it. */
	memset(reply, 0, sizeof(reply));
	n = read(out_pipe[0], reply, sizeof(reply) - 1U);
	close(out_pipe[0]);

	/* Waits for passkey to end. */
	status = 0;
	for (;;) {
		wp = waitpid(pid, &status, 0);
		if (wp < 0 && errno == EINTR)
			continue;

		/* passkey has ended. */
		break;
	}

	/* Verifies passkey exit status. */
	exited = WIFEXITED(status);
	exit_code = WEXITSTATUS(status);
	if (!exited || exit_code != 0)
		return EACCES;

	/* The exit status alone is the answer; the reply is not read further. */
	(void)n;

	/* Gives the account's ids, home and shell to a caller that wants them. */
	if (out_uid != NULL)
		*out_uid = pwd.pw_uid;

	/* The group id. */
	if (out_gid != NULL)
		*out_gid = pwd.pw_gid;

	/* The home directory. */
	if (out_home != NULL && home_cap > 0U)
		(void)snprintf(out_home, home_cap, "%s", pwd.pw_dir);

	/* The login shell. */
	if (out_shell != NULL && shell_cap > 0U)
		(void)snprintf(out_shell, shell_cap, "%s", pwd.pw_shell);

	/* Succeeded: the password is the user's. */
	return 0;
}

/*
 * Launches headless wayland (--headless --rdp-fd=N --seat-fd=4) via sessiond seat isolation.
 */
int
rdpd_session_start(
	struct rdpd_session *sess,
	uid_t uid,
	gid_t gid,
	const char *user,
	const char *home,
	const char *shell,
	uint32_t width,
	uint32_t height,
	uint32_t event_dev)
{
	int sv[2];
	int seat_fd;
	int control_fd;
	char user_run[64];
	char runtime_dir[96];
	char opt_width[32];
	char opt_height[32];
	char opt_fd[32];
	char opt_sock[160];
	char runtime_name[32];
	const char *step;
	char opt_seat[24];
	char opt_ctrl[24];
	char *comp_argv[16];
	int argc;
	int readable;
	pid_t comp_pid;
	pid_t parent;
	int rc;
	int err;

	/* Starts from no compositor and no channels, 1280x720 where no size is given. */
	memset(sess, 0, sizeof(*sess));
	sess->rdp_fd = -1;
	sess->sessiond_fd = -1;
	sess->width = 1280U;
	if (width != 0U)
		sess->width = width;

	/* The height, likewise. */
	sess->height = 720U;
	if (height != 0U)
		sess->height = height;

	/* The user's runtime directory, without which there is no session. */
	err = session_runtime_prepare(SESSION_RUNTIME_ROOT, uid, gid, user_run,
				      sizeof(user_run), &step);
	if (err != 0) {
		syslog(LOG_ERR,
		       "no session for %s: the runtime directory %s: %s: %s",
		       user, user_run, step, strerror(err));
		return err;
	}

	/* The input devices and the control socket the session is given. */
	session_claim_seat(event_dev, &sess->sessiond_fd, &seat_fd);
	session_claim_control(uid, &control_fd);

	/* The channel between this server and the compositor. */
	rc = socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
	if (rc != 0) {
		if (control_fd >= 0)
			close(control_fd);

		/* Gives back the seat socket. */
		if (seat_fd >= 0)
			close(seat_fd);

		/* Gives back the seat itself. */
		if (sess->sessiond_fd >= 0) {
			close(sess->sessiond_fd);
			sess->sessiond_fd = -1;
		}

		/* Reports why the channel could not be made. */
		return errno;
	}

	/* The compositor's options; its seat and control sockets arrive as 4 and 3. */
	(void)snprintf(opt_width, sizeof(opt_width), "--width=%u", sess->width);
	(void)snprintf(opt_height, sizeof(opt_height), "--height=%u", sess->height);
	(void)snprintf(opt_fd, sizeof(opt_fd), "--rdp-fd=%d", sv[1]);
	(void)snprintf(opt_seat, sizeof(opt_seat), "--seat-fd=%d", 4);
	(void)snprintf(opt_ctrl, sizeof(opt_ctrl), "--control-fd=%d", 3);

	/* Makes the process that becomes the compositor. */
	comp_pid = fork();
	if (comp_pid < 0) {
		err = errno;
		close(sv[0]);
		close(sv[1]);
		if (control_fd >= 0)
			close(control_fd);

		/* Gives back the seat socket. */
		if (seat_fd >= 0)
			close(seat_fd);

		/* Gives back the seat itself. */
		if (sess->sessiond_fd >= 0) {
			close(sess->sessiond_fd);
			sess->sessiond_fd = -1;
		}

		/* Reports why the compositor could not be started. */
		return err;
	}

	/* Child drops privileges and execs headless wayland with full desktop look. */
	if (comp_pid == 0) {
		/* An open log must not be at a descriptor the sockets go to. */
		closelog();
		close(sv[0]);
		if (sess->sessiond_fd >= 0)
			close(sess->sessiond_fd);

		/* Puts the control socket at 3, the seat socket at 4 and the channel past them. */
		err = session_place_fds(&sv[1], control_fd, seat_fd);
		if (err != 0) {
			syslog(LOG_ERR, "no session for %s: cannot pass its descriptors: %s",
			       user, strerror(err));
			_exit(126);
		}

		/* The channel's number may have changed. */
		(void)snprintf(opt_fd, sizeof(opt_fd), "--rdp-fd=%d", sv[1]);

		/* Becomes the user, or ends without starting anything. */
		err = drop_privileges(uid, gid, user);
		if (err != 0) {
			syslog(LOG_ERR, "no session for %s: cannot become the user: %s",
			       user, strerror(err));
			_exit(126);
		}

		/*
		 * This connection's own directory, new, and made by the user:
		 * the directory it goes in is the user's to change, so root
		 * makes nothing there and gives nothing away there.
		 */
		parent = getppid();
		(void)snprintf(runtime_name, sizeof(runtime_name), "rdp-%ld",
			       (long)parent);
		err = session_runtime_private(user_run, runtime_name,
					      runtime_dir, sizeof(runtime_dir));
		if (err != 0) {
			syslog(LOG_ERR,
			       "no session for %s: cannot make a directory in %s: %s",
			       user, user_run, strerror(err));
			_exit(126);
		}

		/* The compositor's socket goes there. */
		(void)snprintf(opt_sock, sizeof(opt_sock), "--socket=%s/wayland-0",
			       runtime_dir);
		session_environment(user, home, shell, runtime_dir);

		/* Builds the compositor's command line, with the sockets it was given. */
		argc = 0;
		comp_argv[argc++] = (char *)RDPD_WAYLAND_PATH;
		comp_argv[argc++] = (char *)"--headless";
		comp_argv[argc++] = opt_width;
		comp_argv[argc++] = opt_height;
		comp_argv[argc++] = opt_fd;
		comp_argv[argc++] = opt_sock;
		if (control_fd >= 0)
			comp_argv[argc++] = opt_ctrl;

		/* The seat socket, when sessiond gave one. */
		if (seat_fd >= 0)
			comp_argv[argc++] = opt_seat;

		/* The full desktop, with its session and glass look. */
		comp_argv[argc++] = (char *)"--session";
		comp_argv[argc++] = (char *)"--glass";

		/* The system's wallpaper, when it is installed. */
		readable = access(RDPD_WALLPAPER, R_OK);
		if (readable == 0)
			comp_argv[argc++] = (char *)"--wallpaper=" RDPD_WALLPAPER;

		/* Ends the list. */
		comp_argv[argc] = NULL;

		/* Runs the compositor in place of this process. */
		execv(RDPD_WAYLAND_PATH, comp_argv);
		_exit(127);
	}

	/* Records compositor state without spawning a duplicate compositor. */
	close(sv[1]);
	if (control_fd >= 0)
		close(control_fd);

	/* The compositor has its own copy of the seat socket. */
	if (seat_fd >= 0)
		close(seat_fd);

	/* Remembers the compositor and this end of the channel. */
	sess->compositor_pid = comp_pid;
	sess->rdp_fd = sv[0];

	/* Succeeded: the compositor is starting. */
	return 0;
}

/*
 * Sends a RESIZE control message to the headless compositor.
 */
void
rdpd_session_resize(
	struct rdpd_session *sess,
	uint32_t width,
	uint32_t height)
{
	uint8_t msg[KWL_RDP_CTRL_HDR_SIZE];

	/* Without a compositor there is nothing to resize. */
	if (sess == NULL || sess->rdp_fd < 0)
		return;

	/* Records the size and tells the compositor. */
	sess->width = width;
	sess->height = height;
	kwl_rdp_pack_ctrl(msg, KWL_RDP_MSG_RESIZE, width, height);
	(void)write(sess->rdp_fd, msg, sizeof(msg));
}

/*
 * Sends a FORCE_KEY control message to the headless compositor.
 */
void
rdpd_session_force_key(
	struct rdpd_session *sess)
{
	uint8_t msg[KWL_RDP_CTRL_HDR_SIZE];

	/* Without a compositor there is no picture to ask for. */
	if (sess == NULL || sess->rdp_fd < 0)
		return;

	/* Asks the compositor to make its next frame a key frame. */
	kwl_rdp_pack_ctrl(msg, KWL_RDP_MSG_FORCE_KEY, 0U, 0U);
	(void)write(sess->rdp_fd, msg, sizeof(msg));
}

/*
 * Sends the client's clipboard text to the headless compositor.
 */
void
rdpd_session_clip(
	struct rdpd_session *sess,
	const char *text,
	size_t len)
{
	uint8_t msg[KWL_RDP_CTRL_HDR_SIZE];
	int err;

	/* Without a compositor there is no clipboard to give it to. */
	if (sess == NULL || sess->rdp_fd < 0)
		return;

	/* The message, then the whole text it announces. */
	kwl_rdp_pack_ctrl(msg, KWL_RDP_MSG_CLIP, (uint32_t)len, 0U);
	err = write_str_fd(sess->rdp_fd, (const char *)msg, sizeof(msg));
	if (err != 0)
		return;

	/* The text follows the header. */
	(void)write_str_fd(sess->rdp_fd, text, len);
}

/*
 * Terminates the headless compositor and session processes.
 */
void
rdpd_session_stop(
	struct rdpd_session *sess)
{
	int status;
	pid_t wp;

	/* There is nothing to stop without a session. */
	if (sess == NULL)
		return;

	/* Closes the compositor's channel. */
	if (sess->rdp_fd >= 0) {
		close(sess->rdp_fd);
		sess->rdp_fd = -1;
	}

	/* Closes the seat's connection, which gives the input devices back. */
	if (sess->sessiond_fd >= 0) {
		close(sess->sessiond_fd);
		sess->sessiond_fd = -1;
	}

	/* Stops the session script process. */
	if (sess->session_pid > 0) {
		(void)kill(sess->session_pid, SIGTERM);

		/* Waits for it to end. */
		for (;;) {
			wp = waitpid(sess->session_pid, &status, 0);
			if (wp < 0 && errno == EINTR)
				continue;

			/* It has ended. */
			break;
		}

		/* Clears the stopped session PID. */
		sess->session_pid = 0;
	}

	/* Stops the headless Wayland compositor process. */
	if (sess->compositor_pid > 0) {
		(void)kill(sess->compositor_pid, SIGTERM);

		/* Waits for it to end. */
		for (;;) {
			wp = waitpid(sess->compositor_pid, &status, 0);
			if (wp < 0 && errno == EINTR)
				continue;

			/* It has ended. */
			break;
		}

		/* Clears the stopped compositor PID. */
		sess->compositor_pid = 0;
	}
}

/* Writes len bytes to fd, retrying on EINTR. */
static int
write_str_fd(
	int fd,
	const char *s,
	size_t len)
{
	size_t off;
	ssize_t n;

	/* Writes until every byte is out. */
	off = 0U;
	while (off < len) {
		/* An interrupted write is tried again. */
		n = write(fd, s + off, len - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;

			/* Any other error ends the write. */
			return EIO;
		}

		/* Advances past the written slice. */
		off += (size_t)n;
	}

	/* Succeeded. */
	return 0;
}

/* Connects to sessiond's RDP socket, returning the descriptor or -1. */
static int
rdp_sock_connect(
	void)
{
	struct sockaddr_un addr;
	int fd;
	int error;

	/* A stream socket to sessiond. */
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;

	/* Connects to the path sessiond listens on for rdpd. */
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	(void)snprintf(addr.sun_path, sizeof(addr.sun_path), "/run/sessiond-rdp.sock");
	error = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
	if (error != 0) {
		close(fd);
		return -1;
	}

	/* Succeeded: the caller closes it. */
	return fd;
}

/* Decodes the hash of sessiond's reply, returning 0, or -1 when it is not a good reply. */
static int
extend_reply_hash(
	const char *resp,
	uint8_t out_nt_hash[16])
{
	int order;
	int hi;
	int lo;
	size_t length;
	size_t i;

	/* A good reply is "OK " and 32 hexadecimal digits. */
	order = strncmp(resp, "OK ", 3U);
	if (order != 0)
		return -1;

	/* A short reply cannot hold the whole hash. */
	length = strlen(resp);
	if (length < 35U)
		return -1;

	/* Decodes the 16 bytes of the hash. */
	for (i = 0U; i < 16U; i++) {
		hi = hex_val(resp[3U + i * 2U]);
		lo = hex_val(resp[3U + i * 2U + 1U]);
		if (hi < 0 || lo < 0)
			return -1;

		/* Puts the two digits together. */
		out_nt_hash[i] = (uint8_t)((hi << 4) | lo);
	}

	/* Succeeded: the hash is out. */
	return 0;
}

/* Decodes one ASCII hexadecimal digit to 0..15, or -1 if invalid. */
static int
hex_val(
	char c)
{
	/* The decimal digits. */
	if (c >= '0' && c <= '9')
		return c - '0';

	/* The small letters. */
	if (c >= 'a' && c <= 'f')
		return 10 + (c - 'a');

	/* The capital letters. */
	if (c >= 'A' && c <= 'F')
		return 10 + (c - 'A');

	/* Not a hexadecimal digit. */
	return -1;
}

/*
 * Gives the descriptors the numbers the compositor finds them at: the control
 * socket 3, the seat socket 4 (either may be -1 for none), and the channel
 * any number above, returned in *rdp_fd.  All of them stay open across exec.
 *
 * Returns 0, or an errno value; the caller must then end.
 */
static int
session_place_fds(
	int *rdp_fd,
	int control_fd,
	int seat_fd)
{
	int *given[3];
	int index;
	int moved;
	int placed;

	/* Moves all three past 4 first, so that placing one closes no other. */
	given[0] = rdp_fd;
	given[1] = &control_fd;
	given[2] = &seat_fd;
	for (index = 0; index < 3; index++) {
		/* One that is past 4 already, or was not given, stays as it is. */
		if (*given[index] < 0 || *given[index] > 4)
			continue;

		/* Copies it to the first free number from 5. */
		moved = fcntl(*given[index], F_DUPFD, 5);
		if (moved < 0)
			return errno;

		/* Leaves the old number free. */
		close(*given[index]);
		*given[index] = moved;
	}

	/* The channel stays open across exec. */
	(void)fcntl(*rdp_fd, F_SETFD, 0);

	/* Puts the control socket at descriptor 3; the copy stays open across exec. */
	if (control_fd >= 0) {
		placed = dup2(control_fd, 3);
		if (placed < 0)
			return errno;

		/* Only the copy goes to the compositor. */
		close(control_fd);
	}

	/* Puts the seat socket at descriptor 4 in the same way. */
	if (seat_fd >= 0) {
		placed = dup2(seat_fd, 4);
		if (placed < 0)
			return errno;

		/* Only the copy goes to the compositor. */
		close(seat_fd);
	}

	/* Succeeded: every descriptor is where the compositor looks for it. */
	return 0;
}

/*
 * Becomes the user: the groups, then the group, then the user id.
 *
 * Returns 0, or an errno value; the caller must then end without running
 * anything, because root or its groups are still there.
 */
static int
drop_privileges(
	uid_t uid,
	gid_t gid,
	const char *user)
{
	int error;

	/* The user's groups in place of root's. */
	error = initgroups(user, gid);
	if (error != 0)
		return errno;

	/* The user's own group. */
	error = setgid(gid);
	if (error != 0)
		return errno;

	/* The user id, the last step as root. */
	error = setuid(uid);
	if (error != 0)
		return errno;

	/* Succeeded: root is left behind. */
	return 0;
}

/* Enters the user's home directory and prepares the session's environment variables. */
static void
session_environment(
	const char *user,
	const char *home,
	const char *shell,
	const char *runtime_dir)
{
	int entered;

	/* The session starts in the home directory, or at the root without one. */
	entered = -1;
	if (home != NULL && home[0] != '\0')
		entered = chdir(home);

	/* A home that cannot be entered leaves the session at the root. */
	if (entered != 0)
		(void)chdir("/");

	/* The variables a login gives. */
	(void)setenv("HOME", home, 1);
	(void)setenv("USER", user, 1);
	(void)setenv("LOGNAME", user, 1);
	(void)setenv("SHELL", shell, 1);
	(void)setenv("XDG_RUNTIME_DIR", runtime_dir, 1);
}

/* Claims an isolated seat socket from sessiond for /dev/input/event<event_dev>. */
static void
session_claim_seat(
	uint32_t event_dev,
	int *out_owner_fd,
	int *out_seat_fd)
{
	struct sockaddr_un addr;
	char req[32];
	char resp[32];
	union {
		struct cmsghdr header;
		char space[CMSG_SPACE(sizeof(int))];
	} control;
	struct msghdr msg;
	struct iovec vec;
	struct cmsghdr *cmsg;
	ssize_t n;
	size_t length;
	int order;
	int error;
	int fd;

	/* Without sessiond the session has no seat. */
	*out_owner_fd = -1;
	*out_seat_fd = -1;
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return;

	/* Connects to sessiond's RDP socket. */
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	(void)snprintf(addr.sun_path, sizeof(addr.sun_path), "/run/sessiond-rdp.sock");
	error = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
	if (error != 0) {
		close(fd);
		return;
	}

	/* Asks for the seat of the input device. */
	(void)snprintf(req, sizeof(req), "RDP_SEAT %u\n", (unsigned)event_dev);
	length = strlen(req);
	error = write_str_fd(fd, req, length);
	if (error != 0) {
		close(fd);
		return;
	}

	/* Takes the reply, with room for the descriptor it carries. */
	memset(&msg, 0, sizeof(msg));
	memset(&control, 0, sizeof(control));
	vec.iov_base = resp;
	vec.iov_len = sizeof(resp) - 1U;
	msg.msg_iov = &vec;
	msg.msg_iovlen = 1;
	msg.msg_control = control.space;
	msg.msg_controllen = sizeof(control.space);
	n = recvmsg(fd, &msg, 0);
	if (n <= 0) {
		close(fd);
		return;
	}

	/* Ends the reply so it can be read as a string. */
	resp[n] = '\0';

	/* Anything but "OK" is a refusal. */
	order = strncmp(resp, "OK", 2U);
	if (order != 0) {
		close(fd);
		return;
	}

	/* Takes the first descriptor the reply passed. */
	for (cmsg = CMSG_FIRSTHDR(&msg); cmsg != NULL; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
		if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS &&
		    cmsg->cmsg_len >= CMSG_LEN(sizeof(int))) {
			memcpy(out_seat_fd, CMSG_DATA(cmsg), sizeof(int));
			break;
		}
	}

	/* A reply without a descriptor gave no seat. */
	if (*out_seat_fd < 0) {
		close(fd);
		return;
	}

	/* The connection stays open for as long as the seat is held. */
	*out_owner_fd = fd;
}

/* Claims an isolated session control socket from sessiond for admin actions. */
static void
session_claim_control(
	uid_t uid,
	int *out_control_fd)
{
	char req[32];
	char resp[32];
	union {
		struct cmsghdr header;
		char space[CMSG_SPACE(sizeof(int))];
	} control;
	struct msghdr msg;
	struct iovec vec;
	struct cmsghdr *cmsg;
	ssize_t n;
	size_t length;
	int order;
	int error;
	int fd;

	/* Without sessiond the session has no control socket. */
	*out_control_fd = -1;
	fd = rdp_sock_connect();
	if (fd < 0)
		return;

	/* Asks for the user's control socket. */
	(void)snprintf(req, sizeof(req), "RDP_CONTROL %lu\n", (unsigned long)uid);
	length = strlen(req);
	error = write_str_fd(fd, req, length);
	if (error != 0) {
		close(fd);
		return;
	}

	/* Takes the reply, with room for the descriptor it carries. */
	memset(&msg, 0, sizeof(msg));
	memset(&control, 0, sizeof(control));
	vec.iov_base = resp;
	vec.iov_len = sizeof(resp) - 1U;
	msg.msg_iov = &vec;
	msg.msg_iovlen = 1;
	msg.msg_control = control.space;
	msg.msg_controllen = sizeof(control.space);
	n = recvmsg(fd, &msg, 0);
	close(fd);
	if (n <= 0)
		return;

	/* Ends the reply so it can be read as a string. */
	resp[n] = '\0';

	/* Anything but "OK" is a refusal. */
	order = strncmp(resp, "OK", 2U);
	if (order != 0)
		return;

	/* Takes the first descriptor the reply passed. */
	for (cmsg = CMSG_FIRSTHDR(&msg); cmsg != NULL; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
		if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS &&
		    cmsg->cmsg_len >= CMSG_LEN(sizeof(int))) {
			memcpy(out_control_fd, CMSG_DATA(cmsg), sizeof(int));
			break;
		}
	}
}
