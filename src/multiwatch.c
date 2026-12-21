#include "multiwatch.h"
#include "shell.h"
#include <poll.h>

#define MULTIWATCH_SEP "----------------------------------------------------\n"

bool multiwatch_parse_syntax(const char *input, char commands[MAX_MULTIWATCH_CMDS][512], int *count) {
    *count = 0;
    while (isspace((unsigned char)*input)) input++;
    if (*input++ != '[') return false;
    for (;;) {
        while (isspace((unsigned char)*input)) input++;
        char quote = *input++;
        if ((quote != '"' && quote != '\'') || *count == MAX_MULTIWATCH_CMDS) return false;
        char *command = commands[*count];
        size_t used = 0;
        while (*input && *input != quote) {
            if (*input == '\\' && input[1] == quote) input++;
            if (used == sizeof(commands[0]) - 1) return false;
            command[used++] = *input++;
        }
        if (!used || *input++ != quote) return false;
        command[used] = '\0';
        (*count)++;
        while (isspace((unsigned char)*input)) input++;
        if (*input != ',') break;
        input++;
    }
    if (*input++ != ']') return false;
    while (isspace((unsigned char)*input)) input++;
    return *input == '\0';
}

typedef struct {
    const char *command;
    pid_t pid;
    struct timespec finished_at;
} MultiwatchEntry;

static bool start_entry(MultiwatchEntry *entry, struct pollfd *stream, const char *cwd) {
    int p[2];
    if (pipe(p) < 0) return false;
    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        shell_reset_child_signals();
        close(p[0]);
        dup2(p[1], STDOUT_FILENO);
        dup2(p[1], STDERR_FILENO);
        close(p[1]);
        int input = open("/dev/null", O_RDONLY);
        if (input >= 0) {
            dup2(input, STDIN_FILENO);
            close(input);
        }
        if (cwd && chdir(cwd) < 0) _exit(1);
        execl("/bin/sh", "sh", "-c", entry->command, (char *)NULL);
        _exit(127);
    }
    close(p[1]);
    if (pid < 0) {
        close(p[0]);
        return false;
    }
    setpgid(pid, pid);
    fcntl(p[0], F_SETFD, FD_CLOEXEC);
    stream->fd = p[0];
    entry->pid = pid;
    return true;
}

static void forward_output(int out_fd, const char *command, const char *text, ssize_t len) {
    dprintf(out_fd, "\"%s\", %ld:\n%s", command, (long)time(NULL), MULTIWATCH_SEP);
    while (len > 0) {
        ssize_t n = write(out_fd, text, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        if (text[n - 1] != '\n' && n == len) (void)write(out_fd, "\n", 1);
        text += n;
        len -= n;
    }
    dprintf(out_fd, "%s", MULTIWATCH_SEP);
}

static bool restart_due(const struct timespec *finished_at) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    time_t elapsed = now.tv_sec - finished_at->tv_sec;
    return elapsed > 2 || (elapsed == 2 && now.tv_nsec >= finished_at->tv_nsec);
}

int multiwatch_execute(char commands[MAX_MULTIWATCH_CMDS][512], int count, int out_fd,
                       atomic_bool *cancel_flag, const char *cwd) {
    MultiwatchEntry entries[MAX_MULTIWATCH_CMDS] = {0};
    struct pollfd streams[MAX_MULTIWATCH_CMDS];
    int status = 0;
    for (int i = 0; i < count; i++) streams[i] = (struct pollfd){ .fd = -1, .events = POLLIN };
    for (int i = 0; i < count && !*cancel_flag; i++) {
        entries[i].command = commands[i];
        if (!start_entry(&entries[i], &streams[i], cwd)) {
            status = 1;
            break;
        }
    }

    while (!status && !*cancel_flag) {
        if (poll(streams, count, 100) < 0) {
            if (errno == EINTR) continue;
            status = 1;
            break;
        }
        for (int i = 0; i < count && !*cancel_flag; i++) {
            MultiwatchEntry *entry = &entries[i];
            if (streams[i].fd >= 0 && streams[i].revents) {
                char buf[4096];
                ssize_t n = read(streams[i].fd, buf, sizeof(buf));
                if (n > 0) forward_output(out_fd, entry->command, buf, n);
                else if (n == 0 || errno != EINTR) {
                    close(streams[i].fd);
                    streams[i].fd = -1;
                }
            }
            if (streams[i].fd < 0 && entry->pid > 0) {
                pid_t r = waitpid(entry->pid, NULL, WNOHANG);
                if (r == entry->pid || (r < 0 && errno == ECHILD)) {
                    entry->pid = 0;
                    clock_gettime(CLOCK_MONOTONIC, &entry->finished_at);
                }
            }
            if (!entry->pid && restart_due(&entry->finished_at) &&
                !start_entry(entry, &streams[i], cwd)) {
                status = 1;
                break;
            }
        }
    }

    for (int i = 0; i < count; i++) {
        if (entries[i].pid > 0) kill(-entries[i].pid, SIGKILL);
        if (streams[i].fd >= 0) close(streams[i].fd);
    }
    for (int i = 0; i < count; i++) {
        if (entries[i].pid > 0) {
            while (waitpid(entries[i].pid, NULL, 0) < 0 && errno == EINTR) {}
        }
    }
    if (status) dprintf(out_fd, "terminator: multiWatch could not monitor its commands\n");
    return *cancel_flag ? 130 : status;
}
