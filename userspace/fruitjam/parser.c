// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
#include "parser.h"
#include <limits.h>
#include <string.h>
#include <stdlib.h>

static int space(char c) { return c == ' ' || c == '\t' || c == '\r'; }
static int operator(char c) { return c == '|' || c == '<' || c == '>'; }
static int name_char(char c, int first)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || (!first && c >= '0' && c <= '9');
}

/*
 * The end of a $(( )) whose first '(' is at s: just past its "))", or 0 when it does not close before
 * end. Parentheses inside it nest; a ')' that closes none of them must be the first of the two.
 */
static const char *arith_close(const char *s, const char *end)
{
    unsigned depth = 0;

    for (s += 2; s < end; ++s) {
        if (*s == '(') {
            ++depth;
        } else if (*s == ')') {
            if (!depth)
                return s + 1 < end && s[1] == ')' ? s + 2 : 0;
            --depth;
        }
    }
    return 0;
}

/*
 * The end of a $(command) whose '(' is at s: just past its ')', or 0 when it does not close before end.
 * Parentheses nest - a $(( )) or a subshell inside - quotes and backslashes are skipped as a word's are,
 * so a quoted ')' is the command's; a case item's bare `pattern)` inside one is a close, a limit.
 */
static const char *subst_close(const char *s, const char *end)
{
    unsigned depth = 0;
    char quote = 0;

    for (; s < end; ++s) {
        char c = *s;
        if (quote) {
            if (c == quote)
                quote = 0;
            else if (c == '\\' && quote == '"' && s + 1 < end)
                ++s;
        } else if (c == '\'' || c == '"') {
            quote = c;
        } else if (c == '\\' && s + 1 < end) {
            ++s;
        } else if (c == '(') {
            ++depth;
        } else if (c == ')' && --depth == 0) {
            return s + 1;
        }
    }
    return 0;
}

static unsigned pos_argc;
static char *const *pos_argv;

void p2sh_parse_set_args(unsigned argc, char *const *argv)
{
    pos_argc = argv ? argc : 0;
    pos_argv = argv;
}

void p2sh_parse_get_args(unsigned *argc, char *const **argv)
{
    *argc = pos_argc;
    *argv = pos_argv;
}

enum p2sh_tok p2sh_token(const char **at, const char *end, struct p2sh_token *t)
{
    const char *p = *at;
    char quote = 0;
    int unclosed = 0;

    while (p < end && space(*p))
        ++p;
    if (p < end && *p == '#')           /* a comment runs to the end of its line */
        while (p < end && *p != '\n')
            ++p;
    t->s = p;
    if (p >= end) {
        t->kind = P2SH_TOK_END;
    } else if (*p == '\n') {
        t->kind = P2SH_TOK_NEWLINE; ++p;
    } else if (*p == ';') {
        t->kind = P2SH_TOK_SEMI; ++p;
    } else if (*p == '&') {
        t->kind = p + 1 < end && p[1] == '&' ? P2SH_TOK_AND : P2SH_TOK_AMP;
        p += t->kind == P2SH_TOK_AND ? 2 : 1;
    } else if (*p == '|') {
        t->kind = p + 1 < end && p[1] == '|' ? P2SH_TOK_OR : P2SH_TOK_PIPE;
        p += t->kind == P2SH_TOK_OR ? 2 : 1;
    } else {
        /*
         * a word: to the next unquoted space or operator; the escaped character belongs to it, and so
         * does a whole $((expression)) or $(command), whose spaces and operators are their own
         */
        while (p < end) {
            char c = *p;
            if (quote) {
                if (c == quote)
                    quote = 0;
                else if (c == '\\' && quote == '"' && p + 1 < end)
                    ++p;
                ++p;
                continue;
            }
            if (space(c) || c == '\n' || c == ';' || c == '&' || c == '|')
                break;
            if (c == '$' && end - p > 1 && p[1] == '(') {
                const char *close = end - p > 2 && p[2] == '(' ? arith_close(p + 1, end) : subst_close(p + 1, end);
                if (!close) {
                    p = end;
                    unclosed = 1;
                    break;
                }
                p = close;
                continue;
            }
            if (c == '\'' || c == '"')
                quote = c;
            else if (c == '\\' && p + 1 < end)
                ++p;
            ++p;
        }
        t->kind = quote || unclosed ? P2SH_TOK_BAD : P2SH_TOK_WORD;
    }
    t->e = p;
    *at = p;
    return t->kind;
}

/* Copy a value into the word being built. */
static const char *emit(char **d, const char *end, const char *val)
{
    while (*val) {
        if (*d == end) return "expanded line too long";
        *(*d)++ = *val++;
    }
    return 0;
}

static const char *emit_number(char **d, const char *end, unsigned long n)
{
    char digits[3 * sizeof(n)];
    unsigned used = 0;
    do { digits[used++] = (char)('0' + n % 10); n /= 10; } while (n);
    while (used) {
        if (*d == end) return "expanded line too long";
        *(*d)++ = digits[--used];
    }
    return 0;
}

static const char *emit_long(char **d, const char *end, long v)
{
    if (v >= 0)
        return emit_number(d, end, (unsigned long)v);
    if (*d == end) return "expanded line too long";
    *(*d)++ = '-';
    return emit_number(d, end, 0UL - (unsigned long)v);
}

/*
 * $((expression)): POSIX shell arithmetic in long integers. The text between $(( and )) is first
 * expanded as if double-quoted - $NAME, ${NAME}, $1.., $#, $?, a nested $((...)) - and then evaluated:
 * decimal, octal (a leading 0) and hexadecimal (0x) constants; variables by bare name (unset or empty is
 * 0, a value that is not a constant is an error); ( ); unary - + ! ~; * / %; + -; << >>; < <= > >=;
 * == !=; &; ^; |; &&; ||; ?: and the assignments = *= /= %= += -= <<= >>= &= ^= |=, with C's precedence
 * and associativity. &&, || and ?: skip the side they do not take: nothing there is assigned and no
 * division there fails. The evaluator is one loop over two small stacks (operator precedence), so the
 * 8 KiB shell stack sees one fixed frame however an expression nests; nesting past the stacks is an error.
 */
#define ARITH_STACK 16
#define ARITH_SKIP 0x80u        /* on &&, || or ?: - the side being read is the one not taken */

enum {
    A_OPEN = 1, A_NEG, A_POS, A_NOT, A_COMPL, A_MUL, A_DIV, A_MOD, A_ADD, A_SUB, A_SHL, A_SHR,
    A_LT, A_LE, A_GT, A_GE, A_EQ, A_NE, A_BAND, A_BXOR, A_BOR, A_LAND, A_LOR, A_QUEST, A_COLON, A_SET
};
/* C's precedence by operator, a higher number binding tighter; ( is never reduced by precedence */
static const unsigned char arith_prec[] = {
    0, 0, 14, 14, 14, 14, 13, 13, 13, 12, 12, 11, 11, 10, 10, 10, 10, 9, 9, 8, 7, 6, 5, 4, 3, 3, 2
};

struct arith_val { long v; const char *name; unsigned char len, got; }; /* len > 0: a bare name */
struct arith {
    struct arith_val val[ARITH_STACK];
    unsigned char op[ARITH_STACK], fl[ARITH_STACK];     /* fl: ARITH_SKIP, or an assignment's operator */
    unsigned nv, no, skip;
};

/* A constant at *s - decimal, octal after a 0, hexadecimal after 0x - and *s past it. */
static const char *arith_constant(const char **s, long *out)
{
    const char *p = *s;
    unsigned long v = 0, base = 10;

    if (*p == '0') {
        base = 8;
        if (p[1] == 'x' || p[1] == 'X') {
            base = 16;
            p += 2;
            if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F')))
                return "bad number";
        }
    }
    for (;; ++p) {
        unsigned long digit;
        if (*p >= '0' && *p <= '9')
            digit = (unsigned long)(*p - '0');
        else if (*p >= 'a' && *p <= 'z')
            digit = (unsigned long)(*p - 'a' + 10);
        else if (*p >= 'A' && *p <= 'Z')
            digit = (unsigned long)(*p - 'A' + 10);
        else if (*p == '_')
            digit = base;
        else
            break;
        if (digit >= base)
            return "bad number";
        if (v > (ULONG_MAX - digit) / base)
            return "number too large";
        v = v * base + digit;
    }
    *s = p;
    *out = (long)v;
    return 0;
}

/* A bare name's value, looked up once: 0 when unset or empty, and 0 unread on a side not taken. */
static __attribute__((noinline)) const char *arith_get(struct arith_val *x, unsigned skip)
{
    char name[32];
    const char *val, *why;
    int neg = 0;

    if (x->got)
        return 0;
    x->got = 1;
    x->v = 0;
    if (skip)
        return 0;
    memcpy(name, x->name, x->len);      /* len < 32, checked when the name was read */
    name[x->len] = 0;
    val = getenv(name);
    if (!val || !*val)
        return 0;
    if (*val == '-' || *val == '+')
        neg = *val++ == '-';
    if (*val < '0' || *val > '9')
        return "not a number";
    if ((why = arith_constant(&val, &x->v)))
        return why;
    if (*val)
        return "not a number";
    if (neg)
        x->v = (long)(0UL - (unsigned long)x->v);
    return 0;
}

static __attribute__((noinline)) const char *arith_set(const struct arith_val *x, long v)
{
    char name[32], text[3 * sizeof(long) + 2], *d = text;

    memcpy(name, x->name, x->len);
    name[x->len] = 0;
    (void)emit_long(&d, text + sizeof(text) - 1, v);
    *d = 0;
    return p2sh_var_set(name, text) ? "cannot set variable" : 0;
}

/* l o r: wrapping like the machine's registers rather than C's undefined overflow; shifts by the count mod the
 * width. */
static const char *arith_binary(unsigned o, long l, long r, unsigned skip, long *out)
{
    unsigned long ul = (unsigned long)l, ur = (unsigned long)r, bits = sizeof(long) * 8 - 1;

    switch (o) {
    case A_MUL: *out = (long)(ul * ur); break;
    case A_DIV:
    case A_MOD:
        if (!r) {
            *out = 0;
            return skip ? 0 : "division by zero";
        }
        *out = r == -1 ? (o == A_DIV ? (long)(0UL - ul) : 0) : o == A_DIV ? l / r : l % r;
        break;
    case A_ADD: *out = (long)(ul + ur); break;
    case A_SUB: *out = (long)(ul - ur); break;
    case A_SHL: *out = (long)(ul << (ur & bits)); break;
    case A_SHR: *out = l >> (ur & bits); break;
    case A_LT: *out = l < r; break;
    case A_LE: *out = l <= r; break;
    case A_GT: *out = l > r; break;
    case A_GE: *out = l >= r; break;
    case A_EQ: *out = l == r; break;
    case A_NE: *out = l != r; break;
    case A_BAND: *out = l & r; break;
    case A_BXOR: *out = l ^ r; break;
    case A_BOR: *out = l | r; break;
    case A_LAND: *out = l && r; break;
    default: *out = l || r; break;      /* A_LOR */
    }
    return 0;
}

/* The operator on top of the stack, applied to its operands. */
static const char *arith_reduce(struct arith *a)
{
    unsigned o = a->op[--a->no], f = a->fl[a->no];
    struct arith_val *y = &a->val[a->nv - 1], *x = y - 1;
    const char *why;
    long v;

    if ((why = arith_get(y, a->skip)))
        return why;
    if (o <= A_COMPL) {         /* unary */
        unsigned long u = (unsigned long)y->v;
        y->v = o == A_NEG ? (long)(0UL - u) : o == A_NOT ? !u : o == A_COMPL ? (long)~u : y->v;
        y->len = 0;
        return 0;
    }
    if (o != A_SET && (f & ARITH_SKIP))
        --a->skip;              /* the side not taken ends here */
    --a->nv;
    if (o == A_COLON) {         /* c ? x : y, the condition below x */
        struct arith_val *c = x - 1;
        c->v = c->v ? x->v : y->v;
        c->len = 0;
        --a->nv;
        return 0;
    }
    if (o == A_SET) {
        if (!f)
            v = y->v;
        else if ((why = arith_binary(f, x->v, y->v, a->skip, &v)))
            return why;
        if (!a->skip && (why = arith_set(x, v)))
            return why;
        x->v = v;
        x->got = 1;
        x->len = 0;
        return 0;
    }
    if ((why = arith_get(x, a->skip)) || (why = arith_binary(o, x->v, y->v, a->skip, &v)))
        return why;
    x->v = v;
    x->len = 0;
    return 0;
}

/* Reduce down to the nearest ( or ?, the marks the operators after them may not pass. */
static const char *arith_unwind(struct arith *a)
{
    const char *why;
    while (a->no && a->op[a->no - 1] != A_OPEN && a->op[a->no - 1] != A_QUEST)
        if ((why = arith_reduce(a)))
            return why;
    return 0;
}

/* Out of line: its stacks are on the shell's stack only while one expression is evaluated, never once per nested
 * $(( )). */
static __attribute__((noinline)) const char *arith_eval(const char *p, long *result)
{
    struct arith a;
    const char *why;
    int want_operand = 1;

    a.nv = a.no = a.skip = 0;
    for (;;) {
        unsigned o = 0, f = 0, len = 1;
        char c;

        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
            ++p;
        c = *p;
        if (want_operand) {
            struct arith_val *x = &a.val[a.nv];
            o = c == '(' ? A_OPEN : c == '-' ? A_NEG : c == '+' ? A_POS : c == '!' ? A_NOT : c == '~' ? A_COMPL : 0;
            if (o) {
                if (a.no == ARITH_STACK)
                    return "arithmetic nests too deep";
                a.op[a.no] = (unsigned char)o;
                a.fl[a.no++] = 0;
                ++p;
                continue;
            }
            if (!c && !a.nv && !a.no) {
                *result = 0;    /* $(( )) */
                return 0;
            }
            if (a.nv == ARITH_STACK)
                return "arithmetic nests too deep";
            x->len = 0;
            x->got = 1;
            if (c >= '0' && c <= '9') {
                if ((why = arith_constant(&p, &x->v)))
                    return why;
            } else if (name_char(c, 1)) {
                x->name = p;
                while (name_char(*p, 0))
                    ++p;
                if (p - x->name >= 32)
                    return "bad variable";
                x->len = (unsigned char)(p - x->name);
                x->got = 0;
            } else {
                return "bad arithmetic";
            }
            ++a.nv;
            want_operand = 0;
            continue;
        }
        if (!c || c == ')') {
            if ((why = arith_unwind(&a)))
                return why;
            if (!c) {
                if (a.no)
                    return "bad arithmetic";    /* a ( not closed, or a ? with no : */
                if ((why = arith_get(&a.val[0], 0)))
                    return why;
                *result = a.val[0].v;
                return 0;
            }
            if (!a.no || a.op[a.no - 1] != A_OPEN)
                return "bad arithmetic";
            --a.no;
            if ((why = arith_get(&a.val[a.nv - 1], a.skip)))
                return why;
            a.val[a.nv - 1].len = 0;    /* (x) is a value, not a variable */
            ++p;
            continue;
        }
        switch (c) {
        case '?': o = A_QUEST; break;
        case ':': o = A_COLON; break;
        case '*': o = A_MUL; break;
        case '/': o = A_DIV; break;
        case '%': o = A_MOD; break;
        case '+': o = A_ADD; break;
        case '-': o = A_SUB; break;
        case '^': o = A_BXOR; break;
        case '&': o = p[1] == '&' ? A_LAND : A_BAND; break;
        case '|': o = p[1] == '|' ? A_LOR : A_BOR; break;
        case '<': o = p[1] == '<' ? A_SHL : p[1] == '=' ? A_LE : A_LT; break;
        case '>': o = p[1] == '>' ? A_SHR : p[1] == '=' ? A_GE : A_GT; break;
        case '=': o = p[1] == '=' ? A_EQ : A_SET; break;
        case '!': o = p[1] == '=' ? A_NE : 0; break;
        }
        if (!o)
            return "bad arithmetic";
        if (o == A_LAND || o == A_LOR || o == A_SHL || o == A_SHR || o == A_LE || o == A_GE || o == A_EQ || o == A_NE)
            len = 2;
        if (((o >= A_MUL && o <= A_SHR) || (o >= A_BAND && o <= A_BOR)) && p[len] == '=') {
            f = o;              /* a compound assignment, x op= y */
            o = A_SET;
            ++len;
        }
        p += len;
        want_operand = 1;
        if (o == A_COLON) {
            /* the middle of ?: is done; the side after : is the one taken when the condition was 0 */
            unsigned q;
            if ((why = arith_unwind(&a)))
                return why;
            if (!a.no || a.op[a.no - 1] != A_QUEST)
                return "bad arithmetic";
            q = a.no - 1;
            if ((why = arith_get(&a.val[a.nv - 1], a.skip)))
                return why;
            a.val[a.nv - 1].len = 0;
            if (a.fl[q] & ARITH_SKIP) {
                a.fl[q] = 0;
                --a.skip;
            } else {
                a.fl[q] = ARITH_SKIP;
                ++a.skip;
            }
            a.op[q] = A_COLON;
            continue;
        }
        /* reduce what binds at least as tightly - more tightly, for the right-associative ?: and = */
        while (a.no && a.op[a.no - 1] != A_OPEN && a.op[a.no - 1] != A_QUEST &&
               (o == A_QUEST || o == A_SET ? arith_prec[a.op[a.no - 1]] > arith_prec[o]
                                           : arith_prec[a.op[a.no - 1]] >= arith_prec[o]))
            if ((why = arith_reduce(&a)))
                return why;
        if (o == A_SET) {
            struct arith_val *x = &a.val[a.nv - 1];
            if (!x->len)
                return "not a variable";
            if (f && (why = arith_get(x, a.skip)))
                return why;
        } else if (o == A_LAND || o == A_LOR || o == A_QUEST) {
            struct arith_val *x = &a.val[a.nv - 1];
            if ((why = arith_get(x, a.skip)))
                return why;
            x->len = 0;
            if (o == A_LOR ? x->v != 0 : x->v == 0) {
                f = ARITH_SKIP;
                ++a.skip;
            }
        }
        if (a.no == ARITH_STACK)
            return "arithmetic nests too deep";
        a.op[a.no] = (unsigned char)o;
        a.fl[a.no++] = (unsigned char)f;
    }
}

static const char *emit_arith(const char **s, char **d, const char *end, unsigned status, unsigned depth);

/*
 * $(command) at *s, just past the '$': the shell runs the text between the parentheses (p2sh_subst) and
 * its standard output takes the expansion's place, its trailing newlines removed.
 */
static const char *emit_subst(const char **s, char **d, const char *end)
{
    const char *open = *s, *close = subst_close(open, open + strlen(open)), *why;
    size_t used = 0;

    if (!close)
        return "bad command substitution";
    if ((why = p2sh_subst(open + 1, (size_t)(close - 1 - (open + 1)), *d, (size_t)(end - *d), &used)))
        return why;
    while (used && (*d)[used - 1] == '\n')
        --used;
    *d += used;
    *s = close;
    return 0;
}

/*
 * One expansion at *s, just past a '$': $?, $0..$9, $#, $@ and $* (the parameters joined by spaces),
 * $NAME and ${NAME} (empty when unset), $((expression)), $(command); a '$' that starts none of them is
 * itself.
 */
static const char *dollar(const char **s, char **d, const char *end, unsigned status, unsigned depth)
{
    const char *p = *s, *why = 0;
    char name[32];
    unsigned n = 0;

    if (p[0] == '(' && p[1] == '(')
        return emit_arith(s, d, end, status, depth);
    if (p[0] == '(')
        return emit_subst(s, d, end);
    *s = p + 1;
    if (*p == '?')
        return emit_number(d, end, status & 255);
    if (*p >= '0' && *p <= '9') {
        unsigned i = (unsigned)(*p - '0');
        return emit(d, end, i < pos_argc ? pos_argv[i] : "");
    }
    if (*p == '#')
        return emit_number(d, end, pos_argc ? pos_argc - 1 : 0);
    if (*p == '@' || *p == '*') {
        unsigned i;
        for (i = 1; i < pos_argc && !why; ++i) {
            if (i > 1) why = emit(d, end, " ");
            if (!why) why = emit(d, end, pos_argv[i]);
        }
        return why;
    }
    if (*p == '{') {
        ++p;
        while (*p && *p != '}' && n + 1 < sizeof(name) && name_char(*p, 0))
            name[n++] = *p++;
        if (*p != '}' || !n)
            return "bad variable";
        ++p;
    } else if (name_char(*p, 1)) {
        while (*p && n + 1 < sizeof(name) && name_char(*p, 0))
            name[n++] = *p++;
    } else {
        *s = p;                 /* a '$' alone */
        if (*d == end) return "expanded line too long";
        *(*d)++ = '$';
        return 0;
    }
    name[n] = 0;
    *s = p;
    p = getenv(name);
    return p ? emit(d, end, p) : 0;
}

/*
 * $((expression)) at *s, just past the '$': the expression is expanded into the word at *d, evaluated
 * there, and its value written over it. Nested $(( )) are bounded: each holds a frame of the 8 KiB stack.
 */
static const char *emit_arith(const char **s, char **d, const char *end, unsigned status, unsigned depth)
{
    const char *p = *s + 2, *close = arith_close(*s, *s + strlen(*s)), *why;
    char *start = *d;
    long v;

    if (!close)
        return "bad arithmetic";
    if (depth == 4)
        return "arithmetic nests too deep";
    while (p < close - 2) {
        if (*p == '$') {
            ++p;
            if ((why = dollar(&p, d, end, status, depth + 1)))
                return why;
            continue;
        }
        if (*d == end) return "expanded line too long";
        *(*d)++ = *p++;
    }
    if (*d == end) return "expanded line too long";
    **d = 0;
    if ((why = arith_eval(start, &v)))
        return why;
    *d = start;
    *s = close;
    return emit_long(d, end, v);
}

static int glob_meta(char c)
{
    return c == '*' || c == '?' || c == '[' || c == ']' || c == '\\';
}

/* A backslash before each wildcard character in from..*d, the text moving right to make room. */
static const char *escape_meta(char *from, char **d, const char *end)
{
    size_t extra = 0;
    char *p, *q;

    for (p = from; p < *d; ++p)
        extra += (size_t)glob_meta(*p);
    if (!extra)
        return 0;
    if (*d + extra > end)
        return "expanded line too long";
    p = *d;
    q = *d = *d + extra;
    while (p > from) {
        char c = *--p;
        *--q = c;
        if (glob_meta(c))
            *--q = '\\';
    }
    return 0;
}

/*
 * A case pattern, expanded as a word is - $ expansions, quotes and backslashes removed - except
 * that every character quoted, or escaped, or brought by an expansion inside double quotes stays itself:
 * a backslash goes before it when it is a wildcard. Unquoted, an expansion's wildcards match.
 */
const char *p2sh_pattern(const char *s, unsigned status, char *out, size_t room)
{
    char *d = out;
    const char *end = out + room - 1, *why;
    char quote = 0;

    while (*s) {
        char c = *s++;
        int literal = quote != 0;
        if ((c == '\'' || c == '"') && (!quote || quote == c)) {
            quote = quote ? 0 : c;
            continue;
        }
        if (c == '$' && quote != '\'') {
            char *from = d;
            if ((why = dollar(&s, &d, end, status, 0)) || (quote && (why = escape_meta(from, &d, end))))
                return why;
            continue;
        }
        if (c == '\\' && quote != '\'') {
            if (!*s) return "trailing escape";
            c = *s++;
            literal = 1;
        }
        if (literal && glob_meta(c)) {
            if (d == end) return "expanded line too long";
            *d++ = '\\';
        }
        if (d == end) return "expanded line too long";
        *d++ = c;
    }
    if (quote) return "unclosed quote";
    *d = 0;
    return 0;
}

/*
 * A here-document's line, expanded as a body whose delimiter was not quoted is: the $
 * expansions a word has, a backslash before $, ` or \ taken as that character, and everything else -
 * quotes included - as it is.
 */
const char *p2sh_heredoc(const char *s, unsigned status, char *out, size_t room)
{
    char *d = out;
    const char *end = out + room - 1, *why;

    while (*s) {
        char c = *s++;
        if (c == '\\' && (*s == '$' || *s == '`' || *s == '\\')) {
            c = *s++;
        } else if (c == '$') {
            if ((why = dollar(&s, &d, end, status, 0)))
                return why;
            continue;
        }
        if (d == end) return "expanded line too long";
        *d++ = c;
    }
    *d = 0;
    return 0;
}

const char *p2sh_parse(const char *line, unsigned status, struct p2sh_pipeline *p)
{
    const char *s = line;
    char *d = p->words, *end = p->words + sizeof(p->words) - 1;
    struct p2sh_command *cmd;
    int redirect = 0;

    memset(p, 0, sizeof(*p));
    if (strlen(line) >= P2SH_LINE)
        return "line too long";
    while (space(*s)) ++s;
    if (!*s || *s == '#') return 0;
    p->count = 1;
    cmd = &p->command[0];
    while (*s) {
        char quote = 0, *word;
        int quoted = 0;
        while (space(*s)) ++s;
        if (!*s) break;
        /* 2> / 2>> stderr redirect (digit must not become argv). */
        if (*s == '2' && s[1] == '>') {
            if (redirect) return "missing redirect path";
            s += 2;
            if (*s == '>') {
                ++s;
                redirect = 'E'; /* 2>> */
            } else {
                redirect = 'e'; /* 2> */
            }
            continue;
        }
        if (operator(*s)) {
            char op = *s++;
            if (redirect) return "missing redirect path";
            if (op == '|') {
                if (!cmd->argc) return "missing command";
                if (p->count == P2SH_STAGES) return "too many pipeline stages";
                cmd = &p->command[p->count++];
            } else {
                if (op == '>' && *s == '>') {
                    ++s;
                    redirect = 'A'; /* append */
                } else if (*s == op) {
                    return "unsupported redirect";
                } else {
                    redirect = op;
                }
            }
            continue;
        }
        /*
         * "$@" (or a bare $@) as a whole word: each positional parameter becomes its own word, as POSIX
         * has it - none when there are none - so `for w in "$@"` and `f "$@"` see the arguments one by
         * one. Inside a longer word $@ still joins them with spaces.
         */
        if (!redirect && ((s[0] == '"' && s[1] == '$' && s[2] == '@' && s[3] == '"' &&
                           (!s[4] || space(s[4]) || operator(s[4]))) ||
                          (s[0] == '$' && s[1] == '@' && (!s[2] || space(s[2]) || operator(s[2]))))) {
            unsigned i;
            s += s[0] == '"' ? 4 : 2;
            for (i = 1; i < pos_argc; ++i) {
                const char *why = 0;
                if (cmd->argc == P2SH_ARGS) return "too many arguments";
                word = d;
                why = emit(&d, end, pos_argv[i]);
                if (why) return why;
                if (d == end) return "expanded line too long";
                *d++ = 0;
                if (cmd->argc < 32) cmd->quoted |= 1u << cmd->argc;     /* a parameter is not a glob */
                cmd->argv[cmd->argc++] = word;
            }
            continue;
        }
        word = d;
        while (*s && (quote || (!space(*s) && !operator(*s)))) {
            char c = *s++;
            if (c == '\'' || c == '"') {
                if (!quote) { quote = c; quoted = 1; continue; }
                if (quote == c) { quote = 0; continue; }
            }
            if (c == '\\' && quote != '\'') {
                if (!*s) return "trailing escape";
                c = *s++;
                if (c == '*' || c == '?' || c == '[')
                    quoted = 1;         /* an escaped wildcard is itself: the word is not a pattern */
            } else if (c == '$' && quote != '\'') {
                const char *why = dollar(&s, &d, end, status, 0);
                if (why) return why;
                continue;
            }
            if (d == end) return "expanded line too long";
            *d++ = c;
        }
        if (quote) return "unclosed quote";
        if (d == end) return "expanded line too long";
        *d++ = 0;
        if (redirect) {
            char **path;
            if (redirect == '<')
                path = &cmd->input;
            else if (redirect == 'e' || redirect == 'E')
                path = &cmd->errput;
            else
                path = &cmd->output;
            if (*path) return "duplicate redirect";
            if (!*word) return "empty redirect path";
            *path = word;
            if (redirect == 'A') cmd->append = 1;
            if (redirect == 'E') cmd->err_append = 1;
            redirect = 0;
        } else {
            if (cmd->argc == P2SH_ARGS) return "too many arguments";
            if (quoted && cmd->argc < 32) cmd->quoted |= 1u << cmd->argc;
            cmd->argv[cmd->argc++] = word;
        }
    }
    if (redirect) return "missing redirect path";
    if (!cmd->argc) return "missing command";
    return 0;
}
