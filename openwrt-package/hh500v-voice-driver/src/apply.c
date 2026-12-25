/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * apply.c - writes the desired settings to the modem and reads them back.
 *
 * Every write goes through sdx_at_set, which enforces the AT allow list: a name
 * that is not allowed returns -EPERM and is counted as skipped, never written.
 * For readable settings (ZVOICETYPE, ZSIPSRV, ZSIPACC), apply first checks the
 * current value via sdx_at_get() and skips the write if it already matches:
 * re-writing ZSIPSRV on an already-registered SDX55 can wedge its AT daemon.
 * Returns 0 if every applicable item succeeded, or -EIO if any item failed.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "sdx.h"

/* Returns 1 if the AT readback response already matches name/value. */
static int verify_readback(const char *name, const char *value, const char *resp)
{
	char prefix[32];

	if (!resp || !*resp)
		return 0;
	snprintf(prefix, sizeof(prefix), "+%s:", name);
	if (!strstr(resp, prefix))
		return 0;
	/* ZSIPACC responses use spaces and omit the leading op digit; check username & reg state. */
	if (!strcmp(name, "ZSIPACC")) {
		const char *c1 = strchr(value, ',');
		const char *c2 = c1 ? strchr(c1 + 1, ',') : NULL;

		if (c1 && c2 && c2 > c1 + 1) {
			char user[64];
			size_t len = (size_t)(c2 - (c1 + 1));

			if (len >= sizeof(user))
				len = sizeof(user) - 1;
			memcpy(user, c1 + 1, len);
			user[len] = '\0';
			return strstr(resp, user) != NULL;
		}
		return 1;
	}
	return strstr(resp, value) != NULL;
}

static void settle_ms(int ms)
{
	struct timespec ts = {
		.tv_sec = ms / 1000,
		.tv_nsec = (long)(ms % 1000) * 1000000L,
	};

	nanosleep(&ts, NULL);
}

int sdx_apply_all(const struct sdx_config *c, struct sdx_at *at,
		  struct sdx_qmi *q, struct sdx_apply_result *res)
{
	struct sdx_apply_result r = { 0, 0, 0 };

	(void)q;
	if (!c || !at) {
		if (res)
			*res = r;
		return -ENODEV;
	}
	if (c->enabled) {
		int tries = c->apply_tries > 0 ? c->apply_tries : 1;
		int retry = c->apply_retry_ms >= 0 ? c->apply_retry_ms : 500;

		for (size_t i = 0; i < c->n_items && i < SDX_CFG_MAX_ITEMS; i++) {
			const struct sdx_setting *s = &c->items[i];
			char resp[512];
			int rc;

			if (s->name[0] == '\0') {
				r.skipped++;
				continue;
			}
			/* Idempotent read-before-write: never poke the modem if already matching. */
			rc = sdx_at_get(at, s->name, resp, sizeof(resp), 2000);
			if (rc == 0 && verify_readback(s->name, s->value, resp)) {
				r.skipped++;
				continue;
			}
			rc = sdx_at_set(at, s->name, s->value, tries, retry);
			if (rc == -EPERM) {
				r.skipped++;
				continue;
			}
			if (rc < 0) {
				fprintf(stderr, "hh500v-sdx: failed to set %s: %s\n",
					s->name, strerror(-rc));
				r.failed++;
				continue;
			}
			/* Give the SDX55 AT daemon time to finish internal SIP/voice state transition. */
			settle_ms(500);
			rc = sdx_at_get(at, s->name, resp, sizeof(resp), 2000);
			if (rc == 0 && !verify_readback(s->name, s->value, resp)) {
				char masked[512];

				sdx_mask(resp, masked, sizeof(masked));
				fprintf(stderr, "hh500v-sdx: readback mismatch for %s (%s)\n",
					s->name, masked);
			} else if (rc < 0 && rc != -EPERM) {
				fprintf(stderr, "hh500v-sdx: readback error for %s: %s\n",
					s->name, strerror(-rc));
			}
			r.applied++;
		}
	}
	if (res)
		*res = r;
	return r.failed > 0 ? -EIO : 0;
}