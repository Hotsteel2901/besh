#include "shell.h"
#include <ctype.h>

/* Synthetic traps run only at evaluator safe points. Copy the action since
 * it may replace itself or delete any other registration. */
static const char *const events[] = {"EXIT", "ERR", "DEBUG", "RETURN"};

int event_index(const char *name) {
    if (!strcmp(name, "0") || !strcmp(name, "SIGEXIT")) return EV_EXIT;
    for (int i = 0; i < 4; i++) if (!strcmp(name, events[i])) return i;
    return -1;
}

void event_print(int index) {
    const char *action = shell_get()->events[index];
    if (!action) return;
    printf("trap -- '");
    for (; *action; action++) {
        if (*action == 39) fputs("'\\''", stdout);
        else putchar(*action);
    }
    printf("' %s\n", events[index]);
}

void event_run(enum Event index) {
    Shell *sh = shell_get();
    if (!sh->events[index] || sh->in_trap_handler) return;
    if (sh->function_depth && index != EV_EXIT &&
        !(index == EV_ERR ? sh->opt_errtrace : sh->opt_functrace)) return;
    char *action = sh_strdup(sh->events[index]);
    int status = sh->exit_status, exiting = sh->exit_request;
    int returning = sh->return_request, running = sh->running;
    sh->in_trap_handler = sh->running = 1;
    sh->exit_request = sh->return_request = 0;
    execute_string(action);
    free(action);
    if (sh->running) {
        sh->running = running;
        sh->exit_status = status;
    }
    sh->exit_request |= exiting;
    sh->return_request |= returning;
    sh->in_trap_handler = 0;
}

int shell_finish(int status) {
    Shell *sh = shell_get();
    sh->exit_status = status;
    if (getpid() == sh->shell_pid) event_run(EV_EXIT);
    status = sh->exit_status;
    for (int i = 0; i < 4; i++) free(sh->events[i]);
    hash_reset();
    shell_destroy();
    return status;
}

/* Bounded, direct-mapped executable cache. Never cache relative PATHs. */
typedef struct { char *name, *path; unsigned hits; } Entry;
static Entry cache[256];
static char *cached_path;

void hash_reset(void) {
    for (int i = 0; i < 256; i++) {
        free(cache[i].name);
        free(cache[i].path);
        cache[i] = (Entry){0};
    }
    free(cached_path);
    cached_path = NULL;
}

static Entry *slot(const char *cmd) {
    unsigned key = 0;
    while (*cmd) key = key * 33u + (unsigned char)*cmd++;
    return &cache[key % 256];
}

static int executable(const char *path) {
    struct stat st;
    return !access(path, X_OK) && !stat(path, &st) && S_ISREG(st.st_mode);
}

char *resolve_path(const char *cmd) {
    if (!cmd || !*cmd) return NULL;
    if (strchr(cmd, '/')) return executable(cmd) ? sh_strdup(cmd) : NULL;
    const char *path = sh_getenv("PATH");
    if (!path) path = "/usr/local/bin:/usr/bin:/bin";
    if (!cached_path || strcmp(path, cached_path)) {
        hash_reset();
        cached_path = sh_strdup(path);
    }
    Entry *e = slot(cmd);
    int store = shell_get()->opt_hashall;
    if (store && e->name && !strcmp(cmd, e->name) && executable(e->path)) {
        e->hits++;
        return sh_strdup(e->path);
    }
    char *copy = sh_strdup(path), *rest = copy, *dir;
    while ((dir = strsep(&rest, ":"))) {
        if (*dir != '/') store = 0;
        char full[MAX_PATH];
        int n = snprintf(full, sizeof(full), "%s/%s", *dir ? dir : ".", cmd);
        if (n < 0 || n >= MAX_PATH || !executable(full)) continue;
        if (store) {
            free(e->name);
            free(e->path);
            *e = (Entry){sh_strdup(cmd), sh_strdup(full), 1};
        }
        free(copy);
        return sh_strdup(full);
    }
    free(copy);
    return NULL;
}

int builtin_hash(int argc, char **argv) {
    if (!shell_get()->opt_hashall) { fputs("besh: hash: disabled\n", stderr); return 1; }
    if (argc == 1) {
        for (int i = 0; i < 256; i++)
            if (cache[i].path) printf("%u\t%s\n", cache[i].hits, cache[i].path);
        return 0;
    }
    if (!strcmp(argv[1], "-r")) { hash_reset(); return 0; }
    int print = !strcmp(argv[1], "-t");
    if ((print && argc < 3) || (!print && argv[1][0] == '-')) return 2;
    int rc = 0;
    for (int i = 1 + print; i < argc; i++) {
        Entry *e = slot(argv[i]);
        char *p = print ? NULL : resolve_path(argv[i]);
        if (print && e->name && !strcmp(e->name, argv[i])) puts(e->path);
        else if (!p) { fprintf(stderr, "besh: hash: %s: not found\n", argv[i]); rc = 1; }
        free(p);
    }
    return rc;
}

int builtin_eval(int argc, char **argv) {
    size_t size = 1;
    for (int i = 1; i < argc; i++) size += strlen(argv[i]) + 1;
    char *cmd = sh_malloc(size), *p = cmd;
    for (int i = 1; i < argc; i++) {
        if (i > 1) *p++ = ' ';
        p = stpcpy(p, argv[i]);
    }
    *p = 0;
    int rc = execute_string(cmd);
    free(cmd);
    return rc;
}

int builtin_mapfile(int argc, char **argv) {
    int trim = 0, i = 1, delim = '\n', append = 0;
    long limit = 0, skip = 0, offset = 0;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "--")) { i++; break; }
        if (!strcmp(argv[i], "-t")) { trim = 1; continue; }
        if (strlen(argv[i]) != 2 || i + 1 == argc) return 2;
        char opt = argv[i++][1];
        if (opt == 'd') { delim = (unsigned char)*argv[i]; continue; }
        char *end;
        errno = 0;
        long n = strtol(argv[i], &end, 10);
        if (errno || *end || end == argv[i] || n < 0 || n > 2147483647) return 2;
        if (opt == 'n') limit = n;
        else if (opt == 's') skip = n;
        else if (opt == 'O') { offset = n; append = 1; }
        else return 2;
    }
    const char *name = i == argc ? "MAPFILE" : argv[i];
    if (!*name || isdigit((unsigned char)*name) || strlen(name) > 990) return 1;
    for (const char *p = name; *p; p++)
        if (*p != '_' && !isalnum((unsigned char)*p)) return 1;
    if (!append) var_array_clear(name);
    var_set_array_attr(name, 1);
    char *line = NULL;
    size_t cap = 0;
    long count = 0;
    /* Read from the descriptor directly to avoid stdio read-ahead across
     * temporary stdin redirections and subsequent read builtins. */
    while (!limit || count < limit) {
        size_t len = 0;
        unsigned char c;
        ssize_t r;
        do {
            r = read(0, &c, 1);
            if (r < 0 && errno == EINTR) continue;
            if (r < 0) { free(line); perror("mapfile"); return 1; }
            if (!r) break;
            if (len + 2 > cap) { cap = cap ? cap * 2 : 128; line = sh_realloc(line, cap); }
            line[len++] = c;
            if (c == delim) break;
        } while (1);
        if (!len) break;
        if (skip) { skip--; continue; }
        if (trim && (unsigned char)line[len-1] == delim) len--;
        line[len] = 0;
        var_array_set(name, offset + count++, line);
    }
    free(line);
    return 0;
}

static const struct { const char *name, *words; } tools[] = {
        {"git", "add branch checkout cherry cherry-pick clone commit diff fetch log merge pull push rebase restore show stash status switch tag"},
        {"ssh", "-A -F -i -J -L -o -p -R -T -v -X"},
        {"docker", "build compose exec images inspect logs network ps pull push run stop volume"},
        {"podman", "build exec images inspect logs network pod ps pull push run stop volume"},
        {"cargo", "add bench build check clippy doc fmt new publish run test update"},
        {"npm", "ci exec init install publish run start test uninstall update"},
        {"python", "-c -m -i -V --help --version"},
        {"pacman", "-Q -Qi -Ql -R -S -Si -Ss -Syu -U"},
        {"paru", "-Q -R -S -Si -Ss -Syu -U"},
        {"apt", "install list policy remove search show update upgrade"},
        {"systemctl", "daemon-reload disable enable is-active list-units reload restart start status stop"},
};

const char *developer_words(const char *command) {
    for (size_t i = 0; i < sizeof(tools)/sizeof(*tools); i++)
        if (!strcmp(command, tools[i].name)) return tools[i].words;
    return NULL;
}

void editor_defaults(void) {
    for (size_t i = 0; i < sizeof(tools)/sizeof(*tools); i++) {
        compspec_add(tools[i].name, tools[i].words, NULL, NULL);
        compspec_find(tools[i].name)->fallback = 1;
    }
}
