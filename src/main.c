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
}

/* Select the execution mode, initialize the app, then run and clean up the GUI. */
int main(int argc, char **argv) {
    ExecMode mode = EXEC_MODE_THREAD;
    for (int i = 1; i < argc; i++) {
        if (strcasecmp(argv[i], "useProcess=True") == 0 ||
            strcasecmp(argv[i], "useProcess=1") == 0 ||
            strcmp(argv[i], "-p") == 0 ||
            strcmp(argv[i], "--process") == 0) {
            mode = EXEC_MODE_PROCESS;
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

    /* Initialize configuration */
    config_init(NULL);

    /* Initialize shared history */
    if (!history_init(mode)) return 1;

    /* Initialize X11 GUI */
    if (!gui_init(mode)) {
        fprintf(stderr, "Failed to initialize GUI. Make sure X11 / XQuartz is running and DISPLAY is set.\n");
        history_cleanup();
        return 1;
    }

    /* Run event loop */
    gui_run();

    /* Clean up */
    gui_cleanup();
    history_cleanup();

    return 0;
}
