/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * main.c - hh500v-sdx, the command line of the SDX55 driver
 *
 * Every command here only reads, except "at set", which is limited to the
 * settings on the allow list in sdx_at_proto.c.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdx.h"

/* Defined in monitor.c. */
void sdx_json_string(FILE *f, const char *s);
int sdx_cmd_hw(int json);
int sdx_cmd_probe(int json);
int sdx_cmd_rf(int json);
int sdx_cmd_rf_watch(int json, const char *sec_str);
int sdx_cmd_thermal(int json);

#define PROG			"hh500v-sdx"
#define EXIT_USAGE		2
#define VOICE_ALL_CALL_INFO	0x002f
#define QRTR_VOICE		9
#define MAX_SERVICES		256
#define MAX_MESSAGES		512
#define QMI_TIMEOUT_MS		2000
#define AT_TIMEOUT_MS		3000
#define LOOKUP_MS		1000
#define SET_TRIES		3
#define SET_RETRY_MS		1000

struct options {
	int json;
	const char *qmi_dev;
	const char *at_dev;
	const char *sip_if;
};

static void usage(FILE *f)
{
	fputs("usage: " PROG " [options] command\n"
	      "  status              voice service, active calls, AT settings, QRTR\n"
	      "  services            QRTR services of the modem\n"
	      "  messages            QMI voice messages the modem supports\n"
	      "  monitor [seconds]   time line of modem events (0 = until Ctrl+C)\n"
	      "  at get NAME         ZVOICETYPE ZSIPSRV ZSIPACC\n"
	      "  at set NAME VALUES  ZVOICETYPE ZCIDMODE ZSIPSRV ZSIPACC ZSIPRULE\n"
	      "  apply               apply the saved UCI settings once, then exit\n"
	      "  daemon              apply on boot and re-apply when the modem returns\n"
	      "  hw                  PCIe BAR0 MMIO, MHI rings, channels & power states\n"
	      "  probe               raw AF_QIPCRTR scan of Node 2 (APSS) & Node 3 (MPSS)\n"
	      "  rf                  passive 4G/5G RF, MIMO RX chains & neighbor cells\n"
	      "  rf-watch [seconds]  live RF stream + passive jamming detector (0=forever)\n"
	      "  thermal             live temperatures of SDX55 internal silicon sensors\n"
	      "  pm [status|m0|auto] PCIe M0/D0 low-latency lock vs M3 autosuspend\n"
	      "  board               complete IPQ8072A + SDX55 motherboard hardware snapshot\n"
	      "  help\n"
	      "options: --json (monitor: one object per line)\n"
	      "         --qmi DEV (/dev/wwan0qmi0)  --at DEV (/dev/ttyUSB1)\n"
	      "         --sip-if IF (mhi_swip0)\n", f);
}

static const char *error_text(int rc)
{
	if (rc == -EREMOTEIO)
		return "the modem answered with an error";
	if (rc == -EWOULDBLOCK)
		return "in use by another program";
	return strerror(-rc);
}

static void report(const char *what, int rc)
{
	fprintf(stderr, PROG ": %s: %s\n", what, error_text(rc));
}

/* Ends a JSON object that reports a part which could not be done. */
static void json_error(const char *key, int rc)
{
	printf("\"%s\":{\"ok\":false,\"error\":", key);
	sdx_json_string(stdout, error_text(rc));
	putchar('}');
}

/* ---- QMI session --------------------------------------------------------- */

/*
 * Signals wait while we hold a client id: being killed in between would leave
 * it allocated in the modem. Every step has a timeout, so the wait is short.
 */
static void hold_signals(int how)
{
	sigset_t set;

	sigemptyset(&set);
	sigaddset(&set, SIGINT);
	sigaddset(&set, SIGTERM);
	sigaddset(&set, SIGHUP);
	sigprocmask(how, &set, NULL);
}

static int voice_open(struct sdx_qmi **q, const char *dev)
{
	int rc;

	hold_signals(SIG_BLOCK);
	rc = sdx_qmi_open(q, dev);
	if (!rc) {
		rc = sdx_qmi_attach(*q, QMI_SVC_VOICE);
		if (rc)
			sdx_qmi_close(*q);
	}
	if (rc)
		hold_signals(SIG_UNBLOCK);
	return rc;
}

static void voice_close(struct sdx_qmi *q)
{
	sdx_qmi_close(q);
	hold_signals(SIG_UNBLOCK);
}

/* ---- AT answers ---------------------------------------------------------- */

/*
 * Prints the answer to a read, masked, without the echo and the final OK.
 * JSON: an array of strings.
 */
static void print_answer(const char *resp, int json)
{
	char masked[2048];
	int count = 0;

	sdx_mask(resp, masked, sizeof(masked));
	if (json)
		putchar('[');
	for (char *line = strtok(masked, "\r\n"); line;
	     line = strtok(NULL, "\r\n")) {
		if (!strcmp(line, "OK") || !strncmp(line, "AT", 2))
			continue;
		if (json) {
			if (count)
				putchar(',');
			sdx_json_string(stdout, line);
		} else {
			printf("  %s\n", line);
		}
		count++;
	}
	if (json)
		putchar(']');
}

static int cmd_at_get(const struct options *o, const char *name)
{
	char cmd[64], resp[1024];
	struct sdx_at *at;
	int rc;

	/* Checked before the port is opened: a bad name never reaches it. */
	if (at_build_get(name, cmd, sizeof(cmd)) < 0) {
		fprintf(stderr, PROG ": %s cannot be read\n", name);
		return EXIT_USAGE;
	}
	rc = sdx_at_open(&at, o->at_dev);
	if (rc) {
		report(o->at_dev, rc);
		return EXIT_FAILURE;
	}
	rc = sdx_at_get(at, name, resp, sizeof(resp), AT_TIMEOUT_MS);
	sdx_at_close(at);
	if (rc) {
		report(name, rc);
		return EXIT_FAILURE;
	}
	if (o->json) {
		printf("{\"name\":\"%s\",\"lines\":", name);
		print_answer(resp, 1);
		puts("}");
	} else {
		printf("%s\n", name);
		print_answer(resp, 0);
	}
	return EXIT_SUCCESS;
}

static int cmd_at_set(const struct options *o, const char *name,
		      const char *values)
{
	char cmd[300];
	struct sdx_at *at;
	int rc;

	rc = at_build_set(name, values, cmd, sizeof(cmd));
	if (rc < 0) {
		/* The values may hold a password, so they are not repeated. */
		fprintf(stderr, PROG ": %s: %s\n", name,
			rc == -EPERM ? "not a setting that may be changed"
				     : "invalid values");
		return EXIT_USAGE;
	}
	rc = sdx_at_open(&at, o->at_dev);
	if (rc) {
		report(o->at_dev, rc);
		return EXIT_FAILURE;
	}
	rc = sdx_at_set(at, name, values, SET_TRIES, SET_RETRY_MS);
	sdx_at_close(at);
	if (rc) {
		report(name, rc);
		return EXIT_FAILURE;
	}
	if (o->json)
		printf("{\"name\":\"%s\",\"set\":true}\n", name);
	else
		printf("%s set\n", name);
	return EXIT_SUCCESS;
}

/* ---- status --------------------------------------------------------------- */

/*
 * Asks for all calls. A QMI error is information, not a failure: the modem may
 * answer that way simply because there is no call.
 */
static int print_calls(struct sdx_qmi *q, int json)
{
	uint8_t resp[QMI_MAX_MSG];
	const uint8_t *val;
	uint16_t len;
	int qmi_err, rc;

	rc = sdx_qmi_request(q, QMI_SVC_VOICE, VOICE_ALL_CALL_INFO, NULL, 0,
			     resp, sizeof(resp), &qmi_err, QMI_TIMEOUT_MS);
	if (rc == -EREMOTEIO) {
		printf(json ? "\"all_call_info\":{\"qmi_error\":%d}"
			    : "  active calls: QMI error %d\n", qmi_err);
		return 0;
	}
	if (rc < 0) {
		if (json)
			json_error("all_call_info", rc);
		report("call info", rc);
		return -1;
	}
	/* TLV 0x10 starts with the number of calls and is absent without any. */
	int calls = !qmi_tlv_get(resp, (size_t)rc, 0x10, &val, &len) && len
		    ? val[0] : 0;

	printf(json ? "\"all_call_info\":{\"calls\":%d}" : "  active calls: %d\n",
	       calls);
	return 0;
}

static int status_qmi(const struct options *o)
{
	uint16_t ids[MAX_MESSAGES];
	struct sdx_qmi *q;
	int rc, count, failed = 0;

	rc = voice_open(&q, o->qmi_dev);
	if (rc) {
		if (o->json)
			json_error("qmi", rc);
		else
			puts("QMI voice: not reachable");
		report(o->qmi_dev, rc);
		return -1;
	}
	printf(o->json ? "\"qmi\":{\"ok\":true," : "QMI voice: reachable\n");

	count = sdx_voice_supported(q, ids, MAX_MESSAGES);
	if (count < 0) {
		report("supported messages", count);
		failed = -1;
	}
	if (o->json)
		printf(count < 0 ? "\"messages\":null," : "\"messages\":%d,", count);
	else if (count >= 0)
		printf("  supported messages: %d\n", count);

	if (print_calls(q, o->json))
		failed = -1;
	voice_close(q);
	if (o->json)
		putchar('}');
	return failed;
}

static int status_at(const struct options *o)
{
	static const char *const names[] = { "ZVOICETYPE", "ZSIPSRV", "ZSIPACC" };
	struct sdx_at *at;
	int rc, failed = 0;

	rc = sdx_at_open(&at, o->at_dev);
	if (rc) {
		if (o->json)
			json_error("at", rc);
		else
			puts("AT settings: port not available");
		report(o->at_dev, rc);
		return -1;
	}
	printf(o->json ? "\"at\":{\"ok\":true" : "AT settings:\n");
	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		char resp[1024];

		rc = sdx_at_get(at, names[i], resp, sizeof(resp), AT_TIMEOUT_MS);
		if (rc) {
			report(names[i], rc);
			failed = -1;
		}
		if (o->json) {
			printf(",\"%s\":", names[i]);
			if (rc)
				printf("null");
			else
				print_answer(resp, 1);
		} else if (!rc) {
			print_answer(resp, 0);
		}
	}
	sdx_at_close(at);
	if (o->json)
		putchar('}');
	return failed;
}

static int status_qrtr(const struct options *o)
{
	struct sdx_service list[MAX_SERVICES];
	int n = sdx_qrtr_lookup(list, MAX_SERVICES, LOOKUP_MS);
	int voice = 0;

	if (n < 0) {
		if (o->json)
			json_error("qrtr", n);
		else
			puts("QRTR: not available");
		report("QRTR", n);
		return -1;
	}
	for (int i = 0; i < n && i < MAX_SERVICES; i++)
		voice |= list[i].service == QRTR_VOICE;
	if (o->json)
		printf("\"qrtr\":{\"ok\":true,\"voice_service\":%s}",
		       voice ? "true" : "false");
	else
		printf("QRTR voice service: %s\n", voice ? "present" : "absent");
	return 0;
}

static int cmd_status(const struct options *o)
{
	int failed = 0;

	if (o->json)
		putchar('{');
	failed |= status_qmi(o);
	if (o->json)
		putchar(',');
	failed |= status_at(o);
	if (o->json)
		putchar(',');
	failed |= status_qrtr(o);
	if (o->json)
		puts("}");
	return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}

/* ---- services, messages --------------------------------------------------- */

static int cmd_services(const struct options *o)
{
	struct sdx_service list[MAX_SERVICES];
	int n = sdx_qrtr_lookup(list, MAX_SERVICES, LOOKUP_MS);

	if (n < 0) {
		report("QRTR", n);
		return EXIT_FAILURE;
	}
	if (n > MAX_SERVICES)
		n = MAX_SERVICES;
	if (o->json)
		printf("[");
	else
		puts("service  version  instance  node   port  name");
	for (int i = 0; i < n; i++) {
		const struct sdx_service *s = &list[i];

		if (o->json)
			printf("%s{\"service\":%u,\"version\":%u,"
			       "\"instance\":%u,\"node\":%u,\"port\":%u,"
			       "\"name\":\"%s\"}", i ? "," : "", s->service,
			       s->version, s->instance, s->node, s->port,
			       sdx_service_name(s->service));
		else
			printf("%7u  %7u  %8u  %4u  %5u  %s\n", s->service,
			       s->version, s->instance, s->node, s->port,
			       sdx_service_name(s->service));
	}
	if (o->json)
		puts("]");
	return EXIT_SUCCESS;
}

static int cmd_messages(const struct options *o)
{
	uint16_t ids[MAX_MESSAGES];
	struct sdx_qmi *q;
	int n = voice_open(&q, o->qmi_dev);

	if (n) {
		report(o->qmi_dev, n);
		return EXIT_FAILURE;
	}
	n = sdx_voice_supported(q, ids, MAX_MESSAGES);
	voice_close(q);
	if (n < 0) {
		report("supported messages", n);
		return EXIT_FAILURE;
	}
	if (n > MAX_MESSAGES)
		n = MAX_MESSAGES;
	if (o->json)
		printf("[");
	for (int i = 0; i < n; i++) {
		if (o->json)
			printf("%s{\"id\":%u,\"name\":\"%s\"}", i ? "," : "",
			       ids[i], sdx_voice_msg_name(ids[i]));
		else
			printf("0x%04x  %s\n", ids[i], sdx_voice_msg_name(ids[i]));
	}
	if (o->json)
		puts("]");
	return EXIT_SUCCESS;
}

/* ---- monitor --------------------------------------------------------------- */

static int cmd_monitor(const struct options *o, const char *seconds)
{
	struct sdx_monitor_opts m = {
		.qmi_dev = o->qmi_dev,
		.at_dev = { o->at_dev, "/dev/ttyUSB2" },
		.sip_if = o->sip_if,
		.qrtr = 1,
		.json = o->json,
	};
	int rc;

	if (seconds) {
		char *end;
		long v = strtol(seconds, &end, 10);

		if (!*seconds || *end || v < 0 || v > 86400) {
			fprintf(stderr, PROG ": bad number of seconds: %s\n",
				seconds);
			return EXIT_USAGE;
		}
		m.seconds = (int)v;
	}
	if (!strcmp(m.at_dev[0], m.at_dev[1]))
		m.at_dev[1] = NULL;

	rc = sdx_monitor(&m);
	if (rc) {
		fprintf(stderr, PROG ": monitor: no source could be opened\n");
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
}

/* ---- apply / daemon -------------------------------------------------------- */

/*
 * Both read the UCI config `hh500v_voice` and apply its settings through the AT
 * allow list. "apply" does it once; "daemon" stays up and re-applies when the
 * modem's voice service re-appears, which is how the settings survive a reboot.
 */
static int cmd_apply(const struct options *o)
{
	struct sdx_daemon_opts d = {
		.qmi_dev = NULL, .at_dev = o->at_dev,
		.watch_reconnect = 0, .oneshot = 1,
	};
	int rc = sdx_daemon_run(&d);

	if (rc) {
		report("apply", rc);
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
}

static int cmd_daemon(const struct options *o)
{
	struct sdx_daemon_opts d = {
		.qmi_dev = NULL, .at_dev = o->at_dev,
		.sip_if = o->sip_if,
		.watch_reconnect = 1, .oneshot = 0,
	};
	int rc = sdx_daemon_run(&d);

	if (rc) {
		report("daemon", rc);
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
}

/* ---- command line ---------------------------------------------------------- */

static int run(const struct options *o, int argc, char **argv)
{
	const char *cmd = argc ? argv[0] : "";

	if (argc == 1 && !strcmp(cmd, "status"))
		return cmd_status(o);
	if (argc == 1 && !strcmp(cmd, "services"))
		return cmd_services(o);
	if (argc == 1 && !strcmp(cmd, "messages"))
		return cmd_messages(o);
	if ((argc == 1 || argc == 2) && !strcmp(cmd, "monitor"))
		return cmd_monitor(o, argc == 2 ? argv[1] : NULL);
	if (argc == 1 && !strcmp(cmd, "apply"))
		return cmd_apply(o);
	if (argc == 1 && !strcmp(cmd, "daemon"))
		return cmd_daemon(o);
	if (argc == 1 && !strcmp(cmd, "hw"))
		return sdx_cmd_hw(o->json);
	if (argc == 1 && !strcmp(cmd, "probe"))
		return sdx_cmd_probe(o->json);
	if (argc == 1 && !strcmp(cmd, "rf"))
		return sdx_cmd_rf(o->json);
	if ((argc == 1 || argc == 2) && !strcmp(cmd, "rf-watch"))
		return sdx_cmd_rf_watch(o->json, argc == 2 ? argv[1] : NULL);
	if (argc == 1 && !strcmp(cmd, "thermal"))
		return sdx_cmd_thermal(o->json);
	if ((argc == 1 || argc == 2) && !strcmp(cmd, "pm"))
		return sdx_cmd_pm(o->json, argc == 2 ? argv[1] : NULL);
	if (argc == 1 && !strcmp(cmd, "board"))
		return sdx_cmd_board(o->json);
	if (argc == 3 && !strcmp(cmd, "at") && !strcmp(argv[1], "get"))
		return cmd_at_get(o, argv[2]);
	if (argc == 4 && !strcmp(cmd, "at") && !strcmp(argv[1], "set"))
		return cmd_at_set(o, argv[2], argv[3]);
	if (argc == 1 && !strcmp(cmd, "help")) {
		usage(stdout);
		return EXIT_SUCCESS;
	}
	usage(stderr);
	return EXIT_USAGE;
}

int main(int argc, char **argv)
{
	struct options o = {
		.qmi_dev = "/dev/wwan0qmi0",
		.at_dev = "/dev/ttyUSB1",
		.sip_if = "mhi_swip0",
	};
	char *words[8];
	int count = 0;

	/* A closed pipe must not kill us while we hold a QMI client id. */
	signal(SIGPIPE, SIG_IGN);

	for (int i = 1; i < argc; i++) {
		const char **value = NULL;

		if (!strcmp(argv[i], "--json")) {
			o.json = 1;
			continue;
		}
		if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
			usage(stdout);
			return EXIT_SUCCESS;
		}
		if (!strcmp(argv[i], "--qmi"))
			value = &o.qmi_dev;
		else if (!strcmp(argv[i], "--at"))
			value = &o.at_dev;
		else if (!strcmp(argv[i], "--sip-if"))
			value = &o.sip_if;

		if (value && i + 1 < argc) {
			*value = argv[++i];
		} else if (value || !strncmp(argv[i], "--", 2) ||
			   count == (int)(sizeof(words) / sizeof(words[0]))) {
			fprintf(stderr, PROG ": bad option or argument: %s\n",
				argv[i]);
			return EXIT_USAGE;
		} else {
			words[count++] = argv[i];
		}
	}
	return run(&o, count, words);
}
