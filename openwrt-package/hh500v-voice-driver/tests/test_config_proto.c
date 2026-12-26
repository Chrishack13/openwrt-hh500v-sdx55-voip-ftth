/* SPDX-License-Identifier: GPL-2.0-only */
/* test_config_proto.c - unit tests for the pure UCI parser. */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "sdx.h"

static int checks;

#define CHECK(c) do { \
	if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); return 1; } \
	checks++; \
} while (0)

static int find(const struct sdx_config *c, const char *name, const char **val)
{
	for (size_t i = 0; i < c->n_items; i++)
		if (!strcmp(c->items[i].name, name)) {
			if (val)
				*val = c->items[i].value;
			return (int)i;
		}
	return -1;
}

int main(void)
{
	struct sdx_config c;
	const char *v;

	/* Empty input -> defaults. */
	CHECK(sdx_config_parse("", &c) == 0);
	CHECK(c.enabled == 0);
	CHECK(c.reapply_on_reconnect == 1);
	CHECK(c.recover_on_cancel == 0);
	CHECK(c.apply_tries == 20);
	CHECK(c.apply_retry_ms == 500);
	CHECK(c.n_items == 0);

	/* NULL arguments. */
	CHECK(sdx_config_parse(NULL, &c) == -EINVAL);

	/* Well-formed, anonymous setting sections. */
	{
		const char *in =
			"hh500v_voice.main=hh500v_voice\n"
			"hh500v_voice.main.enabled='1'\n"
			"hh500v_voice.main.reapply_on_reconnect='0'\n"
			"hh500v_voice.main.recover_on_cancel='1'\n"
			"hh500v_voice.main.apply_tries='5'\n"
			"hh500v_voice.main.apply_retry_ms='250'\n"
			"hh500v_voice.@setting[0]=setting\n"
			"hh500v_voice.@setting[0].name='ZVOICETYPE'\n"
			"hh500v_voice.@setting[0].value='1'\n"
			"hh500v_voice.@setting[1]=setting\n"
			"hh500v_voice.@setting[1].name='ZCIDMODE'\n"
			"hh500v_voice.@setting[1].value='1'\n";

		CHECK(sdx_config_parse(in, &c) == 0);
		CHECK(c.enabled == 1);
		CHECK(c.reapply_on_reconnect == 0);
		CHECK(c.recover_on_cancel == 1);
		CHECK(c.apply_tries == 5);
		CHECK(c.apply_retry_ms == 250);
		CHECK(c.n_items == 2);
		CHECK(find(&c, "ZVOICETYPE", &v) >= 0 && !strcmp(v, "1"));
		CHECK(find(&c, "ZCIDMODE", &v) >= 0 && !strcmp(v, "1"));
	}

	/* A value that itself contains '=' (split on the first '=' only). */
	{
		const char *in =
			"hh500v_voice.s=setting\n"
			"hh500v_voice.s.name='ZSIPRULE'\n"
			"hh500v_voice.s.value='0,prefix=00'\n";

		CHECK(sdx_config_parse(in, &c) == 0);
		CHECK(c.n_items == 1);
		CHECK(find(&c, "ZSIPRULE", &v) >= 0 && !strcmp(v, "0,prefix=00"));
		/* Globals default back when main is absent. */
		CHECK(c.enabled == 0);
	}

	/* Malformed and foreign lines are ignored without crashing. */
	{
		const char *in =
			"garbage line\n"
			"hh500v_voice.main.enabled\n"	/* no '=' */
			"not_our_pkg.main.enabled='1'\n"
			"hh500v_voice.main.enabled='1'\n";

		CHECK(sdx_config_parse(in, &c) == 0);
		CHECK(c.enabled == 1);
		CHECK(c.n_items == 0);
	}

	/* Too many settings clamp to SDX_CFG_MAX_ITEMS. */
	{
		static char big[16384];
		size_t p = 0;
		int i;

		p += (size_t)snprintf(big + p, sizeof(big) - p,
				      "hh500v_voice.main=hh500v_voice\n");
		for (i = 0; i < SDX_CFG_MAX_ITEMS + 10; i++)
			p += (size_t)snprintf(big + p, sizeof(big) - p,
				"hh500v_voice.@setting[%d]=setting\n"
				"hh500v_voice.@setting[%d].name='ZVOICETYPE'\n",
				i, i);
		CHECK(sdx_config_parse(big, &c) == 0);
		CHECK(c.n_items == SDX_CFG_MAX_ITEMS);
	}

	/* An over-long value is truncated safely and stays terminated. */
	{
		char line[400];
		char longval[300];

		memset(longval, 'x', sizeof(longval) - 1);
		longval[sizeof(longval) - 1] = '\0';
		snprintf(line, sizeof(line),
			 "hh500v_voice.s=setting\n"
			 "hh500v_voice.s.name='ZVOICETYPE'\n"
			 "hh500v_voice.s.value='%s'\n", longval);
		CHECK(sdx_config_parse(line, &c) == 0);
		CHECK(find(&c, "ZVOICETYPE", &v) >= 0);
		CHECK(strlen(v) < sizeof(c.items[0].value));
	}

	/* recover_on_cancel explicitly disabled parses '0' -> 0. */
	{
		const char *in =
			"hh500v_voice.main=hh500v_voice\n"
			"hh500v_voice.main.recover_on_cancel='0'\n";

		CHECK(sdx_config_parse(in, &c) == 0);
		CHECK(c.recover_on_cancel == 0);
	}

	printf("test_config_proto: %d checks passed\n", checks);
	return 0;
}
