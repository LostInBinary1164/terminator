#include "shell.h"
#include "tab.h"
#include "history.h"
#include "multiwatch.h"
#include "script.h"
#include "jobs.h"

void shell_reset_child_signals(void) {
    signal(SIGINT, SIG_DFL);
    signal(SIGTSTP, SIG_DFL);
    signal(SIGQUIT, SIG_DFL);
    signal(SIGPIPE, SIG_DFL);
}

/* Ask Bash's syntax checker whether an unfinished command needs more input. */
static bool bash_parser_needs_more_input(const char *line) {
    int error_pipe[2];
    if (pipe(error_pipe) < 0) return false;

    pid_t pid = fork();
    if (pid < 0) {
        close(error_pipe[0]);
        close(error_pipe[1]);
        return false;
    }

    if (pid == 0) {
        close(error_pipe[0]);
        dup2(error_pipe[1], STDERR_FILENO);
        close(error_pipe[1]);
        execl("/bin/bash", "bash", "-n", "-c", line, (char *)NULL);
        _exit(127);
    }

    close(error_pipe[1]);
    char diagnostics[1024] = {0};
    size_t used = 0;
    while (used < sizeof(diagnostics) - 1) {
        ssize_t n = read(error_pipe[0], diagnostics + used, sizeof(diagnostics) - used - 1);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        used += (size_t)n;
    }
    close(error_pipe[0]);
    waitpid(pid, NULL, 0);

    return strstr(diagnostics, "unexpected end of file") != NULL ||
           strstr(diagnostics, "delimited by end-of-file") != NULL;
}

static const char *scan_word_end(const char *text, char closing, unsigned depth);

/* Find a separator at the command level, ignoring quoted or nested text. */
static const char *command_separator(const char *line, const char *separators) {
    char quote = 0;
    for (const char *p = line; *p; p++) {
        if (*p == '\\' && quote != '\'' && p[1]) {
            p++;
        } else if ((*p == '"' && quote != '\'') || (*p == '\'' && quote != '"')) {
            quote = quote ? 0 : *p;
        } else if (quote != '\'' && ((*p == '$' && p[1] == '(') || *p == '\x60')) {
            bool dollar = *p == '$';
            p = scan_word_end(p + (dollar ? 2 : 1), dollar ? ')' : '\x60', 1);
            if (!p) return NULL;
        } else if (!quote && strchr(separators, *p)) {
            if (*p != '#' || p == line || isspace((unsigned char)p[-1])) return p;
        }
    }
    return NULL;
}

bool shell_validate_operators(const char *line) {
    bool command = false, operand_needed = false;
    const char *p = line;
    for (;;) {
        while (isspace((unsigned char)*p)) p++;
        const char *op = command_separator(p, "|<>");
        if (!op || op > p) {
            if (*p && (!op || op > p)) {
                if (!operand_needed) command = true;
                operand_needed = false;
            }
            if (!op) return command && !operand_needed;
            p = op;
        }
        if (operand_needed) return false;
        if (*p == '|') {
            if (!command) return false;
            command = false;
            p++;
        } else {
            operand_needed = true;
            if (*p++ == '>' && *p == '>') p++;
        }
    }
}

void shell_normalize_script(char *line) {
    const char *separator;
    while ((separator = command_separator(line, ";#"))) {
        char *p = line + (separator - line);
        if (*p == ';') {
            *p = '\n';
            line = p + 1;
        } else {
            while (*p && *p != '\n') *p++ = ' ';
            line = p;
        }
    }
}

/* Run a complete multiline program in Bash and connect its output to the tab. */
static int shell_execute_bash_block(const char *line, int out_fd, struct Tab *tab) {
    pid_t pid = fork();
    if (pid < 0) return 1;

    if (pid == 0) {
        setpgid(0, 0);
        shell_reset_child_signals();
        if (tab && tab->cwd[0] && chdir(tab->cwd) < 0) _exit(1);
        if (tab && tab->command_input_fd >= 0) dup2(tab->command_input_fd, STDIN_FILENO);
        dup2(out_fd, STDOUT_FILENO);
        dup2(out_fd, STDERR_FILENO);
        execl("/bin/bash", "bash", "-c", line, (char *)NULL);
        dprintf(STDERR_FILENO, "terminator: cannot start bash\n");
        _exit(127);
    }

    setpgid(pid, pid);
    tab_set_foreground(tab, pid);

    if (tab) {
        pid_t *pids = malloc(sizeof(*pids));
        if (pids) {
            pids[0] = pid;
            Job *job = job_add(&tab->jobs, pid, line, pids, 1);
            if (job) {
                int status = job_wait(job);
                tab_set_foreground(tab, 0);
                if (job->state == JOB_STOPPED) {
                    job_register(&tab->jobs, job);
                    dprintf(out_fd, "\n[%d]+ Stopped %s\n", job->id, job->command);
                } else {
                    job_remove(&tab->jobs, job->id);
                }
                return status;
            }
            free(pids);
        }
        kill(-pid, SIGKILL);
    }
    int status = 0;
    pid_t result;
    do {
        result = waitpid(pid, &status, 0);
    } while (result < 0 && errno == EINTR);
    tab_set_foreground(tab, 0);
    if (result < 0) return 1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);

}

/* A nested substitution starts a fresh quoting context. */
static const char *scan_word_end(const char *text, char closing, unsigned depth) {
    if (depth >= 128) return NULL;
    char quote = 0;
    unsigned parens = 0;
    for (const char *p = text; *p; p++) {
        if (*p == '\\' && quote != '\'' && p[1]) {
            p++;
        } else if (*p == closing && (closing == '\x60' || (!quote && !parens))) {
            return p;
        } else if (quote == '\'') {
            if (*p == quote) quote = 0;
        } else if (*p == '"' || (*p == '\'' && !quote)) {
            quote = quote ? 0 : *p;
        } else if ((*p == '$' && p[1] == '(') || *p == '\x60') {
            bool dollar = *p == '$';
            p = scan_word_end(p + (dollar ? 2 : 1), dollar ? ')' : '\x60', depth + 1);
            if (!p) return NULL;
        } else if (!quote && closing == ')') {
            if (*p == '(') parens++;
            if (*p == ')' && parens) parens--;
        }
    }
    return !closing && !quote ? text + strlen(text) : NULL;
}

bool shell_has_open_syntax(const char *line) {
    size_t len = strlen(line);
    size_t escapes = 0;
    while (escapes < len && line[len - escapes - 1] == '\\') escapes++;
    return escapes % 2 || !scan_word_end(line, 0, 0);
}

bool shell_is_line_incomplete(const char *line) {
    if (!line) return false;
    while (isspace((unsigned char)*line)) line++;
    if (!*line || *line == '#') return false;
    const char *comment = command_separator(line, "#");
    if (comment) return bash_parser_needs_more_input(line);
    return shell_has_open_syntax(line) || bash_parser_needs_more_input(line);
}

/* Give the subshell local variables without exporting them or changing the app's environment. */
static char *substitution_script(const char *cmd, ScriptContext *ctx, int status) {
    size_t size = strlen(cmd) + 64;
    if (ctx) {
        for (int i = 0; i < ctx->var_count; i++)
            size += strlen(ctx->vars[i].name) + 4 * strlen(ctx->vars[i].value) + 4;
    }
    char *program = malloc(size);
    if (!program) return NULL;
    char *out = program;
    if (ctx) {
        for (int i = 0; i < ctx->var_count; i++) {
            const ScriptVar *var = &ctx->vars[i];
            size_t len = strlen(var->name);
            if (!len || isdigit((unsigned char)var->name[0]) ||
                strspn(var->name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_0123456789") != len)
                continue;
            memcpy(out, var->name, len);
            out += len;
            *out++ = '=';
            *out++ = '\'';
            for (const char *p = var->value; *p; p++) {
                if (*p == '\'') {
                    memcpy(out, "'\\''", 4);
                    out += 4;
                } else {
                    *out++ = *p;
                }
            }
            *out++ = '\'';
            *out++ = '\n';
        }
    }
    snprintf(out, size - (size_t)(out - program), "(exit %u)\n%s", (unsigned)status & 255, cmd);
    return program;
}

/* Capture only standard output. Diagnostics go straight to the tab. */
static void run_subshell_capture(const char *cmd, const char *cwd, int out_fd,
                                 Tab *tab, ScriptContext *ctx, char *output, size_t capacity) {
    output[0] = '\0';
    char *program = substitution_script(cmd, ctx, tab ? tab->last_exit_status : ctx ? ctx->last_exit_status : 0);
    if (!program) return;
    char *argv[69] = {"sh", "-c", program, ctx ? ctx->script_path : "sh", NULL};
    if (ctx) {
        for (int i = 0; i < ctx->arg_count; i++) argv[4 + i] = ctx->args[i];
    }
    int p[2];
    if (pipe(p) < 0) {
        free(program);
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        shell_reset_child_signals();
        close(p[0]);
        dup2(p[1], STDOUT_FILENO);
        close(p[1]);
        dup2(out_fd, STDERR_FILENO);
        if (cwd && chdir(cwd) < 0) _exit(1);
        if (tab && tab->command_input_fd >= 0) dup2(tab->command_input_fd, STDIN_FILENO);
        execv("/bin/sh", argv);
        _exit(127);
    }
    free(program);
    close(p[1]);
    if (pid < 0) {
        close(p[0]);
        return;
    }
    setpgid(pid, pid);
    if (tab && tab->control) tab->control->capturing = true;
    tab_set_foreground(tab, pid);
    size_t used = 0;
    char bytes[512];
    for (;;) {
        ssize_t n = read(p[0], bytes, sizeof(bytes));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        for (ssize_t i = 0; i < n && used + 1 < capacity; i++) {
            if (bytes[i]) output[used++] = bytes[i];
        }
    }
    close(p[0]);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    tab_set_foreground(tab, 0);
    if (tab && tab->control) tab->control->capturing = false;
    while (used && output[used - 1] == '\n') used--;
    output[used] = '\0';
}

static void append_char(char *out, size_t capacity, size_t *pos, char c) {
    if (*pos + 1 < capacity) out[(*pos)++] = c;
}

/* Treat expanded bytes as data. Quoted results remain a single word. */
static void append_value(char *out, size_t capacity, size_t *pos, const char *value, char quote) {
    for (; value && *value; value++) {
        if ((quote == '"' && (*value == '"' || *value == '\\')) ||
            (!quote && strchr("'\"\\|<>&\x60", *value))) {
            if (*pos + 2 >= capacity) return;
            append_char(out, capacity, pos, '\\');
        }
        append_char(out, capacity, pos, *value);
    }
}

void shell_expand_line(const char *input, char *output, size_t capacity, const char *cwd,
                       int out_fd, Tab *tab, ScriptContext *ctx) {
    size_t used = 0;
    char quote = 0;
    for (const char *p = input; *p && used + 1 < capacity; p++) {
        if (*p == '\\' && quote != '\'' && p[1]) {
            if (p[1] != '\n') {
                if (used + 2 >= capacity) break;
                append_char(output, capacity, &used, *p);
                append_char(output, capacity, &used, p[1]);
            }
            p++;
        } else if (*p == '"' && quote != '\'') {
            quote = quote ? 0 : '"';
            append_char(output, capacity, &used, *p);
        } else if (*p == '\'' && quote != '"') {
            quote = quote ? 0 : '\'';
            append_char(output, capacity, &used, *p);
        } else if (quote != '\'' && ((*p == '$' && p[1] == '(') || *p == '\x60')) {
            bool dollar = *p == '$';
            const char *start = p + (dollar ? 2 : 1);
            const char *end = scan_word_end(start, dollar ? ')' : '\x60', 1);
            if (!end) break;
            char *command = strndup(start, (size_t)(end - start));
            if (command) {
                if (!dollar) {
                    char *out = command;
                    for (const char *in = command; *in; in++) {
                        if (*in == '\\' && in[1] && strchr("$\\\x60", in[1])) in++;
                        *out++ = *in;
                    }
                    *out = '\0';
                }
                char captured[MAX_CMD_LEN];
                run_subshell_capture(command, cwd, out_fd, tab, ctx, captured, sizeof(captured));
                append_value(output, capacity, &used, captured, quote);
                free(command);
            }
            p = end;
        } else if (*p == '$' && quote != '\'') {
            char number[32];
            const char *value = NULL;
            if (p[1] == '?' || (ctx && p[1] == '#')) {
                int n = p[1] == '?' ? (tab ? tab->last_exit_status : ctx ? ctx->last_exit_status : 0)
                                   : ctx->arg_count;
                snprintf(number, sizeof(number), "%d", n);
                value = number;
                p++;
            } else if (ctx && isdigit((unsigned char)p[1])) {
                int index = *++p - '0';
                value = index == 0 ? ctx->script_path : index <= ctx->arg_count ? ctx->args[index - 1] : "";
            } else {
                bool braced = p[1] == '{';
                const char *start = p + (braced ? 2 : 1);
                const char *end = start;
                while (isalnum((unsigned char)*end) || *end == '_') end++;
                if (end == start || (braced && *end != '}')) {
                    append_char(output, capacity, &used, '$');
                    continue;
                }
                char *name = strndup(start, (size_t)(end - start));
                if (name) {
                    value = script_get_var(ctx, name);
                    free(name);
                }
                p = braced ? end : end - 1;
            }
            append_value(output, capacity, &used, value, quote);
        } else {
            append_char(output, capacity, &used, *p);
        }
    }
    output[used] = '\0';
}

void shell_unquote_word(char *word) {
    char quote = 0;
    char *out = word;
    for (const char *p = word; *p; p++) {
        char c = *p;
        if ((quote && c == quote) || (!quote && (c == '\'' || c == '"'))) {
            quote = quote ? 0 : c;
        } else {
            if (c == '\\' && p[1] && quote != '\'' &&
                (quote != '"' || strchr("$\x60\"\\\n", p[1]))) c = *++p;
            *out++ = c;
        }
    }
    *out = '\0';
}

typedef struct {
    char *argv[MAX_ARGS];
    int argc;
    char *input_file;
    char *output_file;
    bool append_output;
} Command;

/* Expand only unquoted wildcard characters, with a literal tab directory prefix. */
static bool append_glob(Command *cmd, const char *word, const char *pattern, const char *cwd) {
    char path[PATH_MAX * 2 + MAX_CMD_LEN * 2];
    size_t pos = 0, prefix = 0;
    if (word[0] != '/' && cwd && *cwd) {
        for (const char *p = cwd; *p; p++) {
            if (strchr("\\*?[", *p)) path[pos++] = '\\';
            path[pos++] = *p;
            prefix++;
        }
        if (cwd[prefix - 1] != '/') {
            path[pos++] = '/';
            prefix++;
        }
    }
    snprintf(path + pos, sizeof(path) - pos, "%s", pattern);
    glob_t matches;
    if (glob(path, 0, NULL, &matches) != 0) return false;
    for (size_t i = 0; i < matches.gl_pathc && cmd->argc < MAX_ARGS - 1; i++)
        cmd->argv[cmd->argc++] = strdup(matches.gl_pathv[i] + prefix);
    globfree(&matches);
    return true;
}

/* Read shell words and redirection operands with the same quoting rules. */
static bool parse_single_command(const char *p, Command *cmd, const char *cwd) {
    memset(cmd, 0, sizeof(*cmd));
    while (*p) {
        while (isspace((unsigned char)*p)) p++;
        if (!*p || *p == '#') break;

        char **redirect = NULL;
        if (*p == '<' || *p == '>') {
            redirect = *p == '<' ? &cmd->input_file : &cmd->output_file;
            if (*p++ == '>') {
                cmd->append_output = *p == '>';
                if (cmd->append_output) p++;
            }
            while (isspace((unsigned char)*p)) p++;
            if (!*p || *p == '<' || *p == '>' || *p == '#') return false;
        }

        char word[MAX_CMD_LEN], pattern[MAX_CMD_LEN * 2];
        size_t len = 0, pattern_len = 0;
        char quote = 0;
        bool wildcard = false;
        while (*p && (quote || (!isspace((unsigned char)*p) && *p != '<' && *p != '>'))) {
            char c = *p++;
            bool literal = quote != 0;
            if ((quote && c == quote) || (!quote && (c == '\'' || c == '"'))) {
                quote = quote ? 0 : c;
                continue;
            }
            if (c == '\\' && *p && quote != '\'' &&
                (quote != '"' || strchr("$\x60\"\\\n", *p))) {
                c = *p++;
                literal = true;
            }
            if (len + 1 >= sizeof(word)) return false;
            word[len++] = c;
            if (strchr("\\*?[", c) && (literal || c == '\\')) pattern[pattern_len++] = '\\';
            if (!literal && strchr("*?[", c)) wildcard = true;
            pattern[pattern_len++] = c;
        }
        if (quote) return false;
        word[len] = pattern[pattern_len] = '\0';
        if (redirect) {
            free(*redirect);
            *redirect = strdup(word);
            if (!*redirect) return false;
        } else {
            if (cmd->argc == MAX_ARGS - 1) return false;
            if (!wildcard || !append_glob(cmd, word, pattern, cwd)) {
                char *arg = strdup(word);
                if (!arg) return false;
                cmd->argv[cmd->argc++] = arg;
            }
        }
    }
    return true;
}

/* Free the strings allocated while parsing a command. */
static void free_command(Command *cmd) {
    for (int i = 0; i < cmd->argc; i++) {
        if (cmd->argv[i]) free(cmd->argv[i]);
    }
    if (cmd->input_file) free(cmd->input_file);
    if (cmd->output_file) free(cmd->output_file);
}

/* Return whether a command name is handled inside Terminator. */
bool shell_is_builtin(const char *cmd) {
    if (!cmd) return false;
    return (strcmp(cmd, "cd") == 0 ||
            strcmp(cmd, "exit") == 0 ||
            strcmp(cmd, "history") == 0 ||
            strcmp(cmd, "multiWatch") == 0 ||
            strcmp(cmd, "jobs") == 0 ||
            strcmp(cmd, "fg") == 0 ||
            strcmp(cmd, "bg") == 0 ||
            strcmp(cmd, "source") == 0 ||
            strcmp(cmd, ".") == 0 ||
            strcmp(cmd, "bindkey") == 0);
}

/* Run a built-in such as cd, history, source, or job control in the current tab. */
int shell_execute_builtin(int argc, char **argv, int out_fd, struct Tab *tab) {
    if (argc == 0 || !argv || !argv[0]) return 0;
    const char *cmd = argv[0];

    if (strcmp(cmd, "cd") == 0) {
        const char *target = (argc > 1) ? argv[1] : getenv("HOME");
        if (!target) target = "/";

        char path[PATH_MAX];
        if (target[0] == '~') {
            const char *home = getenv("HOME");
            snprintf(path, sizeof(path), "%s%s", home ? home : "", target + 1);
        } else if (target[0] == '/' || !tab) {
            strncpy(path, target, sizeof(path) - 1);
        } else {
            snprintf(path, sizeof(path), "%s/%s", tab->cwd, target);
        }
        path[sizeof(path) - 1] = '\0';

        char resolved[PATH_MAX];
        if (realpath(path, resolved) != NULL) {
            struct stat st;
            if (stat(resolved, &st) == 0 && S_ISDIR(st.st_mode)) {
                if (tab) {
                    strncpy(tab->cwd, resolved, sizeof(tab->cwd) - 1);
                }
                return 0;
            }
        }

        char err[512];
        snprintf(err, sizeof(err), "terminator: cd: %s: No such file or directory\n", target);
        write(out_fd, err, strlen(err));
        return 1;
    }

    if (strcmp(cmd, "exit") == 0) {
        int code = (argc > 1) ? atoi(argv[1]) : (tab ? tab->last_exit_status : 0);
        if (tab) {
            tab->exit_requested = true;
        }
        return code;
    }

    if (strcmp(cmd, "history") == 0) {
        size_t capacity = HISTORY_DISPLAY_COUNT * (HIST_MAX_CMD_LEN + 16) + 1;
        char *hist_buf = malloc(capacity);
        if (!hist_buf) return 1;
        history_get_display_list(hist_buf, capacity, HISTORY_DISPLAY_COUNT);
        size_t written = 0, length = strlen(hist_buf);
        while (written < length) {
            ssize_t n = write(out_fd, hist_buf + written, length - written);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            written += (size_t)n;
        }
        free(hist_buf);
        return 0;
    }

    if (strcmp(cmd, "jobs") == 0) {
        if (tab) {
            char jobs_buf[4096];
            job_check_status(&tab->jobs, NULL, 0);
            job_format_list(&tab->jobs, jobs_buf, sizeof(jobs_buf));
            write(out_fd, jobs_buf, strlen(jobs_buf));
        }
        return 0;
    }

    if (strcmp(cmd, "fg") == 0) {
        if (!tab) return 1;
        int job_id = -1;
        if (argc > 1) {
            const char *arg = argv[1];
            if (arg[0] == '%') arg++;
            job_id = atoi(arg);
        }

        Job *j = (job_id > 0) ? job_find(&tab->jobs, job_id) : job_get_current(&tab->jobs);
        if (!j) {
            char err[128];
            snprintf(err, sizeof(err), "terminator: fg: no such job\n");
            write(out_fd, err, strlen(err));
            return 1;
        }

        char msg[512];
        snprintf(msg, sizeof(msg), "%s\n", j->command);
        write(out_fd, msg, strlen(msg));

        job_resume(j);
        tab_set_foreground(tab, j->pgid);
        int status = job_wait(j);
        tab_set_foreground(tab, 0);
        if (j->state == JOB_STOPPED) {
            dprintf(out_fd, "\n[%d]+ Stopped %s\n", j->id, j->command);
        } else {
            job_remove(&tab->jobs, j->id);
        }
        return status;
    }

    if (strcmp(cmd, "bg") == 0) {
        if (!tab) return 1;
        int job_id = -1;
        if (argc > 1) {
            const char *arg = argv[1];
            if (arg[0] == '%') arg++;
            job_id = atoi(arg);
        }

        Job *j = (job_id > 0) ? job_find(&tab->jobs, job_id) : job_get_current(&tab->jobs);
        if (!j) {
            char err[128];
            snprintf(err, sizeof(err), "terminator: bg: no such job\n");
            write(out_fd, err, strlen(err));
            return 1;
        }

        job_resume(j);

        char msg[512];
        snprintf(msg, sizeof(msg), "[%d]+ %s &\n", j->id, j->command);
        write(out_fd, msg, strlen(msg));
        return 0;
    }

    if (strcmp(cmd, "source") == 0 || strcmp(cmd, ".") == 0) {
        if (argc < 2) {
            write(out_fd, "terminator: source: filename argument required\n", 47);
            return 1;
        }
        const char *filepath = argv[1];
        char fullpath[PATH_MAX];
        if (filepath[0] == '/' || !tab) {
            strncpy(fullpath, filepath, sizeof(fullpath) - 1);
        } else {
            snprintf(fullpath, sizeof(fullpath), "%s/%s", tab->cwd, filepath);
        }
        return script_execute_file(fullpath, argc - 2, argv + 2, out_fd,
                                   tab ? tab->cwd : ".", tab ? (tab->active_script ? tab->active_script : &tab->script_ctx) : NULL, tab);
    }

    if (strcmp(cmd, "bindkey") == 0) {
        dprintf(out_fd, "terminator: bindkey must be entered at the prompt\n");
        return 1;
    }

    return 0;
}

static int open_tab_file(const char *cwd, const char *path, int flags) {
    if (path[0] == '/') return open(path, flags, 0666);
    char resolved[PATH_MAX];
    if (snprintf(resolved, sizeof(resolved), "%s/%s", cwd, path) >= (int)sizeof(resolved)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return open(resolved, flags, 0666);
}

static int redirect_internal(const Command *cmd, const char *cwd, int out_fd, int *input, int *output) {
    *input = cmd->input_file ? open_tab_file(cwd, cmd->input_file, O_RDONLY) : -1;
    if (cmd->input_file && *input < 0) {
        dprintf(out_fd, "terminator: %s: %s\n", cmd->input_file, strerror(errno));
        return 1;
    }
    *output = cmd->output_file ? open_tab_file(cwd, cmd->output_file,
                   O_WRONLY | O_CREAT | (cmd->append_output ? O_APPEND : O_TRUNC)) : -1;
    if (cmd->output_file && *output < 0) {
        dprintf(out_fd, "terminator: %s: %s\n", cmd->output_file, strerror(errno));
        if (*input >= 0) close(*input);
        return 1;
    }
    return 0;
}

/* Retain Bash's compound syntax while running simple lists in the tab shell. */
static bool simple_command_list(const char *line) {
    const char *p = line;
    while (*p) {
        p += strspn(p, " \t\r\n;");
        const char *first = p;
        p += strcspn(p, " \t\r\n;(");
        size_t len = (size_t)(p - first);
        if (*p == '(' || *first == '{' || *first == '!' || memchr(first, '=', len)) return false;
        const char *reserved[] = {"if", "for", "while", "until", "case", "select",
                                  "function", "time", "coproc", "[["};
        for (size_t i = 0; i < sizeof(reserved) / sizeof(reserved[0]); i++) {
            if (strlen(reserved[i]) == len && !strncmp(first, reserved[i], len)) return false;
        }
        const char *separator = command_separator(first, "&|<>\n;#");
        while (separator && strchr("&|<>", *separator)) {
            if (*separator == '&' || (*separator == '|' && separator[1] == '|') ||
                (*separator == '<' && separator[1] == '<') ||
                ((*separator == '<' || *separator == '>') && separator[1] == '('))
                return false;
            separator = command_separator(separator + 1, "&|<>\n;#");
        }
        if (separator && *separator == '#') separator = strchr(separator, '\n');
        if (!separator) break;
        p = separator + 1;
    }
    return true;
}

static int execute_command_list(const char *line, int out_fd, int in_fd, Tab *tab) {
    int status = tab->last_exit_status;
    while (*line && !tab->exit_requested && !(tab->control && tab->control->cancel)) {
        const char *end = command_separator(line, "\n;#");
        size_t len = end ? (size_t)(end - line) : strlen(line);
        char *command = strndup(line, len);
        if (!command) return 1;
        status = shell_execute_line(command, out_fd, in_fd, tab);
        free(command);
        tab->last_exit_status = status;
        if (!end) break;
        if (*end == '#') {
            end = strchr(end, '\n');
            if (!end) break;
        }
        line = end + 1;
    }
    return tab->control && tab->control->cancel ? 130 : status;
}

/* An escaped final space belongs to the last argument. */
static char *trim_command(char *line) {
    while (isspace((unsigned char)*line)) line++;
    size_t len = strlen(line);
    while (len && isspace((unsigned char)line[len - 1])) {
        size_t slashes = 0;
        while (len > slashes + 1 && line[len - slashes - 2] == '\\') slashes++;
        if (slashes % 2) break;
        line[--len] = '\0';
    }
    return line;
}

/* Expand and dispatch one command, including built-ins, pipelines, and redirections. */
int shell_execute_line(const char *line, int out_fd, int in_fd, struct Tab *tab) {
    if (!line) return 0;
    if (tab && tab->control && tab->control->closing) return 1;

    const char *separator = command_separator(line, "\n;#");
    if (separator && *separator == '#') separator = strchr(separator, '\n');
    if (separator && (!tab || !tab->active_script)) {
        if (tab && simple_command_list(line)) return execute_command_list(line, out_fd, in_fd, tab);
        return shell_execute_bash_block(line, out_fd, tab);
    }

    char expanded[MAX_CMD_LEN];
    const char *cwd = tab ? tab->cwd : ".";
    char *trimmed;
    while (isspace((unsigned char)*line)) line++;
    if (!*line || *line == '#') return tab ? tab->last_exit_status : 0;

    /* Check for multiWatch built-in first */
    trimmed = (char *)line;
    if (strncmp(trimmed, "multiWatch", 10) == 0 && (trimmed[10] == ' ' || trimmed[10] == '\t' || trimmed[10] == '[')) {
        char cmds[MAX_MULTIWATCH_CMDS][512];
        int count = 0;
        if (multiwatch_parse_syntax(trimmed + 10, cmds, &count)) {
            atomic_bool dummy_cancel = false;
            atomic_bool *p_cancel = tab && tab->control ? &tab->control->cancel : &dummy_cancel;
            return multiwatch_execute(cmds, count, out_fd, p_cancel, cwd);
        } else {
            dprintf(out_fd, "terminator: multiWatch expects a list of quoted commands\n");
            return 1;
        }
    }

    char without_comment[MAX_CMD_LEN];
    const char *comment = command_separator(line, "#");
    if (comment) {
        snprintf(without_comment, sizeof(without_comment), "%.*s", (int)(comment - line), line);
        line = without_comment;
    }
    shell_expand_line(line, expanded, sizeof(expanded), cwd, out_fd, tab,
                      tab ? (tab->active_script ? tab->active_script : &tab->script_ctx) : NULL);
    trimmed = trim_command(expanded);
    if (!*trimmed) return 0;

    /* Check if background job '&' */
    size_t tlen = strlen(trimmed);
    bool is_background = false;
    size_t escapes = 0;
    while (tlen > escapes + 1 && trimmed[tlen - escapes - 2] == '\\') escapes++;
    if (tlen > 0 && trimmed[tlen - 1] == '&' && escapes % 2 == 0) {
        is_background = true;
        trimmed[tlen - 1] = '\0';
        trimmed = trim_command(trimmed);
    }

    /* Split pipeline: cmd1 | cmd2 | ... | cmdN */
    char *dup_line = strdup(trimmed);
    if (!dup_line) return 1;
    size_t part_capacity = strlen(dup_line) + 1;
    char **pipe_parts = calloc(part_capacity, sizeof(*pipe_parts));
    if (!pipe_parts) {
        free(dup_line);
        return 1;
    }
    int num_cmds = 0;

    char *curr_pos = dup_line;
    bool in_sq = false;
    bool in_dq = false;
    char *part_start = curr_pos;

    while (*curr_pos && (size_t)num_cmds < part_capacity) {
        if (*curr_pos == '\\' && !in_sq && curr_pos[1]) {
            curr_pos += 2;
            continue;
        }
        if (*curr_pos == '\'' && !in_dq) {
            in_sq = !in_sq;
        } else if (*curr_pos == '"' && !in_sq) {
            in_dq = !in_dq;
        } else if (*curr_pos == '|' && !in_sq && !in_dq) {
            *curr_pos = '\0';
            pipe_parts[num_cmds++] = trim_command(part_start);
            part_start = curr_pos + 1;
        }
        curr_pos++;
    }
    if ((size_t)num_cmds < part_capacity) {
        pipe_parts[num_cmds++] = trim_command(part_start);
    }
    for (int i = 0; i < num_cmds; i++) {
        if (!pipe_parts[i][0]) {
            const char *err = "terminator: empty command in pipeline\n";
            write(out_fd, err, strlen(err));
            free(pipe_parts);
            free(dup_line);
            return 2;
        }
    }

    /* Single built-in check (without pipes) */
    if (num_cmds == 1 && !is_background) {
        Command single_cmd;
        if (!parse_single_command(pipe_parts[0], &single_cmd, cwd)) {
            dprintf(out_fd, "terminator: invalid command or redirection\n");
            free_command(&single_cmd);
            free(pipe_parts);
            free(dup_line);
            return 2;
        }

        if (single_cmd.argc > 0 && shell_is_builtin(single_cmd.argv[0])) {
            int input, output;
            int ret = redirect_internal(&single_cmd, cwd, out_fd, &input, &output);
            if (!ret) {
                int saved = tab ? tab->command_input_fd : -1;
                if (tab && input >= 0) tab->command_input_fd = input;
                ret = shell_execute_builtin(single_cmd.argc, single_cmd.argv,
                                            output >= 0 ? output : out_fd, tab);
                if (tab) tab->command_input_fd = saved;
                if (input >= 0) close(input);
                if (output >= 0) close(output);
            }
            free_command(&single_cmd);
            free(pipe_parts);
            free(dup_line);
            if (tab) tab->last_exit_status = ret;
            return ret;
        }

        /* Run recognized script files with Terminator's interpreter, including `bash file`. */
        if (single_cmd.argc > 0) {
            const char *cmd0 = single_cmd.argv[0];
            bool is_script = false;
            char script_target[PATH_MAX];
            int script_arg_start = 1;
            bool explicit_bash = strcmp(cmd0, "bash") == 0 && single_cmd.argc >= 2 && single_cmd.argv[1][0] != '-';
            const char *candidate = explicit_bash ? single_cmd.argv[1] : cmd0;

            if (explicit_bash) script_arg_start = 2;
            if (explicit_bash || candidate[0] == '.' || strchr(candidate, '/')) {
                if (candidate[0] == '/') {
                    strncpy(script_target, candidate, sizeof(script_target) - 1);
                } else {
                    snprintf(script_target, sizeof(script_target), "%s/%s", cwd, candidate);
                }
                script_target[sizeof(script_target) - 1] = '\0';
                struct stat info;
                if (explicit_bash) {
                    is_script = true;
                } else if (stat(script_target, &info) == 0 && S_ISREG(info.st_mode)) {
                    FILE *tf = fopen(script_target, "r");
                    if (tf) {
                        char header[128];
                        size_t len = strlen(script_target);
                        bool shebang = fgets(header, sizeof(header), tf) && !strncmp(header, "#!", 2);
                        is_script = shebang ? strstr(header, "/bash") || strstr(header, "/sh") ||
                                              strstr(header, "env bash") || strstr(header, "env sh")
                                            : len >= 3 && !strcmp(script_target + len - 3, ".sh");
                        fclose(tf);
                    }
                }
            }

            if (is_script) {
                int s_argc = single_cmd.argc - script_arg_start;
                char **s_argv = single_cmd.argv + script_arg_start;
                int input, output;
                int ret = redirect_internal(&single_cmd, cwd, out_fd, &input, &output);
                if (!ret) {
                    int saved = tab ? tab->command_input_fd : -1;
                    if (tab && input >= 0) tab->command_input_fd = input;
                    ret = script_execute_file(script_target, s_argc, s_argv,
                                              output >= 0 ? output : out_fd, cwd, NULL, tab);
                    if (tab) tab->command_input_fd = saved;
                    if (input >= 0) close(input);
                    if (output >= 0) close(output);
                }
                free_command(&single_cmd);
                free(pipe_parts);
                free(dup_line);
                if (tab) tab->last_exit_status = ret;
                return ret;
            }
        }
        free_command(&single_cmd);
    }

    /* Execute pipeline of external / mixed commands */
    size_t pipe_count = (size_t)(num_cmds - 1);
    int (*pipes)[2] = calloc(pipe_count ? pipe_count : 1, sizeof(*pipes));
    pid_t *pids = calloc((size_t)num_cmds, sizeof(*pids));
    if (!pipes || !pids) {
        free(pipes);
        free(pids);
        free(pipe_parts);
        free(dup_line);
        return 1;
    }
    for (int i = 0; i < num_cmds - 1; i++) {
        if (pipe(pipes[i]) < 0) {
            dprintf(out_fd, "terminator: pipe: %s\n", strerror(errno));
            for (int j = 0; j < i; j++) {
                close(pipes[j][0]);
                close(pipes[j][1]);
            }
            free(pipes);
            free(pids);
            free(pipe_parts);
            free(dup_line);
            return 1;
        }
        fcntl(pipes[i][0], F_SETFD, FD_CLOEXEC);
        fcntl(pipes[i][1], F_SETFD, FD_CLOEXEC);
    }

    int start_gate[2];
    if (pipe(start_gate) < 0) {
        dprintf(out_fd, "terminator: pipe: %s\n", strerror(errno));
        for (int i = 0; i < num_cmds - 1; i++) {
            close(pipes[i][0]);
            close(pipes[i][1]);
        }
        free(pipes);
        free(pids);
        free(pipe_parts);
        free(dup_line);
        return 1;
    }
    for (int i = 0; i < 2; i++) fcntl(start_gate[i], F_SETFD, FD_CLOEXEC);
    pid_t pgid = 0;
    int launched = 0;

    for (int i = 0; i < num_cmds; i++) {
        Command cmd;
        if (!parse_single_command(pipe_parts[i], &cmd, cwd) || cmd.argc == 0) {
            dprintf(out_fd, "terminator: empty pipeline stage\n");
            free_command(&cmd);
            break;
        }

        pid_t pid = fork();
        if (pid < 0) {
            dprintf(out_fd, "terminator: fork: %s\n", strerror(errno));
            free_command(&cmd);
            break;
        }
        if (pid == 0) {
            /* Child process */
            if (i == 0) {
                setpgid(0, 0);
            } else {
                setpgid(0, pgid);
            }

            shell_reset_child_signals();
            close(start_gate[1]);
            char unused;
            while (read(start_gate[0], &unused, 1) < 0 && errno == EINTR) {}
            close(start_gate[0]);

            /* Set working directory */
            if (cwd && cwd[0] && chdir(cwd) < 0) {
                dprintf(out_fd, "terminator: %s: %s\n", cwd, strerror(errno));
                _exit(1);
            }

            /* Setup pipeline input */
            if (i > 0) {
                dup2(pipes[i - 1][0], STDIN_FILENO);
            } else if (in_fd >= 0 && !is_background) {
                dup2(in_fd, STDIN_FILENO);
            } else {
                int null_fd = open("/dev/null", O_RDONLY);
                if (null_fd >= 0) {
                    dup2(null_fd, STDIN_FILENO);
                    close(null_fd);
                }
            }

            /* Setup pipeline output */
            if (i < num_cmds - 1) {
                dup2(pipes[i][1], STDOUT_FILENO);
            } else {
                dup2(out_fd, STDOUT_FILENO);
            }
            /* Keep diagnostics from every pipeline stage visible in the GUI. */
            dup2(out_fd, STDERR_FILENO);

            /* Close all pipeline file descriptors in child */
            for (int k = 0; k < num_cmds - 1; k++) {
                close(pipes[k][0]);
                close(pipes[k][1]);
            }

            if (cmd.input_file) {
                int fd = open(cmd.input_file, O_RDONLY);
                if (fd < 0) {
                    dprintf(STDERR_FILENO, "terminator: %s: %s\n", cmd.input_file, strerror(errno));
                    _exit(1);
                }
                dup2(fd, STDIN_FILENO);
                close(fd);
            }

            if (cmd.output_file) {
                int flags = O_WRONLY | O_CREAT | (cmd.append_output ? O_APPEND : O_TRUNC);
                int fd = open(cmd.output_file, flags, 0666);
                if (fd < 0) {
                    dprintf(STDERR_FILENO, "terminator: %s: %s\n", cmd.output_file, strerror(errno));
                    _exit(1);
                }
                dup2(fd, STDOUT_FILENO);
                close(fd);
            }

            if (shell_is_builtin(cmd.argv[0])) {
                if (tab) {
                    close(tab->to_tab_pipe[0]);
                    close(tab->from_tab_pipe[1]);
                    tab->command_input_fd = STDIN_FILENO;
                    tab->control = NULL;
                }
                int b_ret = shell_execute_builtin(cmd.argc, cmd.argv, STDOUT_FILENO, tab);
                _exit(b_ret);
            }

            execvp(cmd.argv[0], cmd.argv);

            /* If execvp fails */
            char notfound[512];
            snprintf(notfound, sizeof(notfound), "terminator: %s: command not found\n", cmd.argv[0]);
            write(STDERR_FILENO, notfound, strlen(notfound));
            _exit(127);
        }

        if (i == 0) {
            pgid = pid;
        }
        setpgid(pid, pgid);
        pids[i] = pid;
        launched++;
        free_command(&cmd);
    }

    /* Close all pipe file descriptors in parent */
    for (int k = 0; k < num_cmds - 1; k++) {
        close(pipes[k][0]);
        close(pipes[k][1]);
    }

    free(pipes);
    free(pipe_parts);
    free(dup_line);

    JobList local_jobs;
    job_list_init(&local_jobs);
    JobList *jobs = tab ? &tab->jobs : &local_jobs;
    Job *job = launched == num_cmds ? job_add(jobs, pgid, trimmed, pids, num_cmds) : NULL;
    if (!job) {
        if (pgid > 0) kill(-pgid, SIGKILL);
        close(start_gate[0]);
        close(start_gate[1]);
        for (int i = 0; i < launched; i++) {
            while (waitpid(pids[i], NULL, 0) < 0 && errno == EINTR) {}
        }
        free(pids);
        return 1;
    }

    if (!is_background || !tab) tab_set_foreground(tab, pgid);
    close(start_gate[0]);
    close(start_gate[1]);

    if (is_background && tab) {
        job_register(jobs, job);
        dprintf(out_fd, "[%d] %d\n", job->id, (int)pgid);
        return 0;
    }

    int status = job_wait(job);
    tab_set_foreground(tab, 0);
    if (job->state == JOB_STOPPED && tab) {
        job_register(jobs, job);
        dprintf(out_fd, "\n[%d]+ Stopped %s\n", job->id, trimmed);
    } else if (job->state == JOB_STOPPED) {
        job_terminate_all(jobs);
    } else {
        job_remove(jobs, job->id);
    }
    if (tab) tab->last_exit_status = status;
    return status;
}
