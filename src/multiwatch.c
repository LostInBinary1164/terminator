#include "multiwatch.h"

#define MULTIWATCH_SEP "----------------------------------------------------\n"

/* Parse the bracketed list of quoted commands used by multiWatch. */
bool multiwatch_parse_syntax(const char *input, char commands[MAX_MULTIWATCH_CMDS][512], int *count) {
    if (!input || !commands || !count) return false;
    *count = 0;

    const char *start = strchr(input, '[');
    if (!start) return false;
    const char *end = strrchr(input, ']');
    if (!end || end <= start) return false;

    const char *p = start + 1;
    while (p < end && *count < MAX_MULTIWATCH_CMDS) {
        while (p < end && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (p >= end) break;

        if (*p == '"' || *p == '\'') {
            char quote = *p++;
            char buf[512];
            int bidx = 0;
            while (p < end && *p != quote && bidx < (int)sizeof(buf) - 1) {
                if (*p == '\\' && p + 1 < end) {
                    p++;
                }
                buf[bidx++] = *p++;
            }
            buf[bidx] = '\0';
            if (p < end && *p == quote) p++;

            if (bidx > 0) {
                strncpy(commands[*count], buf, sizeof(commands[0]) - 1);
                commands[*count][sizeof(commands[0]) - 1] = '\0';
                (*count)++;
            }
        } else {
            /* Unquoted command string */
            char buf[512];
            int bidx = 0;
            while (p < end && *p != ',' && bidx < (int)sizeof(buf) - 1) {
                buf[bidx++] = *p++;
            }
            buf[bidx] = '\0';
            char *trimmed = trim_whitespace(buf);
            if (strlen(trimmed) > 0) {
                strncpy(commands[*count], trimmed, sizeof(commands[0]) - 1);
                commands[*count][sizeof(commands[0]) - 1] = '\0';
                (*count)++;
            }
        }
    }

    return (*count > 0);
}

typedef struct {
    char cmd[512];
    pid_t pid;
    int pipe_fd;
    bool is_running;
    time_t finished_at;
} MultiwatchEntry;

/* Start one monitored command and capture its output through a nonblocking pipe. */
static void start_entry(MultiwatchEntry *e, const char *cwd) {
    int p[2];
    if (pipe(p) < 0) return;

    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        dup2(p[1], STDOUT_FILENO);
        dup2(p[1], STDERR_FILENO);
        close(p[0]);
        close(p[1]);

        if (cwd && cwd[0]) {
            chdir(cwd);
        }

        execl("/bin/sh", "sh", "-c", e->cmd, (char *)NULL);
        _exit(127);
    }

    close(p[1]);
    int flags = fcntl(p[0], F_GETFL, 0);
    fcntl(p[0], F_SETFL, flags | O_NONBLOCK);

    e->pid = pid;
    e->pipe_fd = p[0];
    e->is_running = true;
    e->finished_at = 0;
}

/* Run monitored commands in parallel, forward output, restart them, and honor cancellation. */
void multiwatch_execute(char commands[MAX_MULTIWATCH_CMDS][512], int count, int out_fd, volatile sig_atomic_t *cancel_flag, const char *cwd) {
    if (count <= 0 || !cancel_flag) return;

    MultiwatchEntry entries[MAX_MULTIWATCH_CMDS];
    memset(entries, 0, sizeof(entries));

    for (int i = 0; i < count; i++) {
        entries[i].pipe_fd = -1;
        strncpy(entries[i].cmd, commands[i], sizeof(entries[i].cmd) - 1);
        start_entry(&entries[i], cwd);
    }

    while (!(*cancel_flag)) {
        fd_set rfds;
        FD_ZERO(&rfds);
        int max_fd = -1;

        for (int i = 0; i < count; i++) {
            if (entries[i].pipe_fd >= 0) {
                FD_SET(entries[i].pipe_fd, &rfds);
                if (entries[i].pipe_fd > max_fd) {
                    max_fd = entries[i].pipe_fd;
                }
            }
        }

        struct timeval tv = { .tv_sec = 0, .tv_usec = 100000 }; /* 100 ms */
        int sel = select(max_fd + 1, &rfds, NULL, NULL, &tv);

        if (*cancel_flag) break;

        time_t now = time(NULL);

        for (int i = 0; i < count; i++) {
            if (entries[i].pipe_fd >= 0 && sel > 0 && FD_ISSET(entries[i].pipe_fd, &rfds)) {
                char buf[4096];
                ssize_t n = read(entries[i].pipe_fd, buf, sizeof(buf) - 1);
                if (n > 0) {
                    buf[n] = '\0';
                    char header[512];
                    snprintf(header, sizeof(header), "\"%s\", %ld:\n%s", entries[i].cmd, (long)now, MULTIWATCH_SEP);
                    write(out_fd, header, strlen(header));
                    write(out_fd, buf, n);
                    if (buf[n - 1] != '\n') {
                        write(out_fd, "\n", 1);
                    }
                    write(out_fd, MULTIWATCH_SEP, strlen(MULTIWATCH_SEP));
                } else if (n == 0) {
                    close(entries[i].pipe_fd);
                    entries[i].pipe_fd = -1;
                }
            }

            /* Check if child terminated */
            if (entries[i].is_running && entries[i].pid > 0) {
                int status;
                pid_t r = waitpid(entries[i].pid, &status, WNOHANG);
                if (r > 0 || (r < 0 && errno == ECHILD)) {
                    /* Read any remaining bytes */
                    if (entries[i].pipe_fd >= 0) {
                        char buf[4096];
                        ssize_t n;
                        while ((n = read(entries[i].pipe_fd, buf, sizeof(buf) - 1)) > 0) {
                            buf[n] = '\0';
                            char header[512];
                            snprintf(header, sizeof(header), "\"%s\", %ld:\n%s", entries[i].cmd, (long)now, MULTIWATCH_SEP);
                            write(out_fd, header, strlen(header));
                            write(out_fd, buf, n);
                            if (buf[n - 1] != '\n') {
                                write(out_fd, "\n", 1);
                            }
                            write(out_fd, MULTIWATCH_SEP, strlen(MULTIWATCH_SEP));
                        }
                        close(entries[i].pipe_fd);
                        entries[i].pipe_fd = -1;
                    }
                    entries[i].is_running = false;
                    entries[i].finished_at = now;
                    entries[i].pid = 0;
                }
            }

            /* Rerun command after 2 seconds */
            if (!entries[i].is_running && entries[i].finished_at > 0 && (now - entries[i].finished_at >= 2)) {
                start_entry(&entries[i], cwd);
            }
        }
    }

    /* Stop each monitored process group and reap it before returning to the prompt. */
    for (int i = 0; i < count; i++) {
        if (entries[i].pid > 0) {
            kill(-entries[i].pid, SIGINT);
            kill(-entries[i].pid, SIGTERM);
            while (waitpid(entries[i].pid, NULL, 0) < 0 && errno == EINTR) {}
            entries[i].pid = 0;
        }
        if (entries[i].pipe_fd >= 0) {
            close(entries[i].pipe_fd);
            entries[i].pipe_fd = -1;
        }
    }
}
