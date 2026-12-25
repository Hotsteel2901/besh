#include "lexer.h"
/* ---- utility allocators (used everywhere) -------------------- */
void *sh_malloc(size_t n) {
    void *p = malloc(n);
    if (!p) { perror("besh: malloc"); exit(1); }
    return p;
}
void *sh_realloc(void *p, size_t n) {
    void *q = realloc(p, n);
    if (!q) { perror("besh: realloc"); exit(1); }
    return q;
}
char *sh_strdup(const char *s) {
    if (!s) return NULL;
    char *d = strdup(s);
    if (!d) { perror("besh: strdup"); exit(1); }
    return d;
}
char *sh_strndup(const char *s, size_t n) {
    if (!s) return NULL;
    char *d = strndup(s, n);
    if (!d) { perror("besh: strndup"); exit(1); }
    return d;
}
int sh_is_special_char(int c) {
    return (c == '|' || c == '&' || c == ';' || c == '<' ||
            c == '>' || c == '(' || c == ')' || c == '\n' || c == '\0');
}

