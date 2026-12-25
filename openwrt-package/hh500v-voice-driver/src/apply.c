/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * apply.c - writes the desired settings to the modem and reads them back.
 *
 * Every write goes through sdx_at_set, which enforces the AT allow list: a name
 * that is not allowed returns -EPERM and is counted as skipped, never written.
 * QMI is reserved for a later module; q is accepted and ignored for now.
 */
#include <errno.h>

#include "sdx.h"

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
			rc = sdx_at_set(at, s->name, s->value, tries, retry);
			if (rc == -EPERM) {
				r.skipped++;
				continue;
			}
			if (rc < 0) {
				r.failed++;
				continue;
			}
			/* Best-effort read-back; its value is not inspected here. */
			rc = sdx_at_get(at, s->name, resp, sizeof(resp), 2000);
			(void)rc;
			r.applied++;
		}
	}
	if (res)
		*res = r;
	return 0;
}
