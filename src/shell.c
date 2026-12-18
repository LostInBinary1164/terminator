#include "shell.h"
#include "tab.h"
#include "history.h"
#include "multiwatch.h"
#include "script.h"
#include "jobs.h"
#include "config.h"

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

/* Tell apart newlines inside quoted arguments from multiline Bash code blocks. */
static bool has_unquoted_newline(const char *line) {
    bool in_single = false, in_double = false, in_backtick = false;
    for (size_t i = 0; line && line[i]; i++) {
        char c = line[i];
        if (c == '\\' && !in_single && line[i + 1]) {
            i++;
            continue;
        }
        if (c == '\'' && !in_double && !in_backtick) in_single = !in_single;
        else if (c == '"' && !in_single && !in_backtick) in_double = !in_double;
        else if (c == '`' && !in_single) in_backtick = !in_backtick;
        else if (c == '\n' && !in_single && !in_double && !in_backtick) return true;
    }
    return false;
}

/* Run a complete multiline program in Bash and connect its output to the tab. */
static int shell_execute_bash_block(const char *line, int out_fd, struct Tab *tab) {
    pid_t pid = fork();
    if (pid < 0) return 1;

    if (pid == 0) {
        setpgid(0, 0);
        if (tab && tab->cwd[0]) chdir(tab->cwd);
        dup2(out_fd, STDOUT_FILENO);
        dup2(out_fd, STDERR_FILENO);
        execl("/bin/bash", "bash", "-c", line, (char *)NULL);
        dprintf(STDERR_FILENO, "terminator: cannot start bash\n");
        _exit(127);
    }

    setpgid(pid, pid);
    if (tab && tab->control) tab->control->fg_pid = (sig_atomic_t)pid;

    int status = 0;
    while (waitpid(pid, &status, WUNTRACED) < 0) {
        if (errno != EINTR) {
            status = 1 << 8;
            break;
        }
    }

    int exit_status = WIFEXITED(status) ? WEXITSTATUS(status) :
                      WIFSIGNALED(status) ? 128 + WTERMSIG(status) :
                      WIFSTOPPED(status) ? 128 + WSTOPSIG(status) : 1;
    if (tab) {
        if (tab->control) tab->control->fg_pid = 0;
        tab->last_exit_status = exit_status;
    }
    return exit_status;
}

/* Detect open quotes, substitutions, continuations, or unfinished Bash blocks. */
bool shell_is_line_incomplete(const char *line) {
    if (!line) return false;
    size_t len = strlen(line);
    if (len == 0) return false;

    /* Check trailing backslash (unescaped) */
    if (line[len - 1] == '\\') {
        int backslashes = 0;
        int idx = (int)len - 1;
        while (idx >= 0 && line[idx] == '\\') {
            backslashes++;
            idx--;
        }
        if (backslashes % 2 != 0) {
            return true;
        }
    }

    bool in_single = false;
    bool in_double = false;
    int paren_depth = 0;
    bool in_backtick = false;

    for (size_t i = 0; i < len; i++) {
        char c = line[i];
        if (c == '\\' && !in_single) {
            if (i + 1 < len) i++;
            continue;
        }

        if (c == '\'' && !in_double) {
            in_single = !in_single;
        } else if (c == '"' && !in_single) {
            in_double = !in_double;
        } else if (c == '`' && !in_single) {
            in_backtick = !in_backtick;
        } else if (!in_single) {
            if (c == '$' && i + 1 < len && line[i + 1] == '(') {
                paren_depth++;
                i++;
            } else if (c == '(' && paren_depth > 0) {
                paren_depth++;
            } else if (c == ')' && paren_depth > 0) {
                paren_depth--;
            }
        }
    }

    if (in_single || in_double || in_backtick || paren_depth > 0) {
        return true;
    }

    /* Bash reports an unexpected EOF for unfinished compound commands such
     * as if/fi, for/do/done, case/esac, and function bodies.
     */
    if (bash_parser_needs_more_input(line)) {
        return true;
    }

    return false;
}

/* Run a command string and capture its stdout output */
/* Run a command in a child shell and capture its standard output. */
static void run_subshell_capture(const char *cmd, const char *cwd, char *out_buf, size_t max_out) {
    if (!cmd || !out_buf || max_out == 0) return;
    out_buf[0] = '\0';

    int p[2];
    if (pipe(p) < 0) return;

    pid_t pid = fork();
    if (pid == 0) {
        close(p[0]);
        dup2(p[1], STDOUT_FILENO);
        close(p[1]);

        if (cwd && cwd[0]) {
            chdir(cwd);
        }

        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }

    close(p[1]);
    ssize_t total = 0;
    char chunk[512];
    ssize_t n;
    while ((n = read(p[0], chunk, sizeof(chunk))) > 0) {
        if ((size_t)(total + n) < max_out - 1) {
            memcpy(out_buf + total, chunk, n);
            total += n;
        } else {
            size_t take = max_out - 1 - total;
            if (take > 0) {
                memcpy(out_buf + total, chunk, take);
                total += take;
            }
            break;
        }
    }
    close(p[0]);
    waitpid(pid, NULL, 0);

    out_buf[total] = '\0';
    /* Strip trailing newline(s) like bash */
    while (total > 0 && (out_buf[total - 1] == '\n' || out_buf[total - 1] == '\r')) {
        out_buf[--total] = '\0';
    }
}

/* Expand innermost command substitution $(...) or `...` */
/* Replace one innermost $(...) or backtick substitution in place. */
static bool expand_single_substitution(char *str, size_t max_len, const char *cwd) {
    int len = strlen(str);

    /* Find the innermost command substitution, ignoring quoted/escaped text. */
    int best_open = -1;
    bool in_single = false, in_double = false, in_backtick = false;
    for (int i = 0; i < len - 1; i++) {
        char c = str[i];
        if (c == '\\' && !in_single && i + 1 < len) {
            i++;
            continue;
        }
        if (c == '\'' && !in_double && !in_backtick) in_single = !in_single;
        else if (c == '"' && !in_single && !in_backtick) in_double = !in_double;
        else if (c == '`' && !in_single) in_backtick = !in_backtick;
        else if (c == '$' && str[i + 1] == '(' && !in_single) {
            best_open = i;
            i++;
        }
    }

    if (best_open != -1) {
        int best_close = -1;
        int depth = 1;
        bool sub_single = false, sub_double = false, sub_backtick = false;
        for (int j = best_open + 2; j < len; j++) {
            char c = str[j];
            if (c == '\\' && !sub_single && j + 1 < len) {
                j++;
                continue;
            }
            if (c == '\'' && !sub_double && !sub_backtick) sub_single = !sub_single;
            else if (c == '"' && !sub_single && !sub_backtick) sub_double = !sub_double;
            else if (c == '`' && !sub_single) sub_backtick = !sub_backtick;
            else if (!sub_single && !sub_backtick && c == '$' && str[j + 1] == '(') {
                depth++;
                j++;
            } else if (!sub_single && !sub_double && !sub_backtick && c == '(') depth++;
            else if (!sub_single && !sub_double && !sub_backtick && c == ')' && --depth == 0) {
                best_close = j;
                break;
            }
        }

        if (best_close != -1) {
            char inner_cmd[MAX_CMD_LEN];
            int cmd_len = best_close - (best_open + 2);
            if (cmd_len >= (int)sizeof(inner_cmd)) cmd_len = sizeof(inner_cmd) - 1;
            memcpy(inner_cmd, str + best_open + 2, cmd_len);
            inner_cmd[cmd_len] = '\0';

            char captured[MAX_CMD_LEN];
            run_subshell_capture(inner_cmd, cwd, captured, sizeof(captured));

            char rest[MAX_CMD_LEN];
            strncpy(rest, str + best_close + 1, sizeof(rest) - 1);
            rest[sizeof(rest) - 1] = '\0';

            str[best_open] = '\0';
            strncat(str, captured, max_len - strlen(str) - 1);
            strncat(str, rest, max_len - strlen(str) - 1);
            return true;
        }
    }

    /* 2. Find an unescaped backtick pair outside single quotes. */
    char *b1 = NULL, *b2 = NULL;
    in_single = false;
    in_double = false;
    for (int i = 0; i < len; i++) {
        char c = str[i];
        if (c == '\\' && !in_single && i + 1 < len) {
            i++;
            continue;
        }
        if (c == '\'' && !in_double) in_single = !in_single;
        else if (c == '"' && !in_single) in_double = !in_double;
        else if (c == '`' && !in_single) {
            if (!b1) b1 = str + i;
            else { b2 = str + i; break; }
        }
    }
    if (b1 && b2) {
        char inner_cmd[MAX_CMD_LEN];
        int cmd_len = b2 - (b1 + 1);
        if (cmd_len >= (int)sizeof(inner_cmd)) cmd_len = sizeof(inner_cmd) - 1;
        memcpy(inner_cmd, b1 + 1, cmd_len);
        inner_cmd[cmd_len] = '\0';

        char captured[MAX_CMD_LEN];
        run_subshell_capture(inner_cmd, cwd, captured, sizeof(captured));

        char rest[MAX_CMD_LEN];
        strncpy(rest, b2 + 1, sizeof(rest) - 1);
        rest[sizeof(rest) - 1] = '\0';

        *b1 = '\0';
        strncat(str, captured, max_len - strlen(str) - 1);
        strncat(str, rest, max_len - strlen(str) - 1);
        return true;
    }

    return false;
}

/* Expand command substitutions and environment/status variables in a command. */
void shell_expand_substitutions_and_vars(const char *input, char *output, size_t max_len, const char *cwd, int last_status) {
    if (!input || !output || max_len == 0) return;

    char current[MAX_CMD_LEN];
    strncpy(current, input, sizeof(current) - 1);
    current[sizeof(current) - 1] = '\0';

    /* Recursively resolve innermost substitutions first */
    int loop_guard = 0;
    while (loop_guard++ < 50 && expand_single_substitution(current, sizeof(current), cwd));

    /* Now expand variables $VAR, $?, etc. respecting quotes */
    size_t in_len = strlen(current);
    size_t out_idx = 0;
    bool in_single = false;

    for (size_t i = 0; i < in_len && out_idx < max_len - 1; i++) {
        if (current[i] == '\'' && !in_single) {
            in_single = true;
            output[out_idx++] = current[i];
            continue;
        } else if (current[i] == '\'' && in_single) {
            in_single = false;
            output[out_idx++] = current[i];
            continue;
        }

        if (current[i] == '$' && !in_single) {
            i++;
            if (i >= in_len) {
                output[out_idx++] = '$';
                break;
            }

            if (current[i] == '?') {
                char sbuf[32];
                snprintf(sbuf, sizeof(sbuf), "%d", last_status);
                size_t slen = strlen(sbuf);
                if (out_idx + slen < max_len - 1) {
                    memcpy(output + out_idx, sbuf, slen);
                    out_idx += slen;
                }
                continue;
            }

            char var_name[128];
            int vlen = 0;
            if (current[i] == '{') {
                i++;
                while (i < in_len && current[i] != '}' && vlen < (int)sizeof(var_name) - 1) {
                    var_name[vlen++] = current[i++];
                }
                var_name[vlen] = '\0';
            } else {
                while (i < in_len && (isalnum((unsigned char)current[i]) || current[i] == '_') && vlen < (int)sizeof(var_name) - 1) {
                    var_name[vlen++] = current[i++];
                }
                var_name[vlen] = '\0';
                i--;
            }

            const char *val = getenv(var_name);
            if (val) {
                size_t vlen2 = strlen(val);
                if (out_idx + vlen2 < max_len - 1) {
                    memcpy(output + out_idx, val, vlen2);
                    out_idx += vlen2;
                }
            }
        } else {
            output[out_idx++] = current[i];
        }
    }

    output[out_idx] = '\0';
}

typedef struct {
    char *argv[MAX_ARGS];
    int argc;
    char *input_file;
    char *output_file;
    bool append_output;
} Command;

/* Split one pipeline segment into arguments, redirections, and glob matches. */
static void parse_single_command(char *cmd_str, Command *cmd, const char *cwd) {
    cmd->argc = 0;
    cmd->input_file = NULL;
    cmd->output_file = NULL;
    cmd->append_output = false;

    char *p = cmd_str;
    while (*p && cmd->argc < MAX_ARGS - 1) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;

        /* Check redirection */
        if (*p == '<') {
            p++;
            while (*p && isspace((unsigned char)*p)) p++;
            char *start = p;
            while (*p && !isspace((unsigned char)*p) && *p != '>' && *p != '<') p++;
            char orig = *p;
            *p = '\0';
            cmd->input_file = strdup(start);
            if (orig != '\0') *p = orig;
            continue;
        }

        if (*p == '>') {
            if (*(p + 1) == '>') {
                cmd->append_output = true;
                p += 2;
            } else {
                cmd->append_output = false;
                p++;
            }
            while (*p && isspace((unsigned char)*p)) p++;
            char *start = p;
            while (*p && !isspace((unsigned char)*p) && *p != '>' && *p != '<') p++;
            char orig = *p;
            *p = '\0';
            cmd->output_file = strdup(start);
            if (orig != '\0') *p = orig;
            continue;
        }

        /* Argument token */
        char arg_buf[MAX_LINE_LEN];
        int aidx = 0;
        bool has_glob = false;

        while (*p && !isspace((unsigned char)*p) && *p != '<' && *p != '>') {
            if (*p == '\'') {
                p++;
                while (*p && *p != '\'') {
                    arg_buf[aidx++] = *p++;
                }
                if (*p == '\'') p++;
            } else if (*p == '"') {
                p++;
                while (*p && *p != '"') {
                    if (*p == '\\' && *(p + 1)) {
                        p++;
                    }
                    arg_buf[aidx++] = *p++;
                }
                if (*p == '"') p++;
            } else if (*p == '\\' && *(p + 1)) {
                p++;
                arg_buf[aidx++] = *p++;
            } else {
                if (*p == '*' || *p == '?' || *p == '[') {
                    has_glob = true;
                }
                arg_buf[aidx++] = *p++;
            }
        }
        arg_buf[aidx] = '\0';

        if (has_glob) {
            char glob_pattern[PATH_MAX];
            if (arg_buf[0] == '/' || !cwd) {
                strncpy(glob_pattern, arg_buf, sizeof(glob_pattern) - 1);
            } else {
                snprintf(glob_pattern, sizeof(glob_pattern), "%s/%s", cwd, arg_buf);
            }
            glob_pattern[sizeof(glob_pattern) - 1] = '\0';

            glob_t g;
            if (glob(glob_pattern, 0, NULL, &g) == 0) {
                for (size_t gi = 0; gi < g.gl_pathc && cmd->argc < MAX_ARGS - 1; gi++) {
                    const char *match = g.gl_pathv[gi];
                    if (arg_buf[0] != '/' && cwd && cwd[0]) {
                        size_t cwd_len = strlen(cwd);
                        if (strncmp(match, cwd, cwd_len) == 0 && match[cwd_len] == '/') {
                            match += cwd_len + 1;
                        }
                    }
                    cmd->argv[cmd->argc++] = strdup(match);
                }
                globfree(&g);
                continue;
            }
        }

        cmd->argv[cmd->argc++] = strdup(arg_buf);
    }
    cmd->argv[cmd->argc] = NULL;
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
                    tab_update_title(tab);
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
            tab->is_closed = true;
        }
        return code;
    }

    if (strcmp(cmd, "history") == 0) {
        char hist_buf[65536];
        history_get_display_list(hist_buf, sizeof(hist_buf), HISTORY_DISPLAY_COUNT);
        write(out_fd, hist_buf, strlen(hist_buf));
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

        if (tab->control) tab->control->fg_pid = (sig_atomic_t)j->pgid;
        kill(-j->pgid, SIGCONT);

        int status;
        waitpid(j->pgid, &status, WUNTRACED);
        if (WIFSTOPPED(status)) {
            j->state = JOB_STOPPED;
            snprintf(msg, sizeof(msg), "\n[%d]+ Stopped %s\n", j->id, j->command);
            write(out_fd, msg, strlen(msg));
        } else {
            job_remove(&tab->jobs, j->id);
        }
        if (tab->control) tab->control->fg_pid = 0;
        return 0;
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

        j->state = JOB_RUNNING;
        kill(-j->pgid, SIGCONT);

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
                                   tab ? tab->cwd : ".", tab ? &tab->script_ctx : NULL, tab);
    }

    if (strcmp(cmd, "bindkey") == 0) {
        if (argc < 3) {
            char buf[1024];
            snprintf(buf, sizeof(buf), "Usage: bindkey <ACTION_NAME> <KeyCombo>\nExample: bindkey MOVE_HOME Ctrl+A\n");
            write(out_fd, buf, strlen(buf));
            return 1;
        }
        char err[128];
        if (config_set_binding(argv[1], argv[2], err, sizeof(err))) {
            config_save();
            write(out_fd, "Key binding updated and saved.\n", 31);
            return 0;
        } else {
            char full[256];
            snprintf(full, sizeof(full), "terminator: bindkey error: %s\n", err);
            write(out_fd, full, strlen(full));
            return 1;
        }
    }

    return 0;
}

/* Expand and dispatch one command, including built-ins, pipelines, and redirections. */
int shell_execute_line(const char *line, int out_fd, int in_fd, struct Tab *tab) {
    if (!line) return 0;

    /* Multiline input is a Bash program (quoted strings, compound commands,
     * loops, functions, and other Bash syntax), so let Bash parse and run it.
     */
    if (has_unquoted_newline(line)) {
        return shell_execute_bash_block(line, out_fd, tab);
    }

    char expanded[MAX_CMD_LEN];
    const char *cwd = tab ? tab->cwd : ".";
    int last_status = tab ? tab->last_exit_status : 0;

    shell_expand_substitutions_and_vars(line, expanded, sizeof(expanded), cwd, last_status);
    char *trimmed = trim_whitespace(expanded);
    if (*trimmed == '\0' || *trimmed == '#') return 0;

    /* Check for multiWatch built-in first */
    if (strncmp(trimmed, "multiWatch", 10) == 0 && (trimmed[10] == ' ' || trimmed[10] == '\t' || trimmed[10] == '[')) {
        char cmds[MAX_MULTIWATCH_CMDS][512];
        int count = 0;
        if (multiwatch_parse_syntax(trimmed + 10, cmds, &count)) {
            if (tab && tab->control) tab->control->multiwatch_cancel = 0;
            volatile sig_atomic_t dummy_cancel = 0;
            volatile sig_atomic_t *p_cancel = tab && tab->control ?
                &tab->control->multiwatch_cancel : &dummy_cancel;
            multiwatch_execute(cmds, count, out_fd, p_cancel, cwd);
            return 0;
        } else {
            write(out_fd, "terminator: multiWatch syntax error: expected multiWatch [\"cmd1\", \"cmd2\", ...]\n", 80);
            return 1;
        }
    }

    /* Check if background job '&' */
    size_t tlen = strlen(trimmed);
    bool is_background = false;
    if (tlen > 0 && trimmed[tlen - 1] == '&') {
        is_background = true;
        trimmed[tlen - 1] = '\0';
        trimmed = trim_whitespace(trimmed);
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
    bool in_bt = false;
    int substitution_depth = 0;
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
        } else if (*curr_pos == '`' && !in_sq) {
            in_bt = !in_bt;
        } else if (!in_sq && !in_bt && *curr_pos == '$' && curr_pos[1] == '(') {
            substitution_depth++;
            curr_pos++;
        } else if (!in_sq && !in_bt && substitution_depth > 0 && *curr_pos == '(') {
            substitution_depth++;
        } else if (!in_sq && !in_bt && substitution_depth > 0 && *curr_pos == ')') {
            substitution_depth--;
        } else if (*curr_pos == '|' && !in_sq && !in_dq && !in_bt && substitution_depth == 0) {
            *curr_pos = '\0';
            pipe_parts[num_cmds++] = trim_whitespace(part_start);
            part_start = curr_pos + 1;
        }
        curr_pos++;
    }
    if ((size_t)num_cmds < part_capacity) {
        pipe_parts[num_cmds++] = trim_whitespace(part_start);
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
        parse_single_command(pipe_parts[0], &single_cmd, cwd);

        if (single_cmd.argc > 0 && shell_is_builtin(single_cmd.argv[0])) {
            int ret = shell_execute_builtin(single_cmd.argc, single_cmd.argv, out_fd, tab);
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
            bool explicit_bash = strcmp(cmd0, "bash") == 0 && single_cmd.argc >= 2;
            const char *candidate = explicit_bash ? single_cmd.argv[1] : cmd0;

            if (explicit_bash) script_arg_start = 2;
            if (explicit_bash || candidate[0] == '.' || strchr(candidate, '/')) {
                if (candidate[0] == '/') {
                    strncpy(script_target, candidate, sizeof(script_target) - 1);
                } else {
                    snprintf(script_target, sizeof(script_target), "%s/%s", cwd, candidate);
                }
                script_target[sizeof(script_target) - 1] = '\0';
                FILE *tf = fopen(script_target, "r");
                if (tf) {
                    char header[64];
                    bool has_header = fgets(header, sizeof(header), tf) != NULL;
                    size_t n = strlen(script_target);
                    is_script = explicit_bash || (has_header &&
                        (strncmp(header, "#!", 2) == 0 || strstr(header, "sh") != NULL)) ||
                        (n >= 3 && strcmp(script_target + n - 3, ".sh") == 0);
                    fclose(tf);
                }
            }

            if (is_script) {
                int s_argc = single_cmd.argc - script_arg_start;
                char **s_argv = single_cmd.argv + script_arg_start;
                int ret = script_execute_file(script_target, s_argc, s_argv, out_fd, cwd,
                                              tab ? &tab->script_ctx : NULL, tab);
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
            perror("pipe");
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
    }

    pid_t pgid = 0;

    for (int i = 0; i < num_cmds; i++) {
        Command cmd;
        parse_single_command(pipe_parts[i], &cmd, cwd);
        if (cmd.argc == 0) {
            free_command(&cmd);
            continue;
        }

        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            free_command(&cmd);
            for (int k = 0; k < num_cmds - 1; k++) {
                close(pipes[k][0]);
                close(pipes[k][1]);
            }
            if (pgid > 0) kill(-pgid, SIGTERM);
            for (int k = 0; k < i; k++) {
                if (pids[k] > 0) waitpid(pids[k], NULL, 0);
            }
            free(pipes);
            free(pids);
            free(pipe_parts);
            free(dup_line);
            return 1;
        }
        if (pid == 0) {
            /* Child process */
            if (i == 0) {
                setpgid(0, 0);
            } else {
                setpgid(0, pgid);
            }

            /* Set working directory */
            if (cwd && cwd[0]) {
                chdir(cwd);
            }

            /* Setup pipeline input */
            if (i > 0) {
                dup2(pipes[i - 1][0], STDIN_FILENO);
            } else if (in_fd >= 0) {
                dup2(in_fd, STDIN_FILENO);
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

            /* File input redirection */
            if (cmd.input_file) {
                char in_path[PATH_MAX];
                if (cmd.input_file[0] == '/') {
                    strncpy(in_path, cmd.input_file, sizeof(in_path) - 1);
                } else {
                    snprintf(in_path, sizeof(in_path), "%s/%s", cwd, cmd.input_file);
                }
                int ifd = open(in_path, O_RDONLY);
                if (ifd < 0) {
                    char err[512];
                    snprintf(err, sizeof(err), "terminator: %s: No such file or directory\n", cmd.input_file);
                    write(STDERR_FILENO, err, strlen(err));
                    _exit(1);
                }
                dup2(ifd, STDIN_FILENO);
                close(ifd);
            }

            /* File output redirection */
            if (cmd.output_file) {
                char out_path[PATH_MAX];
                if (cmd.output_file[0] == '/') {
                    strncpy(out_path, cmd.output_file, sizeof(out_path) - 1);
                } else {
                    snprintf(out_path, sizeof(out_path), "%s/%s", cwd, cmd.output_file);
                }
                int flags = O_WRONLY | O_CREAT | (cmd.append_output ? O_APPEND : O_TRUNC);
                int ofd = open(out_path, flags, 0644);
                if (ofd < 0) {
                    char err[512];
                    snprintf(err, sizeof(err), "terminator: %s: Permission denied\n", cmd.output_file);
                    write(STDERR_FILENO, err, strlen(err));
                    _exit(1);
                }
                dup2(ofd, STDOUT_FILENO);
                close(ofd);
            }

            if (shell_is_builtin(cmd.argv[0])) {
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

    int final_status = 0;

    if (is_background) {
        if (tab) {
            Job *j = job_add(&tab->jobs, pgid, trimmed, JOB_RUNNING);
            char bmsg[128];
            snprintf(bmsg, sizeof(bmsg), "[%d] %d\n", j ? j->id : 1, (int)pgid);
            write(out_fd, bmsg, strlen(bmsg));
        }
        free(pids);
        return 0;
    }

    /* Foreground: wait for children */
    if (tab && tab->control) tab->control->fg_pid = (sig_atomic_t)pgid;

    for (int i = 0; i < num_cmds; i++) {
        int st = 0;
        waitpid(pids[i], &st, WUNTRACED);
        if (i == num_cmds - 1) {
            if (WIFEXITED(st)) {
                final_status = WEXITSTATUS(st);
            } else if (WIFSIGNALED(st)) {
                final_status = 128 + WTERMSIG(st);
            } else if (WIFSTOPPED(st)) {
                final_status = 128 + WSTOPSIG(st);
                if (tab) {
                    Job *j = job_add(&tab->jobs, pgid, trimmed, JOB_STOPPED);
                    char smsg[512];
                    snprintf(smsg, sizeof(smsg), "\n[%d]+ Stopped %s\n", j ? j->id : 1, trimmed);
                    write(out_fd, smsg, strlen(smsg));
                }
            }
        }
    }

    if (tab) {
        if (tab->control) tab->control->fg_pid = 0;
        tab->last_exit_status = final_status;
    }

    free(pids);
    return final_status;
}
