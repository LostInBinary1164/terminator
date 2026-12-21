#include "tab.h"
#include "shell.h"
#include "history.h"

#include <poll.h>
#include <sys/socket.h>

/* Shorten paths under HOME for display in a tab title. */
static void format_short_cwd(const char *cwd, char *out, size_t max_len) {
    if (!cwd || !out || max_len == 0) return;
    const char *home = getenv("HOME");
    if (home && strncmp(cwd, home, strlen(home)) == 0 &&
        (cwd[strlen(home)] == '/' || cwd[strlen(home)] == '\0')) {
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
    format_short_cwd(tab->display_cwd, short_path, sizeof(short_path));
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
    tab->output_len = 0;
    tab->escape_state = 0;
    tab->output_cr = false;
}

void tab_flush_output(Tab *tab) {
    if (tab->output_len == 0) return;
    tab->output_cr = false;
    tab->output_line[tab->output_len] = '\0';
    tab_append_line(tab, tab->output_line);
    tab->output_len = 0;
}

/* Assemble one output stream per tab, regardless of pipe read boundaries. */
void tab_append_output(Tab *tab, const char *text, size_t len) {
    for (size_t i = 0; i < len; i++) {
        unsigned char c = text[i];
        if (tab->output_cr) {
            tab->output_cr = false;
            if (c != '\n') tab->output_len = 0;
        }
        if (tab->escape_state == 1) {
            tab->escape_state = c == '[' ? 2 : 0;
            continue;
        }
        if (tab->escape_state == 2) {
            if (c >= 0x40 && c <= 0x7e) tab->escape_state = 0;
            continue;
        }
        if (c == '\n') {
            if (tab->output_len) tab_flush_output(tab);
            else tab_append_line(tab, "");
        } else if (c == '\r') {
            tab->output_cr = true;
        } else if (c == '\b') {
            if (tab->output_len) tab->output_len--;
        } else if (c == '\033') {
            tab->escape_state = 1;
        } else if (c >= 32 || c == '\t') {
            if (tab->output_len == sizeof(tab->output_line) - 1) tab_flush_output(tab);
            tab->output_line[tab->output_len++] = (char)c;
        }
    }
}

void tab_set_foreground(Tab *tab, pid_t pgid) {
    if (!tab || !tab->control) return;
    tab->control->fg_pid = pgid;
    if (pgid > 0 && tab->control->closing) kill(-pgid, SIGKILL);
    else if (pgid > 0 && tab->control->cancel) kill(-pgid, SIGINT);
}

/* Pass the standard-input pipe with the command wakeup in either mode. */
static ssize_t command_message(int socket, bool sending, int *fd) {
    char wake = 'c';
    struct iovec data = { .iov_base = &wake, .iov_len = 1 };
    union {
        struct cmsghdr alignment;
        unsigned char bytes[CMSG_SPACE(sizeof(int))];
    } ancillary;
    struct msghdr msg = { .msg_iov = &data, .msg_iovlen = 1 };
    msg.msg_control = ancillary.bytes;
    msg.msg_controllen = sizeof(ancillary.bytes);
    if (sending && *fd >= 0) {
        memset(&ancillary, 0, sizeof(ancillary));
        struct cmsghdr *header = CMSG_FIRSTHDR(&msg);
        header->cmsg_level = SOL_SOCKET;
        header->cmsg_type = SCM_RIGHTS;
        header->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(header), fd, sizeof(*fd));
    } else if (sending) {
        msg.msg_control = NULL;
        msg.msg_controllen = 0;
    }
    ssize_t result;
    do {
        result = sending ? sendmsg(socket, &msg, 0) : recvmsg(socket, &msg, 0);
    } while (result < 0 && errno == EINTR);
    if (!sending) {
        *fd = -1;
        struct cmsghdr *header = result > 0 ? CMSG_FIRSTHDR(&msg) : NULL;
        if (header && header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_RIGHTS &&
            header->cmsg_len == CMSG_LEN(sizeof(int))) {
            memcpy(fd, CMSG_DATA(header), sizeof(*fd));
            fcntl(*fd, F_SETFD, FD_CLOEXEC);
        }
    }
    return result;
}

/* A wake byte transfers ownership of the shared command to the worker. */
static void tab_shell_loop(Tab *tab) {
    while (!tab->control->closing && !tab->exit_requested) {
        struct pollfd input = { .fd = tab->to_tab_pipe[0], .events = POLLIN };
        int ready = poll(&input, 1, tab->jobs.head ? 200 : -1);
        if (ready < 0 && errno == EINTR) continue;
        job_check_status(&tab->jobs, NULL, 0);
        if (ready == 0) continue;
        int stdin_fd;
        if (ready < 0 || command_message(input.fd, false, &stdin_fd) != 1) break;
        if (tab->control->closing) {
            if (stdin_fd >= 0) close(stdin_fd);
            break;
        }
        tab->command_input_fd = stdin_fd;

        if (atomic_load(&tab->control->busy)) {
            tab->last_exit_status = shell_execute_line(tab->control->command,
                                                      tab->from_tab_pipe[1], stdin_fd, tab);
            if (stdin_fd >= 0) close(stdin_fd);
            tab->command_input_fd = -1;
            memcpy(tab->control->cwd, tab->cwd, sizeof(tab->cwd));
            atomic_store(&tab->control->busy, false);
        }
    }

    job_terminate_all(&tab->jobs);
    tab->control->done = true;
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
Tab *tab_create(int id, ExecMode mode, const char *initial_cwd, Tab *const *existing, int count) {
    Tab *tab = (Tab *)calloc(1, sizeof(Tab));
    if (!tab) return NULL;

    /* Keep only GUI-to-worker control values shared across forked tabs. */
    tab->control = mmap(NULL, sizeof(*tab->control), PROT_READ | PROT_WRITE,
                        MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (tab->control == MAP_FAILED) {
        free(tab);
        return NULL;
    }
    atomic_init(&tab->control->fg_pid, 0);
    atomic_init(&tab->control->cancel, false);
    atomic_init(&tab->control->capturing, false);
    atomic_init(&tab->control->closing, false);
    atomic_init(&tab->control->busy, false);
    atomic_init(&tab->control->done, false);

    tab->id = id;
    tab->command_input_fd = tab->command_input_write = -1;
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
    memcpy(tab->display_cwd, tab->cwd, sizeof(tab->cwd));
    tab_update_title(tab);

    job_list_init(&tab->jobs);
    autocomplete_init(&tab->autocomplete);
    script_ctx_init(&tab->script_ctx, "terminator", 0, NULL, 0);

    tab->hist_browse_idx = -1;

    tab->to_tab_pipe[0] = tab->to_tab_pipe[1] = -1;
    tab->from_tab_pipe[0] = tab->from_tab_pipe[1] = -1;
    if (socketpair(AF_UNIX, SOCK_DGRAM, 0, tab->to_tab_pipe) < 0 || pipe(tab->from_tab_pipe) < 0) {
        if (tab->to_tab_pipe[0] >= 0) {
            close(tab->to_tab_pipe[0]);
            close(tab->to_tab_pipe[1]);
        }
        perror("terminator: pipe failed");
        munmap(tab->control, sizeof(*tab->control));
        free(tab);
        return NULL;
    }

    for (int i = 0; i < 2; i++) {
        fcntl(tab->to_tab_pipe[i], F_SETFD, FD_CLOEXEC);
        fcntl(tab->from_tab_pipe[i], F_SETFD, FD_CLOEXEC);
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
            for (int i = 0; i < count; i++) {
                close(existing[i]->to_tab_pipe[1]);
                close(existing[i]->from_tab_pipe[0]);
                if (existing[i]->command_input_write >= 0) close(existing[i]->command_input_write);
            }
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

    tab->control->closing = true;
    tab->control->cancel = true;
    pid_t pgid = tab->control->fg_pid;
    if (pgid > 0) kill(-pgid, SIGKILL);
    /* Wake the worker even if another process inherited a write descriptor. */
    int no_fd = -1;
    (void)command_message(tab->to_tab_pipe[1], true, &no_fd);
    if (tab->command_input_write >= 0) close(tab->command_input_write);
    close(tab->to_tab_pipe[1]);
    close(tab->from_tab_pipe[0]);

    if (mode == EXEC_MODE_PROCESS) {
        while (waitpid(tab->tab_pid, NULL, 0) < 0 && errno == EINTR) {}
    } else {
        pthread_join(tab->thread, NULL);
        close(tab->to_tab_pipe[0]);
        close(tab->from_tab_pipe[1]);
    }

    tab_clear_screen(tab);
    job_free_all(&tab->jobs);
    script_ctx_free(&tab->script_ctx);
    munmap(tab->control, sizeof(*tab->control));

    free(tab);
}

/* Publish a command before waking its worker. */
bool tab_send_input(Tab *tab, const char *command) {
    if (tab->is_closed || tab->awaiting_command || tab->control->done) return false;
    snprintf(tab->control->command, sizeof(tab->control->command), "%s", command);
    tab->control->cancel = false;
    tab->control->busy = true;
    int input[2];
    if (pipe(input) < 0) {
        tab->control->busy = false;
        return false;
    }
    fcntl(input[0], F_SETFD, FD_CLOEXEC);
    fcntl(input[1], F_SETFD, FD_CLOEXEC);
    int flags = fcntl(input[1], F_GETFL);
    fcntl(input[1], F_SETFL, flags | O_NONBLOCK);
    ssize_t result = command_message(tab->to_tab_pipe[1], true, &input[0]);
    close(input[0]);
    if (result != 1) {
        close(input[1]);
        tab->control->busy = false;
        return false;
    }
    tab->command_input_write = input[1];
    tab->awaiting_command = true;
    return true;
}
