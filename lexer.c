/* ================================================================
 *  lexer.c — tokenizer for besh
 *
 *  Breaks input into tokens: words, operators (|, &&, ||, ;, &,
 *  <, >, >>, <<, (, )), handles single/double quotes,
 *  backslash escapes, and here-documents.
 * ================================================================ */

#include "lexer.h"
#include <limits.h>
#include <errno.h>

Lexer *lexer_new(const char *input) {
    Lexer *l = sh_malloc(sizeof(Lexer));
    l->input = input;
    l->pos = 0;
    l->len = strlen(input);
    l->quiet = 0;
    l->lineno = 1;
    l->token_type = 0;
    l->token_text = NULL;
    l->token_quoted = 0;
    l->token_escaped = 0;
    l->token_fd = -1;
    l->syntax_error = 0;
    return l;
}

void lexer_free(Lexer *l) {
    if (!l) return;
    free(l->token_text);
    free(l);
}

/* ---- helpers ------------------------------------------------- */

static void lexer_skip_whitespace(Lexer *l) {
    while (l->pos < l->len) {
        int c = (unsigned char)l->input[l->pos];
        if (c == '\\' && l->pos + 1 < l->len && l->input[l->pos + 1] == '\n') {
            l->pos += 2;
            l->lineno++;
            continue;
        }
        if (c != ' ' && c != '\t') break;
        l->pos++;
    }
}

static void lexer_skip_comment(Lexer *l) {
    while (l->pos < l->len && l->input[l->pos] != '\n')
        l->pos++;
}

/* Characters that must be protected with a backslash in the token text so
 * that a later stage (expand_string / brace / glob) treats them literally. */
static int lex_protect(int c) {
    return c == '$' || c == '`' || c == '"' || c == '\'' || c == '\\' ||
           c == '~' || c == '*' || c == '?' || c == '[' || c == ']' ||
           c == '{' || c == '}';
}

/* variable-name characters following '$' */
static int lex_name_start(int c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
static int lex_name_char(int c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

static void lex_grow(char **buf, int *cap, int need) {
    if (need > *cap) {
        while (*cap < need) *cap *= 2;
        *buf = sh_realloc(*buf, *cap);
    }
}

/* append one char verbatim */
static void lex_append_raw(char **buf, int *len, int *cap, int c) {
    lex_grow(buf, cap, *len + 2);
    (*buf)[(*len)++] = (char)c;
}

/* append one char, escaping it if it is special to a later stage */
static void lex_append(char **buf, int *len, int *cap, int c) {
    int esc = lex_protect(c);
    lex_grow(buf, cap, *len + (esc ? 3 : 2));
    if (esc) (*buf)[(*len)++] = '\\';
    (*buf)[(*len)++] = (char)c;
}

/* Emit `$name` as `${name}` and advance past the name.  This keeps a
 * variable name from absorbing characters that live in a following,
 * separate quoted segment — bash ends the name at the closing quote
 * (e.g. 'a'"$a"'b' must yield axb, not a + $ab). */
static void lex_emit_dollar_name(Lexer *l, char **buf, int *blen, int *bcap) {
    int j = l->pos + 1;
    while (j < l->len && lex_name_char((unsigned char)l->input[j])) j++;
    lex_append_raw(buf, blen, bcap, '$');
    lex_append_raw(buf, blen, bcap, '{');
    for (int k = l->pos + 1; k < j; k++)
        lex_append_raw(buf, blen, bcap, (unsigned char)l->input[k]);
    lex_append_raw(buf, blen, bcap, '}');
    l->pos = j;
}

/* Emit the single-character special parameter following `$` ($? $$ $# $!
 * $* $@ $- $0..$9) verbatim, escaping only the `$` itself.
 *
 * These must NOT be fed to the generic "escape every protected character"
 * path: `?` * is glob-special and would be written as `\?`, which the
 * parameter-expansion scanner then fails to recognise as the `$?`
 * parameter — it sees `$` followed by a backslash, takes no name at all,
 * and the whole thing later unescapes back to a literal `$?`.  Emitting
 * `$?` untouched keeps the two characters adjacent all the way to the
 * expansion stage.  Returns 1 when a special parameter was consumed. */
static int lex_emit_special_param(Lexer *l, char **buf, int *blen, int *bcap) {
    if (l->pos + 1 >= l->len) return 0;
    char c = l->input[l->pos + 1];
    if (c != '?' && c != '$' && c != '#' && c != '!'
        && c != '*' && c != '@' && c != '-')
        return 0;
    lex_append_raw(buf, blen, bcap, '$');
    lex_append_raw(buf, blen, bcap, c);
    l->pos += 2;
    return 1;
}

/* Copy a whole `$(...)` / `$((...))` substitution verbatim and advance past
 * it.  The text is re-parsed by command substitution later, so it must not
 * be escape-mangled here (quotes and backslashes inside are meaningful). */
static void lex_copy_dollar_paren(Lexer *l, char **buf, int *blen, int *bcap) {
    int start = l->pos;
    int i = l->pos + 2;              /* skip '$(' */
    int depth = 1;
    if (i < l->len && l->input[i] == '(') { i++; depth = 2; }  /* $(( */
    while (i < l->len && depth > 0) {
        char d = l->input[i];
        if (d == '\\' && i + 1 < l->len) { i += 2; continue; }
        if (d == '\'') {
            i++;
            while (i < l->len && l->input[i] != '\'') i++;
            if (i < l->len) i++;
            continue;
        }
        if (d == '"') {
            i++;
            while (i < l->len && l->input[i] != '"') {
                if (l->input[i] == '\\' && i + 1 < l->len) i++;
                i++;
            }
            if (i < l->len) i++;
            continue;
        }
        if (d == '(') depth++;
        else if (d == ')') { depth--; if (depth == 0) { i++; break; } }
        i++;
    }
    if (depth) {
        l->syntax_error = 1;
        if (!l->quiet) fprintf(stderr, "besh: line %d: unterminated substitution\n", l->lineno);
    }
    for (int k = start; k < i; k++)
        lex_append_raw(buf, blen, bcap, (unsigned char)l->input[k]);
    l->pos = i;
}

/* Process substitution: <(list)  >(list)
 *
 * bash replaces the whole construct with a pathname (/dev/fd/N) that the
 * command can open; the list runs asynchronously in a child with a pipe
 * wired accordingly.  We cannot wire up the child at lex time (the fd is
 * only known once the command actually runs), so the construct is carried
 * through the lexer/parser verbatim as a *word* whose first character is
 * the marker \002 (for <(...)) or \003 (for >(...)).  The expansion stage
 * recognizes the marker and performs the fork.  Copying it as one word
 * also keeps the inner list's spaces, pipes and redirections from being
 * split by the ordinary word reader.
 *
 * Returns non-zero and advances past the construct when one is found at
 * the current position. */
static int lex_process_sub(Lexer *l, char **buf, int *blen, int *bcap) {
    if (l->pos + 1 >= l->len) return 0;
    char opener = l->input[l->pos];
    if ((opener != '<' && opener != '>') || l->input[l->pos + 1] != '(')
        return 0;

    int i = l->pos + 2;               /* skip '<(' or '>(' */
    int depth = 1;
    while (i < l->len && depth > 0) {
        char d = l->input[i];
        if (d == '\\' && i + 1 < l->len) { i += 2; continue; }
        if (d == '\'') {
            i++;
            while (i < l->len && l->input[i] != '\'') i++;
            if (i < l->len) i++;
            continue;
        }
        if (d == '"') {
            i++;
            while (i < l->len && l->input[i] != '"') {
                if (l->input[i] == '\\' && i + 1 < l->len) i++;
                i++;
            }
            if (i < l->len) i++;
            continue;
        }
        if (d == '(') depth++;
        else if (d == ')') { depth--; if (depth == 0) { i++; break; } }
        i++;
    }
    if (depth != 0) {
        l->syntax_error = 1;
        if (!l->quiet) fprintf(stderr, "besh: unterminated process substitution\n");
        return 0;
    }

    /* marker + the whole `X(...)` construct, kept verbatim */
    lex_append_raw(buf, blen, bcap, (unsigned char)(opener == '<' ? '\002' : '\003'));
    for (int k = l->pos; k < i; k++)
        lex_append_raw(buf, blen, bcap, (unsigned char)l->input[k]);
    l->pos = i;
    l->token_quoted = 1;              /* never glob/split the placeholder */
    return 1;
}

/* Copy a whole `${ ... }` parameter expansion verbatim and advance past it.
 * This keeps the whole expansion as one word unit: characters that would
 * otherwise terminate a word (space, &, ;, |, (, ), /, #, %) are allowed
 * inside the braces.  Brace pairing honours nested `${ }`, backslash
 * escapes and quotes. */
static void lex_copy_dollar_brace(Lexer *l, char **buf, int *blen, int *bcap) {
    int start = l->pos;
    int i = l->pos + 2;              /* skip '${' */
    int depth = 1;
    while (i < l->len && depth > 0) {
        char d = l->input[i];
        if (d == '\\' && i + 1 < l->len) { i += 2; continue; }
        if (d == '\'') {
            i++;
            while (i < l->len && l->input[i] != '\'') i++;
            if (i < l->len) i++;
            continue;
        }
        if (d == '"') {
            i++;
            while (i < l->len && l->input[i] != '"') {
                if (l->input[i] == '\\' && i + 1 < l->len) i++;
                i++;
            }
            if (i < l->len) i++;
            continue;
        }
        if (d == '$' && i + 1 < l->len && l->input[i + 1] == '{') { depth++; i += 2; continue; }
        if (d == '}') { depth--; if (depth == 0) { i++; break; } }
        i++;
    }
    if (depth) {
        l->syntax_error = 1;
        if (!l->quiet) fprintf(stderr, "besh: line %d: unterminated substitution\n", l->lineno);
    }
    for (int k = start; k < i; k++)
        lex_append_raw(buf, blen, bcap, (unsigned char)l->input[k]);
    l->pos = i;
}

/* Detect an array-assignment literal `name[...]+?=(...)` starting at the
 * current position.  Returns the end offset (just past the closing paren)
 * or -1 if this is not an array literal. */
static int lex_array_literal_end(Lexer *l) {
    int i = l->pos;
    if (i >= l->len || !lex_name_start((unsigned char)l->input[i])) return -1;
    i++;
    while (i < l->len && lex_name_char((unsigned char)l->input[i])) i++;
    if (i < l->len && l->input[i] == '[') {
        int j = i + 1;
        while (j < l->len && l->input[j] != ']' && l->input[j] != '\n') j++;
        if (j >= l->len || l->input[j] != ']') return -1;
        i = j + 1;
    }
    if (i < l->len && l->input[i] == '+') i++;
    if (i >= l->len || l->input[i] != '=') return -1;
    i++;
    if (i >= l->len || l->input[i] != '(') return -1;
    int depth = 0, j = i;
    while (j < l->len) {
        char d = l->input[j];
        if (d == '\\' && j + 1 < l->len) { j += 2; continue; }
        if (d == '\'') {
            j++;
            while (j < l->len && l->input[j] != '\'') j++;
            if (j < l->len) j++;
            continue;
        }
        if (d == '"') {
            j++;
            while (j < l->len && l->input[j] != '"') {
                if (l->input[j] == '\\' && j + 1 < l->len) j++;
                j++;
            }
            if (j < l->len) j++;
            continue;
        }
        if (d == '(') depth++;
        else if (d == ')') { depth--; if (depth == 0) return j + 1; }
        j++;
    }
    return -1;
}

/* read a single-quoted string: '...'
 * Every character is literal, so each special character is backslash-
 * protected in the returned text (quote semantics survive until expansion). */
static char *read_single_quoted(Lexer *l) {
    l->pos++;  /* skip opening ' */
    int blen = 0, bcap = 64;
    char *buf = sh_malloc(bcap);

    while (l->pos < l->len && l->input[l->pos] != '\'') {
        if (l->input[l->pos] == '\n') l->lineno++;
        lex_append(&buf, &blen, &bcap, (unsigned char)l->input[l->pos]);
        l->pos++;
    }
    if (l->pos < l->len) l->pos++;  /* skip closing ' */
    else {
        if (!l->quiet) fprintf(stderr, "besh: unterminated single-quoted string\n");
        l->syntax_error = 1;
    }
    buf[blen] = '\0';
    return buf;
}

/* read a double-quoted string: " ... "
 * `$` and backtick stay unescaped (expansion still happens), while the
 * other special characters are backslash-protected so that they are not
 * expanded, globbed or otherwise reinterpreted later. */
static char *read_double_quoted(Lexer *l) {
    l->pos++;  /* skip opening " */
    int blen = 0, bcap = 64;
    int closed = 0;
    int var_depth = 0;   /* nesting of $ { ... } */
    int prev_dollar = 0;
    char *buf = sh_malloc(bcap);

    while (l->pos < l->len) {
        char c = l->input[l->pos];
        if (c == '"') { l->pos++; closed = 1; break; }
        /* Inside ${ ... }: copy raw so that subscripts ([@], [*]), slashes,
         * '&', '#', '%', spaces and escapes survive verbatim until the
         * parameter-expansion stage. */
        if (var_depth > 0) {
            if (c == '\\' && l->pos + 1 < l->len) {
                lex_append_raw(&buf, &blen, &bcap, '\\');
                lex_append_raw(&buf, &blen, &bcap,
                               (unsigned char)l->input[l->pos + 1]);
                if (l->input[l->pos + 1] == '\n') l->lineno++;
                l->pos += 2;
                continue;
            }
            if (c == '$' && l->pos + 1 < l->len && l->input[l->pos + 1] == '{') {
                lex_append_raw(&buf, &blen, &bcap, '$');
                lex_append_raw(&buf, &blen, &bcap, '{');
                var_depth++;
                l->pos += 2;
                continue;
            }
            if (c == '}') {
                lex_append_raw(&buf, &blen, &bcap, '}');
                var_depth--;
                l->pos++;
                continue;
            }
            if (c == '\n') l->lineno++;
            lex_append_raw(&buf, &blen, &bcap, (unsigned char)c);
            l->pos++;
            continue;
        }
        if (c == '\\') {
            l->pos++;
            prev_dollar = 0;
            if (l->pos < l->len) {
                char n = l->input[l->pos];
                if (n == '$' || n == '`' || n == '"' || n == '\\') {
                    lex_append(&buf, &blen, &bcap, (unsigned char)n);
                    l->pos++;
                } else if (n == '\n') {
                    l->pos++; l->lineno++;  /* line continuation */
                } else {
                    /* backslash is literal here */
                    lex_append(&buf, &blen, &bcap, '\\');
                    lex_append(&buf, &blen, &bcap, (unsigned char)n);
                    l->pos++;
                }
            } else {
                lex_append(&buf, &blen, &bcap, '\\');
            }
            continue;
        }
        if (c == '\n') l->lineno++;

        /* $(...) / $((...)) must be copied verbatim (re-parsed later) */
        if (c == '$' && l->pos + 1 < l->len && l->input[l->pos + 1] == '(') {
            lex_copy_dollar_paren(l, &buf, &blen, &bcap);
            prev_dollar = 0;
            continue;
        }
        /* keep `$name` self-delimiting */
        if (c == '$' && l->pos + 1 < l->len &&
            lex_name_start((unsigned char)l->input[l->pos + 1])) {
            lex_emit_dollar_name(l, &buf, &blen, &bcap);
            prev_dollar = 0;
            continue;
        }
        /* $? $$ $# $! $* $@ $- — copy the pair, never escape the second */
        if (c == '$' && lex_emit_special_param(l, &buf, &blen, &bcap)) {
            prev_dollar = 0;
            continue;
        }
        if (c == '$') {                     /* ${...}, $(, ... */
            lex_append_raw(&buf, &blen, &bcap, '$');
            prev_dollar = 1;
            l->pos++;
            continue;
        }
        if (c == '`') {
            lex_append_raw(&buf, &blen, &bcap, '`');
            prev_dollar = 0;
            l->pos++;
            continue;
        }
        /* $* is a special parameter, not a glob */
        if (prev_dollar && c == '*') {
            lex_append_raw(&buf, &blen, &bcap, '*');
            prev_dollar = 0;
            l->pos++;
            continue;
        }
        if (c == '{') {
            if (prev_dollar) { lex_append_raw(&buf, &blen, &bcap, '{'); var_depth++; }
            else             { lex_append(&buf, &blen, &bcap, '{'); }
            prev_dollar = 0;
            l->pos++;
            continue;
        }
        if (c == '}') {
            if (var_depth > 0) { lex_append_raw(&buf, &blen, &bcap, '}'); var_depth--; }
            else               { lex_append(&buf, &blen, &bcap, '}'); }
            prev_dollar = 0;
            l->pos++;
            continue;
        }
        lex_append(&buf, &blen, &bcap, (unsigned char)c);
        prev_dollar = 0;
        l->pos++;
    }
    buf[blen] = '\0';
    if (!closed) {
        if (!l->quiet) fprintf(stderr, "besh: unterminated double-quoted string\n");
        l->syntax_error = 1;
    }
    return buf;
}

/* read a word token: contiguous sequence of non-special, non-whitespace chars.
 * stops at whitespace or special characters, unless quoted/escaped. */
static char *read_word(Lexer *l) {
    char *buf = sh_malloc(1024);
    int blen = 0, bcap = 1024;

    while (l->pos < l->len) {
        char c = l->input[l->pos];

        /* whitespace ends word */
        /* ANSI-C quotes are decoded here, before parameter expansion. */
        if (c == '$' && l->input[l->pos+1] == 39) {
            l->pos += 2;
            l->token_quoted = 1;
            int nul = 0;
            while (l->pos < l->len && l->input[l->pos] != 39) {
                int v = (unsigned char)l->input[l->pos++];
                if (v == '\\' && l->pos < l->len) {
                    v = (unsigned char)l->input[l->pos++];
                    const char *esc = "abefnrtvE";
                    const char *p = strchr(esc, v);
                    if (p) v = "\a\b\033\f\n\r\t\v\033"[p-esc];
                    else if (v == 'x' || (v >= '0' && v <= '7')) {
                        int radix = v == 'x' ? 16 : 8;
                        if (radix == 8) l->pos--;
                        int code = 0, digits = 0;
                        while (digits < (radix == 8 ? 3 : 2) && l->pos < l->len) {
                            int ch = l->input[l->pos];
                            int d = ch >= '0' && ch <= '9' ? ch-'0' :
                                    ch >= 'a' && ch <= 'f' ? ch-'a'+10 :
                                    ch >= 'A' && ch <= 'F' ? ch-'A'+10 : 16;
                            if (d >= radix) break;
                            code = code * radix + d;
                            digits++;
                            l->pos++;
                        }
                        if (digits) v = code & 255;
                        else if (!nul) lex_append(&buf, &blen, &bcap, '\\');
                    } else if (!nul && v != 39 && v != '"' && v != '\\' && v != '?')
                        lex_append(&buf, &blen, &bcap, '\\');
                }
                if (!v) nul = 1;
                if (!nul) lex_append(&buf, &blen, &bcap, v);
            }
            if (l->pos < l->len) l->pos++;
            else { l->syntax_error = 1; if (!l->quiet) fprintf(stderr, "besh: unterminated ANSI-C quote\n"); }
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\n') break;

        /* handle $(...) and $((...)) before the special-char check,
         * since '(' would otherwise split the word */
        if (c == '$' && l->pos + 1 < l->len && l->input[l->pos + 1] == '(') {
            lex_copy_dollar_paren(l, &buf, &blen, &bcap);
            continue;
        }

        /* process substitution <(...) / >(...) — one opaque word */
        if ((c == '<' || c == '>') && l->pos + 1 < l->len &&
            l->input[l->pos + 1] == '(') {
            if (lex_process_sub(l, &buf, &blen, &bcap)) continue;
        }

        /* handle backtick command substitution inside a word */
        if (c == '`') {
            int start = l->pos;
            l->pos++;                          /* skip opening backtick */
            while (l->pos < l->len && l->input[l->pos] != '`') {
                if (l->input[l->pos] == '\\' && l->pos + 1 < l->len)
                    l->pos++;
                if (l->pos < l->len) l->pos++;
            }
            if (l->pos < l->len) l->pos++;    /* skip closing backtick */
            int sublen = l->pos - start;
            while (blen + sublen + 2 >= bcap) { bcap *= 2; buf = sh_realloc(buf, bcap); }
            memcpy(buf + blen, l->input + start, sublen);
            blen += sublen;
            continue;
        }

        /* handle ${...} before the special-char check: the whole parameter
         * expansion must stay one word even if it contains spaces, &, ;,
         * |, (, ), /, #, % ... */
        if (c == '$' && l->pos + 1 < l->len && l->input[l->pos + 1] == '{') {
            lex_copy_dollar_brace(l, &buf, &blen, &bcap);
            continue;
        }

        /* special characters end word (but are returned separately) */
        if (sh_is_special_char(c) && !(c == '\n' || c == '\0')) break;

        /* handle backslash escape: the escaped char is literal, so protect
         * it in the token text if a later stage would treat it specially */
        if (c == '\\') {
            l->pos++;
            if (l->pos < l->len) {
                char n = l->input[l->pos];
                if (n == '\n') {
                    l->pos++; l->lineno++; continue;  /* line continuation */
                }
                if (lex_protect((unsigned char)n))
                    lex_append(&buf, &blen, &bcap, (unsigned char)n);
                else
                    lex_append_raw(&buf, &blen, &bcap, (unsigned char)n);
                l->token_escaped = 1;   /* `\X` in a word: see <<\EOF */
                l->pos++;
            }
            continue;
        }

        /* handle quotes inside words (no space before/after) */
        if (c == '\'') {
            char *inner = read_single_quoted(l);
            int ilen = strlen(inner);
            lex_grow(&buf, &bcap, blen + ilen + 1);
            memcpy(buf + blen, inner, ilen);
            blen += ilen;
            free(inner);
            l->token_quoted = 1;
            continue;
        }
        if (c == '"') {
            char *inner = read_double_quoted(l);
            int ilen = strlen(inner);
            lex_grow(&buf, &bcap, blen + ilen + 1);
            memcpy(buf + blen, inner, ilen);
            blen += ilen;
            free(inner);
            l->token_quoted = 1;
            continue;
        }

        /* keep `$name` self-delimiting (see lex_emit_dollar_name) */
        if (c == '$' && l->pos + 1 < l->len &&
            lex_name_start((unsigned char)l->input[l->pos + 1])) {
            lex_emit_dollar_name(l, &buf, &blen, &bcap);
            continue;
        }
        /* $? $$ $# $! $* $@ $- — copy the pair, never escape the second */
        if (c == '$' && lex_emit_special_param(l, &buf, &blen, &bcap))
            continue;

        if (blen + 2 >= bcap) { bcap *= 2; buf = sh_realloc(buf, bcap); }
        buf[blen++] = l->input[l->pos++];
    }
    buf[blen] = '\0';
    return buf;
}

/* read here-document content */
/* Read a here-document body.
 *
 * Two callers exist and they arrive with `l` in different places:
 *
 *   - the historical in-line case, where the lexer stopped just after the
 *     `<<DELIM` word: the rest of the current line must be skipped before
 *     the body starts;
 *   - the deferred case used by parse_redirection, where the whole command
 *     line has already been consumed and `l->pos` sits at the newline that
 *     ends it (or just past it).
 *
 * `line_consumed` selects between the two, so the body is located the same
 * way regardless of when the read happens.  Every `<<` on a line is read
 * this way, in declaration order, which is what makes `cat <<A <<B` work. */
char *lexer_heredoc_ex(Lexer *l, const char *delim, int strip_tabs,
                       int line_consumed) {
    char *buf = sh_malloc(HEREDOC_BUF);
    int blen = 0, bcap = HEREDOC_BUF;
    int dlen = strlen(delim);

    /* advance past << or <<- and the delimiter, and the newline that ends
     * the command line on which the here-document was declared */
    if (!line_consumed) {
        while (l->pos < l->len && l->input[l->pos] != '\n')
            l->pos++;
        if (l->pos < l->len) l->pos++;  /* skip newline */
    }

    while (l->pos < l->len) {
        /* start of a line */

        if (strip_tabs) {
            while (l->pos < l->len && l->input[l->pos] == '\t')
                l->pos++;
        }

        /* check if this line matches the delimiter */
        int match = 1;
        int peek = l->pos;
        for (int i = 0; i < dlen; i++) {
            if (peek + i >= l->len || l->input[peek + i] != delim[i]) {
                match = 0;
                break;
            }
        }
        /* delimiter must be followed by newline or EOF */
        if (match) {
            int after = peek + dlen;
            if (after >= l->len || l->input[after] == '\n') {
                l->pos = after;
                buf[blen] = '\0';
                return buf;
            }
        }

        /* copy this line */
        while (l->pos < l->len && l->input[l->pos] != '\n') {
            if (blen + 2 >= bcap) { bcap *= 2; buf = sh_realloc(buf, bcap); }
            buf[blen++] = l->input[l->pos++];
        }
        if (blen + 2 >= bcap) { bcap *= 2; buf = sh_realloc(buf, bcap); }
        buf[blen++] = '\n';
        if (l->pos < l->len) l->pos++;  /* skip newline */
    }

    /* EOF reached without delimiter */
    buf[blen] = '\0';
    if (!l->quiet) fprintf(stderr, "besh: warning: here-document at line %d delimited by "
            "end-of-file (wanted `%s')\n", l->lineno, delim);
    return buf;
}

/* In-line form: the lexer is still sitting on the `<<DELIM` word of the
 * current line, so the body starts after that line's newline. */
char *lexer_heredoc(Lexer *l, const char *delim, int strip_tabs) {
    return lexer_heredoc_ex(l, delim, strip_tabs, 0);
}

/* ================================================================
 *  MAIN LEXER — lexer_next()
 *
 *  Returns the next token type.  The token text is stored in
 *  l->token_text (caller should NOT free it — it is owned by the
 *  lexer and overwritten on next call).
 * ================================================================ */

/* Scan a whole `[[ ... ]]` condition into l->token_text.
 *
 * The text kept is everything BETWEEN the brackets, verbatim (no
 * unescaping, no quoting removal) — builtin_test re-parses it.  Nesting
 * of `(`/`)` is tracked so a `]]` inside a parenthesised sub-condition is
 * not mistaken for the terminator, and quotes suspend all matching.
 * A missing `]]` is reported and the rest of the input is consumed, which
 * keeps the REPL from spinning on an unrecoverable token. */
static void lex_double_bracket(Lexer *l) {
    l->pos += 2;                    /* skip '[[' */

    char *buf = sh_malloc(256);
    int blen = 0, bcap = 256;
    int depth = 0;

    for (;;) {
        /* Look past any blanks: they are only real separators when they
         * sit between two operands.  Leading padding (right after `[[`)
         * and trailing padding (before `]]`) must be dropped, and blanks
         * must never be inserted between the characters of one operand. */
        int probe = l->pos;
        while (probe < l->len &&
               (l->input[probe] == ' ' || l->input[probe] == '\t'))
            probe++;
        int skipped_blanks = (probe > l->pos);

        if (probe >= l->len) {
            l->syntax_error = 1;
            if (!l->quiet) fprintf(stderr, "besh: [[: missing `]]'\n");
            break;
        }
        if (l->input[probe] == '\n') { l->pos = probe + 1; l->lineno++; continue; }

        /* `]]` at nesting depth zero closes the condition */
        if (depth == 0 && l->input[probe] == ']' &&
            probe + 1 < l->len && l->input[probe + 1] == ']') {
            l->pos = probe + 2;
            break;
        }

        /* a real operand separator: emit exactly one space, and only if
         * something has already been written */
        if (skipped_blanks && blen > 0)
            lex_append_raw(&buf, &blen, &bcap, ' ');
        l->pos = probe;

        char d = l->input[l->pos];
        if (d == '\\' && l->pos + 1 < l->len) {
            lex_append_raw(&buf, &blen, &bcap, '\\');
            lex_append_raw(&buf, &blen, &bcap, (unsigned char)l->input[l->pos + 1]);
            l->pos += 2;
            continue;
        }
        if (d == '\'') {                 /* single quotes: keep verbatim    */
            lex_append_raw(&buf, &blen, &bcap, '\'');
            l->pos++;
            while (l->pos < l->len && l->input[l->pos] != '\'') {
                lex_append_raw(&buf, &blen, &bcap, (unsigned char)l->input[l->pos]);
                l->pos++;
            }
            if (l->pos < l->len) { lex_append_raw(&buf, &blen, &bcap, '\''); l->pos++; }
            l->token_quoted = 1;
            continue;
        }
        if (d == '"') {                  /* double quotes: keep verbatim    */
            lex_append_raw(&buf, &blen, &bcap, '"');
            l->pos++;
            while (l->pos < l->len && l->input[l->pos] != '"') {
                if (l->input[l->pos] == '\\' && l->pos + 1 < l->len) {
                    lex_append_raw(&buf, &blen, &bcap, '\\');
                    lex_append_raw(&buf, &blen, &bcap, (unsigned char)l->input[l->pos + 1]);
                    l->pos += 2;
                    continue;
                }
                lex_append_raw(&buf, &blen, &bcap, (unsigned char)l->input[l->pos]);
                l->pos++;
            }
            if (l->pos < l->len) { lex_append_raw(&buf, &blen, &bcap, '"'); l->pos++; }
            continue;
        }
        if (d == '(') { depth++; l->token_quoted = 1; }
        else if (d == ')') { if (depth > 0) depth--; l->token_quoted = 1; }
        lex_append_raw(&buf, &blen, &bcap, (unsigned char)d);
        l->pos++;
    }

    buf[blen] = '\0';
    /* Prefix the condition with a marker so builtin_test can tell a
     * `[[ expr ]]` word apart from a plain argument.  The marker is a
     * control character that cannot appear in normal shell input. */
    {
        char *marked = sh_malloc((size_t)blen + 2);
        marked[0] = '\001';
        memcpy(marked + 1, buf, (size_t)blen + 1);
        free(buf);
        l->token_text = marked;
    }
    l->token_type = TOK_WORD;
}

int lexer_next(Lexer *l) {
    free(l->token_text);
    l->token_text = NULL;
    l->token_quoted = 0;
    l->token_escaped = 0;
    l->token_fd = -1;

    lexer_skip_whitespace(l);

    /* skip comments (lines starting with #, but not $# or # inside words) */
    if (l->pos < l->len && l->input[l->pos] == '#') {
        lexer_skip_comment(l);
        lexer_skip_whitespace(l);
    }

    if (l->pos >= l->len) {
        l->token_type = TOK_EOF;
        l->token_text = sh_strdup("");
        return TOK_EOF;
    }

    char c = l->input[l->pos];

    /* `[[ ... ]]` — a single compound token.
     * The body is scanned as one word here because the operators inside
     * (`<`, `>`, `&&`, `||`, `(`, `)`) are shell metacharacters that must
     * NOT be interpreted as redirection / control operators.  The parser
     * receives it as one word whose text is the condition, and builtin_test
     * evaluates it.  Whitespace inside is preserved so the evaluator can
     * tokenise it itself. */
    if (c == '[' && l->pos + 1 < l->len && l->input[l->pos + 1] == '[' &&
        (l->pos + 2 >= l->len ||
         l->input[l->pos + 2] == ' ' || l->input[l->pos + 2] == '\t' ||
         l->input[l->pos + 2] == '\n')) {
        lex_double_bracket(l);
        l->token_type = TOK_WORD;
        return TOK_WORD;
    }

    /* newline — return as TOK_NEWLINE, but skip consecutive ones */
    if (c == '\n') {
        l->pos++;
        l->lineno++;
        /* skip extra newlines */
        while (l->pos < l->len && l->input[l->pos] == '\n') {
            l->pos++;
            l->lineno++;
        }
        l->token_type = TOK_NEWLINE;
        l->token_text = sh_strdup("\n");
        return TOK_NEWLINE;
    }

    /* semicolon or ;; (case separator) */
    if (c == ';') {
        l->pos++;
        if (l->pos < l->len && l->input[l->pos] == ';') {
            l->pos++;
            l->token_type = TOK_DSEMI;
            l->token_text = sh_strdup(";;");
            return TOK_DSEMI;
        }
        l->token_type = TOK_SEMI;
        l->token_text = sh_strdup(";");
        return TOK_SEMI;
    }

    /* ampersand: &, &&, &>, >& */
    if (c == '&') {
        l->pos++;
        if (l->pos < l->len && l->input[l->pos] == '&') {
            l->pos++;
            l->token_type = TOK_AND;
            l->token_text = sh_strdup("&&");
            return TOK_AND;
        }
        if (l->pos < l->len && l->input[l->pos] == '>') {
            l->pos++;
            l->token_type = TOK_BOTHREDIR;
            l->token_text = sh_strdup("&>");
            return TOK_BOTHREDIR;
        }
        l->token_type = TOK_BG;
        l->token_text = sh_strdup("&");
        return TOK_BG;
    }

    /* pipe: |, || */
    if (c == '|') {
        l->pos++;
        if (l->pos < l->len && l->input[l->pos] == '|') {
            l->pos++;
            l->token_type = TOK_OR;
            l->token_text = sh_strdup("||");
            return TOK_OR;
        }
        l->token_type = TOK_PIPE;
        l->token_text = sh_strdup("|");
        return TOK_PIPE;
    }

    /* process substitution: <(...) / >(...)
     * Must be tested before the redirection branches below, since both
     * start with the same characters.  read_word() copies the whole
     * construct verbatim and marks it with a leading \002 / \003. */
    if ((c == '<' || c == '>') && l->pos + 1 < l->len &&
        l->input[l->pos + 1] == '(') {
        int save = l->pos;
        l->token_text = read_word(l);
        if (l->token_text[0] == '\002' || l->token_text[0] == '\003') {
            l->token_type = TOK_WORD;
            return TOK_WORD;
        }
        /* not a real substitution (unterminated) — rewind and let the
         * redirection branches handle it */
        free(l->token_text);
        l->token_text = NULL;
        l->pos = save;
    }

    /* generic fd-prefixed redirection: N>, N>>, N<, N>&, N<&, N>|
     * (`2>` and `2>>` are covered here too — they are just N=2, and are
     * reported with their own token types for backward compatibility.)
     * The fd number is carried on the token text so the parser can pick
     * it up without re-scanning the input. */
    if (c >= '0' && c <= '9') {
        int p = l->pos;
        while (p < l->len && l->input[p] >= '0' && l->input[p] <= '9') p++;
        if (p < l->len && (l->input[p] == '>' || l->input[p] == '<')) {
            int fdlen = p - l->pos;
            errno = 0;
            long descriptor = strtol(l->input + l->pos, NULL, 10);
            if (errno || descriptor > INT_MAX) {
                l->syntax_error = 1;
                if (!l->quiet) fprintf(stderr, "besh: line %d: descriptor too large\n", l->lineno);
                l->pos = l->len;
                l->token_text = sh_strdup("");
                return l->token_type = TOK_EOF;
            }
            int fdnum = (int)descriptor;
            char dir = l->input[p];
            p++;

            char tokbuf[24];
            /* N>& / N<& : duplicate a fd */
            if (p < l->len && l->input[p] == '&') {
                p++;
                l->pos = p;
                snprintf(tokbuf, sizeof(tokbuf), "%d%c&", fdnum, dir);
                l->token_text = sh_strdup(tokbuf);
                l->token_fd = fdnum;
                l->token_type = (fdnum == 2) ? TOK_ERRDUP : TOK_BOTHREDIR;
                return l->token_type;
            }
            /* N>> : append */
            if (dir == '>' && p < l->len && l->input[p] == '>') {
                p++;
                l->pos = p;
                l->token_fd = fdnum;
                l->token_type = (fdnum == 2) ? TOK_ERRAPPEND : TOK_APPEND;
                l->token_text = sh_strdup((fdnum == 2) ? "2>>" : ">>");
                return l->token_type;
            }
            /* N>| : clobber */
            if (dir == '>' && p < l->len && l->input[p] == '|') {
                p++;
                l->pos = p;
                l->token_fd = fdnum;
                l->token_type = TOK_RREDIR2;
                l->token_text = sh_strdup(">|");
                return l->token_type;
            }
            /* plain N> / N< */
            l->pos = p;
            l->token_fd = fdnum;
            if (dir == '>') {
                l->token_type = (fdnum == 2) ? TOK_ERRREDIR : TOK_RREDIR;
                l->token_text = sh_strdup((fdnum == 2) ? "2>" : ">");
            } else {
                l->token_type = TOK_LREDIR;
                l->token_text = sh_strdup("<");
            }
            (void)fdlen;
            return l->token_type;
        }
    }

    /* less-than: <, <<, <<-, <& */
    if (c == '<') {

        l->pos++;
        if (l->pos < l->len && l->input[l->pos] == '<') {
            l->pos++;
            if (l->pos < l->len && l->input[l->pos] == '-') {
                l->pos++;
                l->token_type = TOK_DLESSDASH;
                l->token_text = sh_strdup("<<-");
                return TOK_DLESSDASH;
            }
            if (l->pos < l->len && l->input[l->pos] == '<') {
                l->pos++;
                l->token_text = sh_strdup("<<<");
                return l->token_type = TOK_HERESTRING;
            }
            l->token_type = TOK_DLESS;
            l->token_text = sh_strdup("<<");
            return TOK_DLESS;
        }
        if (l->pos < l->len && l->input[l->pos] == '&') {
            l->pos++;
            l->token_type = TOK_LREDIR;
            l->token_text = sh_strdup("<&");
            return TOK_LREDIR;
        }
        l->token_type = TOK_LREDIR;
        l->token_text = sh_strdup("<");
        return TOK_LREDIR;
    }

    /* greater-than: >, >>, >|, >&, 2>, 2>> */
    if (c == '>' || (c == '2' && l->pos + 1 < l->len &&
                     (l->input[l->pos + 1] == '>' || l->input[l->pos + 1] == '|'))) {
        if (c == '2') {
            l->pos++;  /* skip '2' */
            if (l->pos < l->len && l->input[l->pos] == '>') {
                l->pos++;
                if (l->pos < l->len && l->input[l->pos] == '>') {
                    l->pos++;
                    l->token_type = TOK_ERRAPPEND;
                    l->token_text = sh_strdup("2>>");
                    return TOK_ERRAPPEND;
                }
                if (l->pos < l->len && l->input[l->pos] == '&') {
                    /* 2>& — duplicate a fd onto stderr (2>&1, 2>&-) */
                    l->pos++;
                    l->token_type = TOK_ERRDUP;
                    l->token_text = sh_strdup("2>&");
                    return TOK_ERRDUP;
                }
                l->token_type = TOK_ERRREDIR;
                l->token_text = sh_strdup("2>");
                return TOK_ERRREDIR;
            }
        }
        if (c == '>') {
            l->pos++;
            if (l->pos < l->len) {
                if (l->input[l->pos] == '>') {
                    l->pos++;
                    l->token_type = TOK_APPEND;
                    l->token_text = sh_strdup(">>");
                    return TOK_APPEND;
                }
                if (l->input[l->pos] == '|') {
                    l->pos++;
                    l->token_type = TOK_RREDIR2;
                    l->token_text = sh_strdup(">|");
                    return TOK_RREDIR2;
                }
                if (l->input[l->pos] == '&') {
                    l->pos++;
                    l->token_type = TOK_BOTHREDIR;
                    l->token_text = sh_strdup(">&");
                    return TOK_BOTHREDIR;
                }
            }
            l->token_type = TOK_RREDIR;
            l->token_text = sh_strdup(">");
            return TOK_RREDIR;
        }
    }

    /* brace group: `{ list; }`.
     * A `{` is a reserved word only when it stands alone (followed by a
     * blank or newline); `{a,b}` brace expansion and `${...}` are handled
     * inside read_word / the $-branches above and never reach here. */
    if (c == '{' && (l->pos + 1 >= l->len ||
                     l->input[l->pos + 1] == ' ' ||
                     l->input[l->pos + 1] == '\t' ||
                     l->input[l->pos + 1] == '\n' ||
                     l->input[l->pos + 1] == ';')) {
        l->pos++;
        l->token_type = TOK_LBRACE;
        l->token_text = sh_strdup("{");
        return TOK_LBRACE;
    }
    /* closing brace of a brace group: `}`, again only when standalone */
    if (c == '}' && (l->pos + 1 >= l->len ||
                     l->input[l->pos + 1] == ' ' ||
                     l->input[l->pos + 1] == '\t' ||
                     l->input[l->pos + 1] == '\n' ||
                     l->input[l->pos + 1] == ';' ||
                     l->input[l->pos + 1] == '&' ||
                     l->input[l->pos + 1] == '|' ||
                     l->input[l->pos + 1] == '>' ||
                     l->input[l->pos + 1] == '<' ||
                     l->input[l->pos + 1] == ')')) {
        l->pos++;
        l->token_type = TOK_RBRACE;
        l->token_text = sh_strdup("}");
        return TOK_RBRACE;
    }

    /* parentheses */
    if (c == '(') {
        l->pos++;
        l->token_type = TOK_LPAREN;
        l->token_text = sh_strdup("(");
        return TOK_LPAREN;
    }
    if (c == ')') {
        l->pos++;
        l->token_type = TOK_RPAREN;
        l->token_text = sh_strdup(")");
        return TOK_RPAREN;
    }

    /* array-assignment literal: name[...]+?=( ... ) — keep it as one unit
     * so the parser/executor can see the whole `( ... )` element list. */
    {
        int ae = lex_array_literal_end(l);
        if (ae > l->pos) {
            l->token_text = sh_strndup(l->input + l->pos, ae - l->pos);
            l->pos = ae;
            l->token_type = TOK_WORD;
            l->token_quoted = 1;
            return TOK_WORD;
        }
    }

    /* word token — read_word handles quotes, backticks, $(...) and
     * merges adjacent quoted segments ("a"'b' → ab).  A process
     * substitution at the head of the word is read as an opaque word by
     * the same routine (see lex_process_sub). */
    l->token_text = read_word(l);
    l->token_type = TOK_WORD;
    return TOK_WORD;
}
