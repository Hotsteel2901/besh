/* ================================================================
 *  executor.c — AST execution engine for besh
 *
 *  Walks the AST and executes commands:
 *   - Simple commands: fork + execvp (or run builtin)
 *   - Pipelines: create pipe, fork children, connect fds
 *   - Lists: execute left, then right
 *   - AND/OR: conditional execution based on exit status
 *   - Background: fork and don't wait
 *   - Subshells: fork and execute in child
 *   - Redirections: dup2 fds before exec
 *   - Job control: track background processes
 * ================================================================ */

#include "shell.h"
#include <ctype.h>

/* ---- forward declarations ------------------------------------ */
static int execute_node_internal(ASTNode *node, int *pipe_in, int *pipe_out,
                                 int async);
static int wait_for_pid(pid_t pid);
static int setup_redirections(Redir *redirs);

/* A redirection target may itself be a process substitution
 * (`cmd > >(sink)` / `cmd < <(source)`).  Such a filename is kept by the
 * parser with a leading \002 / \003 marker; fork the inner list here and
 * return the /dev/fd/N pathname the redirection should actually open.
 * For ordinary filenames the input pointer is returned unchanged.
 *
 * *psub_fd receives the raw descriptor when a process substitution was
 * created, or -1 otherwise.  The caller is responsible for closing it:
 * bash keeps the pipe end only long enough for the redirection to be
 * installed, and leaking it would keep the writer's pipe from ever
 * seeing EOF (so the next `while ... < <(...)` would read nothing). */
/* Redirection targets are ordinary words: variables, command substitution,
 * tilde and the quote-protection layer all apply before open(2) sees the
 * name.  The expansion is performed here, once, so every caller (builtin
 * path, fork/exec path, compound path) gets the same behaviour; the caller
 * frees a non-NULL *owned result.  Process substitution is handled first
 * because its marker byte must not reach the expander.
 *
 * `*owned` is set to 1 when the returned pointer must be freed. */
static const char *redir_resolve_name_ex(const char *name, int *psub_fd,
                                         int *owned) {    if (owned) *owned = 0;
    if (psub_fd) *psub_fd = -1;
    if (!name) return name;

    if (name[0] == '\002' || name[0] == '\003') {
        int pid = -1;
        char *path = expand_process_sub(name, &pid);
        if (path) {
            /* The descriptor is handed to the caller through *psub_fd and
             * closed there once the redirection is installed; only the child
             * is queued here, for psub_reap() to wait on. */
            psub_register(pid, -1);
            if (psub_fd) {
                /* the pathname is /dev/fd/N — recover N */
                const char *slash = strrchr(path, '/');
                if (slash && slash[1]) *psub_fd = atoi(slash + 1);
            }
            if (owned) *owned = 1;
            return path;                 /* freed by the caller after use */
        }
        return "/dev/null";
    }

    /* `$(...)`, `$VAR` and friends — only when something actually needs
     * expanding, so the common literal case allocates nothing. */
    if (strchr(name, '$') || strchr(name, '`') || strchr(name, '~')) {
        char *ex = expand_string(name);
        char *un = unescape_token(ex);
        free(ex);
        if (owned) *owned = 1;
        return un;
    }
    return name;
}

/* ---- job management ------------------------------------------ */
void job_add(pid_t pgid, pid_t *pids, int npids, const char *cmd) {
    Shell *sh = shell_get();
    Job *j = sh_malloc(sizeof(Job));
    j->id = ++sh->njob;
    j->pgid = pgid;
    j->pids = sh_malloc(npids * sizeof(pid_t));
    memcpy(j->pids, pids, npids * sizeof(pid_t));
    j->npids = npids;
    j->command = sh_strdup(cmd ? cmd : "");
    j->status = JOB_RUNNING;
    j->last_status = 0;
    j->next = sh->jobs;
    sh->jobs = j;
}

void job_update(pid_t pid, int status) {
    Shell *sh = shell_get();
    for (Job *j = sh->jobs; j; j = j->next) {
        for (int i = 0; i < j->npids; i++) {
            if (j->pids[i] == pid) {
                if (WIFSTOPPED(status)) {
                    j->status = JOB_STOPPED;
                } else if (WIFEXITED(status) || WIFSIGNALED(status)) {
                    /* Remember how the job finished so `wait` can report
                     * it: the Job list is the only record left once the
                     * SIGCHLD handler has reaped the process. */
                    j->last_status = WIFSIGNALED(status)
                                   ? 128 + WTERMSIG(status)
                                   : WEXITSTATUS(status);
                    job_remember_status(pid, j->last_status);
                    /* mark this pid as done */
                    j->pids[i] = 0;
                    /* check if all pids in job are done */
                    int all_done = 1;
                    for (int k = 0; k < j->npids; k++) {
                        if (j->pids[k] != 0) { all_done = 0; break; }
                    }
                    if (all_done) j->status = JOB_DONE;
                }
                return;
            }
        }
    }
}

/* ---- recently collected child statuses ----------------------- */
void job_remember_status(pid_t pid, int status) {
    Shell *sh = shell_get();
    int slot = sh->reaped_next;
    sh->reaped_cache[slot].pid = pid;
    sh->reaped_cache[slot].status = status;
    sh->reaped_next = (slot + 1) % (int)(sizeof(sh->reaped_cache) /
                                         sizeof(sh->reaped_cache[0]));
}

/* -1 when this pid was never seen */
int job_recall_status(pid_t pid) {
    Shell *sh = shell_get();
    int n = (int)(sizeof(sh->reaped_cache) / sizeof(sh->reaped_cache[0]));
    for (int i = 0; i < n; i++)
        if (sh->reaped_cache[i].pid == pid) return sh->reaped_cache[i].status;
    return -1;
}

/* Reap one specific pid, tolerating the SIGCHLD handler having beaten us
 * to it.  Returns the child's exit status, or -1 when there is nothing
 * left to collect for it (bash reports 127 in that case).  `*stopped` is
 * set when the child merely stopped rather than exited/appended. */
int job_reap_pid(pid_t pid, int *stopped) {
    int status;
    pid_t w;
    if (stopped) *stopped = 0;

    sigchld_block();
    do {
        w = waitpid(pid, &status, WUNTRACED);
    } while (w < 0 && errno == EINTR);
    sigchld_unblock();

    if (w == pid) {
        if (WIFEXITED(status) || WIFSIGNALED(status)) {
            job_remember_status(pid, (WIFSIGNALED(status)) ? 128 + WTERMSIG(status)
                                                           : WEXITSTATUS(status));
        }
        /* Record the completion for the same reason the SIGCHLD path
         * does: `$!` and a second `wait` both consult the job list, and
         * in a non-interactive shell nothing else ever marks the entry
         * done.  Without this, `wait $!` twice — or a loop that starts a
         * job per iteration — kept seeing the *old* pid as the most
         * recent job. */
        Shell *sh2 = shell_get();
        for (Job *j = sh2->jobs; j; j = j->next) {
            for (int i = 0; i < j->npids; i++) {
                if (j->pids[i] != pid) continue;
                j->last_status = WIFSIGNALED(status) ? 128 + WTERMSIG(status)
                              : WIFSTOPPED(status)  ? 128 + WSTOPSIG(status)
                              : WEXITSTATUS(status);
                if (WIFSTOPPED(status)) {
                    /* a stopped job stays in the list and can be continued */
                    if (stopped) *stopped = 1;
                } else {
                    j->pids[i] = 0;
                    int all_done = 1;
                    for (int k = 0; k < j->npids; k++)
                        if (j->pids[k] != 0) { all_done = 0; break; }
                    if (all_done) j->status = JOB_DONE;
                }
            }
        }
        if (WIFEXITED(status))   return WEXITSTATUS(status);
        if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
        if (WIFSTOPPED(status)) { if (stopped) *stopped = 1; return 128 + WSTOPSIG(status); }
        return 0;
    }

    /* ECHILD: the process is already gone — the SIGCHLD handler got there
     * first, or an earlier `wait $pid` collected it.  The recorded status
     * is the only answer left, and bash gives the same one every time this
     * pid is asked about.  An unknown pid is an error (the caller reports
     * 127), which is what makes `wait 999999` fail instead of silently
     * succeeding. */
    return job_recall_status(pid);
}

void job_remove(pid_t pgid) {
    Shell *sh = shell_get();
    Job *prev = NULL;
    for (Job *j = sh->jobs; j; prev = j, j = j->next) {
        if (j->pgid == pgid) {
            if (prev) prev->next = j->next;
            else sh->jobs = j->next;
            free(j->pids);
            free(j->command);
            free(j);
            return;
        }
    }
}

Job *job_find_by_pgid(pid_t pgid) {
    Shell *sh = shell_get();
    for (Job *j = sh->jobs; j; j = j->next)
        if (j->pgid == pgid) return j;
    return NULL;
}

Job *job_find_by_id(int id) {
    Shell *sh = shell_get();
    for (Job *j = sh->jobs; j; j = j->next)
        if (j->id == id) return j;
    return NULL;
}

void job_print(Job *j) {
    if (!j) return;
    const char *status_str = "Running";
    if (j->status == JOB_STOPPED) status_str = "Stopped";
    else if (j->status == JOB_DONE) status_str = "Done";
    fprintf(stderr, "[%d] %s\t\t%s\n", j->id, status_str, j->command);
}

void job_cleanup(void) {
    Shell *sh = shell_get();
    Job *prev = NULL;
    Job *j = sh->jobs;
    while (j) {
        Job *next = j->next;
        if (j->status == JOB_DONE) {
            if (prev) prev->next = next;
            else sh->jobs = next;
            free(j->pids);
            free(j->command);
            free(j);
        } else {
            prev = j;
        }
        j = next;
    }
}

void job_notify(void) {
    reap_background();
    Shell *sh = shell_get();
    Job *prev = NULL;
    Job *j = sh->jobs;
    int changed = 0;

    /* Like the `[1] pid` line, the `[1]  Done` report belongs to job
     * control: bash prints it only in an interactive shell.  Emitting it
     * from a script put text on stderr that the reference shell never
     * writes, and the very common `cmd & wait` idiom suddenly had noise. */
    if (!sh->job_interactive) return;

    while (j) {
        Job *next = j->next;
        if (j->status == JOB_DONE) {
            fprintf(stderr, "[%d]  Done\t\t%s\n", j->id, j->command);
            if (prev) prev->next = next;
            else sh->jobs = next;
            free(j->pids);
            free(j->command);
            free(j);
            changed = 1;
        } else {
            prev = j;
        }
        j = next;
    }
    if (changed && sh->job_interactive)
        job_cleanup();
}

/* ---- wait for a process -------------------------------------- */
static int wait_for_pid(pid_t pid) {
    int status;
    pid_t w;
    sigchld_block();
    do {
        w = waitpid(pid, &status, WUNTRACED);
    } while (w < 0 && errno == EINTR);
    sigchld_unblock();

    if (w < 0) {
        if (errno == ECHILD) {
            /* already reaped by the SIGCHLD handler — treat as success */
            return 0;
        }
        perror("besh: waitpid");
        return 1;
    }

    if (WIFEXITED(status))
        return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) {
        /* bash reports a signal death only through the exit status; it is
         * silent for the *foreground* case and leaves the "Terminated"
         * wording to the job-control reporter.  SIGPIPE in particular is
         * routine (`yes | head`, `producer | head`) and must never
         * produce a diagnostic, so echoing one here made every pipeline
         * with an early-closing reader noisy.  Propagate the status
         * 128+signo and stay quiet. */
        return 128 + WTERMSIG(status);
    }
    if (WIFSTOPPED(status)) {
        /* job stopped — keep tracking */
        return 146;  /* suspend marker */
    }
    return status;
}

/* ---- set up redirections ------------------------------------- */
/* A small document fits in an empty pipe. Larger ones use an anonymous
 * temporary file so an early reader exit cannot strand a writer process. */
static int install_document(const Redir *r, int target) {
    char *data = r->quoted ? sh_strdup(r->heredoc ? r->heredoc : "")
                           : expand_string(r->heredoc ? r->heredoc : "");
    size_t len = strlen(data);
    int rd = -1, wr = -1;
    if (len <= 512) {
        int fds[2];
        if (pipe(fds) < 0) goto fail;
        rd = fds[0];
        wr = fds[1];
    } else {
        FILE *tmp = tmpfile();
        if (!tmp) goto fail;
        rd = wr = dup(fileno(tmp));
        fclose(tmp);
        if (rd < 0) goto fail;
    }
    for (size_t off = 0; off < len; ) {
        ssize_t n = write(wr, data + off, len - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) goto fail;
        off += n;
    }
    if (rd == wr && lseek(rd, 0, SEEK_SET) < 0) goto fail;
    if (rd != wr) close(wr);
    wr = -1;
    if (dup2(rd, target) < 0) goto fail;
    if (rd != target) close(rd);
    free(data);
    return 0;
fail:
    perror("besh: here-document");
    if (wr >= 0 && wr != rd) close(wr);
    if (rd >= 0) close(rd);
    free(data);
    return -1;
}

static int setup_redirections(Redir *redirs) {
    Shell *sh = shell_get();
    int psub_fd = -1;
    int rname_owned = 0;
    const char *rname = NULL;

    for (Redir *r = redirs; r; r = r->next) {
        int fd = -1;
        psub_fd = -1;
        rname_owned = 0;
        int target_fd = (r->src_fd >= 0) ? r->src_fd : STDOUT_FILENO;
        rname = redir_resolve_name_ex(r->filename, &psub_fd, &rname_owned);

        switch (r->type) {
        case REDIR_IN:
            fd = open(rname, O_RDONLY);
            if (fd < 0) { perror(rname); goto redir_fail; }
            dup2(fd, target_fd);
            close(fd);
            break;

        case REDIR_OUT: {
            int flags = O_WRONLY | O_CREAT | O_TRUNC;
            if (sh->opt_noclobber) flags |= O_EXCL;
            fd = open(rname, flags, 0644);
            if (fd < 0) { perror(rname); goto redir_fail; }
            dup2(fd, target_fd);
            close(fd);
            break;
        }

        case REDIR_APPEND:
            fd = open(rname, O_WRONLY | O_CREAT | O_APPEND, 0644);
            if (fd < 0) { perror(rname); goto redir_fail; }
            dup2(fd, target_fd);
            close(fd);
            break;

        case REDIR_CLOBBER:
            fd = open(rname, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd < 0) { perror(rname); goto redir_fail; }
            dup2(fd, target_fd);
            close(fd);
            break;

        case REDIR_ERR:
            fd = open(rname, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd < 0) { perror(rname); goto redir_fail; }
            dup2(fd, STDERR_FILENO);
            close(fd);
            break;

        case REDIR_ERRAPPEND:
            fd = open(rname, O_WRONLY | O_CREAT | O_APPEND, 0644);
            if (fd < 0) { perror(rname); goto redir_fail; }
            dup2(fd, STDERR_FILENO);
            close(fd);
            break;

        case REDIR_BOTH:
            fd = open(rname, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd < 0) { perror(rname); goto redir_fail; }
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            close(fd);
            break;

        case REDIR_HEREDOC:
        case REDIR_HEREDOC_DASH: {
            if (install_document(r, target_fd) < 0) goto redir_fail;
            break;
        }

        case REDIR_DUPIN:
            /* <&n — duplicate fd n onto the target */
            dup2(r->fd, target_fd);
            break;

        case REDIR_DUPOUT:
            /* >&n — duplicate fd n onto the target */
            dup2(r->fd, target_fd);
            break;

        case REDIR_CLOSE:
            /* >&- / <&- — close the target fd */
            close(target_fd);
            break;

        default:
            break;
        }

        /* The redirection is installed on its target fd now, so the
         * temporary descriptor (and the pipe end behind a process
         * substitution) can be released.  Keeping it open would stop the
         * writer from ever seeing EOF. */
        if (psub_fd >= 0) close(psub_fd);
        if (rname_owned) { free((void *)rname); rname_owned = 0; }
    }

    return 0;

redir_fail:
    if (psub_fd >= 0) close(psub_fd);
    if (rname_owned) free((void *)rname);
    return -1;
}

/* ---- helper: detect NAME=value assignment word ---------------- */
/* Recognise "name=", "name+=", "name[idx]=", "name[idx]+=".  Returns the
 * length of the assignment prefix (up to and including '=' / '+='), or 0
 * if `word` is not an assignment; *op is set to 1 for '+='. */
/* Look up a shell function by name.  Declared here (rather than in
 * shell.h) because it is only used inside this translation unit. */
static Function *exec_func_lookup(const char *name) {
    Shell *sh = shell_get();
    for (int i = 0; i < sh->nfuncs; i++)
        if (strcmp(sh->funcs[i].name, name) == 0)
            return &sh->funcs[i];
    return NULL;
}

/* Invoke a shell function that is already known to exist.  `argv` holds
 * the arguments verbatim: argv[0] becomes $1, argv[1] becomes $2, and so
 * on.  (The normal command-dispatch path passes `cmd_argv + 1`, since for
 * a regular call the command name is not an argument.)  Saves and
 * restores the caller's positional parameters and pushes a `local`
 * scope, exactly as the inline path in execute_node_internal() does. */
static int call_shell_function(Function *fn, int argc, char **argv) {
    Shell *sh = shell_get();

    if (sh->function_depth >= 128) {
        fprintf(stderr, "besh: function nesting limit exceeded\n");
        return 1;
    }
    sh->function_depth++;
    char **old_pos = sh->positional;
    int old_npos = sh->npositional;

    if (argc > 0) {
        sh->positional = sh_malloc(argc * sizeof(char *));
        for (int j = 0; j < argc; j++)
            sh->positional[j] = sh_strdup(argv[j]);
    } else {
        sh->positional = NULL;
    }
    sh->npositional = argc;

    scope_push();
    int ret = execute_node_internal(fn->body, NULL, NULL, 0);
    sh->exit_status = ret;
    event_run(EV_RETURN);
    sh->function_depth--;
    scope_pop();
    sh->return_request = 0;

    for (int j = 0; j < sh->npositional; j++)
        free(sh->positional[j]);
    free(sh->positional);

    sh->positional = old_pos;
    sh->npositional = old_npos;

    sh->exit_status = ret;
    return ret;
}

/* Completion input is data, never a command string. Preserve Besh's $1
 * prefix convention for standalone compgen. Tab also provides Bash's
 * command/current/previous arguments and COMP_* word context. */
void invoke_completion(const char *func, const char *prefix) {
    Function *fn = exec_func_lookup(func);
    if (!fn) return;
    Shell *sh = shell_get();
    int status = sh->exit_status;
    char *args[] = {(char *)prefix, (char *)prefix, ""};
    int n = 0;
    if (sh->line_buf && sh->line_pos > 0) {
        char *line = sh_strndup(sh->line_buf, sh->line_pos);
        Lexer *lx = lexer_new(line);
        lx->quiet = 1;
        var_array_clear("COMP_WORDS");
        while (lexer_next(lx) != TOK_EOF && !lx->syntax_error) {
            if (lx->token_type == TOK_WORD) var_array_set("COMP_WORDS", n++, lx->token_text);
            else if (lx->token_type == TOK_PIPE || lx->token_type == TOK_SEMI ||
                     lx->token_type == TOK_AND || lx->token_type == TOK_OR) {
                var_array_clear("COMP_WORDS");
                n = 0;
            }
        }
        lexer_free(lx);
        free(line);
        sh_setenv("COMP_LINE", sh->line_buf, 0);
        char num[32];
        snprintf(num, sizeof num, "%d", sh->line_pos);
        sh_setenv("COMP_POINT", num, 0);
        snprintf(num, sizeof num, "%d", n ? n-1 : 0);
        sh_setenv("COMP_CWORD", num, 0);
        if (n > 1) {
            args[0] = var_array_get("COMP_WORDS", 0, NULL);
            args[2] = var_array_get("COMP_WORDS", n-2, NULL);
        }
    }
    call_shell_function(fn, n > 1 ? 3 : 1, args);
    if (n > 1) { free(args[0]); free(args[2]); }
    sh->exit_status = status;
}

void run_hook(const char *name, const char *argument) {
    static int busy;
    if (busy) return;
    Function *fn = exec_func_lookup(name);
    if (!fn) return;
    Shell *sh = shell_get();
    int status = sh->exit_status;
    char *arg = (char *)argument;
    busy = 1;
    call_shell_function(fn, argument ? 1 : 0, &arg);
    busy = 0;
    if (sh->running) sh->exit_status = status;
}

static int assign_prefix_len(const char *word, int *op) {
    if (op) *op = 0;
    if (!word) return 0;
    unsigned char c0 = (unsigned char)word[0];
    if (!(c0 == '_' || isalpha(c0))) return 0;
    const char *p = word + 1;
    while (*p && (isalnum((unsigned char)*p) || *p == '_')) p++;
    if (*p == '[') {
        const char *cl = strchr(p, ']');
        if (!cl) return 0;
        p = cl + 1;
    }
    if (*p == '+') {
        if (p[1] == '=') { if (op) *op = 1; return (int)(p - word) + 2; }
        return 0;
    }
    if (*p == '=') return (int)(p - word) + 1;
    return 0;
}

static int is_assignment(const char *word) {
    return assign_prefix_len(word, NULL) > 0;
}

/* name[..]+?=( ... ) — a whole array literal kept as one lexer token */
static int is_array_literal(const char *word) {
    int op;
    int n = assign_prefix_len(word, &op);
    if (n <= 0) return 0;
    if (word[n] != '(') return 0;
    size_t l = strlen(word);
    return l > (size_t)n + 1 && word[l - 1] == ')';
}

/* evaluate `a=(one two three)` / `a+=(four)` */
static void exec_array_literal(const char *word, int export_flag) {
    (void)export_flag;
    int op;
    int n = assign_prefix_len(word, &op);       /* index of '(' */
    char *namepart = sh_strndup(word, n - 1 - (op ? 1 : 0));
    char *inner = sh_strndup(word + n + 1, strlen(word) - n - 2);

    /* lex the element list (preserving per-element quoting) */
    Lexer *lx = lexer_new(inner);
    char *toks[MAX_ARGS];
    int qt[MAX_ARGS];
    int nt = 0;
    while (lexer_next(lx) == TOK_WORD && nt < MAX_ARGS - 1) {
        toks[nt] = sh_strdup(lx->token_text);
        qt[nt] = lx->token_quoted;
        nt++;
    }
    lexer_free(lx);

    int nw = nt;
    char **ex = expand_words_q(toks, qt, &nw);
    for (int i = 0; i < nt; i++) free(toks[i]);

    char *base = NULL;
    long idx = 0;
    int star = 0;
    int kind = var_parse_subscript(namepart, &base, &idx, &star);
    if (!base) base = sh_strdup(namepart);

    if (kind == 1) {
        for (int i = 0; i < nw; i++) var_array_set(base, idx + i, ex[i]);
    } else {
        long start = 0;
        if (op) {
            int ni = 0;
            long *idxs = var_array_indices(base, &ni);
            if (ni > 0) start = idxs[ni - 1] + 1;
            free(idxs);
        } else {
            var_array_clear(base);
        }
        for (int i = 0; i < nw; i++) var_array_set(base, start + i, ex[i]);
    }
    var_set_array_attr(base, 1);

    for (int i = 0; i < nw; i++) free(ex[i]);
    free(ex);
    free(base);
    free(inner);
    free(namepart);
}

/* A temporary binding must restore both the shell variable and the process
 * environment. A name may occur more than once, so unwind in reverse order. */
typedef struct {
    char *name, *value, *env;
    int exported;
} Binding;

static Var *find_binding(Shell *sh, const char *name) {
    for (int i = 0; i < sh->nvars; i++)
        if (!strcmp(sh->vars[i].name, name)) return &sh->vars[i];
    return NULL;
}

static void restore_bindings(Binding *saved, int count) {
    if (!saved) return;
    while (count) {
        Binding *b = &saved[--count];
        if (b->value) {
            sh_setenv(b->name, b->value, b->exported);
            Var *v = find_binding(shell_get(), b->name);
            if (v) v->exported = b->exported;
        } else sh_unsetenv(b->name);
        if (b->env) setenv(b->name, b->env, 1);
        else unsetenv(b->name);
        if (!strcmp(b->name, "PATH")) hash_reset();
        free(b->env);
        free(b->value);
        free(b->name);
    }
    free(saved);
}

static int push_compound_redirs(Redir *, int *, int *, int *);
static void pop_compound_redirs(int, int, int);

/* Determine assignments from source words, before a substitution can
 * synthesize a NAME= prefix. Expand their values one at a time without
 * splitting or globbing, after the command arguments have been expanded. */
static int execute_simple(ASTNode *node, int background_child) {
    if (!node || node->type != NODE_COMMAND) return 1;
    Shell *sh = shell_get();
    sh->sub_status = 0;
    int n_assign = 0;
    while (n_assign < node->argc && is_assignment(node->argv[n_assign])) n_assign++;
    int expanded_argc = node->argc - n_assign;
    char **expanded_argv = expanded_argc ? expand_words_q(node->argv + n_assign,
        node->argv_quoted ? node->argv_quoted + n_assign : NULL, &expanded_argc) : NULL;
    Binding *saved = expanded_argc && n_assign ? sh_malloc(n_assign * sizeof *saved) : NULL;
    int bound = 0;
    for (int i = 0; i < n_assign && !sh->exit_request; i++) {
        const char *word = node->argv[i];
        if (!expanded_argc && is_array_literal(word)) {
            exec_array_literal(word, sh->opt_allexport);
            continue;
        }
        int op;
        int n = assign_prefix_len(word, &op);
        char *name = sh_strndup(word, n - 1 - op);
        char *value = expand_string_no_split(word + n);
        if (sh->exit_request) { free(name); free(value); break; }
        if (saved) {
            Var *v = find_binding(sh, name);
            const char *env = getenv(name);
            saved[bound++] = (Binding){name, v && v->value ? sh_strdup(v->value) : NULL,
                                       env ? sh_strdup(env) : NULL, v && v->exported};
            sh_setenv(name, value, 1);
        } else {
            sh_assign(name, value, sh->opt_allexport, op);
            free(name);
        }
        free(value);
    }
    if (sh->exit_request || (expanded_argc && (!expanded_argv || !expanded_argv[0]))) {
        restore_bindings(saved, bound);
        var_free_list(expanded_argv, expanded_argc);
        return 1;
    }
    if (!expanded_argc) {
        int in, out, err;
        int rc = push_compound_redirs(node->redirs, &in, &out, &err);
        pop_compound_redirs(in, out, err);
        free(expanded_argv);
        return sh->exit_status = rc < 0 ? 1 : sh->sub_status;
    }
    char **cmd_argv = expanded_argv;
    int cmd_argc = expanded_argc;

    /* first, check if it's a shell function */
    Function *fn = exec_func_lookup(cmd_argv[0]);
    /* check builtins */
    builtin_fn bf = builtin_lookup(cmd_argv[0]);
    /* a `[[ ... ]]` condition word (marker \001) is handled by builtin_test
     * regardless of its literal text */
    if (!bf && cmd_argv[0] && cmd_argv[0][0] == '\001')
        bf = builtin_lookup("test");
    if (bf || fn) {
        /* Functions and builtins share descriptor restoration. */
        int saved_stdin = -1, saved_stdout = -1, saved_stderr = -1;
        int redir_failed = 0;

        /* set up redirections */
        for (Redir *r = node->redirs; r; r = r->next) {
            int bpsub_fd = -1;
            int brname_owned = 0;
            const char *rname = redir_resolve_name_ex(r->filename, &bpsub_fd,
                                                      &brname_owned);
            switch (r->type) {
            case REDIR_IN:
                if (saved_stdin < 0) saved_stdin = dup(STDIN_FILENO);
                { int fd = open(rname, O_RDONLY);
                  if (fd < 0) { fprintf(stderr, "besh: %s: %s\n", rname, strerror(errno)); redir_failed = 1; }
                  else { dup2(fd, STDIN_FILENO); close(fd); } }
                break;
            case REDIR_OUT: {
                if (saved_stdout < 0) saved_stdout = dup(STDOUT_FILENO);
                int flags = O_WRONLY | O_CREAT | O_TRUNC;
                if (sh->opt_noclobber) flags |= O_EXCL;
                int fd = open(rname, flags, 0644);
                if (fd < 0) {
                    fprintf(stderr, "besh: %s: %s\n", rname, strerror(errno));
                    redir_failed = 1;
                } else {
                    dup2(fd, STDOUT_FILENO); close(fd);
                }
                break;
            }
            case REDIR_APPEND:
                if (saved_stdout < 0) saved_stdout = dup(STDOUT_FILENO);
                { int fd = open(rname, O_WRONLY|O_CREAT|O_APPEND, 0644);
                  if (fd < 0) { fprintf(stderr, "besh: %s: %s\n", rname, strerror(errno)); redir_failed = 1; }
                  else { dup2(fd, STDOUT_FILENO); close(fd); } }
                break;
            case REDIR_ERR:
                if (saved_stderr < 0) saved_stderr = dup(STDERR_FILENO);
                { int fd = open(rname, O_WRONLY|O_CREAT|O_TRUNC, 0644);
                  if (fd < 0) { fprintf(stderr, "besh: %s: %s\n", rname, strerror(errno)); redir_failed = 1; }
                  else { dup2(fd, STDERR_FILENO); close(fd); } }
                break;
            case REDIR_BOTH:
                if (saved_stdout < 0) saved_stdout = dup(STDOUT_FILENO);
                if (saved_stderr < 0) saved_stderr = dup(STDERR_FILENO);
                { int fd = open(rname, O_WRONLY|O_CREAT|O_TRUNC, 0644);
                  if (fd < 0) { fprintf(stderr, "besh: %s: %s\n", rname, strerror(errno)); redir_failed = 1; }
                  else { dup2(fd, STDOUT_FILENO); dup2(fd, STDERR_FILENO); close(fd); } }
                break;
            case REDIR_ERRAPPEND:
                if (saved_stderr < 0) saved_stderr = dup(STDERR_FILENO);
                { int fd = open(rname, O_WRONLY|O_CREAT|O_APPEND, 0644);
                  if (fd < 0) { fprintf(stderr, "besh: %s: %s\n", rname, strerror(errno)); redir_failed = 1; }
                  else { dup2(fd, STDERR_FILENO); close(fd); } }
                break;
            case REDIR_CLOBBER:
                if (saved_stdout < 0) saved_stdout = dup(STDOUT_FILENO);
                { int fd = open(rname, O_WRONLY|O_CREAT|O_TRUNC, 0644);
                  if (fd < 0) { fprintf(stderr, "besh: %s: %s\n", rname, strerror(errno)); redir_failed = 1; }
                  else { dup2(fd, STDOUT_FILENO); close(fd); } }
                break;
            case REDIR_HEREDOC:
            case REDIR_HEREDOC_DASH: {
                if (saved_stdin < 0) saved_stdin = dup(STDIN_FILENO);
                if (saved_stdin < 0 || install_document(r, STDIN_FILENO) < 0) redir_failed = 1;
                break;
            }
            case REDIR_DUPIN:
            case REDIR_DUPOUT:
                if (r->src_fd == STDIN_FILENO) {
                    if (saved_stdin < 0) saved_stdin = dup(STDIN_FILENO);
                    dup2(r->fd, STDIN_FILENO);
                } else if (r->src_fd == STDERR_FILENO) {
                    if (saved_stderr < 0) saved_stderr = dup(STDERR_FILENO);
                    dup2(r->fd, STDERR_FILENO);
                } else {
                    if (saved_stdout < 0) saved_stdout = dup(STDOUT_FILENO);
                    dup2(r->fd, STDOUT_FILENO);
                }
                break;
            case REDIR_CLOSE:
                if (r->src_fd == STDIN_FILENO) {
                    if (saved_stdin < 0) saved_stdin = dup(STDIN_FILENO);
                    close(STDIN_FILENO);
                } else if (r->src_fd == STDERR_FILENO) {
                    if (saved_stderr < 0) saved_stderr = dup(STDERR_FILENO);
                    close(STDERR_FILENO);
                } else {
                    if (saved_stdout < 0) saved_stdout = dup(STDOUT_FILENO);
                    close(STDOUT_FILENO);
                }
                break;
            default: break;
            }
            if (bpsub_fd >= 0) close(bpsub_fd);
            if (brname_owned) free((void *)rname);
        }

        /* A redirection failure must abort the command (bash reports the
         * error and returns 1 without running the builtin). */
        if (redir_failed) {
            if (saved_stdin >= 0)  { dup2(saved_stdin, STDIN_FILENO); close(saved_stdin); }
            if (saved_stdout >= 0) { dup2(saved_stdout, STDOUT_FILENO); close(saved_stdout); }
            if (saved_stderr >= 0) { dup2(saved_stderr, STDERR_FILENO); close(saved_stderr); }
            restore_bindings(saved, bound);
            for (int j = 0; j < expanded_argc; j++) free(expanded_argv[j]);
            free(expanded_argv);
            sh->exit_status = 1;
            return 1;
        }

        int ret = fn ? call_shell_function(fn, cmd_argc - 1, cmd_argv + 1)
                     : bf(cmd_argc, cmd_argv);
        if (node->redirs) flush_outputs();

        /* restore fds */
        if (saved_stdin >= 0)  { dup2(saved_stdin, STDIN_FILENO); close(saved_stdin); }
        if (saved_stdout >= 0) { dup2(saved_stdout, STDOUT_FILENO); close(saved_stdout); }
        if (saved_stderr >= 0) { dup2(saved_stderr, STDERR_FILENO); close(saved_stderr); }

        /* restore env from prefix assignments */
        restore_bindings(saved, bound);

        sh->exit_status = ret;
        for (int j = 0; j < expanded_argc; j++) free(expanded_argv[j]);
        free(expanded_argv);
        return ret;
    }

    /* autocd (fish/zsh): typing a directory name changes into it */
    char *autocd_path = (sh->opt_autocd && cmd_argv[0][0] != '/' &&
                         strchr(cmd_argv[0], '/') == NULL)
                            ? resolve_path(cmd_argv[0]) : NULL;
    if (sh->opt_autocd && cmd_argv[0][0] != '/' && strchr(cmd_argv[0], '/') == NULL &&
        !autocd_path) {
        struct stat st;
        if (stat(cmd_argv[0], &st) == 0 && S_ISDIR(st.st_mode)) {
            int r = cd_to(cmd_argv[0]);
            /* restore env from prefix assignments */
            restore_bindings(saved, bound);
            for (int j = 0; j < expanded_argc; j++) free(expanded_argv[j]);
            free(expanded_argv);
            sh->exit_status = r;
            return r;
        }
    }
    free(autocd_path);

    /* command_not_found_handler (zsh-style): when the command cannot be
     * resolved and a function of that name exists, call it with the whole
     * command line as arguments and adopt its exit status.  The handler
     * runs in the parent shell (so it can `cd`, print hints, offer to
     * install the missing package, …); a non-zero return from the fork
     * path below is consequently never reached. */
    Function *cnf = exec_func_lookup("command_not_found_handler");
    char *cnf_path = cnf ? resolve_path(cmd_argv[0]) : NULL;
    if (cnf && !cnf_path) {
        int r = call_shell_function(cnf, cmd_argc, cmd_argv);
        restore_bindings(saved, bound);
        for (int j = 0; j < expanded_argc; j++) free(expanded_argv[j]);
        free(expanded_argv);
        return r;
    }
    free(cnf_path);

    /* Resolve in the parent so subsequent commands share cached hits. */
    char *resolved = resolve_path(cmd_argv[0]);
    flush_outputs();
    /* A simple background job already owns the PID exposed through $!. */
    pid_t pid = background_child ? 0 : fork();
    if (pid < 0) {
        perror("besh: fork");
        free(resolved);
        restore_bindings(saved, bound);
        for (int j = 0; j < expanded_argc; j++) free(expanded_argv[j]);
        free(expanded_argv);
        return 1;
    }
    if (pid == 0) {
        /* child */
        signal(SIGINT, SIG_DFL);
        signal(SIGQUIT, SIG_DFL);
        signal(SIGTSTP, SIG_DFL);
        signal(SIGCHLD, SIG_DFL);

        /* set up redirections */
        if (node->redirs) {
            if (setup_redirections(node->redirs) < 0) _exit(1);
        }

        execvp(resolved ? resolved : cmd_argv[0], cmd_argv);
        int err = errno;
        fprintf(stderr, "besh: %s: %s\n", cmd_argv[0], strerror(err));
        _exit(err == ENOENT || err == ENOTDIR ? 127 : 126);
    }
    free(resolved);

    /* parent */
    /* set process group for job control */
    if (sh->job_interactive) {
        setpgid(pid, pid);
    }

    int ret = wait_for_pid(pid);

    /* restore env from prefix assignments */
    restore_bindings(saved, bound);

    sh->exit_status = ret;
    for (int j = 0; j < expanded_argc; j++) free(expanded_argv[j]);
    free(expanded_argv);
    return ret;
}

int execute_command(ASTNode *node) {
    return execute_simple(node, 0);
}

/* ---- execute a pipeline -------------------------------------- */
int execute_pipeline(ASTNode *pipeline) {
    if (!pipeline) return 0;
    if (pipeline->type != NODE_PIPELINE) {
        return execute_node_internal(pipeline, NULL, NULL, 0);
    }

    Shell *sh = shell_get();

    /* collect all commands in the pipeline */
    ASTNode *cmds[256];
    int ncmds = 0;
    ASTNode *cur = pipeline;
    while (cur && cur->type == NODE_PIPELINE && ncmds < 255) {
        cmds[ncmds++] = cur->right;
        cur = cur->left;
    }
    if (cur && cur->type == NODE_PIPELINE) {
        fputs("besh: pipeline exceeds 256 commands\n", stderr);
        return 2;
    }
    if (cur) cmds[ncmds++] = cur;
    flush_outputs();
    /* reverse to original order */
    for (int i = 0; i < ncmds / 2; i++) {
        ASTNode *tmp = cmds[i];
        cmds[i] = cmds[ncmds - 1 - i];
        cmds[ncmds - 1 - i] = tmp;
    }

    /* create pipes */
    int pipes[256][2];
    pid_t pids[256] = {0};

    for (int i = 0; i < ncmds - 1; i++) {
        if (pipe(pipes[i]) < 0) {
            perror("pipe");
            for (int k = 0; k < i; k++) { close(pipes[k][0]); close(pipes[k][1]); }
            return 1;
        }
    }

    int parent_last = sh->opt_lastpipe && !sh->job_interactive && !sh->async_depth && ncmds > 1;
    int children = ncmds - parent_last;
    for (int i = 0; i < children; i++) {
        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            for (int k = 0; k < ncmds-1; k++) { close(pipes[k][0]); close(pipes[k][1]); }
            for (int k = 0; k < i; k++) { kill(pids[k], SIGKILL); wait_for_pid(pids[k]); }
            return 1;
        }
        if (pid == 0) {
            /* child */
            signal(SIGINT, SIG_DFL);
            signal(SIGQUIT, SIG_DFL);
            signal(SIGTSTP, SIG_DFL);
            /* Inherited handlers must not survive into the child.  A
             * `producer | while ... done` stage that itself forks would
             * otherwise have the *parent's* SIGCHLD handler reaping its
             * own children behind its back, so `wait` returned ECHILD and
             * the grandchild's status was lost. */
            signal(SIGCHLD, SIG_DFL);

            /* stdin from previous pipe */
            if (i > 0) {
                dup2(pipes[i - 1][0], STDIN_FILENO);
            }
            /* stdout to next pipe */
            if (i < ncmds - 1) {
                dup2(pipes[i][1], STDOUT_FILENO);
            }

            /* close all pipe fds */
            for (int j = 0; j < ncmds - 1; j++) {
                close(pipes[j][0]);
                close(pipes[j][1]);
            }

            /* A stage already has its own process. Share ordinary command
             * dispatch, including assignments, functions and redirections. */
            sh->job_interactive = 0;
            int rc = cmds[i]->type == NODE_COMMAND
                   ? execute_simple(cmds[i], 1)
                   : execute_node_internal(cmds[i], NULL, NULL, 0);
            flush_outputs();
            _exit(rc);
        }
        pids[i] = pid;

        /* set process group for first command */
        if (i == 0 && sh->job_interactive) {
            setpgid(pid, pid);
        } else if (sh->job_interactive) {
            setpgid(pid, pids[0]);
        }
    }

    /* Close every write end before running a parent stage, or the last
     * reader could wait forever for its own copy of the writer. */
    for (int i = 0; i < ncmds - 1; i++) {
        if (!parent_last || i != ncmds - 2) close(pipes[i][0]);
        close(pipes[i][1]);
    }
    int parent_status = 1;
    if (parent_last) {
        int input = pipes[ncmds-2][0];
        int saved = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 10);
        if (saved < 0 || dup2(input, STDIN_FILENO) < 0) {
            perror("besh: lastpipe");
            close(input);
        } else {
            close(input);
            sh->in_condition++;
            parent_status = execute_node_internal(cmds[ncmds-1], NULL, NULL, 0);
            sh->in_condition--;
            if (dup2(saved, STDIN_FILENO) < 0) {
                perror("besh: restoring stdin");
                parent_status = 1;
            }
        }
        if (saved >= 0) close(saved);
    }

    /* bring pipeline to foreground */
    if (sh->job_interactive) {
        tcsetpgrp(sh->term_fd, pids[0]);
    }

    var_array_clear("PIPESTATUS");
    /* wait for all children */
    int last_status = 0;
    int pipefail_status = 0;      /* last non-zero, for set -o pipefail */
    for (int i = 0; i < ncmds; i++) {
        int status = i < children ? wait_for_pid(pids[i]) : parent_status;
        char code[24];
        snprintf(code, sizeof(code), "%d", status);
        var_array_set("PIPESTATUS", i, code);
        if (i == ncmds - 1) last_status = status;
        if (status != 0) pipefail_status = status;
    }

    /* restore foreground */
    if (sh->job_interactive) {
        tcsetpgrp(sh->term_fd, sh->shell_pgid);
    }

    /* `set -o pipefail`: the pipeline fails if ANY stage failed, using the
     * right-most non-zero status — plain bash semantics. */
    if (sh->opt_pipefail && pipefail_status != 0)
        last_status = pipefail_status;

    sh->exit_status = last_status;
    return last_status;
}

/* ---- internal execution dispatcher --------------------------- */
/* Compound commands can carry redirections too (`while ...; done < f`,
 * `{ ...; } 2>&1`, `for i in ...; do ...; done > out`).  They must apply
 * for the whole construct, so they are installed before the body runs and
 * undone afterwards — unlike a simple command, which keeps them for the
 * lifetime of its forked child.
 *
 * Returns 0 on success (the saved fds are written to *save_in/out/err, -1
 * when not saved), or -1 if a redirection could not be opened. */
static int push_compound_redirs(Redir *redirs, int *save_in, int *save_out,
                                int *save_err) {
    *save_in = *save_out = *save_err = -1;
    if (!redirs) return 0;

    int psub_fd = -1;
    int name_owned = 0;
    const char *name = NULL;

    for (Redir *r = redirs; r; r = r->next) {
        psub_fd = -1;
        name_owned = 0;
        name = redir_resolve_name_ex(r->filename, &psub_fd, &name_owned);
        switch (r->type) {
        case REDIR_HEREDOC:
        case REDIR_HEREDOC_DASH:
            if (*save_in < 0) *save_in = dup(STDIN_FILENO);
            if (*save_in < 0 || install_document(r, STDIN_FILENO) < 0) goto crd_fail;
            break;
        case REDIR_IN:
            if (*save_in < 0) *save_in = dup(STDIN_FILENO);
            { int fd = open(name, O_RDONLY);
              if (fd < 0) { perror(name); goto crd_fail; }
              dup2(fd, STDIN_FILENO); close(fd); }
            break;
        case REDIR_OUT:
        case REDIR_CLOBBER:
            if (*save_out < 0) *save_out = dup(STDOUT_FILENO);
            { int fd = open(name, O_WRONLY|O_CREAT|O_TRUNC, 0644);
              if (fd < 0) { perror(name); goto crd_fail; }
              dup2(fd, STDOUT_FILENO); close(fd); }
            break;
        case REDIR_APPEND:
            if (*save_out < 0) *save_out = dup(STDOUT_FILENO);
            { int fd = open(name, O_WRONLY|O_CREAT|O_APPEND, 0644);
              if (fd < 0) { perror(name); goto crd_fail; }
              dup2(fd, STDOUT_FILENO); close(fd); }
            break;
        case REDIR_ERR:
            if (*save_err < 0) *save_err = dup(STDERR_FILENO);
            { int fd = open(name, O_WRONLY|O_CREAT|O_TRUNC, 0644);
              if (fd < 0) { perror(name); goto crd_fail; }
              dup2(fd, STDERR_FILENO); close(fd); }
            break;
        case REDIR_ERRAPPEND:
            if (*save_err < 0) *save_err = dup(STDERR_FILENO);
            { int fd = open(name, O_WRONLY|O_CREAT|O_APPEND, 0644);
              if (fd < 0) { perror(name); goto crd_fail; }
              dup2(fd, STDERR_FILENO); close(fd); }
            break;
        case REDIR_BOTH:
            if (*save_out < 0) *save_out = dup(STDOUT_FILENO);
            if (*save_err < 0) *save_err = dup(STDERR_FILENO);
            { int fd = open(name, O_WRONLY|O_CREAT|O_TRUNC, 0644);
              if (fd < 0) { perror(name); goto crd_fail; }
              dup2(fd, STDOUT_FILENO); dup2(fd, STDERR_FILENO); close(fd); }
            break;
        case REDIR_DUPIN:
        case REDIR_DUPOUT: {
            int tf = (r->src_fd == STDIN_FILENO)  ? STDIN_FILENO
                   : (r->src_fd == STDERR_FILENO) ? STDERR_FILENO
                                                  : STDOUT_FILENO;
            if (tf == STDIN_FILENO)       { if (*save_in  < 0) *save_in  = dup(tf); }
            else if (tf == STDERR_FILENO) { if (*save_err < 0) *save_err = dup(tf); }
            else                          { if (*save_out < 0) *save_out = dup(tf); }
            dup2(r->fd, tf);
            break;
        }
        case REDIR_CLOSE: {
            int tf = (r->src_fd == STDIN_FILENO)  ? STDIN_FILENO
                   : (r->src_fd == STDERR_FILENO) ? STDERR_FILENO
                                                  : STDOUT_FILENO;
            if (tf == STDIN_FILENO)       { if (*save_in  < 0) *save_in  = dup(tf); }
            else if (tf == STDERR_FILENO) { if (*save_err < 0) *save_err = dup(tf); }
            else                          { if (*save_out < 0) *save_out = dup(tf); }
            close(tf);
            break;
        }
        default:
            break;
        }
        /* release the temporary fd / process-substitution pipe end */
        if (psub_fd >= 0) close(psub_fd);
        if (name_owned) free((void *)name);
    }
    return 0;

crd_fail:
    if (psub_fd >= 0) close(psub_fd);
    if (name_owned) free((void *)name);
    return -1;
}

static void pop_compound_redirs(int save_in, int save_out, int save_err) {
    if (save_in  >= 0) { dup2(save_in,  STDIN_FILENO);  close(save_in);  }
    if (save_out >= 0) { dup2(save_out, STDOUT_FILENO); close(save_out); }
    if (save_err >= 0) { dup2(save_err, STDERR_FILENO); close(save_err); }
}

/* Return a copy of `s` in which every glob metacharacter is escaped, so
 * fnmatch() compares the text literally.  Used for case alternatives that
 * were written as a quoted word: bash builds those patterns from the raw
 * word, and characters originating inside quotes are not special, so the
 * resulting string still matches only itself. */
static char *glob_escape_literal(const char *s) {
    size_t n = strlen(s);
    char *out = sh_malloc(n * 2 + 1);
    size_t at = 0;
    for (size_t i = 0; i < n; i++) {
        if (strchr("*?[]\\", s[i]))
            out[at++] = '\\';
        out[at++] = s[i];
    }
    out[at] = '\0';
    return out;
}

static int execute_node_internal(ASTNode *node, int *pipe_in, int *pipe_out,
                                 int async) {
    Shell *sh = shell_get();
    if (!node) return 0;

    /* Set by constructs that are inherently exempt from errexit (&& / ||
     * lists, `!` pipelines).  Reaching the generic check below with
     * `sh->exit_request` set means a *nested* construct that IS subject
     * to errexit failed, so the request must survive.  Clearing it here
     * instead would silently disable `set -e` for everything below. */
    int exempt_errexit = 0;

    /* NB: no psub_reap() here.  Reaping on *entry* looks tidy — it would
     * cover every return path of this large function — but it deadlocks on
     * an unbounded producer bound to a self-consuming consumer:
     *
     *     while read l; do echo "$l"; done < <(yes)
     *
     * The second iteration calls psub_reap() while the loop is still
     * reading, and waitpid(yes, ..., 0) blocks forever: the child is
     * blocked in write(2) because the loop has stopped draining the pipe
     * (it is stuck waiting for the child to die).  Neither side can make
     * progress.  bash reaps substitutions only after the command that owns
     * them has finished, so we do the same — see execute_string() and
     * shell_destroy(), which between them cover every exit. */

    /* A signal with a `trap` action may have arrived while we were
     * blocked in waitpid() or read().  Run it now, between commands,
     * where the parser and the allocator are safe to use.  This is a
     * cheap no-op when no trap is installed or nothing is pending. */
    trap_run_pending();

    /* `return` unwinds the current function body / sourced file */
    if (sh->return_request) return sh->exit_status;

    int ret = 0;

    /* Compound commands carry their own redirections; install them for the
     * whole construct.  Simple commands handle redirections internally
     * (possibly in a forked child), so they are excluded here. */
    int cr_in = -1, cr_out = -1, cr_err = -1;
    int cr_active = 0;
    switch (node->type) {
    case NODE_ARITH:
    case NODE_ARITH_FOR:
    case NODE_WHILE:
    case NODE_FOR:
    case NODE_IF:
    case NODE_CASE:
    case NODE_SUBSHELL:
    case NODE_BRACEGROUP:
        if (node->redirs) {
            if (push_compound_redirs(node->redirs, &cr_in, &cr_out, &cr_err) < 0) {
                pop_compound_redirs(cr_in, cr_out, cr_err);
                sh->exit_status = 1;
                return 1;
            }
            cr_active = 1;
        }
        break;
    default:
        break;
    }

    switch (node->type) {

    case NODE_ARITH:
    case NODE_COMMAND: {
        /* handle pipe_in / pipe_out for pipeline children */
        if (pipe_in)  { dup2(*pipe_in, STDIN_FILENO); close(*pipe_in); }
        if (pipe_out) { dup2(*pipe_out, STDOUT_FILENO); close(*pipe_out); }
        event_run(EV_DEBUG);
        if (!sh->running) return sh->exit_status;
        if (node->type == NODE_ARITH) {
            long value;
            ret = arithmetic_eval(node->argv[0], 0, &value) < 0 || !value;
        } else ret = execute_command(node);
        if (sh->last_single_status != ret) {
            char code[24];
            snprintf(code, sizeof(code), "%d", ret);
            if (sh_getenv("PIPESTATUS[1]")) var_array_clear("PIPESTATUS");
            var_array_set("PIPESTATUS", 0, code);
            sh->last_single_status = ret;
        }
        break;
    }

    case NODE_PIPELINE:
        ret = execute_pipeline(node);
        break;

    case NODE_LIST: {
        /* Sequential list.  `a && b; c` must still run `c` even though the
         * `&&` list came back non-zero.  The parse tree is left-nested
         * (LIST(LIST(stmt, stmt), stmt)), so the exemption flag has to
         * travel outward: a list whose last-executed statement was exempt
         * is itself exempt.  Only a genuinely failing statement that is
         * NOT exempt leaves `exit_request` set for us to honour. */
        ret = execute_node_internal(node->left, NULL, NULL, async);
        if (!sh->running) return sh->exit_status;
        int left_exempt = sh->last_exempt;
        sh->last_exempt = 0;          /* will be re-set by the right side */
        if (sh->break_request || sh->continue_request || sh->return_request)
            break;
        if (left_exempt && sh->opt_errexit) sh->exit_request = 0;
        if (sh->exit_request) break;
        ret = execute_node_internal(node->right, NULL, NULL, async);
        /* `last_exempt` now describes the right operand; the generic reset
         * below would wipe it for a non-exempt node, so make this node
         * count as exempt when its last statement was. */
        exempt_errexit = sh->last_exempt;
        break;
    }

    case NODE_AND:
    case NODE_OR: {
        sh->in_condition++;
        ret = execute_node_internal(node->left, NULL, NULL, async);
        sh->in_condition--;
        if (sh->running && !sh->exit_request && !sh->return_request &&
            ((node->type == NODE_AND) == (ret == 0))) {
            ret = execute_node_internal(node->right, NULL, NULL, async);
            exempt_errexit = sh->last_exempt;
        } else {
            exempt_errexit = sh->last_exempt = 1;
        }
        break;
    }

    case NODE_BG: {
        flush_outputs();
        pid_t pid = fork();
        if (pid < 0) {
            perror("besh: fork");
            ret = 1;
        } else if (pid == 0) {
            /* child — run in background */
            sh->async_depth++;
            signal(SIGINT, SIG_DFL);
            signal(SIGQUIT, SIG_DFL);
            signal(SIGCHLD, SIG_DFL);   /* never inherit the shell's reaper */
            if (sh->job_interactive) {
                setpgid(0, 0);  /* new process group */
            }
            /* _exit() skips stdio flushing, so a builtin that printed with
             * printf (pwd, jobs, type, …) would lose its buffered output
             * whenever stdout is a pipe or a file rather than a terminal.
             * Flush explicitly, exactly as the pipeline child does. */
            int bgret = node->left && node->left->type == NODE_COMMAND
                      ? execute_simple(node->left, 1)
                      : execute_node_internal(node->left, NULL, NULL, 0);
            flush_outputs();
            _exit(bgret);
        } else {
            /* parent */
            if (sh->job_interactive) {
                setpgid(pid, pid);
            }
            pid_t pids[1] = { pid };

            /* build command string for job listing */
            char cmdstr[1024] = "";
            if (node->left && node->left->type == NODE_COMMAND && node->left->argc > 0) {
                for (int i = 0; i < node->left->argc && strlen(cmdstr) < 1000; i++) {
                    if (i > 0) strcat(cmdstr, " ");
                    strncat(cmdstr, node->left->argv[i], 1000 - strlen(cmdstr));
                }
            }
            sh->last_background = pid;
            job_add(pid, pids, 1, cmdstr);
            /* The `[1] 12345` line is an *interactive* convenience: bash
             * only prints it when job control is on, so a script's stderr
             * stays clean.  Printing it unconditionally made every
             * backgrounded command in a script emit noise the reference
             * shell never produces. */
            if (sh->job_interactive)
                fprintf(stderr, "[%d] %d\n", sh->njob, pid);
            ret = 0;
        }
        break;
    }

    case NODE_NOT: {
        /* `! cmd` inverts the status, so a failure is expected control
         * flow — errexit must not fire for the negated command. */
        sh->in_condition++;
        ret = execute_node_internal(node->left, NULL, NULL, async);
        sh->in_condition--;
        if (sh->opt_errexit) sh->exit_request = 0;
        ret = (ret == 0) ? 1 : 0;
        exempt_errexit = 1;
        sh->last_exempt = 1;
        break;
    }

    case NODE_SUBSHELL: {
        flush_outputs();
        pid_t pid = fork();
        if (pid < 0) {
            perror("besh: fork");
            ret = 1;
        } else if (pid == 0) {
            signal(SIGINT, SIG_DFL);
            signal(SIGQUIT, SIG_DFL);
            signal(SIGCHLD, SIG_DFL);
            if (sh->job_interactive) setpgid(0, 0);
            /* as above: flush before _exit, or a builtin's buffered output
             * is discarded when stdout is not a terminal */
            int subret = execute_node_internal(node->left, NULL, NULL, 0);
            flush_outputs();
            _exit(subret);
        } else {
            if (sh->job_interactive) {
                setpgid(pid, pid);
                tcsetpgrp(sh->term_fd, pid);
            }
            ret = wait_for_pid(pid);
            if (sh->job_interactive) {
                tcsetpgrp(sh->term_fd, sh->shell_pgid);
            }
        }
        break;
    }

    case NODE_BRACEGROUP:
        /* `{ list; }` runs in the current shell — only the redirections
         * (if any) are scoped, and those are installed above.  This is
         * what makes `{ cd /tmp; pwd; }` affect the parent shell while
         * `( cd /tmp; pwd )` does not. */
        ret = execute_node_internal(node->left, NULL, NULL, 0);
        break;

    case NODE_FUNCDEF:
        /* Install the function *now*, not at parse time: the whole line is
         * parsed before any of it runs, so a later `unset -f` on the same
         * line would otherwise erase a definition that appears after it.
         * func_register() overwrites a same-named entry in place, which is
         * what makes redefinition take effect.  Ownership of the body
         * moves to the function table, so clear it here to keep ast_free()
         * from freeing it twice. */
        if (node->func_name && node->func_body) {
            func_register(node->func_name, node->func_body);
            node->func_body = NULL;
        }
        ret = 0;
        break;

    case NODE_IF: {
        sh->in_condition++;          /* suppress errexit while testing */
        int cond_ret = execute_node_internal(node->cond, NULL, NULL, 0);
        sh->in_condition--;
        if (cond_ret == 0) {
            ret = execute_node_internal(node->body, NULL, NULL, 0);
        } else if (node->else_body) {
            ret = execute_node_internal(node->else_body, NULL, NULL, 0);
        }
        break;
    }

    case NODE_ARITH_FOR: {
        long value;
        if (arithmetic_eval(node->argv[0], 0, &value) < 0) { ret = 1; break; }
        for (;;) {
            if (arithmetic_eval(node->argv[1], 1, &value) < 0) { ret = 1; break; }
            if (!value) break;
            ret = execute_node_internal(node->body, NULL, NULL, 0);
            psub_reap_nonblock();
            if (!sh->running || sh->exit_request || sh->return_request) break;
            if (sh->break_request) { sh->break_request = 0; break; }
            sh->continue_request = 0;
            if (arithmetic_eval(node->argv[2], 0, &value) < 0) { ret = 1; break; }
        }
        break;
    }
    case NODE_FOR: {
        char *var_name = node->func_name;  /* variable name stored here */
        char **items = NULL;
        int nitems = 0;

        if (node->cond && node->cond->type == NODE_COMMAND) {
            /* expand the word list: honours $list, "${a[@]}", "$@", globs */
            int wc = node->cond->argc;
            char **w = sh_malloc((wc + 1) * sizeof(char *));
            int *wq = sh_malloc((wc + 1) * sizeof(int));
            for (int i = 0; i < wc; i++) {
                w[i] = sh_strdup(node->cond->argv[i]);
                wq[i] = node->cond->argv_quoted ? node->cond->argv_quoted[i] : 0;
            }
            w[wc] = NULL;
            items = expand_words_q(w, wq, &wc);
            nitems = wc;
            for (int i = 0; i < node->cond->argc; i++) free(w[i]);
            free(w);
            free(wq);
        } else {
            /* no `in` list: iterate over the positional parameters */
            nitems = sh->npositional;
            items = sh_malloc((nitems ? nitems : 1) * sizeof(char *));
            for (int i = 0; i < nitems; i++)
                items[i] = sh_strdup(sh->positional[i]);
        }

        for (int i = 0; i < nitems; i++) {
            sh_setenv(var_name, items[i], 0);
            ret = execute_node_internal(node->body, NULL, NULL, 0);
            psub_reap_nonblock();
            if (!sh->running || sh->exit_request || sh->return_request) break;
            if (sh->break_request) {
                sh->break_request = 0;
                break;
            }
            if (sh->continue_request) {
                sh->continue_request = 0;
                continue;
            }
        }
        for (int i = 0; i < nitems; i++) free(items[i]);
        free(items);
        break;
    }

    case NODE_WHILE: {
        int is_until = (node->argc == 1);
        while (1) {
            sh->in_condition++;      /* suppress errexit while testing */
            int cond_ret = execute_node_internal(node->cond, NULL, NULL, 0);
            sh->in_condition--;
            if (!sh->running || sh->exit_request || sh->return_request) break;
            if (is_until) { if (cond_ret == 0) break; }
            else          { if (cond_ret != 0) break; }
            if (sh->exit_request) break;
            ret = execute_node_internal(node->body, NULL, NULL, 0);
            psub_reap_nonblock();
            if (!sh->running || sh->exit_request || sh->return_request) break;
            if (sh->exit_request) break;
            if (sh->break_request) {
                sh->break_request = 0;
                break;
            }
            if (sh->continue_request) {
                sh->continue_request = 0;
                continue;
            }
        }
        break;
    }

    case NODE_CASE: {
        /* The case *word* is a plain value: `case "a*b"` compares against
         * the three-character string a*b, so any quote-protection escape
         * has to be resolved here.  expand_string() deliberately keeps
         * the glob-escape backslashes for the pattern stage, which would
         * leave the subject as the literal text `a\*b` and break every
         * quoted word containing a glob character.  The no-split variant
         * is the one that unescapes, and it is also what a case word
         * wants: no word splitting, always exactly one word. */
        char *expanded = expand_string_no_split(node->case_word);
        int matched = 0;

        for (int i = 0; i < node->case_count && !matched; i++) {
            /* patterns are joined with '|' — split and fnmatch each.
             *
             * Each alternative must be *expanded* before matching: a case
             * pattern is a word like any other, so `case $x in $y)` and
             * `case $x in "$y")` both compare against the value of y.
             * The patterns were stored raw, and the unquoted form
             * therefore never matched anything — a whole class of
             * scripts silently took the `*)` branch. */
            char *pat_copy = sh_strdup(node->case_patterns[i]);
            char *save = NULL;
            char *token = strtok_r(pat_copy, "|", &save);
            while (token) {
                /* A case pattern is a word like any other, so it must be
                 * expanded before matching: `case $x in $y)` and
                 * `case $x in "$y")` both compare against the value of y.
                 * The patterns were stored raw, so neither form ever
                 * matched and the script silently fell through to `*)`.
                 *
                 * Quoting decides whether the *result* of that expansion is
                 * a pattern or a literal.  Bash builds the pattern from the
                 * word as written: characters that came out of a quoted
                 * expansion are not special, so `x="a*b"; case "axxb" in
                 * "$x")` compares against the three-character string "a*b"
                 * and does *not* match "axxb", while the unquoted `$x`
                 * stays a glob and does.  expand_string() drops the
                 * quoting information, so the k-th entry of
                 * case_pat_literal rescues it: when set, the expanded text
                 * is escaped so every byte is matched literally. */
                char *pat_exp = expand_string(token);
                if (node->case_pat_literal[i]) {
                    char *lit = glob_escape_literal(pat_exp);
                    free(pat_exp);
                    pat_exp = lit;
                }
                int rc_match = fnmatch(pat_exp, expanded, 0);
                free(pat_exp);
                if (rc_match == 0) { matched = 1; break; }
                token = strtok_r(NULL, "|", &save);
            }
            free(pat_copy);

            if (matched) {
                ret = execute_node_internal(node->case_bodies[i], NULL, NULL, 0);
            }
        }
        free(expanded);
        break;
    }

    default:
        break;
    }

    /* undo compound-command redirections before the status propagates, so
     * a following statement writes to the shell's own stdout again */
    if (cr_active) flush_outputs();
    if (cr_active) pop_compound_redirs(cr_in, cr_out, cr_err);

    sh->exit_status = ret;

    if (ret && sh->running && !sh->in_condition && !sh->return_request &&
        (node->type == NODE_COMMAND || node->type == NODE_ARITH || node->type == NODE_PIPELINE))
        event_run(EV_ERR);

    /* ---- errexit (set -e) -------------------------------------------
     * bash does NOT trigger this when the failing command is part of a
     * condition (if/while/until, either operand of && / ||, or a `!`
     * pipeline), which is what sh->in_condition tracks.  When it does
     * fire, the shell unwinds: we flag `exit_request` so enclosing
     * constructs stop at once and the REPL / script loop terminates. */
    if (sh->opt_errexit && ret != 0 && sh->in_condition == 0 &&
        !exempt_errexit &&
        !sh->return_request && !sh->break_request && !sh->continue_request) {
        /* a failure inside a background job or a subshell child is not a
         * reason to kill the shell itself */
        if (node->type != NODE_BG) {
            sh->exit_request = 1;
        }
    }

    /* A node that is not inherently exempt clears the exemption flag, so
     * `false && true` followed by `echo` does not keep suppressing
     * errexit.  Exempt nodes set the flag themselves above. */
    if (!exempt_errexit && node->type != NODE_AND &&
        node->type != NODE_OR && node->type != NODE_NOT)
        sh->last_exempt = 0;

    return ret;
}

/* ---- execute an AST from the root ---------------------------- */
int execute_node(ASTNode *node, int *piped_fds) {
    (void)piped_fds;
    return execute_node_internal(node, NULL, NULL, 0);
}

/* ---- execute a string (parse + execute) ---------------------- */
/* Register a process-substitution child (and optionally the pipe end still
 * owned by the shell) for later reclamation.  `fd` is -1 when a redirection
 * took ownership of the descriptor instead.  The arrays grow on demand so a
 * line with many substitutions cannot silently lose track of any of them. */
void psub_register(int pid, int fd) {
    Shell *sh = shell_get();
    if (pid <= 0 && fd < 0) return;
    if (sh->npsub == sh->psub_cap) {
        sh->psub_cap = sh->psub_cap ? sh->psub_cap * 2 : 16;
        sh->psub_pids = sh_realloc(sh->psub_pids,
                                   (size_t)sh->psub_cap * sizeof(int));
        sh->psub_fds  = sh_realloc(sh->psub_fds,
                                   (size_t)sh->psub_cap * sizeof(int));
    }
    sh->psub_pids[sh->npsub] = pid;
    sh->psub_fds[sh->npsub]  = fd;
    sh->npsub++;
}

/* Release everything a process substitution left behind.
 *
 * `<(...)` / `>(...)` forks a child and hands the command a /dev/fd/N path.
 * Once that command has run, two things must happen or the shell degrades:
 *
 *   - close the parent-side descriptor, so the child writing into the pipe
 *     actually observes EOF (a leaked descriptor also keeps the pipe alive,
 *     which is why a later `while ... < <(...)` would read nothing), and
 *   - wait for the child, so it does not linger as a zombie for the whole
 *     session.
 *
 * Descriptors already handed to a redirection are closed by that caller
 * (they are recorded as -1 here); only the ones still owned by this queue
 * are closed.  Called at the end of every top-level command line, which is
 * where bash finalises substitutions too. */
void psub_reap(void) {
    Shell *sh = shell_get();
    if (sh->npsub == 0) return;

    for (int i = 0; i < sh->npsub; i++) {
        if (sh->psub_fds[i] >= 0) close(sh->psub_fds[i]);
    }
    for (int i = 0; i < sh->npsub; i++) {
        if (sh->psub_pids[i] > 0) {
            int status;
            while (waitpid(sh->psub_pids[i], &status, 0) < 0 && errno == EINTR)
                ;
        }
    }
    sh->npsub = 0;
}

/* Best-effort reclamation, safe to call from inside a loop body.
 *
 * With WNOHANG a substitution whose producer is still running — `yes`,
 * a long `sleep`, a tail -f — is simply *skipped* rather than waited for.
 * Only children that have already exited are waited on and removed from
 * the queue; the rest stay registered for a later, blocking psub_reap().
 *
 * The descriptor half is what matters inside a loop: it is closed as soon
 * as the command that consumed /dev/fd/N has returned, so a loop like
 *
 *     while [ $i -lt 40 ]; do diff <(echo $i) <(echo $i); i=$((i+1)); done
 *
 * does not climb to one leaked descriptor per iteration.  Closing it also
 * lets a *subsequent* producer see EOF, but it does not disturb a pipe
 * the current iteration's redirection is still reading from, because the
 * caller that installed that redirection owns its own dup'd descriptor. */
void psub_reap_nonblock(void) {
    Shell *sh = shell_get();
    if (sh->npsub == 0) return;

    /* close every parent-side pipe end we still own */
    for (int i = 0; i < sh->npsub; i++) {
        if (sh->psub_fds[i] >= 0) {
            close(sh->psub_fds[i]);
            sh->psub_fds[i] = -1;
        }
    }

    /* reap only the children that are already gone; compact in place */
    int keep = 0;
    for (int i = 0; i < sh->npsub; i++) {
        int pid = sh->psub_pids[i];
        if (pid > 0) {
            int status;
            pid_t r;
            do {
                r = waitpid(pid, &status, WNOHANG);
            } while (r < 0 && errno == EINTR);
            if (r <= 0) {
                /* still running (or unattributable — keep it just in case) */
                sh->psub_pids[keep] = pid;
                sh->psub_fds[keep]  = sh->psub_fds[i];
                keep++;
                continue;
            }
        }
        /* exited: drop it.  Its descriptor was closed above. */
        sh->psub_fds[i] = -1;
    }
    sh->npsub = keep;
}

int execute_string(const char *cmd) {
    if (!cmd || !*cmd) return 0;

    Shell *sh = shell_get();
    Lexer *l = lexer_new(cmd);

    /* handle multi-line / compound commands */
    ASTNode *ast = parse_complete(l);

    /* An unterminated quote is a syntax error, and bash refuses to run
     * anything at all: it exits with status 2 and executes none of the
     * input.  The lexer has already reported it; bail out here so the
     * mangled command tree is never executed. */
    if (l->syntax_error) {
        ast_free(ast);
        lexer_free(l);
        sh->exit_status = 2;
        if (!sh->job_interactive) {
            sh->exit_request = 1;
        }
        return 2;
    }

    if (!ast) {
        lexer_free(l);
        return 0;
    }

    if (sh->opt_xtrace) {
        fprintf(stderr, "+ %s\n", cmd);
    }

    int ret = execute_node_internal(ast, NULL, NULL, 0);

    ast_free(ast);
    lexer_free(l);
    psub_reap();          /* close pipes, reap children from <( ) / >( ) */
    job_notify();
    return ret;
}
