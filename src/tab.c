#include "tab.h"
#include "shell.h"
#include "history.h"

#define TAB_SENTINEL_READY "\x1E"

/* Shorten paths under HOME for display in a tab title. */
static void format_short_cwd(const char *cwd, char *out, size_t max_len) {
    if (!cwd || !out || max_len == 0) return;
    const char *home = getenv("HOME");
    if (home && strncmp(cwd, home, strlen(home)) == 0) {
        snprintf(out, max_len, "~%s", cwd + strlen(home));
    } else {
        strncpy(out, cwd, max_len - 1);
        out[max_len - 1] = '\0';
    }
}

/* Refresh a tab's label from its ID and current working directory. */
void tab_update_title(Tab *tab) {
    if (!tab) return;
    char short_path[100];
    format_short_cwd(tab->cwd, short_path, sizeof(short_path));
    snprintf(tab->title, sizeof(tab->title), "%d: %s", tab->id, short_path);
}

/* Add one complete line to the tab buffer, discarding the oldest at capacity. */
void tab_append_line(Tab *tab, const char *line) {
    if (!tab || !line) return;

    if (tab->line_count < MAX_BUFFER_LINES) {
        tab->lines[tab->line_count++] = strdup(line);
    } else {
        free(tab->lines[0]);
        memmove(&tab->lines[0], &tab->lines[1], sizeof(tab->lines[0]) * (MAX_BUFFER_LINES - 1));
        tab->lines[MAX_BUFFER_LINES - 1] = strdup(line);
    }
}

/* Free all displayed lines and reset the tab's scroll position. */
void tab_clear_screen(Tab *tab) {
    if (!tab) return;
    for (int i = 0; i < tab->line_count; i++) {
        if (tab->lines[i]) {
            free(tab->lines[i]);
            tab->lines[i] = NULL;
        }
    }
    tab->line_count = 0;
    tab->scroll_offset = 0;
}

/* Convert command output into display lines while handling basic terminal controls. */
void tab_append_output(Tab *tab, const char *text) {
    if (!tab || !text) return;

    static char line_accum[MAX_LINE_LEN] = {0};
    static int accum_pos = 0;

    const char *p = text;
    while (*p) {
        if (*p == '\n') {
            line_accum[accum_pos] = '\0';
            tab_append_line(tab, line_accum);
            accum_pos = 0;
            line_accum[0] = '\0';
            p++;
        } else if (*p == '\r') {
            accum_pos = 0;
            line_accum[0] = '\0';
            p++;
        } else if (*p == '\b') {
            if (accum_pos > 0) accum_pos--;
            p++;
        } else if (*p == '\033') {
            /* Skip ANSI escape code if present */
            p++;
            if (*p == '[') {
                p++;
                while (*p && !isalpha((unsigned char)*p)) p++;
                if (*p) p++;
            }
        } else {
            if (accum_pos < (int)sizeof(line_accum) - 1) {
                line_accum[accum_pos++] = *p;
            }
            p++;
        }
    }

    if (accum_pos > 0 && strchr(text, '\n') == NULL) {
        /* Partial line update without newline yet */
        line_accum[accum_pos] = '\0';
        if (tab->line_count > 0 && tab->lines[tab->line_count - 1]) {
            char *last = tab->lines[tab->line_count - 1];
            size_t new_len = strlen(last) + accum_pos + 1;
            char *expanded = (char *)realloc(last, new_len);
            if (expanded) {
                strcat(expanded, line_accum);
                tab->lines[tab->line_count - 1] = expanded;
            }
        } else {
            tab_append_line(tab, line_accum);
        }
        accum_pos = 0;
        line_accum[0] = '\0';
    }
}

/* Read complete commands from the GUI pipe, execute them, and signal completion. */
static void tab_shell_loop(Tab *tab) {
    char cmd_buffer[MAX_CMD_LEN];
    int cmd_pos = 0;

    while (!tab->is_closed) {
        char ch;
        ssize_t n = read(tab->to_tab_pipe[0], &ch, 1);
        if (n <= 0) {
            if (n == 0) {
                /* GUI closed communication pipe */
                break;
            }
            if (errno == EINTR) continue;
            break;
        }

        if (ch == '\n') {
            cmd_buffer[cmd_pos] = '\0';

            /* Keep reading when a command is continued across a quoted line,
             * command substitution, or trailing backslash. The GUI sends the
             * complete multiline command in one write, with embedded newlines.
             */
            if (shell_is_line_incomplete(cmd_buffer)) {
                if (cmd_pos < (int)sizeof(cmd_buffer) - 1) {
                    cmd_buffer[cmd_pos++] = '\n';
                }
                continue;
            }

            if (strlen(cmd_buffer) > 0) {
                shell_execute_line(cmd_buffer, tab->from_tab_pipe[1], -1, tab);
            }

            cmd_pos = 0;

            /* Send sentinel that command execution finished */
            write(tab->from_tab_pipe[1], TAB_SENTINEL_READY, 1);
        } else {
            if (cmd_pos < (int)sizeof(cmd_buffer) - 1) {
                cmd_buffer[cmd_pos++] = ch;
            }
        }
    }

    tab->is_closed = true;
}

/* Thread-mode entry point for a tab's command-processing loop. */
void *tab_thread_worker(void *arg) {
    Tab *tab = (Tab *)arg;
    tab_shell_loop(tab);
    return NULL;
}

/* Process-mode entry point; close unused pipe ends before serving the tab. */
void tab_process_worker(Tab *tab) {
    /* Close unused ends in child */
    close(tab->to_tab_pipe[1]);
    close(tab->from_tab_pipe[0]);

    tab_shell_loop(tab);

    close(tab->to_tab_pipe[0]);
    close(tab->from_tab_pipe[1]);
    _exit(0);
}

/* Allocate a tab, initialize its state and pipes, then start its worker. */
Tab *tab_create(int id, ExecMode mode, const char *initial_cwd) {
    Tab *tab = (Tab *)calloc(1, sizeof(Tab));
    if (!tab) return NULL;

    /* Keep only GUI-to-worker control values shared across forked tabs. */
    tab->control = mmap(NULL, sizeof(*tab->control), PROT_READ | PROT_WRITE,
                        MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (tab->control == MAP_FAILED) {
        free(tab);
        return NULL;
    }
    memset(tab->control, 0, sizeof(*tab->control));

    tab->id = id;
    if (initial_cwd && initial_cwd[0]) {
        strncpy(tab->cwd, initial_cwd, sizeof(tab->cwd) - 1);
    } else {
        const char *home = getenv("HOME");
        if (home) {
            strncpy(tab->cwd, home, sizeof(tab->cwd) - 1);
        } else {
            if (getcwd(tab->cwd, sizeof(tab->cwd)) == NULL) {
                strncpy(tab->cwd, ".", sizeof(tab->cwd) - 1);
            }
        }
    }
    tab->cwd[sizeof(tab->cwd) - 1] = '\0';
    tab_update_title(tab);

    job_list_init(&tab->jobs);
    autocomplete_init(&tab->autocomplete);
    script_ctx_init(&tab->script_ctx, "terminator", 0, NULL, 0);

    tab->hist_browse_idx = -1;

    if (pipe(tab->to_tab_pipe) < 0 || pipe(tab->from_tab_pipe) < 0) {
        perror("terminator: pipe failed");
        munmap(tab->control, sizeof(*tab->control));
        free(tab);
        return NULL;
    }

    /* Make reading from tab output pipe non-blocking for GUI */
    int flags = fcntl(tab->from_tab_pipe[0], F_GETFL, 0);
    fcntl(tab->from_tab_pipe[0], F_SETFL, flags | O_NONBLOCK);

    if (mode == EXEC_MODE_THREAD) {
        if (pthread_create(&tab->thread, NULL, tab_thread_worker, tab) != 0) {
            perror("terminator: pthread_create failed");
            close(tab->to_tab_pipe[0]); close(tab->to_tab_pipe[1]);
            close(tab->from_tab_pipe[0]); close(tab->from_tab_pipe[1]);
            munmap(tab->control, sizeof(*tab->control));
            free(tab);
            return NULL;
        }
    } else {
        pid_t pid = fork();
        if (pid < 0) {
            perror("terminator: fork failed for tab process");
            close(tab->to_tab_pipe[0]); close(tab->to_tab_pipe[1]);
            close(tab->from_tab_pipe[0]); close(tab->from_tab_pipe[1]);
            munmap(tab->control, sizeof(*tab->control));
            free(tab);
            return NULL;
        } else if (pid == 0) {
            /* Child process */
            tab_process_worker(tab);
        } else {
            /* Parent GUI process */
            tab->tab_pid = pid;
            close(tab->to_tab_pipe[0]);
            close(tab->from_tab_pipe[1]);
        }
    }

    return tab;
}

/* Stop the worker, close pipes, and release the tab's buffers and state. */
void tab_destroy(Tab *tab, ExecMode mode) {
    if (!tab) return;

    tab->is_closed = true;

    if (mode == EXEC_MODE_PROCESS && tab->tab_pid > 0) {
        kill(tab->tab_pid, SIGTERM);
        int status;
        waitpid(tab->tab_pid, &status, WNOHANG);
    }

    if (tab->to_tab_pipe[1] >= 0) close(tab->to_tab_pipe[1]);
    if (tab->from_tab_pipe[0] >= 0) close(tab->from_tab_pipe[0]);

    if (mode == EXEC_MODE_THREAD && tab->thread) {
        pthread_join(tab->thread, NULL);
    }

    tab_clear_screen(tab);
    job_free_all(&tab->jobs);
    script_ctx_free(&tab->script_ctx);
    munmap(tab->control, sizeof(*tab->control));

    free(tab);
}

/* Send user-entered bytes from the GUI to the tab worker. */
void tab_send_input(Tab *tab, const char *data, size_t len) {
    if (!tab || !data || len == 0 || tab->is_closed) return;
    write(tab->to_tab_pipe[1], data, len);
}
