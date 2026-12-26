/* Shared evaluator for arithmetic expansions, commands and loop clauses.
 * The cursor borrows the expanded input. Skipped branches are parsed but
 * never read or write variables and cannot cause division faults. */
#include "shell.h"
#include <ctype.h>
#include <limits.h>

typedef struct {
    const char *p, *error;
    unsigned depth;
} Arithmetic;

typedef struct {
    const char *text;
    int priority;
} Operator;

/* Longest spelling first. Priority 2 and exponentiation associate right. */
static const Operator operators[] = {
    {"<<=",2}, {">>=",2}, {"<<",11}, {">>",11}, {"**",14},
    {"<=",10}, {">=",10}, {"==",9}, {"!=",9}, {"&&",5}, {"||",4},
    {"+=",2}, {"-=",2}, {"*=",2}, {"/=",2}, {"%=",2},
    {"&=",2}, {"^=",2}, {"|=",2}, {"=",2}, {",",1}, {"?",3},
    {"|",6}, {"^",7}, {"&",8}, {"<",10}, {">",10},
    {"+",12}, {"-",12}, {"*",13}, {"/",13}, {"%",13}, {NULL,0}
};

static void skip_space(Arithmetic *a) {
    while (isspace((unsigned char)*a->p)) a->p++;
}

static const Operator *peek_op(Arithmetic *a) {
    skip_space(a);
    const Operator *op = operators;
    while (op->text && (op->text[0] != *a->p ||
           strncmp(a->p, op->text, strlen(op->text)))) op++;
    return op;
}

static long apply_op(Arithmetic *a, const char *op, long x, long y) {
    unsigned long u = (unsigned long)x, v = (unsigned long)y;
    unsigned shift = v % (sizeof(long) * CHAR_BIT);
    switch (op[0]) {
    case '+': return (long)(u + v);
    case '-': return (long)(u - v);
    case '*':
        if (op[1] != '*') return (long)(u * v);
        if (y < 0) { a->error = "negative exponent"; return 0; }
        unsigned long r = 1;
        for (; v; v >>= 1, u *= u) if (v & 1) r *= u;
        return (long)r;
    case '/': case '%':
        if (!y) { a->error = "division by zero"; return 0; }
        if (x == LONG_MIN && y == -1) return *op == '/' ? LONG_MIN : 0;
        return *op == '/' ? x / y : x % y;
    case '<': return op[1]=='<' ? (long)(u << shift) : op[1]=='=' ? x<=y : x<y;
    case '>': return op[1]=='>' ? x >> shift : op[1]=='=' ? x>=y : x>y;
    case '=': return op[1]=='=' ? x==y : y;
    case '!': return x!=y;
    case '&': return op[1]=='&' ? x && y : x & y;
    case '|': return op[1]=='|' ? x || y : x | y;
    case '^': return x ^ y;
    default: return y;  /* comma */
    }
}

static void store_number(Arithmetic *a, const char *name, long n) {
    Shell *sh = shell_get();
    for (int i = 0; i < sh->nvars; i++)
        if (sh->vars[i].readonly && !strcmp(sh->vars[i].name, name)) {
            a->error = "readonly variable";
            return;
        }
    char buf[32];
    snprintf(buf, sizeof buf, "%ld", n);
    sh_setenv(name, buf, 0);
}

static int step_op(const char *s) {
    return (*s == '+' || *s == '-') && s[1] == *s;
}

static long expression(Arithmetic *a, int min, int run) {
    if (a->error) return 0;
    if (a->depth >= 128) { a->error = "nesting limit"; return 0; }
    a->depth++;
    skip_space(a);
    char name[256] = "";
    long x = 0;
    int prefix = step_op(a->p) ? *a->p : 0;
    if (prefix) { a->p += 2; skip_space(a); }
    unsigned char c = *a->p;
    if (isalpha(c) || c == '_') {
        const char *start = a->p++;
        while (isalnum((unsigned char)*a->p) || *a->p == '_') a->p++;
        size_t n = a->p - start;
        if (n >= sizeof name) { a->error = "identifier too long"; goto end; }
        memcpy(name, start, n);
        skip_space(a);
        int postfix = step_op(a->p) ? *a->p : 0;
        if (postfix) a->p += 2;
        if (run && (*a->p != '=' || a->p[1] == '=' || prefix || postfix)) {
            char *s = sh_getenv(name);
            if (!s && shell_get()->opt_nounset) a->error = "unbound variable";
            if (s) x = strtol(s, NULL, 0);
        }
        if (prefix || postfix) {
            if (prefix && postfix) a->error = "invalid increment";
            long next = (long)((unsigned long)x + ((prefix|postfix)=='+' ? 1UL : -1UL));
            if (run && !a->error) store_number(a, name, next);
            if (prefix) x = next;
            name[0] = 0;
        }
    } else if (prefix) {
        a->error = "expected variable";
    } else if (c == '(') {
        a->p++;
        x = expression(a, 1, run);
        skip_space(a);
        if (*a->p == ')') a->p++;
        else a->error = "expected )";
    } else if (isdigit(c)) {
        char *end;
        x = strtol(a->p, &end, 0);
        a->p = end;
    } else if (c && strchr("+-!~", c)) {
        a->p++;
        x = expression(a, 15, run);
        if (c == '-') x = (long)(0UL - (unsigned long)x);
        if (c == '!') x = !x;
        if (c == '~') x = ~x;
    } else a->error = "expected operand";

    while (!a->error) {
        const Operator *op = peek_op(a);
        int prec = op->priority;
        if (prec < min) break;
        a->p += strlen(op->text);
        if (prec == 3) {
            long yes = expression(a, 1, run && x);
            skip_space(a);
            if (*a->p != ':') { a->error = "expected :"; break; }
            a->p++;
            long no = expression(a, 3, run && !x);
            x = x ? yes : no;
        } else {
            if (prec == 2 && !*name) { a->error = "invalid assignment"; break; }
            int active = run && !(prec == 4 && x) && !(prec == 5 && !x);
            long y = expression(a, prec + (prec != 2 && prec != 14), active);
            if (run && !a->error) {
                x = apply_op(a, op->text, x, y);
                if (prec == 2 && !a->error) store_number(a, name, x);
            }
        }
        name[0] = 0;
    }
end:
    a->depth--;
    return x;
}

int arithmetic_eval(const char *source, long empty, long *result) {
    Shell *sh = shell_get();
    if (sh->arith_depth >= 64) {
        fprintf(stderr, "besh: arithmetic expansion nesting limit\n");
        return -1;
    }
    sh->arith_depth++;
    char *expanded = strchr(source, '$') ? expand_string(source) : NULL;
    sh->arith_depth--;
    Arithmetic a = {.p = expanded ? expanded : source};
    skip_space(&a);
    *result = *a.p && !sh->exit_request ? expression(&a, 1, 1) : empty;
    skip_space(&a);
    if (!a.error && *a.p) a.error = "unexpected token";
    if (a.error) fprintf(stderr, "besh: arithmetic: %s near %.32s\n", a.error, a.p);
    free(expanded);
    return a.error || sh->exit_request ? -1 : 0;
}

/* Return the first of the two closing parens. Keep nested substitutions
 * together so the caller can expand them afresh on each loop iteration. */
const char *arithmetic_end(const char *s) {
    int level = 0, quote = 0;
    for (; *s; s++) {
        if (*s == '\\' && s[1] && quote != 39) { s++; continue; }
        if (quote) { if (*s == quote) quote = 0; continue; }
        if (*s == 39 || *s == '"') { quote = *s; continue; }
        if (*s == '(') level++;
        if (*s == ')') {
            if (!level) return s[1] == ')' ? s : NULL;
            level--;
        }
    }
    return NULL;
}
