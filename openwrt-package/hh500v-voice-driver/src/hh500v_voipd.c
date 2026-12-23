/*
 * hh500v_voipd.c - TCL LINKHUB HH500V SDX55 SLIC/SIP Bridge Daemon for OpenWrt
 *
 * Drives the Qualcomm SDX55 modem's embedded FXS SLIC & PJSIP stack over AT
 * (/dev/ttyUSB1) and pairs it with a local Asterisk PJSIP endpoint over
 * MHI IP_SW0 (mhi_swip0: router 192.168.3.1 <-> SDX55 192.168.3.50).
 *
 * Verified AT command protocol (baseband MDMVDFE1C2019):
 *   AT+ZVOICETYPE=<volte_en>,<voip_en>  -> Switch RJ11 SLIC to VoIP (0,1)
 *   AT+ZCIDMODE=<mode>                  -> Caller ID mode (0=FSK, 1=DTMF)
 *   AT+ZSIPSRV=<proxy>,<domain>,<port>,<ob>,<ob_port>,<trans>
 *   AT+ZSIPACC=<op>,<user>,<pwd>        -> op: 0=del, 1=add, 2=modify
 *   AT+ZSIPRULE=<prefix>,<suffix>       -> Dialing rule
 *   AT+ZSIPACC?                         -> Query SIP registration status (0/1)
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

static volatile sig_atomic_t g_running = 1;

static void handle_sig(int sig) {
    (void)sig;
    g_running = 0;
}

static int open_at_port(const char *dev) {
    int fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        fprintf(stderr, "[hh500v_voipd] open(%s) failed: %s\n", dev, strerror(errno));
        return -1;
    }

    struct termios tio;
    if (tcgetattr(fd, &tio) == 0) {
        cfmakeraw(&tio);
        cfsetispeed(&tio, B115200);
        cfsetospeed(&tio, B115200);
        tio.c_cflag |= (CLOCAL | CREAD);
        tio.c_cflag &= ~CRTSCTS;
        tcsetattr(fd, TCSANOW, &tio);

        int mctl = TIOCM_DTR | TIOCM_RTS;
        ioctl(fd, TIOCMBIS, &mctl);
        tcflush(fd, TCIOFLUSH);
    }
    return fd;
}

static int send_at_cmd(int fd, const char *cmd, char *resp, size_t resp_sz, int timeout_ms) {
    char tx[512];
    int n = snprintf(tx, sizeof(tx), "%s\r", cmd);
    if (n <= 0 || n >= (int)sizeof(tx)) return -1;

    fprintf(stdout, "[AT TX] %s\n", cmd);
    fflush(stdout);

    ssize_t wr = write(fd, tx, (size_t)n);
    if (wr != n) {
        fprintf(stderr, "[AT ERR] write failed: %s\n", strerror(errno));
        return -1;
    }

    size_t pos = 0;
    if (resp && resp_sz > 0) resp[0] = '\0';

    int elapsed = 0;
    while (elapsed < timeout_ms) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, 100);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (pr == 0) {
            elapsed += 100;
            continue;
        }
        if (pfd.revents & POLLIN) {
            char tmp[256];
            ssize_t rd = read(fd, tmp, sizeof(tmp) - 1);
            if (rd > 0) {
                tmp[rd] = '\0';
                if (resp && pos + (size_t)rd < resp_sz - 1) {
                    memcpy(resp + pos, tmp, (size_t)rd);
                    pos += (size_t)rd;
                    resp[pos] = '\0';
                }
                if (resp && (strstr(resp, "\nOK") || strstr(resp, "\rOK") ||
                             strstr(resp, "ERROR"))) {
                    break;
                }
            }
        }
    }

    if (resp && pos > 0) {
        fprintf(stdout, "[AT RX] %s\n", resp);
    } else {
        fprintf(stdout, "[AT RX] <no response / timeout>\n");
    }
    fflush(stdout);
    return (pos > 0) ? 0 : -1;
}

static void usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s -d <at_dev> [options]\n"
        "  -d <dev>      AT port (default: /dev/ttyUSB1)\n"
        "  -p <proxy>    SIP proxy IP on mhi_swip0 (default: 192.168.3.1)\n"
        "  -r <domain>   SIP domain (default: 192.168.3.1)\n"
        "  -P <port>     SIP port (default: 5060)\n"
        "  -o <outbound> Outbound proxy IP (default: 192.168.3.1)\n"
        "  -O <ob_port>  Outbound proxy port (default: 5060)\n"
        "  -u <user>     Local FXS SIP username (default: hh500v_fxs)\n"
        "  -w <pass>     Local FXS SIP password (default: hh500v_fxs_local)\n"
        "  -c <cid>      Caller ID mode (0=FSK, 1=DTMF; default: 0)\n"
        "  -q            Query/probe mode only (do not modify modem config)\n",
        prog);
}

int main(int argc, char **argv) {
    const char *at_dev = "/dev/ttyUSB1";
    const char *proxy = "192.168.3.1";
    const char *domain = "192.168.3.1";
    const char *port = "5060";
    const char *outbound = "192.168.3.1";
    const char *ob_port = "5060";
    const char *user = "hh500v_fxs";
    const char *pass = "hh500v_fxs_local";
    int cid_mode = 0;
    int query_only = 0;

    int opt;
    while ((opt = getopt(argc, argv, "d:p:r:P:o:O:u:w:c:qh")) != -1) {
        switch (opt) {
            case 'd': at_dev = optarg; break;
            case 'p': proxy = optarg; break;
            case 'r': domain = optarg; break;
            case 'P': port = optarg; break;
            case 'o': outbound = optarg; break;
            case 'O': ob_port = optarg; break;
            case 'u': user = optarg; break;
            case 'w': pass = optarg; break;
            case 'c': cid_mode = atoi(optarg); break;
            case 'q': query_only = 1; break;
            default: usage(argv[0]); return 1;
        }
    }

    signal(SIGINT, handle_sig);
    signal(SIGTERM, handle_sig);

    int fd = open_at_port(at_dev);
    if (fd < 0) return 1;

    char buf[2048];
    send_at_cmd(fd, "ATI", buf, sizeof(buf), 1500);
    send_at_cmd(fd, "AT+ZVOICETYPE?", buf, sizeof(buf), 1500);
    send_at_cmd(fd, "AT+ZSIPSRV?", buf, sizeof(buf), 1500);
    send_at_cmd(fd, "AT+ZSIPACC?", buf, sizeof(buf), 1500);

    if (query_only) {
        close(fd);
        return 0;
    }

    char cmd[512];
    snprintf(cmd, sizeof(cmd), "AT+ZCIDMODE=%d", cid_mode);
    send_at_cmd(fd, cmd, buf, sizeof(buf), 1500);

    snprintf(cmd, sizeof(cmd), "AT+ZSIPSRV=%s,%s,%s,%s,%s,0",
             proxy, domain, port, outbound, ob_port);
    send_at_cmd(fd, cmd, buf, sizeof(buf), 2000);

    snprintf(cmd, sizeof(cmd), "AT+ZSIPACC=2,%s,%s", user, pass);
    send_at_cmd(fd, cmd, buf, sizeof(buf), 2000);

    snprintf(cmd, sizeof(cmd), "AT+ZVOICETYPE=0,1");
    send_at_cmd(fd, cmd, buf, sizeof(buf), 2000);

    while (g_running) {
        send_at_cmd(fd, "AT+ZSIPACC?", buf, sizeof(buf), 1500);
        for (int s = 0; s < 30 && g_running; s++) sleep(1);
    }

    close(fd);
    return 0;
}