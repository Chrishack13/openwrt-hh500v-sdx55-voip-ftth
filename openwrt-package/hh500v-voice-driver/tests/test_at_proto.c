/* SPDX-License-Identifier: GPL-2.0-only */
/* Tests for sdx_at_proto.c. Pure code, so they run on any computer. */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "sdx.h"

static int checks;

#define CHECK(x) do { assert(x); checks++; } while (0)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static void set_ok(const char *name, const char *values, const char *cmd)
{
	char out[300];

	CHECK(at_build_set(name, values, out, sizeof(out)) == (int)strlen(cmd));
	CHECK(!strcmp(out, cmd));
}

/* A rejected command must also leave the output buffer alone. */
static void set_fails(const char *name, const char *values, int err)
{
	char out[300] = "untouched";

	CHECK(at_build_set(name, values, out, sizeof(out)) == err);
	CHECK(!strcmp(out, "untouched"));
}

static void test_allowed(void)
{
	char out[64];
	const char *gets[] = { "ZVOICETYPE", "ZSIPSRV", "ZSIPACC" };

	for (size_t i = 0; i < COUNT(gets); i++) {
		char want[64];

		snprintf(want, sizeof(want), "AT+%s?\r", gets[i]);
		CHECK(at_build_get(gets[i], out, sizeof(out)) == (int)strlen(want));
		CHECK(!strcmp(out, want));
	}
	set_ok("ZVOICETYPE", "0,1", "AT+ZVOICETYPE=0,1\r");
	set_ok("ZCIDMODE", "0", "AT+ZCIDMODE=0\r");
	set_ok("ZCIDMODE", "1", "AT+ZCIDMODE=1\r");
	set_ok("ZSIPSRV", "proxy.example,sip-x.example,1,out.example,65535,2",
	       "AT+ZSIPSRV=proxy.example,sip-x.example,1,out.example,65535,2\r");
	set_ok("ZSIPACC", "2,fakeuser,fake!pw#1", "AT+ZSIPACC=2,fakeuser,fake!pw#1\r");
	set_ok("ZSIPACC", "0,fakeuser,x", "AT+ZSIPACC=0,fakeuser,x\r");
	set_ok("ZSIPRULE", ",", "AT+ZSIPRULE=,\r");
	set_ok("ZSIPRULE", "+0*,#", "AT+ZSIPRULE=+0*,#\r");
}

static void test_forbidden_names(void)
{
	const char *bad[] = {
		"CFUN", "+CFUN", "^RESET", "$QCPWRDN", "MMITEST", "NVRW",
		"zvoicetype", "Zsipacc", "+ZSIPACC", "AT+ZSIPACC", "ZSIPACC?",
		"ZSIPACC ", "ZSIPADDR", "ZSIP", "ZCIDMODE=0;+CFUN", "",
	};
	char out[64];

	for (size_t i = 0; i < COUNT(bad); i++) {
		set_fails(bad[i], "1", -EPERM);
		CHECK(at_build_get(bad[i], out, sizeof(out)) == -EPERM);
	}
	/* write-only settings cannot be read */
	CHECK(at_build_get("ZCIDMODE", out, sizeof(out)) == -EPERM);
	CHECK(at_build_get("ZSIPRULE", out, sizeof(out)) == -EPERM);
	CHECK(at_build_get(NULL, out, sizeof(out)) == -EPERM);
	set_fails(NULL, "1", -EPERM);
}

static void test_injection(void)
{
	const char *bad[] = {
		"2,user,pw\rAT+CFUN=0", "2,user,pw\nAT^RESET", "2,user,pw;+CFUN=0",
		"2,user,\"pw\"", "2,user,p'w", "2,us er,pw", "2,user,pw\t",
		"2,user,pw\x01", "2,user,pw\x7f", "2,user,p\xc3\xa9", "2,user,p,w",
	};
	char huge[600];

	for (size_t i = 0; i < COUNT(bad); i++)
		set_fails("ZSIPACC", bad[i], -EINVAL);
	set_fails("ZCIDMODE", "0\r", -EINVAL);
	set_fails("ZCIDMODE", NULL, -EINVAL);

	/* "AT+ZSIPACC=2,u," is 15 bytes, CR is 1: 240 more reach the limit. */
	memcpy(huge, "2,u,", 4);
	memset(huge + 4, 'p', 241);
	huge[4 + 240] = '\0';
	{
		char out[300];

		CHECK(at_build_set("ZSIPACC", huge, out, sizeof(out)) == 256);
	}
	huge[4 + 240] = 'p';
	huge[4 + 241] = '\0';
	set_fails("ZSIPACC", huge, -EINVAL);
	memset(huge, 'p', sizeof(huge) - 1);
	huge[sizeof(huge) - 1] = '\0';
	set_fails("ZSIPACC", huge, -EINVAL);
}

static void test_values(void)
{
	static const struct {
		const char *name, *values;
	} bad[] = {
		{ "ZVOICETYPE", "0" }, { "ZVOICETYPE", "0,1,0" },
		{ "ZVOICETYPE", "2,0" }, { "ZVOICETYPE", "0,2" },
		{ "ZVOICETYPE", "0," }, { "ZVOICETYPE", "-1,0" },
		{ "ZCIDMODE", "" }, { "ZCIDMODE", "2" }, { "ZCIDMODE", "0,0" },
		{ "ZSIPSRV", "a,b,5060,c,5060" },
		{ "ZSIPSRV", "a,b,5060,c,5060,0,0" },
		{ "ZSIPSRV", "a,b,0,c,5060,0" },
		{ "ZSIPSRV", "a,b,65536,c,5060,0" },
		{ "ZSIPSRV", "a,b,5060,c,99999,0" },
		{ "ZSIPSRV", "a,b,5060,c,4294967297,0" },
		{ "ZSIPSRV", "a,b,5060,c,5060,3" },
		{ "ZSIPSRV", ",b,5060,c,5060,0" },
		{ "ZSIPSRV", "a_x,b,5060,c,5060,0" },
		{ "ZSIPSRV", "a,b:1,5060,c,5060,0" },
		{ "ZSIPSRV", "a,b,5060,c/d,5060,0" },
		{ "ZSIPACC", "3,u,p" }, { "ZSIPACC", "1,,p" },
		{ "ZSIPACC", "1,u," }, { "ZSIPACC", "1,u" },
		{ "ZSIPRULE", "" }, { "ZSIPRULE", "1,2,3" },
		{ "ZSIPRULE", "a,1" }, { "ZSIPRULE", "1,-" },
		{ "ZSIPRULE", ",,,,,,,," },
	};

	for (size_t i = 0; i < COUNT(bad); i++)
		set_fails(bad[i].name, bad[i].values, -EINVAL);
}

static void test_small_buffers(void)
{
	char out[32];

	/* "AT+ZCIDMODE=0\r" is 14 bytes and needs room for the NUL too */
	memset(out, 'x', sizeof(out));
	CHECK(at_build_set("ZCIDMODE", "0", out, 14) == -EMSGSIZE);
	CHECK(out[0] == 'x');
	CHECK(at_build_set("ZCIDMODE", "0", out, 15) == 14);
	CHECK(at_build_get("ZSIPSRV", out, 4) == -EMSGSIZE);
	CHECK(at_build_get("ZSIPSRV", out, 0) == -EMSGSIZE);
}

static void test_final_result(void)
{
	CHECK(at_final_result("\r\nOK\r\n") == 1);
	CHECK(at_final_result("AT+X?\r\r\n+X: 1\r\n\r\nOK\r\n") == 1);
	CHECK(at_final_result("OK\r") == 1);
	CHECK(at_final_result("\r\nERROR\r\n") == -1);
	CHECK(at_final_result("\r\n+CME ERROR: 3\r\n") == -1);
	CHECK(at_final_result("") == 0);
	CHECK(at_final_result("\r\nOK") == 0);		/* line not complete */
	CHECK(at_final_result("\r\nOKAY\r\n") == 0);
	CHECK(at_final_result("+ZSIPSRV:OK.example,ERROR\r\n") == 0);
	CHECK(at_final_result("+ZSIPACC:OK  ERROR  1\r\n") == 0);
	CHECK(at_final_result(" OK\r\n") == 0);
}

static void masks_to(const char *in, const char *want)
{
	char out[128];

	sdx_mask(in, out, sizeof(out));
	CHECK(!strcmp(out, want));
}

static void test_mask(void)
{
	char out[8];

	/* answer form: whitespace separated */
	masks_to("\r\n+ZSIPACC:fakeuser  fakepass  1\r\nOK\r\n",
		 "\r\n+ZSIPACC:fakeuser  ***  1\r\nOK\r\n");
	masks_to("+ZSIPACC: fakeuser\tfakepass\t0", "+ZSIPACC: fakeuser\t***\t0");
	masks_to("+ZSIPACC:fakeuser  fake pass  1", "+ZSIPACC:fakeuser  ***  1");
	masks_to("+ZSIPACC:fakeuser  fakepass", "+ZSIPACC:fakeuser  ***");
	/* set form: commas */
	masks_to("AT+ZSIPACC=2,fakeuser,fakepass\r", "AT+ZSIPACC=2,fakeuser,***\r");
	masks_to("at+zsipacc=1,u,a,b", "at+zsipacc=1,u,***");
	masks_to("AT+ZSIPACC=2,0000000000,1234567890\r\n",
		 "AT+ZSIPACC=2,********00,***\r\n");
	masks_to("+ZSIPACC:0000000000  000000000  1",
		 "+ZSIPACC:********00  ***  1");
	masks_to("AT+ZSIPACC?", "AT+ZSIPACC?");
	/* digit runs */
	masks_to("123456", "123456");
	masks_to("1234567", "*****67");
	masks_to("IMEI 000000000000000 port 5060", "IMEI *************00 port 5060");
	masks_to("+0000000000@example", "+********00@example");
	masks_to("192.0.2.1", "192.0.2.1");

	/* truncation must neither overflow nor unmask */
	sdx_mask("1234567890", out, 5);
	CHECK(!strcmp(out, "****"));
	sdx_mask("abc", out, 1);
	CHECK(out[0] == '\0');
	out[0] = 'x';
	sdx_mask("abc", out, 0);
	CHECK(out[0] == 'x');
}

int main(void)
{
	test_allowed();
	test_forbidden_names();
	test_injection();
	test_values();
	test_small_buffers();
	test_final_result();
	test_mask();
	printf("test_at_proto: all %d checks passed\n", checks);
	return 0;
}
