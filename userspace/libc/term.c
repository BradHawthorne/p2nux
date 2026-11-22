// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* The terminal's calls over its ioctls, and the signal sets. */
#include <errno.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

int tcgetattr(int fd, struct termios *t) { return ioctl(fd, TCGETS, t); }

int tcsetattr(int fd, int when, const struct termios *t)
{
    unsigned long req = when == TCSANOW ? TCSETS : when == TCSADRAIN ? TCSETSW : when == TCSAFLUSH ? TCSETSF : 0;

    if (!req) {
        errno = EINVAL;
        return -1;
    }
    return ioctl(fd, req, t);
}

/* raw mode as termios(3) defines cfmakeraw: no input or output processing, no echo, no signals, 8 bits, a byte a read */
void cfmakeraw(struct termios *t)
{
    t->c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
    t->c_oflag &= ~(tcflag_t)OPOST;
    t->c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    t->c_cflag &= ~(tcflag_t)(CSIZE | PARENB);
    t->c_cflag |= CS8;
    t->c_cc[VMIN] = 1;
    t->c_cc[VTIME] = 0;
}

int isatty(int fd)
{
    struct termios t;

    return tcgetattr(fd, &t) == 0;
}

pid_t tcgetpgrp(int fd)
{
    pid_t g;

    return ioctl(fd, TIOCGPGRP, &g) ? -1 : g;
}

int tcsetpgrp(int fd, pid_t group) { return ioctl(fd, TIOCSPGRP, &group); }

static int bit(int sig, unsigned *word, unsigned long *mask)
{
    if (sig < 1 || sig >= NSIG) {
        errno = EINVAL;
        return -1;
    }
    *word = (unsigned)(sig - 1) / 32;
    *mask = 1ul << ((unsigned)(sig - 1) % 32);
    return 0;
}

int sigemptyset(sigset_t *s) { s->sig[0] = s->sig[1] = 0; return 0; }
int sigfillset(sigset_t *s) { s->sig[0] = s->sig[1] = ~0ul; return 0; }

int sigaddset(sigset_t *s, int sig)
{
    unsigned w;
    unsigned long m;

    if (bit(sig, &w, &m))
        return -1;
    s->sig[w] |= m;
    return 0;
}

int sigdelset(sigset_t *s, int sig)
{
    unsigned w;
    unsigned long m;

    if (bit(sig, &w, &m))
        return -1;
    s->sig[w] &= ~m;
    return 0;
}

int sigismember(const sigset_t *s, int sig)
{
    unsigned w;
    unsigned long m;

    if (bit(sig, &w, &m))
        return -1;
    return !!(s->sig[w] & m);
}
