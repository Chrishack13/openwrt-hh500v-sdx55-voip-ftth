/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * config_proto.c - pure parser for the UCI config `hh500v_voice`.
 *
 * Turns the text output of `uci -q show hh500v_voice` into a struct sdx_config.
 * No I/O and no OS-specific headers, so its tests run on any computer.
 *
 * The config holds global options in the `main` section and a list of `setting`
 * sections, each one an AT name/value the daemon re-applies. The daemon, not this
 * parser, gates which names may actually be written (the AT allow list).
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "sdx.h"

static void set_defaults(struct sdx_config *c)
{
	memset(c, 0, sizeof(*c));
	c->enabled = 0;
	c->reapply_on_reconnect = 1;
	c->recover_on_cancel = 0;
	c->apply_tries = 20;
	c->apply_retry_ms = 500;
	c->n_items = 0;
}

/* Copies val into dst[dst_sz], always NUL-terminated, truncating if needed. */
static void copy_field(char *dst, size_t dst_sz, const char *val)
{
	size_t n = strlen(val);

	if (n >= dst_sz)
		n = dst_sz - 1;
	memcpy(dst, val, n);
	dst[n] = '\0';
}

/* Reads a non-negative integer; leaves *out unchanged on anything unexpected. */
static void parse_int(const char *val, int *out)
{
	char *end;
	long v = strtol(val, &end, 10);

	if (end == val || *end || v < 0 || v > 1000000)
		return;
	*out = (int)v;
}

/* Finds the slot for a setting section id, adding one if there is room. */
static int slot_for(char ids[][40], size_t *nids, const char *section)
{
	for (size_t i = 0; i < *nids; i++)
		if (!strcmp(ids[i], section))
			return (int)i;
	if (*nids >= SDX_CFG_MAX_ITEMS)
		return -1;
	copy_field(ids[*nids], 40, section);
	return (int)(*nids)++;
}

int sdx_config_parse(const char *uci_export, struct sdx_config *c)
{
	static const char pfx[] = "hh500v_voice.";
	char ids[SDX_CFG_MAX_ITEMS][40];
	size_t nids = 0;
	const char *p;

	if (!uci_export || !c)
		return -EINVAL;
	set_defaults(c);

	for (p = uci_export; *p; ) {
		const char *nl = strchr(p, '\n');
		size_t linelen = nl ? (size_t)(nl - p) : strlen(p);
		char line[512];
		char *eq, *key, *val, *rest, *dot, *section, *option;
		char secbuf[40];
		size_t vl;

		if (linelen >= sizeof(line))
			linelen = sizeof(line) - 1;
		memcpy(line, p, linelen);
		line[linelen] = '\0';
		p = nl ? nl + 1 : p + strlen(p);

		eq = strchr(line, '=');
		if (!eq)
			continue;		/* not a key=value line */
		*eq = '\0';
		key = line;
		val = eq + 1;

		/* Strip one layer of surrounding single quotes from the value. */
		vl = strlen(val);
		if (vl >= 2 && val[0] == '\'' && val[vl - 1] == '\'') {
			val[vl - 1] = '\0';
			val++;
		}

		if (strncmp(key, pfx, sizeof(pfx) - 1))
			continue;		/* a different uci package */
		rest = key + sizeof(pfx) - 1;	/* "<section>" or "<section>.<option>" */
		dot = strchr(rest, '.');
		option = NULL;
		if (dot) {
			size_t sl = (size_t)(dot - rest);

			if (sl >= sizeof(secbuf))
				sl = sizeof(secbuf) - 1;
			memcpy(secbuf, rest, sl);
			secbuf[sl] = '\0';
			section = secbuf;
			option = dot + 1;
		} else {
			section = rest;		/* "<section>=<type>" declaration */
		}

		if (!option) {
			/* Reserve a slot in declaration order for setting sections. */
			if (!strcmp(val, "setting"))
				slot_for(ids, &nids, section);
			continue;
		}

		if (!strcmp(section, "main")) {
			if (!strcmp(option, "enabled"))
				parse_int(val, &c->enabled);
			else if (!strcmp(option, "reapply_on_reconnect"))
				parse_int(val, &c->reapply_on_reconnect);
			else if (!strcmp(option, "recover_on_cancel"))
				parse_int(val, &c->recover_on_cancel);
			else if (!strcmp(option, "apply_tries"))
				parse_int(val, &c->apply_tries);
			else if (!strcmp(option, "apply_retry_ms"))
				parse_int(val, &c->apply_retry_ms);
			continue;
		}

		/* A field of a setting section. */
		{
			int slot = slot_for(ids, &nids, section);

			if (slot < 0)
				continue;	/* table full */
			if (!strcmp(option, "name"))
				copy_field(c->items[slot].name,
					   sizeof(c->items[slot].name), val);
			else if (!strcmp(option, "value"))
				copy_field(c->items[slot].value,
					   sizeof(c->items[slot].value), val);
		}
	}

	c->n_items = nids;
	return 0;
}
