/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * daemon.c - applies the saved settings on boot and keeps them applied.
 *
 * On start it reads the UCI config and applies it. At cold boot the modem's AT
 * port is not ready yet, so a single attempt would silently miss; instead the
 * daemon keeps retrying on a short tick until the apply actually succeeds, then
 * falls idle. It also re-applies when the modem's voice service re-appears on
 * QRTR (the modem came back after a reset or re-enumeration) and reloads live
 * UCI settings on SIGHUP without dropping the daemon.
 *
 * The AT port is opened only for the moment of applying and closed again, so the
 * `hh500v-sdx at ...` commands can still use it the rest of the time.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <endian.h>
#include <errno.h>
#include <linux/qrtr.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "sdx.h"

#define QRTR_VOICE		9
#define MAX_APPLY_ROUNDS	20

static volatile sig_atomic_t stop_requested;
static volatile sig_atomic_t reload_requested;
static volatile sig_atomic_t voice_back;

static void request_stop(int sig)
{
	(void)sig;
	stop_requested = 1;
}

static void request_reload(int sig)
{
	(void)sig;
	reload_requested = 1;
}

/* Loads the config and, if there is anything to do, applies it once. */
static int apply_now(const char *at_dev, struct sdx_config *cfg_out)
{
	struct sdx_config cfg;
	struct sdx_apply_result res;
	struct sdx_at *at;
	int rc;

	sdx_config_load(&cfg);
	if (cfg_out)
		*cfg_out = cfg;
	if (!cfg.enabled || cfg.n_items == 0)
		return 0;
	rc = sdx_at_open(&at, at_dev);
	if (rc)
		return rc;
	rc = sdx_apply_all(&cfg, at, NULL, &res);
	sdx_at_close(at);
	fprintf(stderr, "hh500v-sdx: applied %d, failed %d, skipped %d\n",
		res.applied, res.failed, res.skipped);
	return rc;
}

/* Raises voice_back when the modem's voice service (re)appears. */
static void on_qrtr_ev(const struct sdx_event *ev, void *user)
{
	struct qrtr_ctrl_pkt pkt;

	(void)user;
	if (ev->len < sizeof(pkt))
		return;
	memcpy(&pkt, ev->data, sizeof(pkt));
	if (ev->msg_id == QRTR_TYPE_NEW_SERVER &&
	    le32toh(pkt.server.service) == QRTR_VOICE)
		voice_back = 1;
}

/* Opens the QRTR watch socket and drains the initial already-running service dump. */
static int open_qrtr_watch(void)
{
	int fd = sdx_qrtr_watch_open();

	if (fd < 0)
		return fd;
	for (int i = 0; i < 4; i++) {
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		int n = poll(&pfd, 1, 60);

		if (n <= 0 || !(pfd.revents & POLLIN))
			break;
		sdx_qrtr_watch_readable(fd, NULL, NULL);
	}
	return fd;
}

static void sync_qrtr_watch(int *fd, int want_watch)
{
	if (want_watch && *fd < 0) {
		*fd = open_qrtr_watch();
		if (*fd < 0)
			fprintf(stderr, "hh500v-sdx: QRTR watch unavailable: %s\n",
				strerror(-(*fd)));
	} else if (!want_watch && *fd >= 0) {
		close(*fd);
		*fd = -1;
	}
}

int sdx_daemon_run(const struct sdx_daemon_opts *o)
{
	struct sigaction sa_stop = { .sa_handler = request_stop, .sa_flags = 0 };
	struct sigaction sa_hup = { .sa_handler = request_reload, .sa_flags = 0 };
	struct sdx_config cfg;
	int fd = -1, rc, need_apply, fail_rounds = 0;

	if (!o || !o->at_dev)
		return -EINVAL;
	signal(SIGPIPE, SIG_IGN);

	rc = apply_now(o->at_dev, &cfg);
	if (o->oneshot)
		return rc < 0 ? rc : 0;

	sigemptyset(&sa_stop.sa_mask);
	sigaction(SIGINT, &sa_stop, NULL);
	sigaction(SIGTERM, &sa_stop, NULL);
	sigemptyset(&sa_hup.sa_mask);
	sigaction(SIGHUP, &sa_hup, NULL);

	sync_qrtr_watch(&fd, o->watch_reconnect && cfg.reapply_on_reconnect);

	/*
	 * If the first apply failed (cold boot AT port missing or modem not ready),
	 * keep retrying on a 3 s tick until it succeeds or hits MAX_APPLY_ROUNDS.
	 */
	need_apply = rc < 0;

	while (!stop_requested) {
		int timeout = need_apply ? 3000 : 30000;
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		int n = poll(fd >= 0 ? &pfd : NULL, fd >= 0 ? 1 : 0, timeout);

		if (reload_requested) {
			reload_requested = 0;
			sdx_config_load(&cfg);
			sync_qrtr_watch(&fd, o->watch_reconnect && cfg.reapply_on_reconnect);
			fail_rounds = 0;
			need_apply = (cfg.enabled && cfg.n_items > 0) ? 1 : 0;
			fprintf(stderr,
				"hh500v-sdx: reloaded (enabled=%d, reapply=%d, items=%zu)\n",
				cfg.enabled, cfg.reapply_on_reconnect, cfg.n_items);
		}
		if (stop_requested)
			break;
		if (n < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (fd >= 0 && n > 0 && (pfd.revents & POLLIN)) {
			voice_back = 0;
			sdx_qrtr_watch_readable(fd, on_qrtr_ev, NULL);
			if (voice_back) {
				sdx_config_load(&cfg);
				if (cfg.enabled && cfg.reapply_on_reconnect && cfg.n_items > 0) {
					fail_rounds = 0;
					need_apply = 1;	/* the modem came back */
				}
			}
		}
		/* A hung-up watch socket stays ready: reopen it or we would spin. */
		if (fd >= 0 && n > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
			close(fd);
			fd = open_qrtr_watch();
		}
		if (need_apply) {
			rc = apply_now(o->at_dev, &cfg);
			if (rc == 0) {
				need_apply = 0;
				fail_rounds = 0;
			} else if (++fail_rounds >= MAX_APPLY_ROUNDS) {
				fprintf(stderr,
					"hh500v-sdx: giving up after %d failed rounds (last: %s)\n",
					fail_rounds, strerror(-rc));
				need_apply = 0;
			}
		}
	}
	if (fd >= 0)
		close(fd);
	return 0;
}