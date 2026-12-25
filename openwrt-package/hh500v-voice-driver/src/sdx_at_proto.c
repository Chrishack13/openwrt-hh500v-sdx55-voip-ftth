/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sdx_at_proto.c - the rules for talking AT to the modem (pure, no I/O)
 *
 * The AT port can reset or reconfigure the whole modem, so commands are never
 * passed through: each one is built here from a name on an allow list and
 * values that were checked field by field.
 */
#include <errno.h>
#include <string.h>

#include "sdx.h"

#define AT_CMD_MAX	256	/* whole command, including the final CR */
#define AT_FIELDS_MAX	6

struct field {
	const char *p;
	size_t len;
};

typedef int (*check_fn)(const struct field *f);

static int is_digit(char c)
{
	return c >= '0' && c <= '9';
}

static int is_alnum(char c)
{
	return is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

/* A plain decimal number in [min, max]; no sign, no spaces. */
static int number_in(const struct field *f, long min, long max)
{
	long v = 0;

	if (!f->len || f->len > 5)
		return 0;
	for (size_t i = 0; i < f->len; i++) {
		if (!is_digit(f->p[i]))
			return 0;
		v = v * 10 + (f->p[i] - '0');
	}
	return v >= min && v <= max;
}

static int is_host(const struct field *f)
{
	if (!f->len)
		return 0;
	for (size_t i = 0; i < f->len; i++)
		if (!is_alnum(f->p[i]) && f->p[i] != '.' && f->p[i] != '-')
			return 0;
	return 1;
}

static int is_dial_rule(const struct field *f)
{
	for (size_t i = 0; i < f->len; i++)
		if (!is_digit(f->p[i]) && !strchr("*#+", f->p[i]))
			return 0;
	return 1;
}

static int check_voicetype(const struct field *f)
{
	return number_in(&f[0], 0, 1) && number_in(&f[1], 0, 1);
}

static int check_cidmode(const struct field *f)
{
	return number_in(&f[0], 0, 1);
}

/* proxy,domain,port,outbound,outbound_port,transport */
static int check_sipsrv(const struct field *f)
{
	return is_host(&f[0]) && is_host(&f[1]) && number_in(&f[2], 1, 65535) &&
	       is_host(&f[3]) && number_in(&f[4], 1, 65535) &&
	       number_in(&f[5], 0, 2);
}

/* op,user,password: the character rules of values_are_clean() are enough. */
static int check_sipacc(const struct field *f)
{
	return number_in(&f[0], 0, 2) && f[1].len && f[2].len;
}

static int check_siprule(const struct field *f)
{
	return is_dial_rule(&f[0]) && is_dial_rule(&f[1]);
}

static const struct setting {
	const char *name;
	int readable;
	int nfields;
	check_fn check;
} settings[] = {
	{ "ZVOICETYPE", 1, 2, check_voicetype },
	{ "ZCIDMODE",   0, 1, check_cidmode },
	{ "ZSIPSRV",    1, 6, check_sipsrv },
	{ "ZSIPACC",    1, 3, check_sipacc },
	{ "ZSIPRULE",   0, 2, check_siprule },
};

static const struct setting *find_setting(const char *name)
{
	if (!name)
		return NULL;
	for (size_t i = 0; i < sizeof(settings) / sizeof(settings[0]); i++)
		if (!strcmp(name, settings[i].name))
			return &settings[i];
	return NULL;
}

/*
 * CR/LF would start a second command and ';' chains one; quotes change how the
 * modem parses, and spaces would make its ZSIPACC? answer ambiguous.
 */
static int values_are_clean(const char *s, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		unsigned char c = (unsigned char)s[i];

		if (c <= ' ' || c > '~' || c == '"' || c == '\'' || c == ';')
			return 0;
	}
	return 1;
}

/* Splits at commas. Returns the field count, or 0 if there are too many. */
static int split_fields(const char *s, struct field *f)
{
	int n = 0;

	for (;;) {
		size_t len = strcspn(s, ",");

		if (n == AT_FIELDS_MAX)
			return 0;
		f[n].p = s;
		f[n].len = len;
		n++;
		if (!s[len])
			return n;
		s += len + 1;
	}
}

/* Writes "AT+<name><op><values>\r" if it fits the limit and the buffer. */
static int write_command(const char *name, char op, const char *values,
			 char *out, size_t out_sz)
{
	size_t name_len = strlen(name), val_len = strlen(values);
	size_t len = 3 + name_len + 1 + val_len + 1;	/* AT+ name op values CR */

	if (len > AT_CMD_MAX)
		return -EINVAL;
	if (!out || len >= out_sz)
		return -EMSGSIZE;
	memcpy(out, "AT+", 3);
	memcpy(out + 3, name, name_len);
	out[3 + name_len] = op;
	memcpy(out + 4 + name_len, values, val_len);
	out[len - 1] = '\r';
	out[len] = '\0';
	return (int)len;
}

int at_build_get(const char *name, char *out, size_t out_sz)
{
	const struct setting *s = find_setting(name);

	if (!s || !s->readable)
		return -EPERM;
	return write_command(s->name, '?', "", out, out_sz);
}

int at_build_set(const char *name, const char *values, char *out, size_t out_sz)
{
	const struct setting *s = find_setting(name);
	struct field f[AT_FIELDS_MAX];
	size_t len = 0;

	if (!s)
		return -EPERM;
	if (!values)
		return -EINVAL;
	while (len <= AT_CMD_MAX && values[len])
		len++;
	if (len > AT_CMD_MAX || !values_are_clean(values, len))
		return -EINVAL;
	if (split_fields(values, f) != s->nfields || !s->check(f))
		return -EINVAL;
	return write_command(s->name, '=', values, out, out_sz);
}

int at_final_result(const char *buf)
{
	/* Only complete lines count: "OK" may be part of a value or half read. */
	for (;;) {
		size_t len = strcspn(buf, "\r\n");

		if (!buf[len])
			return 0;
		if (len == 2 && !memcmp(buf, "OK", 2))
			return 1;
		if ((len == 5 && !memcmp(buf, "ERROR", 5)) ||
		    (len >= 10 && !memcmp(buf, "+CME ERROR", 10)))
			return -1;
		buf += len + 1;
	}
}

/* Case-insensitive prefix test against an upper case word. */
static int starts_with(const char *s, const char *word)
{
	for (; *word; s++, word++) {
		char c = *s;

		if (c >= 'a' && c <= 'z')
			c = (char)(c - 'a' + 'A');
		if (c != *word)
			return 0;
	}
	return 1;
}

static int is_blank(char c)
{
	return c == ' ' || c == '\t';
}

/*
 * If p starts a ZSIPACC set or answer, reports where its password lies.
 * Errs on the side of hiding more: a password may hold separators.
 */
static int find_password(const char *p, const char **start, const char **end)
{
	const char *s, *e, *eol;

	if (!starts_with(p, "ZSIPACC"))
		return 0;
	s = p + strlen("ZSIPACC");
	if (*s != '=' && *s != ':')
		return 0;
	eol = s + strcspn(s, "\r\n");

	if (*s == '=') {		/* =op,user,password */
		for (int commas = 0; commas < 2; commas++) {
			s = memchr(s, ',', (size_t)(eol - s));
			if (!s)
				return 0;
			s++;
		}
		e = eol;
	} else {			/* :user  password  state */
		s++;
		while (s < eol && is_blank(*s))
			s++;
		while (s < eol && !is_blank(*s))
			s++;
		while (s < eol && is_blank(*s))
			s++;
		e = eol;
		while (e > s && is_blank(e[-1]))
			e--;
		/* keep the trailing one-digit state readable */
		if (e > s && is_digit(e[-1]) && (e - 1 == s || is_blank(e[-2]))) {
			e--;
			while (e > s && is_blank(e[-1]))
				e--;
		}
	}
	if (e <= s)
		return 0;
	*start = s;
	*end = e;
	return 1;
}

static void put(char *out, size_t out_sz, size_t *pos, char c)
{
	if (*pos + 1 < out_sz)
		out[(*pos)++] = c;
}

void sdx_mask(const char *in, char *out, size_t out_sz)
{
	const char *pw_start = NULL, *pw_end = NULL;
	size_t pos = 0;

	if (!out || !out_sz)
		return;

	while (in && *in) {
		size_t run = 0;

		if (in == pw_start) {
			for (int i = 0; i < 3; i++)
				put(out, out_sz, &pos, '*');
			in = pw_end;
			continue;
		}
		find_password(in, &pw_start, &pw_end);

		/* Long digit runs are phone numbers, IMEI and the like. */
		while (is_digit(in[run]))
			run++;
		if (!run) {
			put(out, out_sz, &pos, *in++);
			continue;
		}
		for (size_t i = 0; i < run; i++)
			put(out, out_sz, &pos,
			    run >= 7 && i < run - 2 ? '*' : in[i]);
		in += run;
	}
	out[pos] = '\0';
}
