// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* The stub resolver's I/O (dns_msg.h holds its messages): one UDP question to the resolver file's first server. */
#include "dns_msg.h"
#include "resolve.h"
#include "tinynet.h"

#define RESOLV "/etc/resolv.conf"

int p2_resolve(const char *name, uint32_t *addr, const char **why)
{
    struct p2_sockaddr_in srv = { P2_AF_INET, 0, 0, { 0 } };
    uint8_t q[300], a[512];
    char text[256];
    uint16_t id = (uint16_t)(p2_now_us() ^ (uint64_t)p2_getpid() << 7);
    long fd = p2_open(RESOLV, P2_O_RDONLY), n;
    size_t qn;
    int tries, ret = -1;

    *why = "no-server";
    if (fd < 0)
        return -1;
    n = p2_read((int)fd, text, sizeof(text));
    p2_close((int)fd);
    if (n <= 0 || dns_resolv_server(text, (size_t)n, &srv.addr))
        return -1;
    srv.port = p2_htons(DNS_PORT);
    qn = dns_query(q, sizeof(q), id, name);
    *why = "error";
    if (!qn)
        return -1;
    fd = p2_socket(P2_AF_INET, P2_SOCK_DGRAM, 0);
    if (fd < 0)
        return -1;
    /* connected: the kernel drops datagrams from any other address or port, so only the server asked can answer */
    if (p2_connect((int)fd, &srv, sizeof(srv)) < 0) {
        p2_close((int)fd);
        *why = "error";
        return -1;
    }
    *why = "timeout";
    for (tries = 0; tries < 2 && ret == -1; tries++) {
        uint64_t until = p2_now_ms() + 2000;

        if (p2_sendto((int)fd, q, qn, 0, &srv, sizeof(srv)) != (long)qn) {
            *why = "error";
            break;
        }
        for (;;) {
            struct p2_pollfd p = { (int)fd, P2_POLLIN, 0 };
            uint64_t now = p2_now_ms();
            int r;

            if (now >= until || p2_poll(&p, 1, (int)(until - now)) <= 0)
                break;
            n = p2_recv((int)fd, a, sizeof(a));
            if (n <= 0)
                continue;
            r = dns_answer(a, (size_t)n, id, q, qn, addr);
            if (r == 0) {
                ret = 0;
                break;
            }
            if (r == -2) {
                *why = "no-such-name";
                ret = -2;
                break;
            }
        }
    }
    p2_close((int)fd);
    return ret ? -1 : 0;
}
