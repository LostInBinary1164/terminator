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
    int last_exit_status;

    /* Text buffer */
    char *lines[MAX_BUFFER_LINES];
    int line_count;
    int scroll_offset;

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
    pid_t fg_pid;

    /* multiWatch */
    volatile int multiwatch_cancel;

    /* Script environment variables */
    ScriptContext script_ctx;

    /* IPC / Threading */
    pthread_t thread;
    pid_t tab_pid;
    int to_tab_pipe[2];   /* GUI writes [1] -> Tab reads [0] */
    int from_tab_pipe[2]; /* Tab writes [1] -> GUI reads [0] */
    bool is_closed;
} Tab;

Tab *tab_create(int id, ExecMode mode, const char *initial_cwd);
void tab_destroy(Tab *tab, ExecMode mode);
void tab_append_output(Tab *tab, const char *text);
void tab_append_line(Tab *tab, const char *line);
void tab_clear_screen(Tab *tab);
void tab_update_title(Tab *tab);
void tab_send_input(Tab *tab, const char *data, size_t len);
void *tab_thread_worker(void *arg);
void tab_process_worker(Tab *tab);

#endif /* TAB_H */
