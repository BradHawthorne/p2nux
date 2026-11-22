/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* Sockets: only socket(2) and the constants for it. */
#ifndef P2_SYS_SOCKET_H
#define P2_SYS_SOCKET_H
#include <sys/types.h>
typedef unsigned short sa_family_t;
typedef unsigned socklen_t;
struct sockaddr { sa_family_t sa_family; char sa_data[14]; };
#define AF_UNSPEC 0
#define AF_UNIX   1
#define AF_INET   2
#define PF_INET   AF_INET
#define SOCK_STREAM   1
#define SOCK_DGRAM    2
#define SOCK_RAW      3
#define SOCK_NONBLOCK 04000
#define SOCK_CLOEXEC  02000000
int socket(int family, int type, int protocol);
#endif
