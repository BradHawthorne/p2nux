# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""The network programs' pure parts on the host, each built with gcc under ASan and UBSan, then optimized (-O2), for wifi's,
netup's, ping's and the stub resolver's messages, and tinynet's output line and parsers. The programs' system calls
are the board's; their runs are the board's tests."""
from pathlib import Path
import subprocess
import tempfile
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
  sntp_build(q); T(q[0] == 0x23 && q[47] == 0);
  /* an answer: mode 4, stratum 2, transmit time 2026-10-20 00:00:00 UTC (Unix 1792454400) and a half second */
  memset(q, 0, 48); q[0] = 0x24; q[1] = 2; netup_put32(q + 40, 1792454400u + NTP_UNIX_DELTA); netup_put32(q + 44, 0x80000000u);
  T(sntp_parse(q, 48, &sec, &usec) == 0 && sec == 1792454400u && usec == 500000);
  q[1] = 0; T(sntp_parse(q, 48, &sec, &usec) == -1);         /* a kiss-of-death */
  q[1] = 2; q[0] = 0x23; T(sntp_parse(q, 48, &sec, &usec) == -1);   /* a client's packet */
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
    T(dns_answer(r, sizeof r, 0x1234, &a) == 0 && a == want_a);
    T(dns_answer(r, sizeof r, 0x1235, &a) == -1);                                      /* another question's */
    T(dns_answer(r, sizeof r - 1, 0x1234, &a) == -1);                                  /* cut short */
    r[2] = 0x01; T(dns_answer(r, sizeof r, 0x1234, &a) == -1); r[2] = 0x81;            /* a query, not an answer */
    r[3] = 0x83; T(dns_answer(r, sizeof r, 0x1234, &a) == -2);                         /* no such name */
    r[3] = 0x82; T(dns_answer(r, sizeof r, 0x1234, &a) == -1); r[3] = 0x80;            /* the server failed */
    r[7] = 1; T(dns_answer(r, sizeof r, 0x1234, &a) == -1); r[7] = 2;                  /* the CNAME alone */
    r[12] = 0x40; T(dns_answer(r, sizeof r, 0x1234, &a) == -1); }                      /* not a label */
  { const char *t = "# netup\nsearch lan\nnameserver 192.0.2.1\nnameserver 198.51.100.8\n";
    uint8_t ip[4] = { 192, 0, 2, 1 }; uint32_t w; memcpy(&w, ip, 4);
    T(dns_resolv_server(t, strlen(t), &a) == 0 && a == w); }
  { const char *t = "nameserver\t198.51.100.8"; uint8_t ip[4] = { 198, 51, 100, 8 }; uint32_t w; memcpy(&w, ip, 4);
    T(dns_resolv_server(t, strlen(t), &a) == 0 && a == w); }
  T(dns_resolv_server("", 0, &a) == -1 && dns_resolv_server("nameserver 192.0.2\n", 19, &a) == -1);
  T(dns_resolv_server("nameserver 300.0.2.1\n", 21, &a) == -1);
  T(dns_resolv_server("nameservers 192.0.2.1\n", 22, &a) == -1);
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
