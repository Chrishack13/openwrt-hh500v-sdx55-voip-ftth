/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sdx_sip_proto.c - what may be shown of a packet or a message. Pure, no I/O.
 *
 * SIP messages and QMI call data are full of phone numbers. Nothing is copied
 * out of them: a SIP line is put together from our own constant words and the
 * status number, and hex dumps hide digit runs.
 */
#include <stdio.h>
#include <string.h>

#include "sdx.h"

#define SIP_PORT	5060
#define IP_PROTO_UDP	17
#define UDP_HDR		8
#define DIGITS_HIDE	5	/* shorter runs are codes, not numbers */
#define DIGITS_KEPT	2

static const char *const methods[] = {
	"INVITE", "ACK", "BYE", "CANCEL", "REGISTER", "OPTIONS", "PRACK",
	"SUBSCRIBE", "NOTIFY", "PUBLISH", "INFO", "REFER", "MESSAGE", "UPDATE",
};

static unsigned int get_be16(const uint8_t *p)
{
	return (unsigned int)((p[0] << 8) | p[1]);
}

static int is_digit(uint8_t c)
{
	return c >= '0' && c <= '9';
}

static int is_blank(uint8_t c)
{
	return c == ' ' || c == '\t';
}

/* Points *payload at the UDP data if this is a whole IPv4 packet on port 5060. */
static int sip_payload(const uint8_t *ip, size_t len,
		       const uint8_t **payload, size_t *payload_len)
{
	size_t ihl, total, udp_len;
	const uint8_t *udp;

	if (len < 20 || (ip[0] >> 4) != 4)
		return 0;
	ihl = (size_t)(ip[0] & 0x0f) * 4;
	total = get_be16(ip + 2);
	if (ihl < 20 || total > len || total < ihl + UDP_HDR)
		return 0;
	/* "More fragments" or an offset: we do not reassemble. */
	if ((get_be16(ip + 6) & 0x3fff) || ip[9] != IP_PROTO_UDP)
		return 0;

	udp = ip + ihl;
	udp_len = get_be16(udp + 4);
	if (udp_len < UDP_HDR || udp_len > total - ihl)
		return 0;
	if (get_be16(udp) != SIP_PORT && get_be16(udp + 2) != SIP_PORT)
		return 0;

	*payload = udp + UDP_HDR;
	*payload_len = udp_len - UDP_HDR;
	return 1;
}

/* Length of the first line without CR/LF; *next is where the following starts. */
static size_t line_length(const uint8_t *p, size_t len, size_t *next)
{
	size_t n = 0;

	while (n < len && p[n] != '\n')
		n++;
	*next = n < len ? n + 1 : n;
	if (n && p[n - 1] == '\r')
		n--;
	return n;
}

/* The known method that starts at p and is followed by a blank or the end. */
static const char *match_method(const uint8_t *p, size_t len)
{
	for (size_t i = 0; i < sizeof(methods) / sizeof(methods[0]); i++) {
		size_t n = strlen(methods[i]);

		if (len >= n && !memcmp(p, methods[i], n) &&
		    (len == n || is_blank(p[n])))
			return methods[i];
	}
	return NULL;
}

/* The method named by the CSeq header, or NULL. */
static const char *cseq_method(const uint8_t *p, size_t len)
{
	while (len) {
		size_t next, n = line_length(p, len, &next), i = 4;

		if (!n)
			break;	/* end of headers: never look into the body */
		if (n > 4 && (p[0] | 0x20) == 'c' && (p[1] | 0x20) == 's' &&
		    (p[2] | 0x20) == 'e' && (p[3] | 0x20) == 'q') {
			while (i < n && is_blank(p[i]))
				i++;
			if (i < n && p[i] == ':') {
				i++;
				while (i < n && is_blank(p[i]))
					i++;
				while (i < n && is_digit(p[i]))
					i++;
				while (i < n && is_blank(p[i]))
					i++;
				return match_method(p + i, n - i);
			}
		}
		p += next;
		len -= next;
	}
	return NULL;
}

int sdx_sip_describe(const uint8_t *ip, size_t len, int from_modem,
		     char *out, size_t out_sz)
{
	const char *dir = from_modem ? "modem -> router" : "router -> modem";
	const uint8_t *p;
	const char *method;
	size_t plen, next, first;
	int n;

	if (!out || !out_sz)
		return 0;
	out[0] = '\0';
	if (!sip_payload(ip, len, &p, &plen))
		return 0;
	first = line_length(p, plen, &next);

	if (first >= 11 && !memcmp(p, "SIP/2.0 ", 8)) {
		/* Status line: SIP/2.0 <code> <reason> */
		if (p[8] < '1' || p[8] > '6' || !is_digit(p[9]) ||
		    !is_digit(p[10]) || (first > 11 && !is_blank(p[11])))
			return 0;
		int code = (p[8] - '0') * 100 + (p[9] - '0') * 10 + (p[10] - '0');

		method = cseq_method(p + next, plen - next);
		if (method)
			n = snprintf(out, out_sz, "%s %d (%s)", dir, code, method);
		else
			n = snprintf(out, out_sz, "%s %d", dir, code);
	} else {
		/* Request line: <method> <uri> SIP/2.0. Keep-alives fail here. */
		method = match_method(p, first);
		if (!method || first < 8 || memcmp(p + first - 8, " SIP/2.0", 8))
			return 0;
		n = snprintf(out, out_sz, "%s %s", dir, method);
	}

	/* Half a line could mislead, so it is all or nothing. */
	if (n < 0 || (size_t)n >= out_sz) {
		out[0] = '\0';
		return 0;
	}
	return n;
}

/*
 * Space separated hex of a binary field, for the monitor. Call data carries
 * numbers as ASCII, so a run of DIGITS_HIDE or more digits shows as "**" except
 * its last two. Output that does not fit is cut at a whole byte.
 */
void sdx_hex_masked(const uint8_t *in, size_t len, char *out, size_t out_sz)
{
	static const char hex[] = "0123456789abcdef";
	size_t pos = 0, i = 0;

	if (!out || !out_sz)
		return;

	while (i < len) {
		size_t run = 0;

		while (i + run < len && is_digit(in[i + run]))
			run++;
		size_t count = run ? run : 1;

		for (size_t j = 0; j < count; j++, i++) {
			int hide = run >= DIGITS_HIDE && j < run - DIGITS_KEPT;

			if (out_sz - pos < 4)	/* space, two characters, NUL */
				goto end;
			if (pos)
				out[pos++] = ' ';
			out[pos++] = hide ? '*' : hex[in[i] >> 4];
			out[pos++] = hide ? '*' : hex[in[i] & 0x0f];
		}
	}
end:
	out[pos] = '\0';
}

enum sdx_slic_action sdx_slic_watch_feed(struct sdx_slic_watch *w,
					 const char *sip_line)
{
	int was_busy;

	if (!w || !sip_line)
		return SDX_SLIC_NONE;

	if (!strcmp(sip_line, "router -> modem INVITE")) {
		if (!w->cancel_seen && !w->recover_pending)
			w->incoming_ringing = 1;
		return SDX_SLIC_NONE;
	}
	if (!strcmp(sip_line, "router -> modem CANCEL")) {
		if (w->incoming_ringing && !w->cancel_seen && !w->recover_pending) {
			w->cancel_seen = 1;
			return SDX_SLIC_MARK_BUSY;
		}
		return SDX_SLIC_NONE;
	}
	if (!strcmp(sip_line, "modem -> router 487 (INVITE)")) {
		if (w->incoming_ringing || w->cancel_seen) {
			w->incoming_ringing = 0;
			w->cancel_seen = 0;
			w->recover_pending = 1;
			return SDX_SLIC_START_RECOVER;
		}
		return SDX_SLIC_NONE;
	}
	if (!strcmp(sip_line, "modem -> router 200 (INVITE)") ||
	    !strcmp(sip_line, "modem -> router INVITE")) {
		was_busy = w->cancel_seen || w->recover_pending;
		w->incoming_ringing = 0;
		w->cancel_seen = 0;
		w->recover_pending = 0;
		return was_busy ? SDX_SLIC_ABORT_BUSY : SDX_SLIC_NONE;
	}
	/* Non-487 final failure from modem on INVITE (e.g. 486 Busy, 480, 603). */
	if (!strncmp(sip_line, "modem -> router ", 16) &&
	    sip_line[16] >= '4' && sip_line[16] <= '6' &&
	    strstr(sip_line, "(INVITE)")) {
		was_busy = w->cancel_seen || w->recover_pending;
		w->incoming_ringing = 0;
		w->cancel_seen = 0;
		w->recover_pending = 0;
		return was_busy ? SDX_SLIC_ABORT_BUSY : SDX_SLIC_NONE;
	}
	return SDX_SLIC_NONE;
}