# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""The network programs' pure parts on the host, each built with gcc under ASan and UBSan, then optimized (-O2), for wifi's,
netup's, ping's and the stub resolver's messages, and tinynet's output line and parsers. The programs' system calls
are the board's; their runs are the board's tests."""
from pathlib import Path
import subprocess
import tempfile
import shutil
import unittest

HERE = Path(__file__).resolve().parents[1]


def run_c(case, source, extra=()):
    """source built twice and run: its exit status 0, or the failure's output"""
    with tempfile.TemporaryDirectory() as d:
        src, exe = Path(d) / "t.c", Path(d) / "t"
        src.write_text(source)
        for flags in (["-O1", "-g", "-fsanitize=address,undefined"], ["-O2"]):
            subprocess.run(["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", *flags, "-I", str(HERE), str(src),
                            *[str(HERE / e) for e in extra], "-o", str(exe)], check=True)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            case.assertEqual(run.returncode, 0, run.stdout)


class WifiMessages(unittest.TestCase):
    """The `wifi` tool's messages: its credentials file's rules, JOIN's bytes, and a REPLY read back (wifi_msg.h)"""

    C = r"""
#include <stdio.h>
#include <string.h>
#include "wifi_msg.h"
#define T(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)
static int creds(const char *t, struct wifi_creds *c) { return wifi_creds_parse(t, strlen(t), c); }
int main(void) {
  int bad = 0; struct wifi_creds c; uint8_t b[128]; size_t n; struct wifi_reply r; char s[18];
  T(creds("lab1\npassword\n", &c) == 0 && c.ssid_len == 4 && !memcmp(c.ssid, "lab1", 4));
  T(c.psk_len == 8 && !memcmp(c.psk, "password", 8) && c.auth_min == WIFI_AUTH_WPA2);   /* wpa2 by default */
  T(creds("lab1\r\npassword\r\nwpa3\r\n", &c) == 0 && c.psk_len == 8 && c.auth_min == WIFI_AUTH_WPA3);
  T(creds("open\n\nany\n", &c) == 0 && c.psk_len == 0 && c.auth_min == WIFI_AUTH_ANY);   /* an open network */
  T(creds("lab1\npassword", &c) == 0);                                                  /* no final newline */
  T(creds("lab1\nshort7!\n", &c) == -1);                                                /* 7 is no passphrase */
  T(creds("lab1\npassword\nwep\n", &c) == -1);                                          /* no such floor */
  T(creds("lab1\npassword\nwpa2\nmore\n", &c) == -1);                                   /* nothing after */
  T(creds("lab1\n", &c) == -1 && creds("\npassword\n", &c) == -1);                     /* both lines needed */
  { char t[48]; memset(t, 's', 33); strcpy(t + 33, "\npassword\n"); T(creds(t, &c) == -1); }   /* 33 is too long */
  creds("lab1\npassword\nwpa3\n", &c);
  n = wifi_cmd_join(b, sizeof b, 9, &c);
  T(n == 17 && b[0] == WIFI_OP_JOIN && b[1] == 9 && b[2] == 4 && !memcmp(b + 3, "lab1", 4));
  T(b[7] == 8 && !memcmp(b + 8, "password", 8) && b[16] == WIFI_AUTH_WPA3);
  T(wifi_cmd_join(b, 16, 9, &c) == 0);                                                  /* does not fit */
  T(wifi_cmd_simple(b, WIFI_OP_STATUS, 3) == 2 && b[0] == 4 && b[1] == 3);
  { uint8_t p[] = { 4, 3, 0xfe, 0xff, 2, 0xc4 };
    T(wifi_reply_parse(p, sizeof p, &r) == 0 && r.op == 4 && r.tag == 3 && r.status == -2 && r.n == 2 && r.fields[1] == 0xc4);
    T(wifi_reply_parse(p, 3, &r) == -1); }
  { uint8_t m[6] = { 0x02, 0x11, 0xa2, 0x33, 0x44, 0xff }; char w[18];
    snprintf(w, sizeof w, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
    wifi_bssid(s, m); T(!strcmp(s, w)); }
  T(!strcmp(wifi_reason_why(201), "no-ap") && !strcmp(wifi_reason_why(211), "security"));   /* none, or below the floor */
  T(!strcmp(wifi_reason_why(15), "key") && !strcmp(wifi_reason_why(204), "key"));          /* WPA2's handshake timeouts */
  T(!strcmp(wifi_reason_why(202), "key") && !strcmp(wifi_reason_why(200), "lost"));        /* SAE refused; beacons gone */
  T(!strcmp(wifi_reason_why(8), "left") && !strcmp(wifi_reason_why(47), "dropped"));
  T(!strcmp(wifi_reason_why(0), "none") && !strcmp(wifi_reason_why(65535), "other"));    /* no loss yet; unknown */
  printf("wifi_msg: %s\n", bad ? "FAIL" : "PASS");
  return bad != 0;
}
"""

    def test_wifi_messages(self):
        run_c(self, self.C)


class NetupMessages(unittest.TestCase):
    """netup's messages: DHCP's DISCOVER and REQUEST, an answer's fields, SNTP's request and time, the resolver file
    (netup_msg.h)"""

    C = r"""
#include <stdio.h>
#include <string.h>
#include "netup_msg.h"
#define T(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)
static uint32_t ip(int a, int b, int c, int d) { uint8_t x[4] = { (uint8_t)a, (uint8_t)b, (uint8_t)c, (uint8_t)d }; uint32_t v; memcpy(&v, x, 4); return v; }
int main(void) {
  int bad = 0; uint8_t m[600]; uint8_t mac[6] = { 2, 0x11, 0x22, 0x33, 0x44, 0x55 }; size_t n; struct dhcp_lease l;
  char s[16], r[128]; uint32_t sec, usec; uint8_t q[48];
  n = dhcp_build(m, sizeof m, DHCP_DISCOVER, 0x01020304u, mac, 0, 0);
  T(n == DHCP_MIN && m[0] == 1 && m[1] == 1 && m[2] == 6 && m[4] == 1 && m[7] == 4 && m[10] == 0x80);
  T(!memcmp(m + 28, mac, 6) && m[236] == 0x63 && m[239] == 0x63 && m[240] == 53 && m[242] == DHCP_DISCOVER);
  n = dhcp_build(m, sizeof m, DHCP_REQUEST, 7, mac, ip(192, 0, 2, 50), ip(192, 0, 2, 1));
  T(m[242] == DHCP_REQUEST && m[243] == 50 && m[244] == 4 && m[245] == 192 && m[248] == 50 && m[249] == 54 && m[254] == 1);
  T(dhcp_build(m, 100, DHCP_DISCOVER, 7, mac, 0, 0) == 0);
  /* an ACK: yiaddr, server, mask, router, two DNS servers, an NTP server, the lease */
  memset(m, 0, sizeof m); m[0] = 2; m[7] = 7; m[16] = 192; m[17] = 0; m[18] = 2; m[19] = 50;
  netup_put32(m + 236, DHCP_MAGIC);
  { uint8_t o[] = { 53, 1, DHCP_ACK, 54, 4, 192, 0, 2, 1, 1, 4, 255, 255, 255, 0, 3, 4, 192, 0, 2, 1,
                    6, 8, 192, 0, 2, 1, 198, 51, 100, 8, 0, 42, 4, 192, 0, 2, 2, 51, 4, 0, 0, 0x0e, 0x10, 255 };
    memcpy(m + 240, o, sizeof o); n = 240 + sizeof o; }
  T(dhcp_parse(m, n, 7, &l) == 0 && l.type == DHCP_ACK && l.yiaddr == ip(192, 0, 2, 50) && l.server == ip(192, 0, 2, 1));
  T(l.mask == ip(255, 255, 255, 0) && l.router == ip(192, 0, 2, 1) && l.lease_s == 3600);
  T(l.ndns == 2 && l.dns[1] == ip(198, 51, 100, 8) && l.nntp == 1 && l.ntp[0] == ip(192, 0, 2, 2));
  T(dhcp_parse(m, n, 8, &l) == -1);                         /* another transaction */
  m[0] = 1; T(dhcp_parse(m, n, 7, &l) == -1); m[0] = 2;      /* a request, not a reply */
  m[240 + 1] = 200; T(dhcp_parse(m, n, 7, &l) == -1);        /* an option running past the end */
  netup_ip(s, ip(192, 0, 2, 50)); T(!strcmp(s, "192.0.2.50"));
  netup_ip(s, ip(203, 0, 113, 9)); T(!strcmp(s, "203.0.113.9"));
  m[241] = 1; dhcp_parse(m, n, 7, &l);
  T(resolv_text(r, sizeof r, &l) == 45 && !strcmp(r, "nameserver 192.0.2.1\nnameserver 198.51.100.8\n"));
  { uint8_t nonce[8] = { 9, 8, 7, 6, 5, 4, 3, 2 };
  sntp_build(q, nonce); T(q[0] == 0x23 && !memcmp(q + 40, nonce, 8));
  /* an answer: mode 4, stratum 2, transmit time 2026-10-20 00:00:00 UTC (Unix 1792454400) and a half second */
  memset(q, 0, 48); q[0] = 0x24; q[1] = 2; netup_put32(q + 40, 1792454400u + NTP_UNIX_DELTA); netup_put32(q + 44, 0x80000000u);
  memcpy(q + 24, nonce, 8);
  T(sntp_parse(q, 48, nonce, &sec, &usec) == 0 && sec == 1792454400u && usec == 500000);
  q[24] ^= 1; T(sntp_parse(q, 48, nonce, &sec, &usec) == -1); q[24] ^= 1;   /* another request's originate timestamp */
  q[1] = 0; T(sntp_parse(q, 48, nonce, &sec, &usec) == -1);         /* a kiss-of-death */
  q[1] = 2; q[0] = 0x23; T(sntp_parse(q, 48, nonce, &sec, &usec) == -1);   /* a client's packet */
  }
  /* renewal: a bound client's REQUEST carries its address in ciaddr, no flag, no requested address or server */
  n = dhcp_build_renew(m, sizeof m, 9, mac, ip(192, 0, 2, 50));
  T(n == DHCP_MIN && m[10] == 0 && m[12] == 192 && m[15] == 50 && m[242] == DHCP_REQUEST && m[243] == 55);
  T(dhcp_build_renew(m, 100, 9, mac, ip(192, 0, 2, 50)) == 0);
  { uint32_t t1, t2; struct dhcp_lease d; memset(&d, 0, sizeof d);
    d.lease_s = 3600; dhcp_times(&d, &t1, &t2); T(t1 == 1800 && t2 == 3150);                 /* RFC 2131's 1/2, 7/8 */
    d.t1_s = 1000; d.t2_s = 3000; dhcp_times(&d, &t1, &t2); T(t1 == 1000 && t2 == 3000);      /* the server's */
    d.t1_s = 3000; d.t2_s = 1000; dhcp_times(&d, &t1, &t2); T(t1 == 3000 && t2 == 3150);      /* out of order */
    d.t1_s = 4000; d.t2_s = 0; dhcp_times(&d, &t1, &t2); T(t1 == 1800 && t2 == 3150);         /* past the lease */
    d.lease_s = NETUP_LEASE_FOREVER; dhcp_times(&d, &t1, &t2); T(t1 == NETUP_LEASE_FOREVER && t2 == t1);
    d.lease_s = 0xfffffffeu; d.t1_s = d.t2_s = 0; dhcp_times(&d, &t1, &t2); T(t1 == 0x7fffffffu && t2 > t1); }
  T(dhcp_retry_ms(0, 600000) == 300000 && dhcp_retry_ms(0, 100000) == 100000 && dhcp_retry_ms(5, 5) == 0);
  T(dhcp_retry_ms(9, 5) == 0);
  /* options 58 and 59 read from an ACK */
  memset(m, 0, sizeof m); m[0] = 2; m[7] = 7; netup_put32(m + 236, DHCP_MAGIC);
  { uint8_t o[] = { 53, 1, DHCP_ACK, 51, 4, 0, 0, 0x0e, 0x10, 58, 4, 0, 0, 0x03, 0xe8, 59, 4, 0, 0, 0x0b, 0xb8, 255 };
    memcpy(m + 240, o, sizeof o); n = 240 + sizeof o; }
  T(dhcp_parse(m, n, 7, &l) == 0 && l.lease_s == 3600 && l.t1_s == 1000 && l.t2_s == 3000);
  printf("netup_msg: %s\n", bad ? "FAIL" : "PASS");
  return bad != 0;
}
"""

    def test_netup_messages(self):
        run_c(self, self.C)


class PingMessages(unittest.TestCase):
    """ping's messages: the Internet checksum, an echo request, a reply read back through its IPv4 header"""

    C = r"""
#include <stdio.h>
#include <string.h>
#include "ping_msg.h"
#define T(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)
int main(void) {
  int bad = 0; uint8_t q[64], r[128]; size_t n;
  /* RFC 1071's example: 0001 f203 f4f5 f6f7 sums to ddf2, so the checksum is 220d */
  { uint8_t x[8] = { 0x00, 0x01, 0xf2, 0x03, 0xf4, 0xf5, 0xf6, 0xf7 }; T(ping_sum(x, 8) == 0x220d); }
  n = ping_build(q, 0x1234, 7, 32);
  T(n == 40 && q[0] == 8 && q[4] == 0x12 && q[5] == 0x34 && q[7] == 7 && ping_sum(q, n) == 0);
  /* the reply as a raw socket gives it: a 20-byte IPv4 header, then type 0 with the same id, seq and payload */
  memset(r, 0, sizeof r); r[0] = 0x45; memcpy(r + 20, q, n); r[20] = 0; r[22] = r[23] = 0;
  { uint16_t s = ping_sum(r + 20, n); r[22] = (uint8_t)(s >> 8); r[23] = (uint8_t)s; }
  T(ping_reply(r, 20 + n, 0x1234) == 7);
  T(ping_reply(r, 20 + n, 0x1235) == -1);                    /* someone else's */
  r[30] ^= 1; T(ping_reply(r, 20 + n, 0x1234) == -1); r[30] ^= 1;   /* a damaged reply */
  r[20] = 8; T(ping_reply(r, 20 + n, 0x1234) == -1); r[20] = 0;     /* our own request, looped */
  T(ping_reply(r, 10, 0x1234) == -1);
  printf("ping_msg: %s\n", bad ? "FAIL" : "PASS");
  return bad != 0;
}
"""

    def test_ping_messages(self):
        run_c(self, self.C)

class DnsMessages(unittest.TestCase):
    """The stub resolver's messages (dns_msg.h): the question, an answer's first address through a CNAME and
    compressed names, the refusals, and the resolver file's first server"""

    C = r"""
#include <stdio.h>
#include <string.h>
#include "dns_msg.h"
#define T(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)
int main(void) {
  int bad = 0; uint8_t q[300]; uint32_t a = 0; size_t n; char big[300];
  uint8_t dq[300]; size_t dqn = dns_query(dq, sizeof dq, 0x1234, "www.example.org");
  static const uint8_t want[] = { 0x12, 0x34, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 3, 'o', 'n', 'e', 3, 'o', 'n', 'e',
                                  3, 'o', 'n', 'e', 3, 'o', 'n', 'e', 0, 0, 1, 0, 1 };
  n = dns_query(q, sizeof q, 0x1234, "one.one.one.one");
  T(n == sizeof want && !memcmp(q, want, n));
  T(dns_query(q, sizeof q, 0x1234, "one.one.one.one.") == sizeof want && !memcmp(q, want, sizeof want));
  T(dns_query(q, sizeof q, 1, "") == 0 && dns_query(q, sizeof q, 1, "a..b") == 0 && dns_query(q, sizeof q, 1, ".a") == 0);
  memset(big, 'a', 64); big[64] = 0; T(dns_query(q, sizeof q, 1, big) == 0);           /* a label of 64 */
  big[63] = 0; T(dns_query(q, sizeof q, 1, big) == 12 + 1 + 63 + 1 + 4);               /* of 63 */
  memset(big, 'a', 254); big[254] = 0; for (int i = 63; i < 254; i += 64) big[i] = '.';
  T(dns_query(q, sizeof q, 1, big) == 0);                                              /* 254 is too long */
  T(dns_query(q, 20, 1, "example.org") == 0);                                          /* does not fit */
  /* an answer: the question, then a CNAME and the address, each name a pointer back to the question's */
  { uint8_t r[] = { 0x12, 0x34, 0x81, 0x80, 0, 1, 0, 2, 0, 0, 0, 0,
                    3, 'w', 'w', 'w', 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 3, 'o', 'r', 'g', 0, 0, 1, 0, 1,
                    0xc0, 12, 0, 5, 0, 1, 0, 0, 0, 60, 0, 2, 0xc0, 16,
                    0xc0, 16, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 0, 2, 7 };
    uint8_t ip[4] = { 192, 0, 2, 7 }; uint32_t want_a; memcpy(&want_a, ip, 4);
    T(dns_answer(r, sizeof r, 0x1234, dq, dqn, &a) == 0 && a == want_a);
    T(dns_answer(r, sizeof r, 0x1235, dq, dqn, &a) == -1);                                      /* another question's */
    T(dns_answer(r, sizeof r - 1, 0x1234, dq, dqn, &a) == -1);                                  /* cut short */
    r[2] = 0x01; T(dns_answer(r, sizeof r, 0x1234, dq, dqn, &a) == -1); r[2] = 0x81;            /* a query, not an answer */
    r[3] = 0x83; T(dns_answer(r, sizeof r, 0x1234, dq, dqn, &a) == -2);                         /* no such name */
    r[3] = 0x82; T(dns_answer(r, sizeof r, 0x1234, dq, dqn, &a) == -1); r[3] = 0x80;            /* the server failed */
    r[7] = 1; T(dns_answer(r, sizeof r, 0x1234, dq, dqn, &a) == -1); r[7] = 2;                  /* the CNAME alone */
    r[12] = 0x40; T(dns_answer(r, sizeof r, 0x1234, dq, dqn, &a) == -1); }                      /* not a label */
  { const char *t = "# netup\nsearch lan\nnameserver 192.0.2.1\nnameserver 198.51.100.8\n";
    uint8_t ip[4] = { 192, 0, 2, 1 }; uint32_t w; memcpy(&w, ip, 4);
    T(dns_resolv_server(t, strlen(t), &a) == 0 && a == w); }
  { const char *t = "nameserver\t198.51.100.8"; uint8_t ip[4] = { 198, 51, 100, 8 }; uint32_t w; memcpy(&w, ip, 4);
    T(dns_resolv_server(t, strlen(t), &a) == 0 && a == w); }
  T(dns_resolv_server("", 0, &a) == -1 && dns_resolv_server("nameserver 192.0.2\n", 19, &a) == -1);
  T(dns_resolv_server("nameserver 300.0.2.1\n", 21, &a) == -1);
  T(dns_resolv_server("nameservers 192.0.2.1\n", 22, &a) == -1);
  { uint8_t r[] = { 0x12, 0x34, 0x81, 0x80, 0, 1, 0, 1, 0, 0, 0, 0,
                    3, 'w', 'w', 'w', 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 3, 'o', 'r', 'g', 0, 0, 1, 0, 1,
                    0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 0, 2, 7 };
    T(dns_answer(r, sizeof r, 0x1234, dq, dqn, &a) == 0);
    r[14] = 'x'; T(dns_answer(r, sizeof r, 0x1234, dq, dqn, &a) == -1); r[14] = 'w';   /* another name's answer */
    r[13] = 'W'; T(dns_answer(r, sizeof r, 0x1234, dq, dqn, &a) == 0); r[13] = 'w';    /* ASCII case aside */
    r[5] = 2; T(dns_answer(r, sizeof r, 0x1234, dq, dqn, &a) == -1); r[5] = 1;         /* two questions */
    r[3] = 0x83; r[14] = 'x'; T(dns_answer(r, sizeof r, 0x1234, dq, dqn, &a) == -1); } /* NXDOMAIN for another name */
  printf("dns_msg: %s\n", bad ? "FAIL" : "PASS");
  return bad != 0;
}
"""

    def test_dns_messages(self):
        run_c(self, self.C)


class Tinynet(unittest.TestCase):
    """tinynet.c's output line and parsers, with its system calls replaced by the host's"""

    C = r"""
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <arpa/inet.h>
#include "tinynet.h"
static char out[400]; static unsigned outn;
void p2_write_all(int fd, const void *buf, unsigned long n) { (void)fd; memcpy(out + outn, buf, n); outn += n; }
long p2_clock_gettime(int clock, struct p2_timespec *t) { (void)clock; t->sec = 2; t->nsec = 500000; return 0; }
long p2_nanosleep(const struct p2_timespec *t) { (void)t; return 0; }
long p2_kill(long pid, int sig) { (void)pid; (void)sig; return 0; }
long p2_getpid(void) { return 1; }
#define T(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)
int main(void) {
  int bad = 0; struct p2_line l = { 0, { 0 } }; uint32_t a; unsigned v;
  char w[80]; snprintf(w, sizeof w, "x=0 %llu -5 %lld 203.0.113.9!\n", (unsigned long long)UINT64_MAX, (long long)INT64_MIN);
  p2_l_s(&l, "x="); p2_l_u(&l, 0); p2_l_s(&l, " "); p2_l_u(&l, UINT64_MAX); p2_l_s(&l, " ");
  p2_l_i(&l, -5); p2_l_s(&l, " "); p2_l_i(&l, INT64_MIN); p2_l_s(&l, " ");
  { uint8_t ip[4] = { 203, 0, 113, 9 }; memcpy(&a, ip, 4); p2_l_ip(&l, a); }
  p2_l_mem(&l, "!\n", 2);
  T(l.n == strlen(w) && !memcmp(l.b, w, l.n));
  p2_l_out(&l, 1); T(l.n == 0 && outn == 62 && !memcmp(out, "x=0 ", 4));
  for (int i = 0; i < 400; i++) p2_l_s(&l, "y");
  T(l.n == sizeof l.b);                                                     /* cut at the end, never past it */
  T(p2_now_us() == 2000500 && p2_now_ms() == 2000);
  T(p2_inet_aton("192.0.2.1", &a) == 0 && ((uint8_t *)&a)[0] == 192 && ((uint8_t *)&a)[3] == 1);
  T(p2_inet_aton("1.2.3", &a) == -1 && p2_inet_aton("1.2.3.4.5", &a) == -1 && p2_inet_aton("256.1.1.1", &a) == -1);
  T(p2_inet_aton("1..2.3", &a) == -1 && p2_inet_aton("one.one.one.one", &a) == -1 && p2_inet_aton("", &a) == -1);
  T(p2_atou("4", &v) == 0 && v == 4 && p2_atou("1000", &v) == 0 && v == 1000);
  T(p2_atou("", &v) == -1 && p2_atou("12a", &v) == -1 && p2_atou("-1", &v) == -1 && p2_atou("1234567890", &v) == -1);
  T(p2_streq("ab", "ab") && !p2_streq("ab", "abc") && !p2_streq("", "a") && p2_htons(0x1234) == htons(0x1234));
  printf("tinynet: %s\n", bad ? "FAIL" : "PASS");
  return bad != 0;
}
"""

    def test_tinynet(self):
        run_c(self, self.C, extra=("tinynet.c",))


if __name__ == "__main__":
    unittest.main()


NTP_E2E = r'''
import socket, struct, subprocess, sys, os, threading, time
mode = sys.argv[1]  # honest | forged | originate
NETUP = sys.argv[2]
def ip4(s): return socket.inet_aton(s)
dhcp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
dhcp.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
dhcp.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
dhcp.bind(("0.0.0.0", 67))
log = []
def serve_dhcp():
    while True:
        d, a = dhcp.recvfrom(2048)
        xid = d[4:8]
        opts = d[240:]
        typ = None
        i = 0
        while i < len(opts) and opts[i] != 255:
            if opts[i] == 0: i += 1; continue
            if opts[i] == 53: typ = opts[i+2]
            i += 2 + opts[i+1]
        mt = {1: 2, 3: 5}.get(typ)
        if mt is None: continue
        r = bytearray(240)
        r[0] = 2; r[1] = 1; r[2] = 6
        r[4:8] = xid
        r[10:12] = d[10:12]
        r[16:20] = ip4("127.0.0.2")
        r[20:24] = ip4("127.0.0.1")
        r[28:34] = d[28:34]
        r[236:240] = b"\x63\x82\x53\x63"
        o = bytes([53,1,mt, 54,4]) + ip4("127.0.0.1") + bytes([1,4,255,0,0,0]) + bytes([3,4]) + ip4("127.0.0.1") + bytes([51,4]) + struct.pack(">I", 3600) + bytes([42,4]) + ip4("127.0.0.1") + b"\xff"
        dhcp.sendto(bytes(r) + o, ("127.255.255.255", 68))
        log.append(mt)
threading.Thread(target=serve_dhcp, daemon=True).start()
ntp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
ntp.bind(("127.0.0.1", 123))
forger = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
forger.bind(("127.0.0.1", 1123))
seen = []
def serve_ntp():
    ntp.settimeout(20)
    try:
        q, a = ntp.recvfrom(256)
    except socket.timeout:
        return
    seen.append((q, a))
    rep = bytearray(48)
    rep[0] = 0x24; rep[1] = 2
    rep[24:32] = q[40:48]
    now = int(time.time()) + 2208988800
    rep[40:44] = struct.pack(">I", now)
    if mode == "honest":
        ntp.sendto(bytes(rep), a)
    elif mode == "originate":
        bad = bytearray(rep); bad[24] ^= 0xff
        ntp.sendto(bytes(bad), a)
        time.sleep(0.3)
        ntp.sendto(bytes(rep), a)   # the true answer follows; netup should skip the bad one and take this
    elif mode == "forged":
        forger.sendto(bytes(rep), a)
        time.sleep(0.3)
        ntp.sendto(bytes(rep), a)
    elif mode == "forged_only":
        forger.sendto(bytes(rep), a)
threading.Thread(target=serve_ntp, daemon=True).start()
os.makedirs("/tmp/run", exist_ok=True)
p = subprocess.run([NETUP, "lo", "/tmp/pn133-scratch/resolv.e2e"], capture_output=True, timeout=40)
print(mode, "rc", p.returncode, " ".join(w for w in p.stdout.decode().split() if w.startswith(("ntp=", "ip="))), f"queries={len(seen)}", "nonce=" + (seen[0][0][40:48].hex() if seen else ""))
'''


# netup and the resolver are built for the board: Arm EABI system calls (tinynet_sys.c, tinyio_sys.c) and no C library.
# On the host they link these instead, the same calls through the host's libc, so netup can run in a namespace.
HOST_SYS = r"""
#define _GNU_SOURCE
#include <stdio.h>
#include <stdio.h>
#include <stdio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include "tinynet.h"
static long ret(long r) { return r < 0 ? -errno : r; }
long p2_open_mode(const char *path, int flags, unsigned mode) { return ret(open(path, flags, mode)); }
long p2_rename(const char *from, const char *to) { return ret(rename(from, to)); }
long p2_getpid(void) { return getpid(); }
long p2_poll(struct p2_pollfd *fds, unsigned long n, int timeout_ms) { return ret(poll((struct pollfd *)fds, n, timeout_ms)); }
long p2_socket(int family, int type, int protocol) { return ret(socket(family, type, protocol)); }
long p2_bind(int fd, const void *addr, int len) { return ret(bind(fd, addr, len)); }
long p2_connect(int fd, const void *addr, int len) { return ret(connect(fd, addr, len)); }
long p2_getrandom(void *buf, unsigned long n) { return ret(getrandom(buf, n, 0)); }
long p2_setsockopt(int fd, int level, int name, const void *value, int len) { return ret(setsockopt(fd, level, name, value, len)); }
long p2_sendto(int fd, const void *buf, size_t n, int flags, const void *to, int tolen) { return ret(sendto(fd, buf, n, flags, to, tolen)); }
long p2_recv(int fd, void *buf, size_t n) { return ret(recv(fd, buf, n, 0)); }
/* the board is 32-bit: its CMSG_SPACE rounds to 4 bytes, the host's 64-bit one to 8, so a control message sized
 * by the board's layout can carry a cmsg_len past CMSG_LEN of its data, which the kernel refuses (EINVAL) */
long p2_sendmsg(int fd, const struct p2_msghdr *m, int flags)
{
    struct msghdr h = *(const struct msghdr *)m;
    union { struct cmsghdr c; char b[128]; } ctl;

    if (h.msg_control && h.msg_controllen <= sizeof ctl.b) {
        struct cmsghdr *c;
        memcpy(ctl.b, h.msg_control, h.msg_controllen);
        h.msg_control = ctl.b;
        for (c = CMSG_FIRSTHDR(&h); c; c = CMSG_NXTHDR(&h, c))
            if (c->cmsg_level == IPPROTO_IP && c->cmsg_type == IP_PKTINFO)
                c->cmsg_len = CMSG_LEN(sizeof(struct in_pktinfo));
    }
    return ret(sendmsg(fd, &h, flags));
}
long p2_fstat(int fd, struct p2_stat *st) { return ret(fstat(fd, (struct stat *)st)); }
long p2_ioctl(int fd, unsigned long req, void *arg) { return ret(ioctl(fd, req, arg)); }
long p2_write(int fd, const void *buf, unsigned long n) { return ret(write(fd, buf, n)); }
long p2_read(int fd, void *buf, unsigned long n) { return ret(read(fd, buf, n)); }
long p2_open(const char *path, int flags) { return ret(open(path, flags)); }
long p2_close(int fd) { return ret(close(fd)); }
long p2_nanosleep(const struct p2_timespec *t) { struct timespec ts = { .tv_sec = t->sec, .tv_nsec = t->nsec }; return ret(nanosleep(&ts, 0)); }
long p2_kill(long pid, int sig) { return ret(kill((pid_t)pid, sig)); }
void p2_exit(int code) { _exit(code); }
long p2_signal(int sig, void (*handler)(int)) { return ret(signal(sig, handler) == SIG_ERR ? -1 : 0); }
long p2_clock_gettime(int clock, struct p2_timespec *t)
{
    struct timespec ts;
    long r = ret(clock_gettime(clock, &ts));
    t->sec = ts.tv_sec; t->nsec = ts.tv_nsec;
    return r;
}
long p2_clock_settime(int clock, const struct p2_timespec *t)
{
    struct timespec ts = { .tv_sec = t->sec, .tv_nsec = t->nsec };
    return ret(clock_settime(clock, &ts));
}
"""


def build_netup_host(exe):
    d = Path(exe).parent
    (d / "host_sys.c").write_text(HOST_SYS)
    src = [HERE / f for f in ("netup.c", "resolve.c", "tinynet.c", "tinymem.c", "tinyio.c")]
    subprocess.run(["gcc", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-result", "-I", str(HERE),
                    *[str(s) for s in src], str(d / "host_sys.c"), "-o", str(exe)], check=True)


class AuditNetwork(unittest.TestCase):
    def test_netup_ntp_rejects_forged_sender_and_wrong_originate(self):
        """Opus 5.6 #8: in a user and network namespace with a mock DHCP server on the loopback, netup's SNTP query
        carries a nonce, and netup sets the clock only from the server it asked (port 123) and only from a reply whose
        originate timestamp is that nonce. Skipped where user namespaces are unavailable."""
        if not shutil.which("unshare") or not shutil.which("ip"):
            self.skipTest("unshare and ip make the namespace")
        probe = subprocess.run(["unshare", "-Urn", "true"], capture_output=True)
        if probe.returncode:
            self.skipTest("unprivileged user namespaces are unavailable")
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / "netup"
            build_netup_host(exe)
            script = Path(d) / "e2e.py"
            script.write_text(NTP_E2E)
            want = {"honest": "ntp=127.0.0.1", "originate": "ntp=127.0.0.1", "forged": "ntp=127.0.0.1",
                    "forged_only": "ntp=none"}
            for mode, ntp in want.items():
                r = subprocess.run(["unshare", "-Urn", "sh", "-c", 'ip link set lo up && exec python3 "$0" "$1" "$2"',
                                    str(script), mode, str(exe)], capture_output=True, text=True, timeout=90)
                self.assertEqual(r.returncode, 0, (mode, r.stdout, r.stderr))
                words = r.stdout.split()
                self.assertTrue(any(w == ntp or w == ntp + "!" for w in words), (mode, r.stdout))
                self.assertIn("queries=1", words, (mode, r.stdout))
                self.assertNotIn("nonce=0000000000000000", words, (mode, r.stdout))

    def test_resolver_rejects_forged_sender_and_other_question(self):
        """Opus 5.6 #8: the stub resolver (resolve.c, used by ping and netup) takes a reply only from the server and
        port it asked, and only when the reply repeats the question it asked (ASCII case aside). The fake nameserver
        runs inside a user, mount and network namespace, where port 53 can be bound and /etc/resolv.conf replaced."""
        import shutil
        if not shutil.which("unshare") or not shutil.which("ip") or not shutil.which("mount"):
            self.skipTest("unshare, ip and mount make the namespace")
        if subprocess.run(["unshare", "-Urmn", "true"], capture_output=True).returncode:
            self.skipTest("unprivileged user namespaces are unavailable")
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / "resolve"
            (Path(d) / "host_sys.c").write_text(HOST_SYS)
            (Path(d) / "main.c").write_text(
                '#include <stdio.h>\n#include "resolve.h"\n'
                'int main(int argc, char **argv) { uint32_t a = 0; const char *why = "";\n'
                '  int r = p2_resolve(argv[1], &a, &why); const unsigned char *b = (const unsigned char *)&a;\n'
                '  printf("r=%d %u.%u.%u.%u %s\\n", r, b[0], b[1], b[2], b[3], why); return r != 0; }\n')
            subprocess.run(["gcc", "-O1", "-Wall", "-I", str(HERE), str(Path(d) / "main.c"), str(HERE / "resolve.c"),
                            str(HERE / "tinynet.c"), str(HERE / "tinymem.c"), str(HERE / "tinyio.c"),
                            str(Path(d) / "host_sys.c"), "-o", str(exe)], check=True)
            (Path(d) / "resolv.conf").write_text("nameserver 127.0.0.1\n")
            script = Path(d) / "dns_e2e.py"
            script.write_text(DNS_E2E)
            for mode, ok in (("honest", True), ("qname", False), ("forged", False)):
                r = subprocess.run(["unshare", "-Urmn", "sh", "-c",
                                    'ip link set lo up && mount --bind "$0" /etc/resolv.conf && '
                                    'exec python3 "$1" "$2" "$3"',
                                    str(Path(d) / "resolv.conf"), str(script), mode, str(exe)],
                                   capture_output=True, text=True, timeout=60)
                if "mount" in r.stderr and not r.stdout:
                    self.skipTest("cannot bind the resolver file: " + r.stderr.strip())
                self.assertEqual(r.returncode, 0, (mode, r.stdout, r.stderr))
                if ok:
                    self.assertIn("6.6.6.6", r.stdout, mode)
                else:
                    self.assertNotIn("6.6.6.6", r.stdout, (mode, r.stdout))
                    self.assertIn("timeout", r.stdout, (mode, r.stdout))


DNS_E2E = r"""
import socket, struct, subprocess, sys, threading, time
mode, exe = sys.argv[1], sys.argv[2]
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind(("127.0.0.1", 53))
s.settimeout(6)
forger = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
forger.bind(("127.0.0.1", 5353))

def answer(d, name):
    q = b"".join(bytes([len(x)]) + x.encode() for x in name.split(".")) + b"\0" + d[-4:]   # the name, type, class
    a = b"\xc0\x0c" + struct.pack(">HHIH", 1, 1, 300, 4) + b"\x06\x06\x06\x06"
    return d[:2] + struct.pack(">HHHHH", 0x8180, 1, 1, 0, 0) + q + a

def serve():
    end = time.time() + 6
    while time.time() < end:
        try:
            d, a = s.recvfrom(2048)
        except socket.timeout:
            return
        if mode == "honest":
            s.sendto(answer(d, "example.com"), a)
        elif mode == "qname":
            s.sendto(answer(d, "example.org"), a)
        else:
            forger.sendto(answer(d, "example.com"), a)
threading.Thread(target=serve, daemon=True).start()
p = subprocess.run([exe, "EXAMPLE.com"], capture_output=True, timeout=20)
print(mode, p.stdout.decode().strip(), p.stderr.decode().strip())
"""
