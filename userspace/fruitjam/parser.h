/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#ifndef P2SH_PARSER_H
#define P2SH_PARSER_H

#include <stddef.h>

#define P2SH_LINE 256
#define P2SH_ARGS 32
#define P2SH_STAGES 4

struct p2sh_command {
    char *argv[P2SH_ARGS + 1];
    unsigned argc;
    char *input;
    char *output;
    char *errput;
    int append; /* 1 when output path came from >> */
    int err_append; /* 1 when errput path came from 2>> */
    unsigned quoted; /* bit i set when argv[i] had quotes: no glob expansion */
};

struct p2sh_pipeline {
    struct p2sh_command command[P2SH_STAGES];
    unsigned count;
    char words[P2SH_LINE * 2];
};

/* A shell variable set, in the shell's own store (p2sh.c): libc's setenv would keep every value it replaced. 0, or -1
 * with errno set. */
int p2sh_var_set(const char *name, const char *value);

/* Return 0 for a parsed line (including empty), otherwise a fixed error. */
const char *p2sh_parse(const char *line, unsigned status, struct p2sh_pipeline *p);

/*
 * A case pattern's text, expanded into out for the shell's glob matcher: what was quoted or
 * escaped matches itself (a backslash before its wildcards), the rest as a pattern. 0 or an error.
 */
const char *p2sh_pattern(const char *text, unsigned status, char *out, size_t room);

/*
 * Positional parameters: argv[0] is $0, the rest $1..$9; $# counts the rest. "$@" or
 * $@ as a whole word is each of the rest as its own word; inside a longer word $@ and $* are the
 * rest joined by one space. A NULL argv clears them.
 *
 * Words expand $?, $0..$9, $#, $@, $*, $NAME, ${NAME} and $((expression)) - POSIX arithmetic in longs,
 * C's operators and precedence, assignments included (parser.c) - and $(command).
 */
void p2sh_parse_set_args(unsigned argc, char *const *argv);
void p2sh_parse_get_args(unsigned *argc, char *const **argv);

/*
 * A here-document's line, expanded as an unquoted delimiter's body is: $ expansions, and a
 * backslash before $, ` or \ taken as that character; quotes are ordinary characters. 0 or an error.
 */
const char *p2sh_heredoc(const char *line, unsigned status, char *out, size_t room);

/*
 * $(command): the parser hands the text between the parentheses to the shell,
 * which runs it and writes its standard output - at most room bytes - at out, setting *used; 0, or an
 * error. The parser removes the trailing newlines. A direct call, not a hook: the build's stack bound
 * cannot follow an indirect one (stack_bound.py). The shell (p2sh.c) provides it.
 */
const char *p2sh_subst(const char *text, size_t len, char *out, size_t room, size_t *used);

/*
 * Control flow: the shell's executor works on spans of script text and cuts them into tokens as
 * a shell reads them - words, with their quotes and backslashes kept for p2sh_parse to expand when the
 * command runs, and the operators that end commands (&&, ||, ;, & and | inside a $(( )) are its own).
 * A `#` that starts a word comments out the rest of its line; an unclosed quote or $(( is P2SH_TOK_BAD.
 */
enum p2sh_tok { P2SH_TOK_END, P2SH_TOK_WORD, P2SH_TOK_NEWLINE, P2SH_TOK_SEMI, P2SH_TOK_AMP, P2SH_TOK_AND,
                P2SH_TOK_OR, P2SH_TOK_PIPE, P2SH_TOK_BAD };
struct p2sh_token { enum p2sh_tok kind; const char *s, *e; };
/* The token at *at (before end); *at moves past it. */
enum p2sh_tok p2sh_token(const char **at, const char *end, struct p2sh_token *t);
#endif
