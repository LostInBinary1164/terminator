#ifndef TAB_H
#define TAB_H

#include "common.h"
#include "jobs.h"
#include "autocomplete.h"
#include "script.h"

typedef struct Tab {
    int id;
    char title[128];
    char cwd[PATH_MAX];
    char display_cwd[PATH_MAX];
    int last_exit_status;

    /* Text buffer */
    char *lines[MAX_BUFFER_LINES];
    int line_count;
    int scroll_offset;
    char output_line[MAX_LINE_LEN];
    size_t output_len;
    int escape_state;
    bool output_cr;

    /* Input editing */
    char input_line[MAX_LINE_LEN];
    int cursor_pos;
    char multiline_buf[MAX_CMD_LEN];
    bool in_multiline;

    /* History browsing */
    int hist_browse_idx;
    char saved_input[MAX_LINE_LEN];

    /* History searching (Ctrl+R) */
    bool in_hist_search;
    char hist_search_term[256];
    int hist_search_cursor;

    /* Autocomplete */
    AutocompleteState autocomplete;

    /* Job control */
    JobList jobs;
    /* Foreground PID and multiWatch cancellation are shared with the GUI in process mode. */
    struct TabControl *control;

    /* Script environment variables */
    ScriptContext script_ctx;
    ScriptContext *active_script;
    unsigned script_depth;

    /* IPC / Threading */
    pthread_t thread;
    pid_t tab_pid;
    int to_tab_pipe[2];   /* GUI writes [1] -> Tab reads [0] */
    int from_tab_pipe[2]; /* Tab writes [1] -> GUI reads [0] */
    bool exit_requested; /* Worker only. */
    bool is_closed;      /* GUI only. */
    bool awaiting_command;
    int command_input_fd; /* Worker owns this end. */
    int command_input_write; /* GUI owns this end. */
} Tab;

typedef struct TabControl {
    atomic_int fg_pid;
    atomic_bool cancel;
    atomic_bool capturing;
    atomic_bool closing;
    atomic_bool busy;
    atomic_bool done;
    char command[MAX_CMD_LEN];
    char cwd[PATH_MAX];
} TabControl;

Tab *tab_create(int id, ExecMode mode, const char *initial_cwd, Tab *const *existing, int count);
void tab_destroy(Tab *tab, ExecMode mode);
void tab_append_output(Tab *tab, const char *text, size_t len);
void tab_flush_output(Tab *tab);
void tab_append_line(Tab *tab, const char *line);
void tab_clear_screen(Tab *tab);
void tab_update_title(Tab *tab);
bool tab_send_input(Tab *tab, const char *command);
void tab_set_foreground(Tab *tab, pid_t pgid);
void *tab_thread_worker(void *arg);
void tab_process_worker(Tab *tab);

#endif /* TAB_H */
