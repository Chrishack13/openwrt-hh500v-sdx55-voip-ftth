/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sdx_at.c - the AT serial port of the modem
 *
 * Every command written here comes out of at_build_get() / at_build_set(), so
 * anything outside the allow list never reaches the port. A caller that wants
 * to reject a bad name or value without touching the device calls at_build_*
 * before sdx_at_open().
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "sdx.h"

#define CMD_BUF		260	/* longest command plus NUL */
#define RESP_BUF	512
#define LINE_BUF	256
#define SET_TIMEOUT_MS	2000

struct sdx_at {
	int fd;
	struct termios saved;
	char line[LINE_BUF];	/* unsolicited line being assembled */
	size_t line_len;
};

static int64_t clock_ms(clockid_t id)
{
	struct timespec ts;

	clock_gettime(id, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int set_raw(int fd, const struct termios *saved)
{
	struct termios tio = *saved;

	cfmakeraw(&tio);
	tio.c_cflag |= CLOCAL | CREAD;
	tio.c_cflag &= ~(CRTSCTS | HUPCL);
	tio.c_iflag &= ~(IXON | IXOFF);
	cfsetispeed(&tio, B115200);
	cfsetospeed(&tio, B115200);
	return tcsetattr(fd, TCSANOW, &tio);
}

int sdx_at_open(struct sdx_at **a, const char *dev)
{
	struct sdx_at *at = calloc(1, sizeof(*at));
	int err;

	if (!at)
		return -ENOMEM;
	at->fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
	if (at->fd < 0)
		goto fail;
	/* Lock before touching settings: another user may be mid command. */
	if (flock(at->fd, LOCK_EX | LOCK_NB) < 0 ||
	    tcgetattr(at->fd, &at->saved) < 0 ||
	    set_raw(at->fd, &at->saved) < 0)
		goto fail;
	tcflush(at->fd, TCIOFLUSH);
	*a = at;
	return 0;

fail:
	err = errno;
	if (at->fd >= 0)
		close(at->fd);
	free(at);
	return -err;
}

int sdx_at_fd(const struct sdx_at *a)
{
	return a->fd;
}

void sdx_at_close(struct sdx_at *a)
{
	if (!a)
		return;
	a->saved.c_cflag &= ~HUPCL;
	tcsetattr(a->fd, TCSANOW, &a->saved);
	close(a->fd);	/* also drops the lock */
	free(a);
}

/* Waits until the port is ready for `events` or the deadline passes. */
static int wait_for(int fd, short events, int64_t deadline)
{
	for (;;) {
		struct pollfd pfd = { .fd = fd, .events = events };
		int64_t left = deadline - clock_ms(CLOCK_MONOTONIC);
		int pr;

		if (left <= 0)
			return -ETIMEDOUT;
		pr = poll(&pfd, 1, (int)left);
		if (pr > 0)
			return 0;
		if (pr < 0 && errno != EINTR)
			return -errno;
	}
}

static int write_all(int fd, const char *p, size_t len, int64_t deadline)
{
	while (len) {
		ssize_t n = write(fd, p, len);
		int rc;

		if (n > 0) {
			p += n;
			len -= (size_t)n;
			continue;
		}
		if (n < 0 && errno != EAGAIN && errno != EINTR)
			return -errno;
		rc = wait_for(fd, POLLOUT, deadline);
		if (rc)
			return rc;
	}
	return 0;
}

/* Sends one built command and collects the answer up to OK or ERROR. */
static int run_command(struct sdx_at *a, const char *cmd, size_t cmd_len,
		       char *resp, size_t resp_sz, int timeout_ms)
{
	int64_t deadline = clock_ms(CLOCK_MONOTONIC) + timeout_ms;
	size_t pos = 0;
	int rc;

	resp[0] = '\0';
	/* A late answer to an earlier command must not be taken for this one. */
	tcflush(a->fd, TCIFLUSH);
	a->line_len = 0;

	rc = write_all(a->fd, cmd, cmd_len, deadline);
	if (rc)
		return rc;

	for (;;) {
		ssize_t n;
		int final;

		if (pos + 1 >= resp_sz)
			return -EMSGSIZE;
		rc = wait_for(a->fd, POLLIN, deadline);
		if (rc)
			return rc;
		n = read(a->fd, resp + pos, resp_sz - 1 - pos);
		if (n < 0) {
			if (errno == EAGAIN || errno == EINTR)
				continue;
			return -errno;
		}
		if (n == 0)
			return -EIO;	/* the device went away */

		/* A stray NUL would hide the rest of the answer. */
		for (ssize_t i = 0; i < n; i++)
			if (!resp[pos + i])
				resp[pos + i] = ' ';
		pos += (size_t)n;
		resp[pos] = '\0';

		final = at_final_result(resp);
		if (final) {
			/* Let SDX55 AT daemon finish flushing trailing LF before next command. */
			struct timespec gap = { .tv_sec = 0, .tv_nsec = 150000000L };
			char drain[64];

			nanosleep(&gap, NULL);
			while (read(a->fd, drain, sizeof(drain)) > 0)
				;
			return final > 0 ? 0 : -EREMOTEIO;
		}
	}
}

int sdx_at_get(struct sdx_at *a, const char *name, char *resp, size_t resp_sz,
	       int timeout_ms)
{
	char cmd[CMD_BUF];
	int len = at_build_get(name, cmd, sizeof(cmd));

	if (len < 0)
		return len;
	if (!resp || !resp_sz)
		return -EINVAL;
	return run_command(a, cmd, (size_t)len, resp, resp_sz, timeout_ms);
}

int sdx_at_set(struct sdx_at *a, const char *name, const char *values,
	       int tries, int retry_ms)
{
	char cmd[CMD_BUF], resp[RESP_BUF];
	int len = at_build_set(name, values, cmd, sizeof(cmd));
	int rc;

	if (len < 0)
		return len;

	for (;;) {
		struct timespec pause = {
			.tv_sec = retry_ms / 1000,
			.tv_nsec = (long)(retry_ms % 1000) * 1000000,
		};

		rc = run_command(a, cmd, (size_t)len, resp, sizeof(resp),
				 SET_TIMEOUT_MS);
		/* Only "not ready yet" is worth another try. */
		if ((rc != -EREMOTEIO && rc != -ETIMEDOUT) || --tries <= 0)
			return rc;
		/* A signal ends the retries, so a daemon can stop promptly. */
		if (retry_ms > 0 && nanosleep(&pause, NULL) < 0)
			return -errno;
	}
}

/* Lines are passed on unmasked; whoever prints them must call sdx_mask(). */
static void deliver_line(struct sdx_at *a, sdx_event_cb cb, void *user)
{
	struct sdx_event ev = {
		.ts_ms = clock_ms(CLOCK_REALTIME),
		.source = SDX_SRC_AT,
		.data = (const uint8_t *)a->line,
		.len = a->line_len,
	};

	a->line[a->line_len] = '\0';
	if (cb)
		cb(&ev, user);
}

int sdx_at_on_readable(struct sdx_at *a, sdx_event_cb cb, void *user)
{
	int lines = 0;

	for (;;) {
		char buf[128];
		ssize_t n = read(a->fd, buf, sizeof(buf));

		if (n < 0) {
			if (errno == EINTR)
				continue;
			return errno == EAGAIN ? lines : -errno;
		}
		if (n == 0)
			return -EIO;

		for (ssize_t i = 0; i < n; i++) {
			if (buf[i] == '\r' || buf[i] == '\n') {
				if (a->line_len) {
					deliver_line(a, cb, user);
					lines++;
					a->line_len = 0;
				}
			} else if (a->line_len < sizeof(a->line) - 1) {
				a->line[a->line_len++] = buf[i];
			}
		}
	}
}
