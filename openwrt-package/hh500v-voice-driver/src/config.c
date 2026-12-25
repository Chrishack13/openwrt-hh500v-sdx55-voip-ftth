/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * config.c - loads the UCI config `hh500v_voice` from the running system.
 *
 * Shells out to `uci` and hands the text to the pure parser in config_proto.c.
 * An absent config is not an error: it yields a disabled, empty configuration.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <stdio.h>

#include "sdx.h"

int sdx_config_load(struct sdx_config *c)
{
	static char buf[16384];
	FILE *f;
	size_t n;

	if (!c)
		return -EINVAL;

	f = popen("uci -q show hh500v_voice", "r");
	if (!f) {
		char empty = '\0';

		return sdx_config_parse(&empty, c);	/* treat as absent */
	}
	n = fread(buf, 1, sizeof(buf) - 1, f);
	buf[n] = '\0';
	pclose(f);
	return sdx_config_parse(buf, c);
}
