#include "shell.h"
#include <ctype.h>

/* Decode one escape. The caller advances past the initial backslash. */
static int escape(FILE *out, const char **ptr, int argument) {
    const char *s = *ptr;
    if (!*s) { fputc('\\', out); return 0; }
    int c = (unsigned char)*s++;
    const char *keys = "abefnrtvE\\";
    const char *key = strchr(keys, c);
    if (key) fputc("\a\b\033\f\n\r\t\v\033\\"[key-keys], out);
    else if (argument && c == 'c') return 1;
    else if (c == 'x' || (c >= '0' && c <= '7')) {
        int radix = c == 'x' ? 16 : 8;
        if (radix == 8 && (!argument || c != '0')) s--;
        int v = 0;
        for (int i = 0; i < (radix == 8 ? 3 : 2); i++) {
            int ch = tolower((unsigned char)*s);
            int d = isdigit(ch) ? ch-'0' : ch >= 'a' && ch <= 'f' ? ch-'a'+10 : 16;
            if (d >= radix) break;
            v = v*radix+d;
            s++;
        }
        fputc(v, out);
    } else { fputc('\\', out); fputc(c, out); }
    *ptr = s;
    return 0;
}

static void quote(FILE *out, const char *s) {
    if (!*s) { fputs("''", out); return; }
    int ansi = strpbrk(s, "\t\n\r") != NULL;
    if (ansi) fputs("$'", out);
    for (; *s; s++) {
        if (ansi && *s == '\n') fputs("\\n", out);
        else if (ansi && *s == '\t') fputs("\\t", out);
        else if (ansi && *s == '\r') fputs("\\r", out);
        else {
            if (strchr(ansi ? "'\\" : " \t\\\"'|&;()<>$*?[]{}!#~^\x60", *s))
                fputc('\\', out);
            fputc(*s, out);
        }
    }
    if (ansi) fputc(39, out);
}

/* Build a single validated conversion with an explicit C argument type.
 * Never forward a user format string or accept pointer conversions. */
static int render(FILE *out, const char *format, int argc, char **argv) {
    int i = 0, rc = 0;
    do {
        int before = i;
        const char *p = format;
        while (*p) {
            if (*p == '\\') { p++; escape(out, &p, 0); continue; }
            if (*p != '%') { fputc(*p++, out); continue; }
            if (*++p == '%') { p++; fputc('%', out); continue; }
            const char *start = p;
            p += strspn(p, "-+ #0");
            for (int part = 0; part < 2; part++) {
                unsigned width = 0;
                while (isdigit((unsigned char)*p)) {
                    width = width*10 + (*p++ - '0');
                    if (width > 65536) goto invalid;
                }
                if (part || *p != '.') break;
                p++;
            }
            if (!*p || p-start > 24 || !strchr("sqbcdiouxXfeEgGaAF", *p)) goto invalid;
            char spec[32] = "%";
            memcpy(spec+1, start, p-start);
            size_t n = 1+(p-start);
            char type = *p++;
            const char *arg = i < argc ? argv[i++] : "";
            if (type == 'q') quote(out, arg);
            else if (type == 'b') {
                while (*arg) {
                    if (*arg != '\\') fputc(*arg++, out);
                    else { arg++; if (escape(out, &arg, 1)) return rc; }
                }
            } else if (type == 's' || type == 'c') {
                spec[n] = type;
                if (type == 's') fprintf(out, spec, arg);
                else fprintf(out, spec, (unsigned char)*arg);
            } else {
                char *end = NULL;
                int literal = *arg == 39 || *arg == '"';
                errno = 0;
                if (strchr("feEgGaAF", type)) {
                    spec[n] = type;
                    double v = literal ? (unsigned char)arg[1] : strtod(arg, &end);
                    if (errno || (end && *end)) rc = 1;
                    fprintf(out, spec, v);
                } else {
                    spec[n++] = 'l';
                    spec[n] = type;
                    if (type == 'i' || type == 'd') {
                        long v = literal ? (unsigned char)arg[1] : strtol(arg, &end, 0);
                        if (errno || (end && *end)) rc = 1;
                        fprintf(out, spec, v);
                    } else {
                        unsigned long v = literal ? (unsigned char)arg[1] : strtoul(arg, &end, 0);
                        if (errno || (end && *end)) rc = 1;
                        fprintf(out, spec, v);
                    }
                }
            }
        }
        if (i == before) break;
    } while (i < argc);
    if (rc) fputs("besh: printf: invalid number\n", stderr);
    return rc;
invalid:
    fputs("besh: printf: invalid or oversized conversion\n", stderr);
    return 1;
}

int builtin_printf(int argc, char **argv) {
    int i = 1;
    const char *name = NULL;
    if (i < argc && !strcmp(argv[i], "-v")) {
        if (++i >= argc) return 2;
        name = argv[i++];
        if (!*name || isdigit((unsigned char)*name)) return 2;
        for (const char *p = name; *p; p++)
            if (*p != '_' && !isalnum((unsigned char)*p)) return 2;
    }
    if (i < argc && !strcmp(argv[i], "--")) i++;
    if (i == argc) { fputs("usage: printf [-v var] format [args]\n", stderr); return 2; }
    char *data = NULL;
    size_t size = 0;
    FILE *out = name ? open_memstream(&data, &size) : stdout;
    if (!out) { perror("printf"); return 1; }
    int rc = render(out, argv[i], argc-i-1, argv+i+1);
    if (name) {
        if (fclose(out)) rc = 1;
        else sh_setenv(name, data, 0);
        free(data);
    } else if (fflush(out) || ferror(out)) rc = 1;
    return rc;
}
