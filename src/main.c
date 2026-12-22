#include "terminator.h"

/* Print the supported command-line options. */
static void print_usage(const char *prog) {
    printf("Terminator - Terminal Emulator & Shell in C (v%s)\n\n", TERMINATOR_VERSION);
    printf("Usage:\n");
    printf("  %s                   # Thread mode (default)\n", prog);
    printf("  %s useProcess=True   # Process mode\n\n", prog);
    printf("Options:\n");
    printf("  --help, -h           Show this help message\n");
    printf("  --version, -v        Display version info\n");
    printf("  --foreground         Stay attached to the launching shell\n");
    printf("  --detach             Run in a separate session (default)\n");
}

/* Report startup failures to the invoking shell before leaving the session. */
static void release_launcher(int fd, bool ready) {
    if (fd < 0) return;
    char status = ready ? '1' : '0';
    while (write(fd, &status, 1) < 0 && errno == EINTR) {}
    close(fd);
}

/* Select the execution mode, initialize the app, then run and clean up the GUI. */
int main(int argc, char **argv) {
    ExecMode mode = EXEC_MODE_THREAD;
    bool detach = true;
    for (int i = 1; i < argc; i++) {
        if (strcasecmp(argv[i], "useProcess=True") == 0 ||
            strcasecmp(argv[i], "useProcess=1") == 0 ||
            strcmp(argv[i], "-p") == 0 ||
            strcmp(argv[i], "--process") == 0) {
            mode = EXEC_MODE_PROCESS;
        } else if (strcmp(argv[i], "--detach") == 0) {
            detach = true;
        } else if (strcmp(argv[i], "--foreground") == 0) {
            detach = false;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-v") == 0) {
            printf("Terminator version %s\n", TERMINATOR_VERSION);
            return 0;
        }
    }

    /* Prevent Terminator from stopping on terminal signals */
    signal(SIGINT, SIG_IGN);
    signal(SIGTSTP, SIG_IGN);
    signal(SIGQUIT, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);

    int startup_fd = -1;
    if (detach) {
        int startup[2];
        if (pipe(startup) < 0) {
            perror("terminator: detach pipe");
            return 1;
        }
        pid_t pid = fork();
        if (pid < 0) {
            perror("terminator: detach fork");
            close(startup[0]);
            close(startup[1]);
            return 1;
        }
        if (pid > 0) {
            close(startup[1]);
            char status;
            ssize_t n;
            do {
                n = read(startup[0], &status, 1);
            } while (n < 0 && errno == EINTR);
            close(startup[0]);
            return n == 1 && status == '1' ? 0 : 1;
        }
        close(startup[0]);
        startup_fd = startup[1];
        fcntl(startup_fd, F_SETFD, FD_CLOEXEC);
        if (setsid() < 0) {
            perror("terminator: setsid");
            release_launcher(startup_fd, false);
            return 1;
        }
    }

    /* Initialize configuration */
    config_init(NULL);

    /* Initialize shared history */
    if (!history_init(mode)) {
        release_launcher(startup_fd, false);
        return 1;
    }

    /* Initialize X11 GUI */
    if (!gui_init(mode)) {
        fprintf(stderr, "Failed to initialize GUI. Make sure X11 / XQuartz is running and DISPLAY is set.\n");
        history_cleanup();
        release_launcher(startup_fd, false);
        return 1;
    }

    release_launcher(startup_fd, true);

    /* Run event loop */
    gui_run();

    /* Clean up */
    gui_cleanup();
    history_cleanup();

    return 0;
}
