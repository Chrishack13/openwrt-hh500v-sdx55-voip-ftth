/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Tests for sdx_sip_proto.c. Pure code, so they run on any computer.
 * All addresses are documentation ones and all numbers are made up.
 */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "sdx.h"

void sdx_hex_masked(const uint8_t *in, size_t len, char *out, size_t out_sz);

static int checks;

#define CHECK(x) do { assert(x); checks++; } while (0)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

#define HEADERS \
	"Via: SIP/2.0/UDP 192.0.2.10:5060;branch=z9hG4bKfake\r\n" \
	"f: \"Fake Name\" <sip:5550001111@192.0.2.10>;tag=1\r\n" \
	"t: <sip:5550002222@192.0.2.20>\r\n" \
	"m: <sip:5550001111@192.0.2.10:5060>\r\n" \
	"i: fake@192.0.2.10\r\n"

#define BODY \
	"\r\n" \
	"v=0\r\no=- 1 1 IN IP4 192.0.2.10\r\nc=IN IP4 192.0.2.10\r\n"

/* Builds IPv4 + UDP around a text. ihl is in 32 bit words. */
static size_t packet(uint8_t *out, int ihl, unsigned int sport,
		     unsigned int dport, const char *text)
{
	size_t n = strlen(text), hl = (size_t)ihl * 4, total = hl + 8 + n;
	uint8_t *udp = out + hl;

	memset(out, 0, hl + 8);
	out[0] = (uint8_t)(0x40 | ihl);
	out[2] = (uint8_t)(total >> 8);
	out[3] = (uint8_t)total;
	out[6] = 0x40;		/* don't fragment */
	out[9] = 17;
	memcpy(out + 12, "\xc0\x00\x02\x0a\xc0\x00\x02\x14", 8);
	udp[0] = (uint8_t)(sport >> 8);
	udp[1] = (uint8_t)sport;
	udp[2] = (uint8_t)(dport >> 8);
	udp[3] = (uint8_t)dport;
	udp[4] = (uint8_t)((8 + n) >> 8);
	udp[5] = (uint8_t)(8 + n);
	memcpy(udp + 8, text, n);
	return total;
}

static void expect(const char *text, int from_modem, const char *want)
{
	uint8_t pkt[2048];
	char out[64];
	size_t len = packet(pkt, 5, 5060, 5060, text);
	int n = sdx_sip_describe(pkt, len, from_modem, out, sizeof(out));

	CHECK(n == (int)strlen(want));
	CHECK(!strcmp(out, want));
}

static const char invite[] =
	"INVITE sip:5550002222@192.0.2.20 SIP/2.0\r\n" HEADERS
	"CSeq: 1 INVITE\r\n" BODY;

static void test_messages(void)
{
	expect(invite, 1, "modem -> router INVITE");
	expect(invite, 0, "router -> modem INVITE");
	expect("SIP/2.0 200 OK\r\n" HEADERS "CSeq: 2 INVITE\r\n" BODY, 0,
	       "router -> modem 200 (INVITE)");
	expect("SIP/2.0 401 Unauthorized\r\ncseq:7 REGISTER\r\n\r\n", 0,
	       "router -> modem 401 (REGISTER)");
	expect("SIP/2.0 180 Ringing\r\nCSEQ \t:  3   BYE  \r\n\r\n", 1,
	       "modem -> router 180 (BYE)");
	/* No usable CSeq: the status alone, never a word from the packet. */
	expect("SIP/2.0 200 OK\r\n" HEADERS "\r\n", 0, "router -> modem 200");
	expect("SIP/2.0 200 OK\r\nCSeq: 1 SECRET99\r\n\r\n", 0,
	       "router -> modem 200");
	expect("SIP/2.0 200 OK\r\n\r\nCSeq: 1 INVITE\r\n", 0,
	       "router -> modem 200");
}

static void test_not_sip(void)
{
	static const char *const bad[] = {
		"", "\r\n\r\n", "\r\n", "jaK\n",	/* keep-alives */
		"HELLO sip:5550002222@192.0.2.20 SIP/2.0\r\n\r\n",
		"INVITEX sip:a@192.0.2.20 SIP/2.0\r\n\r\n",
		"INVITE sip:a@192.0.2.20 HTTP/1.1\r\n\r\n",
		"SIP/2.0 2x0 OK\r\n\r\n",
		"SIP/2.0 2000 OK\r\n\r\n",
		"SIP/2.0 999 OK\r\n\r\n",
	};
	uint8_t pkt[2048];
	char out[64];

	for (size_t i = 0; i < COUNT(bad); i++) {
		size_t len = packet(pkt, 5, 5060, 5060, bad[i]);

		CHECK(sdx_sip_describe(pkt, len, 1, out, sizeof(out)) == 0);
		CHECK(!out[0]);
	}
}

static int described(const uint8_t *pkt, size_t len)
{
	char out[64];

	return sdx_sip_describe(pkt, len, 1, out, sizeof(out)) > 0;
}

static void test_ip_udp(void)
{
	uint8_t pkt[2048];
	size_t len;

	/* Either port is enough; IP options only move the UDP header. */
	CHECK(described(pkt, packet(pkt, 5, 5060, 40000, invite)));
	CHECK(described(pkt, packet(pkt, 5, 40000, 5060, invite)));
	CHECK(!described(pkt, packet(pkt, 5, 40000, 5061, invite)));
	CHECK(described(pkt, packet(pkt, 8, 5060, 5060, invite)));
	CHECK(described(pkt, packet(pkt, 15, 5060, 5060, invite)));

	len = packet(pkt, 5, 5060, 5060, invite);
	pkt[6] = 0x20;			/* more fragments */
	CHECK(!described(pkt, len));
	pkt[6] = 0;
	pkt[7] = 1;			/* offset */
	CHECK(!described(pkt, len));

	len = packet(pkt, 5, 5060, 5060, invite);
	pkt[9] = 6;			/* TCP */
	CHECK(!described(pkt, len));

	len = packet(pkt, 5, 5060, 5060, invite);
	pkt[0] = 0x65;			/* IPv6 */
	CHECK(!described(pkt, len));
	pkt[0] = 0x44;			/* header length too small */
	CHECK(!described(pkt, len));

	len = packet(pkt, 5, 5060, 5060, invite);
	pkt[24] = 0xff;			/* UDP length past the packet */
	CHECK(!described(pkt, len));
	pkt[24] = 0;
	pkt[25] = 4;			/* shorter than its own header */
	CHECK(!described(pkt, len));

	/* Every truncation, each in a buffer of exactly that size. */
	len = packet(pkt, 6, 5060, 5060, invite);
	for (size_t cut = 0; cut < len; cut++) {
		uint8_t exact[2048];

		memcpy(exact + sizeof(exact) - cut, pkt, cut);
		CHECK(!described(exact + sizeof(exact) - cut, cut));
	}
	/* Padding after the packet is not an error. */
	CHECK(described(pkt, len + 10));
}

static void test_nothing_leaks(void)
{
	static const char *const secret[] = {
		"555", "192", "0.2", "Fake", "sip:", "@", "IN IP4",
	};
	uint8_t pkt[2048];
	char out[64];
	size_t len = packet(pkt, 5, 5060, 5060, invite);

	CHECK(sdx_sip_describe(pkt, len, 1, out, sizeof(out)) > 0);
	for (size_t i = 0; i < COUNT(secret); i++)
		CHECK(!strstr(out, secret[i]));
	CHECK(!strpbrk(out, "0123456789"));
}

static void test_small_buffer(void)
{
	uint8_t pkt[2048];
	char out[64];
	size_t len = packet(pkt, 5, 5060, 5060, invite);
	size_t need = strlen("modem -> router INVITE") + 1;

	for (size_t size = 1; size < need; size++) {
		memset(out, 'x', sizeof(out));
		CHECK(sdx_sip_describe(pkt, len, 1, out, size) == 0);
		CHECK(!out[0] && out[size] == 'x');
	}
	CHECK(sdx_sip_describe(pkt, len, 1, out, need) == (int)need - 1);
	CHECK(sdx_sip_describe(pkt, len, 1, out, 0) == 0);
}

static void hex_is(const char *in, const char *want)
{
	char out[128];

	sdx_hex_masked((const uint8_t *)in, strlen(in), out, sizeof(out));
	CHECK(!strcmp(out, want));
}

static void test_hex(void)
{
	char out[16];

	hex_is("", "");
	hex_is("A1", "41 31");
	hex_is("1234", "31 32 33 34");		/* four digits stay */
	hex_is("12345", "** ** ** 34 35");
	hex_is("a5550001111b", "61 ** ** ** ** ** ** ** ** 31 31 62");
	hex_is("12 34567", "31 32 20 ** ** ** 36 37");

	/* Too small: whole bytes only, and masking still counts the full run. */
	memset(out, 'x', sizeof(out));
	sdx_hex_masked((const uint8_t *)"1234567", 7, out, 8);
	CHECK(!strcmp(out, "** **"));
	CHECK(out[8] == 'x');
	sdx_hex_masked((const uint8_t *)"a", 1, out, 1);
	CHECK(!out[0]);
}

/* Damaged packets must not read or write out of bounds. */
static void test_fuzz(void)
{
	uint8_t pkt[2048], mut[2048];
	uint32_t seed = 1;
	size_t len = packet(pkt, 6, 5060, 5060, invite);

	for (int i = 0; i < 20000; i++) {
		char out[64];
		size_t cut;
		int n;

		memcpy(mut, pkt, len);
		for (int j = 0; j < 4; j++) {
			seed = seed * 1103515245u + 12345u;
			mut[(seed >> 8) % len] = (uint8_t)(seed >> 3);
		}
		seed = seed * 1103515245u + 12345u;
		cut = i % 2 ? len : (seed >> 8) % (len + 1);
		n = sdx_sip_describe(mut, cut, i % 2, out, sizeof(out));
		assert(n >= 0 && (size_t)n == strlen(out));
		assert(!strstr(out, "555"));
	}
	checks++;
}

static void test_slic_watch(void)
{
	struct sdx_slic_watch w = { 0 };

	/* Unanswered incoming call: INVITE -> 100 -> CANCEL -> 200 -> 487. */
	CHECK(sdx_slic_watch_feed(&w, "router -> modem INVITE") == SDX_SLIC_NONE);
	CHECK(sdx_slic_watch_feed(&w, "modem -> router 100 (INVITE)") == SDX_SLIC_NONE);
	CHECK(sdx_slic_watch_feed(&w, "router -> modem CANCEL") == SDX_SLIC_MARK_BUSY);
	/* Duplicate CANCEL retransmit must not fire twice. */
	CHECK(sdx_slic_watch_feed(&w, "router -> modem CANCEL") == SDX_SLIC_NONE);
	CHECK(sdx_slic_watch_feed(&w, "modem -> router 200 (CANCEL)") == SDX_SLIC_NONE);
	CHECK(sdx_slic_watch_feed(&w, "modem -> router 487 (INVITE)") == SDX_SLIC_START_RECOVER);
	/* Duplicate 487 retransmit must not fire twice. */
	CHECK(sdx_slic_watch_feed(&w, "modem -> router 487 (INVITE)") == SDX_SLIC_NONE);
	memset(&w, 0, sizeof(w));

	/* Answered incoming call: INVITE -> 200 -> BYE -> never recover. */
	CHECK(sdx_slic_watch_feed(&w, "router -> modem INVITE") == SDX_SLIC_NONE);
	CHECK(sdx_slic_watch_feed(&w, "modem -> router 200 (INVITE)") == SDX_SLIC_NONE);
	CHECK(sdx_slic_watch_feed(&w, "router -> modem BYE") == SDX_SLIC_NONE);
	CHECK(sdx_slic_watch_feed(&w, "modem -> router 200 (BYE)") == SDX_SLIC_NONE);

	/* Glare: CANCEL crosses 200 OK -> abort busy, do not recover. */
	CHECK(sdx_slic_watch_feed(&w, "router -> modem INVITE") == SDX_SLIC_NONE);
	CHECK(sdx_slic_watch_feed(&w, "router -> modem CANCEL") == SDX_SLIC_MARK_BUSY);
	CHECK(sdx_slic_watch_feed(&w, "modem -> router 200 (INVITE)") == SDX_SLIC_ABORT_BUSY);
	CHECK(sdx_slic_watch_feed(&w, "modem -> router 487 (INVITE)") == SDX_SLIC_NONE);

	/* Glare during 300ms post-487 settle: user lifts handset to dial out. */
	CHECK(sdx_slic_watch_feed(&w, "router -> modem INVITE") == SDX_SLIC_NONE);
	CHECK(sdx_slic_watch_feed(&w, "router -> modem CANCEL") == SDX_SLIC_MARK_BUSY);
	CHECK(sdx_slic_watch_feed(&w, "modem -> router 487 (INVITE)") == SDX_SLIC_START_RECOVER);
	CHECK(sdx_slic_watch_feed(&w, "modem -> router INVITE") == SDX_SLIC_ABORT_BUSY);

	/* Outgoing call cancelled by handset -> never trigger incoming SLIC recovery. */
	CHECK(sdx_slic_watch_feed(&w, "modem -> router INVITE") == SDX_SLIC_NONE);
	CHECK(sdx_slic_watch_feed(&w, "modem -> router CANCEL") == SDX_SLIC_NONE);
	CHECK(sdx_slic_watch_feed(&w, "router -> modem 487 (INVITE)") == SDX_SLIC_NONE);

	/* Busy rejection (486) without CANCEL -> no recovery. */
	CHECK(sdx_slic_watch_feed(&w, "router -> modem INVITE") == SDX_SLIC_NONE);
	CHECK(sdx_slic_watch_feed(&w, "modem -> router 486 (INVITE)") == SDX_SLIC_NONE);
	CHECK(sdx_slic_watch_feed(&w, "router -> modem CANCEL") == SDX_SLIC_NONE);

	/* Periodic OPTIONS / REGISTER noise -> always NONE. */
	CHECK(sdx_slic_watch_feed(&w, "router -> modem OPTIONS") == SDX_SLIC_NONE);
	CHECK(sdx_slic_watch_feed(&w, "modem -> router 200 (OPTIONS)") == SDX_SLIC_NONE);
	CHECK(sdx_slic_watch_feed(&w, "modem -> router REGISTER") == SDX_SLIC_NONE);
}

int main(void)
{
	test_messages();
	test_not_sip();
	test_ip_udp();
	test_nothing_leaks();
	test_small_buffer();
	test_hex();
	test_fuzz();
	test_slic_watch();
	printf("test_sip_proto: %d checks passed\n", checks);
	return 0;
}
