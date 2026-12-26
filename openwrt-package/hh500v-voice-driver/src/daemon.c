/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * daemon.c - applies the saved settings on boot, keeps them applied, and
 *            recovers the SDX55 SLIC ring generator after unanswered CANCELs.
 *
 * On start it reads the UCI config and applies it. At cold boot the modem's AT
 * port is not ready yet, so a single attempt would silently miss; instead the
 * daemon keeps retrying on a short tick until the apply actually succeeds, then
 * falls idle. It also re-applies when the modem's voice service re-appears on
 * QRTR (the modem came back after a reset or re-enumeration) and reloads live
 * UCI settings on SIGHUP without dropping the daemon.
 *
 * SDX55 firmware workaround: when an incoming SIP INVITE to the RJ11 FXS port
 * is cancelled without being answered (CANCEL -> 487 Request Terminated), the
 * SDX55 SLIC ring generator can remain wedged (Caller ID and off-hook audio
 * still work, but AC ring voltage does not fire on subsequent calls until
 * off-hook/on-hook or a VoIP stack restart). Watching mhi_swip0 passively, the
 * daemon detects incoming CANCEL -> 487 and deterministically bounces
 * AT+ZVOICETYPE=0,0 -> wait readback 0,0 -> AT+ZVOICETYPE=0,1 -> wait fresh
 * SIP REGISTER/OPTIONS while signalling Asterisk via AstDB slic/recovering.
 *
 * The AT port is opened only for the moment of applying/recovering and closed
 * again, so `hh500v-sdx at ...` commands can still use it the rest of the time.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/qrtr.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "sdx.h"

#define QRTR_VOICE		9
#define MAX_APPLY_ROUNDS	20
#define RECOVER_SETTLE_MS	300	/* let Asterisk finish ACK for 487 */
#define CANCEL_FALLBACK_MS	1500	/* recover even if 487 was missed */
#define SLIC_ASTDB_TTL_S	22	/* self-expiring AstDB wait cap */
#define ZVT_POLL_ROUNDS		16	/* 16 * 400 ms = 6.4 s max per edge */
#define ZVT_POLL_STEP_MS	400
#define POST_RESTORE_WAIT_MS	5000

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

static int64_t mono_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Sets or clears AstDB slic/recovering using fork+execv (no shell). */
static void astdb_set_recovering(int ttl_seconds)
{
	char cmd[64];
	pid_t pid;

	if (access("/usr/sbin/asterisk", X_OK) != 0)
		return;
	if (ttl_seconds > 0) {
		long long until = (long long)time(NULL) + ttl_seconds;

		snprintf(cmd, sizeof(cmd), "database put slic recovering %lld", until);
	} else {
		snprintf(cmd, sizeof(cmd), "database del slic recovering");
	}
	pid = fork();
	if (pid < 0)
		return;
	if (pid == 0) {
		int devnull = open("/dev/null", O_RDWR);

		if (devnull >= 0) {
			dup2(devnull, STDIN_FILENO);
			dup2(devnull, STDOUT_FILENO);
			dup2(devnull, STDERR_FILENO);
			if (devnull > STDERR_FILENO)
				close(devnull);
		}
		execl("/usr/sbin/asterisk", "asterisk", "-rx", cmd, (char *)NULL);
		_exit(127);
	}
	while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
		;
}

/* Returns desired ZVOICETYPE value if UCI enables VoIP (ends in ",1"), else NULL. */
static const char *desired_voip_type(const struct sdx_config *cfg)
{
	if (!cfg || !cfg->enabled)
		return NULL;
	for (size_t i = 0; i < cfg->n_items && i < SDX_CFG_MAX_ITEMS; i++) {
		if (!strcmp(cfg->items[i].name, "ZVOICETYPE")) {
			size_t len = strlen(cfg->items[i].value);

			if (len >= 3 && !strcmp(cfg->items[i].value + len - 2, ",1"))
				return cfg->items[i].value;
			return NULL;
		}
	}
	return NULL;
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

/* ---- Post-CANCEL SLIC recovery ------------------------------------------- */

struct sip_daemon_ctx {
	struct sdx_slic_watch watch;
	int recover_enabled;
	int64_t cancel_at_ms;
	int64_t recover_at_ms;
};

static void on_sip_ev(const struct sdx_event *ev, void *user)
{
	struct sip_daemon_ctx *ctx = user;
	const char *line = (const char *)ev->data;
	enum sdx_slic_action act;
	int64_t now = mono_ms();

	if (!ctx || !line || !ev->len)
		return;
	act = sdx_slic_watch_feed(&ctx->watch, line);
	switch (act) {
	case SDX_SLIC_MARK_BUSY:
		if (!ctx->recover_enabled)
			break;
		ctx->cancel_at_ms = now;
		astdb_set_recovering(SLIC_ASTDB_TTL_S);
		break;
	case SDX_SLIC_START_RECOVER:
		ctx->cancel_at_ms = 0;
		if (!ctx->recover_enabled) {
			ctx->recover_at_ms = 0;
			memset(&ctx->watch, 0, sizeof(ctx->watch));
			fprintf(stderr,
				"hh500v-sdx: observed unanswered incoming CANCEL -> 487 (recover_on_cancel=0)\n");
			break;
		}
		ctx->recover_at_ms = now + RECOVER_SETTLE_MS;
		astdb_set_recovering(SLIC_ASTDB_TTL_S);
		break;
	case SDX_SLIC_ABORT_BUSY:
		ctx->cancel_at_ms = 0;
		ctx->recover_at_ms = 0;
		if (ctx->recover_enabled)
			astdb_set_recovering(0);
		break;
	case SDX_SLIC_NONE:
		break;
	}
}

struct rereg_watch {
	int vt_restored;
	int reg_200_count;
	int reg_after_restore;
	int64_t last_reg_200_ms;
	int ready;
};

static void on_rereg_sip_ev(const struct sdx_event *ev, void *user)
{
	struct rereg_watch *rw = user;
	const char *line = (const char *)ev->data;
	int64_t now = mono_ms();

	if (!rw || !line || !ev->len)
		return;
	if (!strcmp(line, "router -> modem 200 (REGISTER)")) {
		rw->reg_200_count++;
		rw->last_reg_200_ms = now;
		if (rw->vt_restored || rw->reg_200_count >= 2)
			rw->reg_after_restore = 1;
	} else if (!strcmp(line, "modem -> router 200 (OPTIONS)")) {
		if (rw->reg_after_restore && (now - rw->last_reg_200_ms) <= 1500)
			rw->ready = 1;
	}
}

static void drain_sip_for(int sip_fd, int ms, struct rereg_watch *rw, int stop_on_ready)
{
	int64_t end = mono_ms() + ms;

	while (!stop_requested) {
		int64_t left = end - mono_ms();
		struct pollfd pfd;
		int n;

		if (stop_on_ready && rw && rw->ready)
			break;
		if (left <= 0)
			break;
		if (sip_fd < 0) {
			struct timespec ts = {
				.tv_sec = left / 1000,
				.tv_nsec = (long)(left % 1000) * 1000000L,
			};

			nanosleep(&ts, NULL);
			break;
		}
		pfd.fd = sip_fd;
		pfd.events = POLLIN;
		n = poll(&pfd, 1, (int)(left > 200 ? 200 : left));
		if (n > 0 && (pfd.revents & POLLIN))
			sdx_sip_on_readable(sip_fd, rw ? on_rereg_sip_ev : NULL, rw);
		else if (n < 0 && errno != EINTR)
			break;
	}
}

static int open_at_retry(struct sdx_at **at, const char *at_dev)
{
	int rc = -EIO;

	for (int i = 0; i < 6 && !stop_requested; i++) {
		rc = sdx_at_open(at, at_dev);
		if (rc == 0 || rc != -EWOULDBLOCK)
			return rc;
		drain_sip_for(-1, 300, NULL, 0);
	}
	return rc;
}

static void recover_slic_ring(const char *at_dev, int sip_fd,
			      const struct sdx_config *cfg)
{
	const char *want_vt = desired_voip_type(cfg);
	struct rereg_watch rw = { 0 };
	struct sdx_at *at = NULL;
	char resp[512];
	int64_t t0 = mono_ms();
	int rc, got_off = 0, got_on = 0;

	if (!want_vt) {
		astdb_set_recovering(0);
		return;
	}

	astdb_set_recovering(SLIC_ASTDB_TTL_S);
	if (sip_fd >= 0)
		sdx_sip_on_readable(sip_fd, NULL, NULL);

	rc = open_at_retry(&at, at_dev);
	if (rc) {
		fprintf(stderr, "hh500v-sdx: SLIC recovery AT open failed: %s\n",
			strerror(-rc));
		astdb_set_recovering(0);
		return;
	}

	/* Phase 1: disable VoIP and wait until SDX55 commits 0,0 (~3s). */
	rc = sdx_at_set(at, "ZVOICETYPE", "0,0", 3, 500);
	if (rc == 0) {
		for (int i = 0; i < ZVT_POLL_ROUNDS && !stop_requested; i++) {
			drain_sip_for(sip_fd, ZVT_POLL_STEP_MS, &rw, 0);
			if (sdx_at_get(at, "ZVOICETYPE", resp, sizeof(resp), 2000) == 0 &&
			    strstr(resp, "0,0")) {
				got_off = 1;
				break;
			}
		}
	} else {
		fprintf(stderr, "hh500v-sdx: SLIC recovery ZVOICETYPE 0,0 failed: %s\n",
			strerror(-rc));
	}

	/* Phase 2: re-enable VoIP and wait until SDX55 commits 0,1 (~3s). */
	rc = sdx_at_set(at, "ZVOICETYPE", want_vt, 5, 500);
	if (rc == 0) {
		for (int i = 0; i < ZVT_POLL_ROUNDS && !stop_requested; i++) {
			drain_sip_for(sip_fd, ZVT_POLL_STEP_MS, &rw, 0);
			if (sdx_at_get(at, "ZVOICETYPE", resp, sizeof(resp), 2000) == 0 &&
			    strstr(resp, want_vt)) {
				got_on = 1;
				rw.vt_restored = 1;
				break;
			}
		}
	} else {
		fprintf(stderr, "hh500v-sdx: SLIC recovery ZVOICETYPE %s failed: %s\n",
			want_vt, strerror(-rc));
	}

	sdx_at_close(at);

	/* Phase 3: wait for fresh REGISTER + OPTIONS Avail (~1-2s after 0,1). */
	if (got_on && !stop_requested) {
		int64_t wait_end = mono_ms() + POST_RESTORE_WAIT_MS;

		while (!stop_requested && !rw.ready) {
			int64_t left = wait_end - mono_ms();

			if (left <= 0)
				break;
			if (rw.reg_after_restore &&
			    (mono_ms() - rw.last_reg_200_ms) >= 350)
				break;
			drain_sip_for(sip_fd, (int)(left > 150 ? 150 : left), &rw, 1);
		}
	}

	astdb_set_recovering(0);
	if (sip_fd >= 0)
		sdx_sip_on_readable(sip_fd, NULL, NULL);

	fprintf(stderr,
		"hh500v-sdx: post-cancel SLIC recovery done in %lld ms (off=%d on=%d regs=%d opt=%d)\n",
		(long long)(mono_ms() - t0), got_off, got_on, rw.reg_200_count, rw.ready);
}

int sdx_daemon_run(const struct sdx_daemon_opts *o)
{
	struct sigaction sa_stop = { .sa_handler = request_stop, .sa_flags = 0 };
	struct sigaction sa_hup = { .sa_handler = request_reload, .sa_flags = 0 };
	struct sip_daemon_ctx sip_ctx = { 0 };
	struct sdx_config cfg;
	int fd = -1, sip_fd = -1, rc, need_apply, fail_rounds = 0;

	if (!o || !o->at_dev)
		return -EINVAL;
	signal(SIGPIPE, SIG_IGN);

	rc = apply_now(o->at_dev, &cfg);
	if (o->oneshot)
		return rc < 0 ? rc : 0;

	sip_ctx.recover_enabled = cfg.recover_on_cancel ? 1 : 0;
	astdb_set_recovering(0);

	sigemptyset(&sa_stop.sa_mask);
	sigaction(SIGINT, &sa_stop, NULL);
	sigaction(SIGTERM, &sa_stop, NULL);
	sigemptyset(&sa_hup.sa_mask);
	sigaction(SIGHUP, &sa_hup, NULL);

	sync_qrtr_watch(&fd, o->watch_reconnect && cfg.reapply_on_reconnect);
	if (o->sip_if && *o->sip_if) {
		sip_fd = sdx_sip_open(o->sip_if);
		if (sip_fd >= 0)
			fprintf(stderr,
				"hh500v-sdx: watching SIP on %s for post-cancel SLIC recovery\n",
				o->sip_if);
	}

	/*
	 * If the first apply failed (cold boot AT port missing or modem not ready),
	 * keep retrying on a 3 s tick until it succeeds or hits MAX_APPLY_ROUNDS.
	 */
	need_apply = rc < 0;

	while (!stop_requested) {
		struct pollfd pfds[2];
		int nfds = 0, qrtr_idx = -1, sip_idx = -1;
		int timeout = (need_apply || (o->sip_if && *o->sip_if && sip_fd < 0))
			      ? 3000 : 30000;
		int64_t now = mono_ms();
		int n;

		if (sip_ctx.recover_at_ms > 0) {
			int64_t left = sip_ctx.recover_at_ms - now;

			timeout = left <= 0 ? 0 : (int)(left < timeout ? left : timeout);
		} else if (sip_ctx.cancel_at_ms > 0) {
			int64_t left = (sip_ctx.cancel_at_ms + CANCEL_FALLBACK_MS) - now;

			timeout = left <= 0 ? 0 : (int)(left < timeout ? left : timeout);
		}

		if (fd >= 0) {
			qrtr_idx = nfds++;
			pfds[qrtr_idx].fd = fd;
			pfds[qrtr_idx].events = POLLIN;
		}
		if (sip_fd >= 0) {
			sip_idx = nfds++;
			pfds[sip_idx].fd = sip_fd;
			pfds[sip_idx].events = POLLIN;
		}

		n = poll(nfds ? pfds : NULL, (nfds_t)nfds, timeout);

		if (reload_requested) {
			reload_requested = 0;
			sdx_config_load(&cfg);
			sip_ctx.recover_enabled = cfg.recover_on_cancel ? 1 : 0;
			if (!sip_ctx.recover_enabled) {
				sip_ctx.cancel_at_ms = 0;
				sip_ctx.recover_at_ms = 0;
				memset(&sip_ctx.watch, 0, sizeof(sip_ctx.watch));
				astdb_set_recovering(0);
			}
			sync_qrtr_watch(&fd, o->watch_reconnect && cfg.reapply_on_reconnect);
			fail_rounds = 0;
			need_apply = (cfg.enabled && cfg.n_items > 0) ? 1 : 0;
			fprintf(stderr,
				"hh500v-sdx: reloaded (enabled=%d, reapply=%d, recover_on_cancel=%d, items=%zu)\n",
				cfg.enabled, cfg.reapply_on_reconnect,
				cfg.recover_on_cancel, cfg.n_items);
		}
		if (stop_requested)
			break;
		if (n < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (qrtr_idx >= 0 && n > 0 && (pfds[qrtr_idx].revents & POLLIN)) {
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
		if (qrtr_idx >= 0 && n > 0 &&
		    (pfds[qrtr_idx].revents & (POLLERR | POLLHUP | POLLNVAL))) {
			close(fd);
			fd = open_qrtr_watch();
		}

		if (sip_idx >= 0 && n > 0 && (pfds[sip_idx].revents & POLLIN))
			sdx_sip_on_readable(sip_fd, on_sip_ev, &sip_ctx);
		if (sip_idx >= 0 && n > 0 &&
		    (pfds[sip_idx].revents & (POLLERR | POLLHUP | POLLNVAL))) {
			close(sip_fd);
			sip_fd = -1;
		}
		if (sip_fd < 0 && o->sip_if && *o->sip_if) {
			sip_fd = sdx_sip_open(o->sip_if);
			if (sip_fd >= 0)
				fprintf(stderr,
					"hh500v-sdx: watching SIP on %s for post-cancel SLIC recovery\n",
					o->sip_if);
		}

		now = mono_ms();
		if (sip_ctx.recover_enabled && sip_ctx.cancel_at_ms > 0 &&
		    sip_ctx.recover_at_ms == 0 &&
		    now >= sip_ctx.cancel_at_ms + CANCEL_FALLBACK_MS) {
			sip_ctx.cancel_at_ms = 0;
			sip_ctx.watch.incoming_ringing = 0;
			sip_ctx.watch.cancel_seen = 0;
			sip_ctx.watch.recover_pending = 1;
			sip_ctx.recover_at_ms = now;
		}
		if (sip_ctx.recover_enabled && sip_ctx.recover_at_ms > 0 &&
		    now >= sip_ctx.recover_at_ms) {
			sip_ctx.recover_at_ms = 0;
			sip_ctx.cancel_at_ms = 0;
			sdx_config_load(&cfg);
			sip_ctx.recover_enabled = cfg.recover_on_cancel ? 1 : 0;
			if (sip_ctx.recover_enabled)
				recover_slic_ring(o->at_dev, sip_fd, &cfg);
			else
				astdb_set_recovering(0);
			memset(&sip_ctx.watch, 0, sizeof(sip_ctx.watch));
		}

		if (need_apply) {
			rc = apply_now(o->at_dev, &cfg);
			sip_ctx.recover_enabled = cfg.recover_on_cancel ? 1 : 0;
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
	astdb_set_recovering(0);
	if (sip_fd >= 0)
		close(sip_fd);
	if (fd >= 0)
		close(fd);
	return 0;
}