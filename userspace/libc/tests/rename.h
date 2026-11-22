/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* test_libc.py's host build of the libc's pure files: every name they define or read, prefixed, beside glibc's */
#define memcpy t_memcpy
#define memmove t_memmove
#define memset t_memset
#define memcmp t_memcmp
#define memchr t_memchr
#define strlen t_strlen
#define strcpy t_strcpy
#define strncpy t_strncpy
#define strcat t_strcat
#define strcmp t_strcmp
#define strncmp t_strncmp
#define strchr t_strchr
#define strrchr t_strrchr
#define strstr t_strstr
#define getenv t_getenv
#define strtoull t_strtoull
#define strtoul t_strtoul
#define environ t_environ
#define errno t_errno
