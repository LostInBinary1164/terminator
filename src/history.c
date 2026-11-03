#include "history.h"

HistoryManager g_history;

/* Build the default path used to persist command history. */
static void get_default_hist_file(char *dest, size_t max_len) {
    const char *home = getenv("HOME");
    if (home) {
        snprintf(dest, max_len, "%s/.bash_history", home);
    } else {
        snprintf(dest, max_len, ".bash_history");
    }
}

/* Rewrite the history file from the bounded shared-memory list while its lock is held. */
static void rewrite_history_file(void) {
    if (!g_history.shm) return;
    FILE *fp = fopen(g_history.hist_file, "w");
    if (!fp) return;
    for (int i = 0; i < g_history.shm->total_entries; i++) {
        fprintf(fp, "%s\n", g_history.shm->entries[i]);
    }
    fclose(fp);
}

/* Protect shared history with the process-shared semaphore or local mutex. */
static void hist_lock(void) {
    if (g_history.sem && g_history.sem != SEM_FAILED) {
        sem_wait(g_history.sem);
    } else {
        pthread_mutex_lock(&g_history.local_mutex);
    }
}

/* Release the lock paired with hist_lock(). */
static void hist_unlock(void) {
    if (g_history.sem && g_history.sem != SEM_FAILED) {
        sem_post(g_history.sem);
    } else {
        pthread_mutex_unlock(&g_history.local_mutex);
    }
}

/* Allocate shared history, initialize synchronization, and load saved commands. */
void history_init(ExecMode mode) {
    memset(&g_history, 0, sizeof(g_history));
    g_history.mode = mode;
    g_history.is_shm_owner = true;
    pthread_mutex_init(&g_history.local_mutex, NULL);
    get_default_hist_file(g_history.hist_file, sizeof(g_history.hist_file));

    /* Allocate shared memory page */
    size_t shm_size = sizeof(SharedHistory);
    int mmap_flags = MAP_SHARED | MAP_ANONYMOUS;

    g_history.shm = (SharedHistory *)mmap(NULL, shm_size, PROT_READ | PROT_WRITE, mmap_flags, -1, 0);
    if (g_history.shm == MAP_FAILED) {
        perror("terminator: mmap failed for shared history");
        g_history.shm = (SharedHistory *)calloc(1, shm_size);
    } else {
        memset(g_history.shm, 0, shm_size);
    }

    /* Initialize POSIX named semaphore for process/thread sharing */
    snprintf(g_history.sem_name, sizeof(g_history.sem_name), "/terminator_hist_%d_%ld", (int)getpid(), (long)time(NULL));
    sem_unlink(g_history.sem_name);
    g_history.sem = sem_open(g_history.sem_name, O_CREAT | O_EXCL, 0600, 1);
    if (g_history.sem == SEM_FAILED) {
        /* Fallback if named semaphore creation fails */
        g_history.sem = NULL;
    }

    /* Load existing history from file */
    FILE *fp = fopen(g_history.hist_file, "r");
    bool history_file_truncated = false;
    if (fp) {
        char line[HIST_MAX_CMD_LEN];
        while (fgets(line, sizeof(line), fp)) {
            char *trimmed = trim_whitespace(line);
            if (*trimmed == '\0') continue;
            if (g_history.shm->total_entries < HISTORY_MAX_ENTRIES) {
                strncpy(g_history.shm->entries[g_history.shm->total_entries], trimmed, HIST_MAX_CMD_LEN - 1);
                g_history.shm->total_entries++;
            } else {
                /* Shift elements if max capacity reached */
                memmove(&g_history.shm->entries[0], &g_history.shm->entries[1], sizeof(g_history.shm->entries[0]) * (HISTORY_MAX_ENTRIES - 1));
                strncpy(g_history.shm->entries[HISTORY_MAX_ENTRIES - 1], trimmed, HIST_MAX_CMD_LEN - 1);
                history_file_truncated = true;
            }
        }
        fclose(fp);
    }
    if (history_file_truncated) rewrite_history_file();
}

/* Add a nonempty command to shared memory and append it to the history file. */
void history_add(const char *cmd) {
    if (!cmd) return;
    char temp[HIST_MAX_CMD_LEN];
    strncpy(temp, cmd, sizeof(temp) - 1);
    temp[sizeof(temp) - 1] = '\0';
    char *clean = trim_whitespace(temp);
    if (*clean == '\0') return;

    hist_lock();

    /* Do not duplicate immediate previous command */
    if (g_history.shm->total_entries > 0) {
        int last_idx = g_history.shm->total_entries - 1;
        if (strcmp(g_history.shm->entries[last_idx], clean) == 0) {
            hist_unlock();
            return;
        }
    }

    bool at_capacity = g_history.shm->total_entries >= HISTORY_MAX_ENTRIES;
    if (!at_capacity) {
        strncpy(g_history.shm->entries[g_history.shm->total_entries], clean, HIST_MAX_CMD_LEN - 1);
        g_history.shm->total_entries++;
    } else {
        memmove(&g_history.shm->entries[0], &g_history.shm->entries[1], sizeof(g_history.shm->entries[0]) * (HISTORY_MAX_ENTRIES - 1));
        strncpy(g_history.shm->entries[HISTORY_MAX_ENTRIES - 1], clean, HIST_MAX_CMD_LEN - 1);
    }

    if (at_capacity) {
        rewrite_history_file();
    } else {
        /* Append until the in-memory history is full, then rewrite its retained window. */
        FILE *fp = fopen(g_history.hist_file, "a");
        if (fp) {
            fprintf(fp, "%s\n", clean);
            fclose(fp);
        }
    }

    hist_unlock();
}

/* Return the number of commands currently stored. */
int history_count(void) {
    hist_lock();
    int count = g_history.shm ? g_history.shm->total_entries : 0;
    hist_unlock();
    return count;
}

/* Copy one command while locked so concurrent history updates cannot invalidate the read. */
bool history_get(int index, char *output, size_t output_len) {
    if (!output || output_len == 0 || !g_history.shm) return false;
    output[0] = '\0';

    hist_lock();
    bool found = index >= 0 && index < g_history.shm->total_entries;
    if (found) {
        strncpy(output, g_history.shm->entries[index], output_len - 1);
        output[output_len - 1] = '\0';
    }
    hist_unlock();
    return found;
}

/* Format the newest commands as a numbered history listing. */
void history_get_display_list(char *output, size_t max_len, int limit) {
    if (!output || max_len == 0) return;
    output[0] = '\0';

    hist_lock();
    int total = g_history.shm->total_entries;
    int start = (total > limit) ? (total - limit) : 0;
    size_t written = 0;

    for (int i = start; i < total; i++) {
        char buf[HIST_MAX_CMD_LEN + 32];
        int len = snprintf(buf, sizeof(buf), " %5d  %s\n", i + 1, g_history.shm->entries[i]);
        if (written + len < max_len) {
            strcat(output, buf);
            written += len;
        } else {
            break;
        }
    }
    hist_unlock();
}

/* Return the length of the longest contiguous substring shared by two strings. */
static int longest_common_substring(const char *s1, const char *s2) {
    if (!s1 || !s2) return 0;
    int len1 = strlen(s1);
    int len2 = strlen(s2);
    if (len1 == 0 || len2 == 0) return 0;

    int max_lcs = 0;
    /* Since search terms and commands are typically short strings,
       sliding window check is very fast and uses minimal memory */
    for (int l = len1; l >= 1; l--) {
        for (int i = 0; i <= len1 - l; i++) {
            char sub[HIST_MAX_CMD_LEN];
            memcpy(sub, s1 + i, l);
            sub[l] = '\0';
            if (strstr(s2, sub) != NULL) {
                return l;
            }
        }
    }
    return max_lcs;
}

/* Search newest-first for an exact command, then for strongest substring matches. */
int history_search(const char *term, char results[][HIST_MAX_CMD_LEN], int max_results) {
    if (!term || !results || max_results <= 0) return 0;

    hist_lock();
    int total = g_history.shm->total_entries;

    /* 1. Check for exact match (most recent first) */
    for (int i = total - 1; i >= 0; i--) {
        if (strcmp(g_history.shm->entries[i], term) == 0) {
            strncpy(results[0], g_history.shm->entries[i], HIST_MAX_CMD_LEN - 1);
            results[0][HIST_MAX_CMD_LEN - 1] = '\0';
            hist_unlock();
            return 1;
        }
    }

    /* 2. Find maximum LCS length across all commands */
    int max_lcs = 0;
    for (int i = total - 1; i >= 0; i--) {
        int lcs = longest_common_substring(term, g_history.shm->entries[i]);
        if (lcs > max_lcs) {
            max_lcs = lcs;
        }
    }

    /* Only accept match if longer than 2 characters */
    if (max_lcs <= 2) {
        hist_unlock();
        return 0;
    }

    /* Collect all commands sharing this maximum LCS length (most recent first) */
    int count = 0;
    for (int i = total - 1; i >= 0 && count < max_results; i--) {
        int lcs = longest_common_substring(term, g_history.shm->entries[i]);
        if (lcs == max_lcs) {
            /* Avoid duplicate consecutive results in list */
            bool already_added = false;
            for (int k = 0; k < count; k++) {
                if (strcmp(results[k], g_history.shm->entries[i]) == 0) {
                    already_added = true;
                    break;
                }
            }
            if (!already_added) {
                strncpy(results[count], g_history.shm->entries[i], HIST_MAX_CMD_LEN - 1);
                results[count][HIST_MAX_CMD_LEN - 1] = '\0';
                count++;
            }
        }
    }

    hist_unlock();
    return count;
}

/* Persisted history is already appended; release shared memory and locks. */
void history_cleanup(void) {
    if (g_history.sem && g_history.sem != SEM_FAILED) {
        sem_close(g_history.sem);
        if (g_history.is_shm_owner) {
            sem_unlink(g_history.sem_name);
        }
    }
    pthread_mutex_destroy(&g_history.local_mutex);
    if (g_history.shm && g_history.shm != MAP_FAILED) {
        munmap(g_history.shm, sizeof(SharedHistory));
    }
}
