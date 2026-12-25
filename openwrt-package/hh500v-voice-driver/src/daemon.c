/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * daemon.c - applies the saved settings on boot and keeps them applied.
 *
 * On start it reads the UCI config and applies it. At cold boot the modem's AT
 * port is not ready yet, so a single attempt would silently miss; instead the
 * daemon keeps retrying on a short tick until the apply actually reaches the
 * modem, then falls idle. It also re-applies when the modem's voice service
 * re-appears on QRTR (the modem came back after a reset or re-enumeration).
 * This is what makes the settings survive a reboot without ever writing to the
 * modem's own storage: the router re-asserts them from its persistent config.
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

#define QRTR_VOICE	9

static volatile sig_atomic_t stop_requested;
static volatile sig_atomic_t voice_back;

static void request_stop(int sig)
{
	(void)sig;
	stop_requested = 1;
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
	if (rc == 0)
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

int sdx_daemon_run(const struct sdx_daemon_opts *o)
{
	struct sigaction sa = { .sa_handler = request_stop, .sa_flags = SA_RESTART };
	struct sdx_config cfg;
	int watch, fd, rc, need_apply;

	if (!o || !o->at_dev)
		return -EINVAL;
	signal(SIGPIPE, SIG_IGN);

	rc = apply_now(o->at_dev, &cfg);
	if (o->oneshot)
		return rc < 0 ? rc : 0;

	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);

	watch = o->watch_reconnect && cfg.reapply_on_reconnect;
	fd = watch ? sdx_qrtr_watch_open() : -1;
	if (watch && fd < 0)
		fprintf(stderr, "hh500v-sdx: QRTR watch unavailable: %s\n",
			strerror(-fd));

	/*
	 * If the first apply could not reach the modem yet (cold boot), keep
	 * trying on a short tick until it succeeds, then fall idle. apply_now
	 * returns 0 once it applied (or there was nothing to do) and -errno
	 * while the AT port is not openable.
	 */
	need_apply = rc < 0;

	while (!stop_requested) {
		int timeout = need_apply ? 3000 : 30000;
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		int n = poll(fd >= 0 ? &pfd : NULL, fd >= 0 ? 1 : 0, timeout);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (fd >= 0 && (pfd.revents & POLLIN)) {
			voice_back = 0;
			sdx_qrtr_watch_readable(fd, on_qrtr_ev, NULL);
			if (voice_back)
				need_apply = 1;	/* the modem came back */
		}
		/* A hung-up watch socket stays ready: reopen it or we would spin. */
		if (fd >= 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
			close(fd);
			fd = sdx_qrtr_watch_open();
		}
		if (need_apply) {
			rc = apply_now(o->at_dev, &cfg);
			if (rc == 0)
				need_apply = 0;
		}
	}
	if (fd >= 0)
		close(fd);
	return 0;
}
