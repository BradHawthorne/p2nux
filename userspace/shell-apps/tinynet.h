/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The network programs' system calls (wifi, netup, ping), beside tinyio's: sockets, the interface ioctls, poll, the
 * clocks, signals and files with a mode. No C library: each structure is the kernel's own layout on 32-bit Arm, from
 * Linux's UAPI headers (named at each), and each call returns the kernel's result, a negative errno on failure.
 */
#ifndef P2_TINYNET_H
#define P2_TINYNET_H
#include <stddef.h>
#include <stdint.h>
#include "tinyio.h"

enum {
    P2_EINTR = 4,
    P2_EEXIST = 17,
    P2_O_CREAT = 0100,
    P2_O_TRUNC = 01000,
    P2_O_NOFOLLOW = 1 << 15,        /* Arm's value (arch/arm/include/uapi/asm/fcntl.h) */
    P2_AF_INET = 2,
    P2_SOCK_DGRAM = 2,
    P2_SOCK_RAW = 3,
    P2_IPPROTO_IP = 0,
    P2_IPPROTO_ICMP = 1,
    P2_IP_PKTINFO = 8,
    P2_SOL_SOCKET = 1,
    P2_SO_REUSEADDR = 2,
    P2_SO_BROADCAST = 6,
    P2_POLLIN = 1,
    P2_IFF_UP = 1,
    P2_RTF_UP = 1,
    P2_RTF_GATEWAY = 2,
    P2_SIGUSR1 = 10,
    P2_CLOCK_REALTIME = 0,
    P2_CLOCK_MONOTONIC = 1
};

/* linux/sockios.h */
#define P2_SIOCADDRT        0x890Bu
#define P2_SIOCGIFFLAGS     0x8913u
#define P2_SIOCSIFFLAGS     0x8914u
#define P2_SIOCSIFADDR      0x8916u
#define P2_SIOCSIFNETMASK   0x891cu
#define P2_SIOCGIFHWADDR    0x8927u
#define P2_SIOCGIFINDEX     0x8933u

#define P2_INADDR_BROADCAST 0xffffffffu

/* linux/socket.h, linux/in.h: addresses and ports in network order */
struct p2_sockaddr { uint16_t family; char data[14]; };
struct p2_sockaddr_in { uint16_t family, port; uint32_t addr; uint8_t zero[8]; };

/* linux/if.h's struct ifreq: the name, then one of its union's members */
#define P2_IFNAMSIZ 16
struct p2_ifreq {
    char name[P2_IFNAMSIZ];
    union {
        struct p2_sockaddr addr;    /* ifr_addr, ifr_netmask, ifr_hwaddr */
        int16_t flags;
        int index;
        uint8_t pad[16];            /* the union is 16 bytes: struct ifreq is 32 */
    } u;
};

/* linux/route.h */
struct p2_rtentry {
    unsigned long pad1;
    struct p2_sockaddr dst, gateway, genmask;
    uint16_t flags;
    int16_t pad2;
    unsigned long pad3;
    void *pad4;
    int16_t metric;
    char *dev;
    unsigned long mtu, window;
    uint16_t irtt;
};

/* linux/uio.h, linux/socket.h's user_msghdr and cmsghdr, linux/in.h's in_pktinfo */
struct p2_iovec { const void *base; size_t len; };
struct p2_msghdr {
    void *name;
    int namelen;
    struct p2_iovec *iov;
    size_t iovlen;
    void *control;
    size_t controllen;
    unsigned flags;
};
struct p2_cmsg_pktinfo {                /* one control message, IP_PKTINFO's, as CMSG_SPACE lays it out */
    size_t len;
    int level, type;
    int ifindex;
    uint32_t spec_dst, addr;
};

/* asm-generic/poll.h */
struct p2_pollfd { int fd; int16_t events, revents; };

/* linux/time_types.h's __kernel_timespec, the time64 calls' */
struct p2_timespec { int64_t sec; long long nsec; };

/* arch/arm/include/uapi/asm/stat.h's struct stat64: only the fields read here are named */
struct p2_stat {
    unsigned long long dev;
    unsigned char pad0[4];
    unsigned long ino32;
    unsigned mode, nlink;
    unsigned long uid, gid;
    unsigned char rest[72];
};

long p2_open_mode(const char *path, int flags, unsigned mode);
long p2_fstat(int fd, struct p2_stat *st);
long p2_rename(const char *from, const char *to);
long p2_getpid(void);
long p2_poll(struct p2_pollfd *fds, unsigned long n, int timeout_ms);
long p2_socket(int family, int type, int protocol);
long p2_bind(int fd, const void *addr, int len);
long p2_connect(int fd, const void *addr, int len);
long p2_getrandom(void *buf, unsigned long n);
long p2_setsockopt(int fd, int level, int name, const void *value, int len);
long p2_sendto(int fd, const void *buf, size_t n, int flags, const void *to, int tolen);
long p2_sendmsg(int fd, const struct p2_msghdr *m, int flags);
long p2_recv(int fd, void *buf, size_t n);
long p2_clock_gettime(int clock, struct p2_timespec *t);
long p2_clock_settime(int clock, const struct p2_timespec *t);
long p2_nanosleep(const struct p2_timespec *t);
/* handler for sig, no flags and an empty mask: the kernel returns through code it writes on the stack */
long p2_signal(int sig, void (*handler)(int));

uint64_t p2_now_us(void);       /* CLOCK_MONOTONIC */
uint64_t p2_now_ms(void);
void p2_sleep_ms(unsigned ms);

/* network order, whatever the host's */
static inline uint16_t p2_htons(uint16_t v)
{
    const uint8_t b[2] = { (uint8_t)(v >> 8), (uint8_t)v };
    uint16_t r;

    __builtin_memcpy(&r, b, 2);
    return r;
}

/*
 * One output line built in memory and written whole, so a probe reading the console sees it in one piece. Each
 * append stops at the buffer's end (the line is cut, never overrun).
 */
struct p2_line { unsigned n; char b[300]; };
void p2_l_s(struct p2_line *l, const char *s);
void p2_l_mem(struct p2_line *l, const void *s, unsigned n);
void p2_l_u(struct p2_line *l, uint64_t v);
void p2_l_i(struct p2_line *l, int64_t v);
void p2_l_ip(struct p2_line *l, uint32_t a);        /* network order, as dotted text */
void p2_l_out(struct p2_line *l, int fd);           /* written, then emptied */

/* text: 0 and *v when s is all digits (at most 9) */
int p2_atou(const char *s, unsigned *v);
int p2_streq(const char *a, const char *b);
/* a dotted IPv4 address into *a (network order): 0, or -1 when s is not one */
int p2_inet_aton(const char *s, uint32_t *a);
#endif
