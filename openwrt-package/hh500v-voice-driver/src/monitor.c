/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * monitor.c - one time line of everything the modem reports
 *
 * One poll() loop over QMI indications, QRTR service changes, unsolicited AT
 * lines and the modem's SIP traffic. It answers one question: what, if
 * anything, happens when the handset is lifted. So a source that is missing or
 * dies is always said out loud; silence must mean "the modem said nothing".
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <endian.h>
#include <errno.h>
#include <linux/qrtr.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "sdx.h"

/* Defined in sdx_sip_proto.c, where the PC tests can reach it. */
void sdx_hex_masked(const uint8_t *in, size_t len, char *out, size_t out_sz);
/* Shared with main.c. */
void sdx_json_string(FILE *f, const char *s);

#define MAX_SERVICES	256
#define LOOKUP_MS	1000
/* How late a signal or the time limit can be noticed. */
#define TICK_MS		200

enum { S_QMI, S_QRTR, S_AT1, S_AT2, S_SIP, S_COUNT };

static const char *const labels[S_COUNT] = { "QMI", "QRTR", "AT1", "AT2", "SIP" };

struct monitor {
	int json;
	int64_t start_ms;
	struct sdx_qmi *qmi;
	struct sdx_at *at[2];
	struct pollfd pfd[S_COUNT];	/* fd -1 = not watched */
	const char *state[S_COUNT];	/* NULL = never wanted */
	unsigned long events[S_COUNT];
	int current_at;			/* port being read, for the AT callback */

	/* Services that existed before we started watching. */
	struct sdx_service known[MAX_SERVICES];
	int known_count;
	unsigned long initial;
};

static volatile sig_atomic_t stop_requested;

static void request_stop(int sig)
{
	(void)sig;
	stop_requested = 1;
}

static int64_t clock_ms(clockid_t id)
{
	struct timespec ts;

	clock_gettime(id, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* OpenWrt keeps the time zone in /etc/TZ, which a static binary does not read. */
static void load_timezone(void)
{
	char tz[64];
	FILE *f;

	if (getenv("TZ"))
		return;
	f = fopen("/etc/TZ", "r");
	if (!f)
		return;
	if (fgets(tz, sizeof(tz), f)) {
		tz[strcspn(tz, "\n")] = '\0';
		setenv("TZ", tz, 1);
		tzset();
	}
	fclose(f);
}

/* Bytes outside printable ASCII are escaped, so the output is always valid. */
void sdx_json_string(FILE *f, const char *s)
{
	fputc('"', f);
	for (; *s; s++) {
		unsigned char c = (unsigned char)*s;

		if (c == '"' || c == '\\')
			fprintf(f, "\\%c", c);
		else if (c < 0x20 || c >= 0x7f)
			fprintf(f, "\\u%04x", c);
		else
			fputc(c, f);
	}
	fputc('"', f);
}

/* Starts a line: time of day, seconds since start, source. */
static void line_start(const struct monitor *m, int64_t ts_ms, const char *source)
{
	time_t sec = (time_t)(ts_ms / 1000);
	struct tm tm;
	char clock[16];
	double since = (double)(ts_ms - m->start_ms) / 1000.0;

	localtime_r(&sec, &tm);
	strftime(clock, sizeof(clock), "%H:%M:%S", &tm);
	if (m->json)
		printf("{\"time\":\"%s.%03d\",\"elapsed\":%.3f,\"source\":\"%s\"",
		       clock, (int)(ts_ms % 1000), since, source);
	else
		printf("%s.%03d %+9.3f %-7s", clock, (int)(ts_ms % 1000), since,
		       source);
}

static void line_end(const struct monitor *m)
{
	puts(m->json ? "}" : "");
	fflush(stdout);
}

/* A line about the monitor itself. */
static void note(const struct monitor *m, const char *text)
{
	line_start(m, clock_ms(CLOCK_REALTIME), "monitor");
	if (m->json) {
		printf(",\"note\":");
		sdx_json_string(stdout, text);
	} else {
		printf(" %s", text);
	}
	line_end(m);
}

static void source_note(const struct monitor *m, int s, const char *what, int err)
{
	char text[200];

	snprintf(text, sizeof(text), "%s %s%s%s", labels[s], what,
		 err ? ": " : "", err ? strerror(-err) : "");
	note(m, text);
}

/* ---- one callback per kind of event ------------------------------------- */

static void print_tlv(const struct monitor *m, int first, uint8_t type,
		      const uint8_t *val, size_t len)
{
	static char hex[3 * QMI_MAX_MSG + 1];

	sdx_hex_masked(val, len, hex, sizeof(hex));
	if (m->json)
		printf("%s{\"type\":%u,\"len\":%zu,\"hex\":\"%s\"}",
		       first ? "" : ",", type, len, hex);
	else
		printf(" | 0x%02x len %zu: %s", type, len, hex);
}

static void on_qmi(const struct sdx_event *ev, void *user)
{
	struct monitor *m = user;
	const char *name = sdx_voice_msg_name(ev->msg_id);
	size_t pos = 0;
	int first = 1;

	m->events[S_QMI]++;
	line_start(m, ev->ts_ms, labels[S_QMI]);
	if (m->json)
		printf(",\"id\":%u,\"name\":\"%s\",\"tlv\":[", ev->msg_id, name);
	else
		printf(" 0x%04x %s", ev->msg_id, name);

	while (ev->len - pos >= 3) {
		const uint8_t *p = ev->data + pos;
		size_t len = (size_t)(p[1] | (p[2] << 8));

		if (len > ev->len - pos - 3)
			break;
		print_tlv(m, first, p[0], p + 3, len);
		first = 0;
		pos += 3 + len;
	}
	if (m->json)
		printf("]");
	/* Damaged data is still evidence: say that it was there. */
	if (pos < ev->len)
		printf(m->json ? ",\"malformed_bytes\":%zu"
			       : " | malformed, %zu bytes left", ev->len - pos);
	line_end(m);
}

/* Forgets a service from the starting list. 1 if it was on it. */
static int take_known(struct monitor *m, uint32_t service, uint32_t node,
		      uint32_t port)
{
	for (int i = 0; i < m->known_count; i++) {
		struct sdx_service *k = &m->known[i];

		if (k->service == service && k->node == node && k->port == port) {
			*k = m->known[--m->known_count];
			return 1;
		}
	}
	return 0;
}

static void on_qrtr(const struct sdx_event *ev, void *user)
{
	struct monitor *m = user;
	struct qrtr_ctrl_pkt pkt;
	uint32_t service, node, port;
	const char *what = "removed";

	if (ev->len < sizeof(pkt))
		return;
	memcpy(&pkt, ev->data, sizeof(pkt));
	service = le32toh(pkt.server.service);
	node = le32toh(pkt.server.node);
	port = le32toh(pkt.server.port);

	/*
	 * A new watch first repeats every existing service. Those are not
	 * changes, so they are labelled and counted apart.
	 */
	if (ev->msg_id == QRTR_TYPE_NEW_SERVER) {
		what = take_known(m, service, node, port) ? "initial" : "added";
	} else {
		take_known(m, service, node, port);
	}
	if (!strcmp(what, "initial"))
		m->initial++;
	else
		m->events[S_QRTR]++;

	line_start(m, ev->ts_ms, labels[S_QRTR]);
	if (m->json)
		printf(",\"id\":%u,\"name\":\"%s\",\"service\":%u,"
		       "\"service_name\":\"%s\",\"node\":%u,\"port\":%u",
		       ev->msg_id, what, service, sdx_service_name(service),
		       node, port);
	else
		printf(" 0x%04x %s | service %u %s, node %u port %u", ev->msg_id,
		       what, service, sdx_service_name(service), node, port);
	line_end(m);
}

/* AT and SIP events are one line of text each. */
static void print_text(struct monitor *m, int s, const struct sdx_event *ev,
		       const char *name)
{
	char masked[512];

	m->events[s]++;
	sdx_mask((const char *)ev->data, masked, sizeof(masked));
	line_start(m, ev->ts_ms, labels[s]);
	if (m->json) {
		printf(",\"name\":\"%s\",\"text\":", name);
		sdx_json_string(stdout, masked);
	} else {
		/* Control characters could rewrite the terminal. */
		for (char *p = masked; *p; p++)
			if ((unsigned char)*p < 0x20 || (unsigned char)*p >= 0x7f)
				*p = '.';
		printf(" %s | %s", name, masked);
	}
	line_end(m);
}

static void on_at(const struct sdx_event *ev, void *user)
{
	struct monitor *m = user;

	print_text(m, m->current_at, ev, "line");
}

static void on_sip(const struct sdx_event *ev, void *user)
{
	print_text(user, S_SIP, ev, "message");
}

/* ---- sources ------------------------------------------------------------ */

/* "from" says which device or interface the label stands for. */
static void watch(struct monitor *m, int s, int fd, const char *from)
{
	char text[200];

	m->pfd[s] = (struct pollfd){ .fd = fd, .events = POLLIN };
	m->state[s] = "watched";
	snprintf(text, sizeof(text), "%s open (%s)", labels[s], from);
	note(m, text);
}

static void unavailable(struct monitor *m, int s, int err)
{
	m->state[s] = "not opened";
	source_note(m, s, "cannot be opened, skipped", err);
}

static void open_qmi(struct monitor *m, const char *dev)
{
	int ret = sdx_qmi_open(&m->qmi, dev);

	if (!ret) {
		sdx_qmi_set_callback(m->qmi, on_qmi, m);
		ret = sdx_qmi_attach(m->qmi, QMI_SVC_VOICE);
		if (ret) {
			sdx_qmi_close(m->qmi);
			m->qmi = NULL;
		}
	}
	if (ret) {
		unavailable(m, S_QMI, ret);
		return;
	}
	watch(m, S_QMI, sdx_qmi_fd(m->qmi), dev);
	ret = sdx_voice_register(m->qmi);
	if (ret)
		source_note(m, S_QMI, "registration for indications failed", ret);
}

static void open_qrtr(struct monitor *m)
{
	int fd;

	/* Listed before watching, so anything newer than the list is "added". */
	m->known_count = sdx_qrtr_lookup(m->known, MAX_SERVICES, LOOKUP_MS);
	if (m->known_count < 0) {
		source_note(m, S_QRTR, "starting list failed, all show as added",
			    m->known_count);
		m->known_count = 0;
	}
	/* The lookup returns the total, which may be more than it stored. */
	if (m->known_count > MAX_SERVICES)
		m->known_count = MAX_SERVICES;
	fd = sdx_qrtr_watch_open();
	if (fd < 0)
		unavailable(m, S_QRTR, fd);
	else
		watch(m, S_QRTR, fd, "name service");
}

static void open_sources(struct monitor *m, const struct sdx_monitor_opts *o)
{
	for (int s = 0; s < S_COUNT; s++)
		m->pfd[s].fd = -1;

	if (o->qmi_dev)
		open_qmi(m, o->qmi_dev);
	if (o->qrtr)
		open_qrtr(m);
	for (int i = 0; i < 2; i++) {
		int ret;

		if (!o->at_dev[i])
			continue;
		ret = sdx_at_open(&m->at[i], o->at_dev[i]);
		if (ret)
			unavailable(m, S_AT1 + i, ret);
		else
			watch(m, S_AT1 + i, sdx_at_fd(m->at[i]),
			      o->at_dev[i]);
	}
	if (o->sip_if) {
		int fd = sdx_sip_open(o->sip_if);

		if (fd < 0)
			unavailable(m, S_SIP, fd);
		else
			watch(m, S_SIP, fd, o->sip_if);
	}
}

static int read_source(struct monitor *m, int s)
{
	switch (s) {
	case S_QMI:
		return sdx_qmi_on_readable(m->qmi);
	case S_QRTR:
		return sdx_qrtr_watch_readable(m->pfd[s].fd, on_qrtr, m);
	case S_SIP:
		return sdx_sip_on_readable(m->pfd[s].fd, on_sip, m);
	default:
		m->current_at = s;
		return sdx_at_on_readable(m->at[s - S_AT1], on_at, m);
	}
}

/* Safe to call for a source that is not open. */
static void close_source(struct monitor *m, int s)
{
	if (s == S_QMI) {
		sdx_qmi_close(m->qmi);	/* gives the client id back */
		m->qmi = NULL;
	} else if (s == S_AT1 || s == S_AT2) {
		sdx_at_close(m->at[s - S_AT1]);
		m->at[s - S_AT1] = NULL;
	} else if (m->pfd[s].fd >= 0) {
		close(m->pfd[s].fd);
	}
	m->pfd[s].fd = -1;
}

static int watched(const struct monitor *m)
{
	int n = 0;

	for (int s = 0; s < S_COUNT; s++)
		n += m->pfd[s].fd >= 0;
	return n;
}

static void run_loop(struct monitor *m, int seconds)
{
	int64_t end = clock_ms(CLOCK_MONOTONIC) + (int64_t)seconds * 1000;

	while (!stop_requested && !ferror(stdout) && watched(m)) {
		int timeout = TICK_MS;

		if (seconds) {
			int64_t left = end - clock_ms(CLOCK_MONOTONIC);

			if (left <= 0)
				break;
			if (left < timeout)
				timeout = (int)left;
		}
		if (poll(m->pfd, S_COUNT, timeout) < 0) {
			if (errno == EINTR)
				continue;
			note(m, "poll failed, stopping");
			break;
		}
		for (int s = 0; s < S_COUNT; s++) {
			short revents = m->pfd[s].revents;
			int ret;

			if (m->pfd[s].fd < 0 || !revents)
				continue;
			ret = read_source(m, s);
			/* A hung up descriptor stays ready: drop it, or we spin. */
			if (ret < 0 || (revents & (POLLERR | POLLHUP | POLLNVAL))) {
				source_note(m, s, "failed, dropped",
					    ret < 0 ? ret : -EIO);
				m->state[s] = "dropped after an error";
				close_source(m, s);
			}
		}
	}
}

static void summary(const struct monitor *m)
{
	line_start(m, clock_ms(CLOCK_REALTIME), "monitor");
	printf(m->json ? ",\"summary\":{" : " events per source:");
	for (int s = 0, first = 1; s < S_COUNT; s++) {
		if (!m->state[s])
			continue;
		if (m->json)
			printf("%s\"%s\":{\"events\":%lu,\"state\":\"%s\"}",
			       first ? "" : ",", labels[s], m->events[s],
			       m->state[s]);
		else
			printf("%s %s %lu (%s)", first ? "" : ",", labels[s],
			       m->events[s], m->state[s]);
		first = 0;
	}
	if (m->json)
		printf("},\"qrtr_initial\":%lu", m->initial);
	else
		printf("; QRTR initial listing %lu", m->initial);
	line_end(m);
}

int sdx_monitor(const struct sdx_monitor_opts *o)
{
	static struct monitor m;
	struct sigaction sa = { .sa_handler = request_stop, .sa_flags = SA_RESTART };
	int opened;

	memset(&m, 0, sizeof(m));
	m.json = o->json;
	stop_requested = 0;
	/* Dying on a signal would leak the QMI client id inside the modem. */
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	load_timezone();
	m.start_ms = clock_ms(CLOCK_REALTIME);
	open_sources(&m, o);
	opened = watched(&m);
	if (opened) {
		note(&m, "ready, watching");
		run_loop(&m, o->seconds);
	}
	for (int s = 0; s < S_COUNT; s++)
		close_source(&m, s);
	summary(&m);
	return opened ? 0 : -ENODEV;
}
