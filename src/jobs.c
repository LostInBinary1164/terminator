#include "jobs.h"

/* Set up an empty per-tab job list and its job-number counters. */
void job_list_init(JobList *jl) {
    if (!jl) return;
    jl->head = NULL;
    jl->next_id = 1;
    jl->current_id = -1;
    jl->previous_id = -1;
}

/* Add a process group to the job list and mark it current. */
Job *job_add(JobList *jl, pid_t pgid, const char *cmd, JobState state) {
    if (!jl) return NULL;
    Job *job = (Job *)malloc(sizeof(Job));
    if (!job) return NULL;

    job->id = jl->next_id++;
    job->pgid = pgid;
    strncpy(job->command, cmd ? cmd : "", sizeof(job->command) - 1);
    job->command[sizeof(job->command) - 1] = '\0';
    job->state = state;
    job->next = jl->head;
    jl->head = job;

    jl->previous_id = jl->current_id;
    jl->current_id = job->id;
    return job;
}

/* Find a job by its shell-visible job number. */
Job *job_find(JobList *jl, int id) {
    if (!jl) return NULL;
    Job *curr = jl->head;
    while (curr) {
        if (curr->id == id) return curr;
        curr = curr->next;
    }
    return NULL;
}

/* Find a job by the process-group ID used for signals and waits. */
Job *job_find_by_pgid(JobList *jl, pid_t pgid) {
    if (!jl) return NULL;
    Job *curr = jl->head;
    while (curr) {
        if (curr->pgid == pgid) return curr;
        curr = curr->next;
    }
    return NULL;
}

/* Return the current job, falling back to the list head if needed. */
Job *job_get_current(JobList *jl) {
    if (!jl) return NULL;
    if (jl->current_id > 0) {
        Job *j = job_find(jl, jl->current_id);
        if (j) return j;
    }
    return jl->head;
}

/* Remove one job and update the current/previous job references. */
void job_remove(JobList *jl, int id) {
    if (!jl) return;
    Job **curr = &jl->head;
    while (*curr) {
        if ((*curr)->id == id) {
            Job *to_del = *curr;
            *curr = to_del->next;
            if (jl->current_id == id) {
                jl->current_id = jl->previous_id;
                jl->previous_id = -1;
            } else if (jl->previous_id == id) {
                jl->previous_id = -1;
            }
            free(to_del);
            return;
        }
        curr = &(*curr)->next;
    }
}

/* Poll child groups, update job states, collect notifications, and remove finished jobs. */
void job_check_status(JobList *jl, char *notify_buf, size_t max_len) {
    if (!jl) return;
    if (notify_buf) notify_buf[0] = '\0';

    Job *curr = jl->head;
    while (curr) {
        int status = 0;
        pid_t res = waitpid(-curr->pgid, &status, WNOHANG | WUNTRACED | WCONTINUED);
        if (res > 0) {
            if (WIFEXITED(status) || WIFSIGNALED(status)) {
                curr->state = JOB_DONE;
                if (notify_buf && strlen(notify_buf) + 128 < max_len) {
                    char msg[128];
                    snprintf(msg, sizeof(msg), "[%d] Done %s\n", curr->id, curr->command);
                    strcat(notify_buf, msg);
                }
            } else if (WIFSTOPPED(status)) {
                curr->state = JOB_STOPPED;
                if (notify_buf && strlen(notify_buf) + 128 < max_len) {
                    char msg[128];
                    snprintf(msg, sizeof(msg), "[%d]+ Stopped %s\n", curr->id, curr->command);
                    strcat(notify_buf, msg);
                }
            } else if (WIFCONTINUED(status)) {
                curr->state = JOB_RUNNING;
            }
        } else if (res < 0 && errno == ECHILD) {
            /* Child process no longer exists */
            curr->state = JOB_DONE;
        }
        curr = curr->next;
    }

    /* Remove completed jobs */
    Job **indirect = &jl->head;
    while (*indirect) {
        if ((*indirect)->state == JOB_DONE) {
            Job *to_free = *indirect;
            *indirect = to_free->next;
            if (jl->current_id == to_free->id) {
                jl->current_id = jl->previous_id;
                jl->previous_id = -1;
            }
            free(to_free);
        } else {
            indirect = &(*indirect)->next;
        }
    }
}

/* Format the job list for display by the `jobs` built-in. */
void job_format_list(JobList *jl, char *output, size_t max_len) {
    if (!jl || !output || max_len == 0) return;
    output[0] = '\0';

    Job *curr = jl->head;
    while (curr) {
        char mark = ' ';
        if (curr->id == jl->current_id) {
            mark = '+';
        } else if (curr->id == jl->previous_id) {
            mark = '-';
        }

        const char *state_str = "Running";
        if (curr->state == JOB_STOPPED) state_str = "Stopped";

        char line[256];
        snprintf(line, sizeof(line), "[%d]%c %s %s\n", curr->id, mark, state_str, curr->command);
        if (strlen(output) + strlen(line) < max_len) {
            strcat(output, line);
        }
        curr = curr->next;
    }
}

/* Free every job record when a tab is destroyed. */
void job_free_all(JobList *jl) {
    if (!jl) return;
    Job *curr = jl->head;
    while (curr) {
        Job *next = curr->next;
        free(curr);
        curr = next;
    }
    jl->head = NULL;
}
