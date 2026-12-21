#ifndef HISTORY_H
#define HISTORY_H

#include "common.h"

#define HIST_MAX_CMD_LEN MAX_CMD_LEN

typedef struct {
    int total_entries;
    int first;
    char entries[HISTORY_MAX_ENTRIES][HIST_MAX_CMD_LEN];
} SharedHistory;

typedef struct {
    SharedHistory *shm;
    sem_t *sem;
    char sem_name[64];
    char hist_file[PATH_MAX];
    bool is_shm_owner;
    pthread_mutex_t local_mutex;
    ExecMode mode;
} HistoryManager;

extern HistoryManager g_history;

bool history_init(ExecMode mode);
void history_add(const char *cmd);
int history_count(void);
bool history_get(int index, char *output, size_t output_len);
void history_get_display_list(char *output, size_t max_len, int limit);
int history_search(const char *term, char results[][HIST_MAX_CMD_LEN], int max_results);
void history_cleanup(void);

#endif /* HISTORY_H */
