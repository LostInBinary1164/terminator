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
Job *job_add(JobList *jl, pid_t pgid, const char *cmd, pid_t *pids, size_t count) {
    if (!jl) return NULL;
    Job *job = (Job *)malloc(sizeof(Job));
    if (!job) return NULL;

    job->id = 0;
    job->pgid = pgid;
    strncpy(job->command, cmd ? cmd : "", sizeof(job->command) - 1);
    job->command[sizeof(job->command) - 1] = '\0';
    job->members = calloc(count, sizeof(*job->members));
    if (!job->members) {
        free(job);
        return NULL;
    }
    job->pids = pids;
    job->count = count;
    job->status = 0;
    job->state = JOB_RUNNING;
    job->next = jl->head;
    jl->head = job;

    return job;
}

void job_register(JobList *jl, Job *job) {
    if (!job->id) job->id = jl->next_id++;
    if (jl->current_id != job->id) {
        jl->previous_id = jl->current_id;
        jl->current_id = job->id;
    }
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
            free(to_del->members);
            free(to_del->pids);
            free(to_del);
            return;
        }
        curr = &(*curr)->next;
    }
}

/* A pipeline remains live until all of its members have exited. */
static void job_update(Job *job, pid_t pid, int status) {
    bool running = false, stopped = false;
    for (size_t i = 0; i < job->count; i++) {
        if (job->pids[i] == pid) {
            if (WIFSTOPPED(status)) {
                job->members[i] = JOB_STOPPED;
            } else if (WIFCONTINUED(status)) {
                job->members[i] = JOB_RUNNING;
            } else {
                job->members[i] = JOB_DONE;
                if (i + 1 == job->count) {
                    job->status = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
                }
            }
        }
        running |= job->members[i] == JOB_RUNNING;
        stopped |= job->members[i] == JOB_STOPPED;
    }
    job->state = running ? JOB_RUNNING : stopped ? JOB_STOPPED : JOB_DONE;
}

void job_resume(Job *job) {
    if (kill(-job->pgid, SIGCONT) < 0) return;
    for (size_t i = 0; i < job->count; i++) {
        if (job->members[i] == JOB_STOPPED) job->members[i] = JOB_RUNNING;
    }
    job->state = JOB_RUNNING;
}

int job_wait(Job *job) {
    while (job->state == JOB_RUNNING) {
        int status;
        pid_t pid = waitpid(-job->pgid, &status, WUNTRACED | WCONTINUED);
        if (pid > 0) job_update(job, pid, status);
        else if (errno != EINTR) {
            job->state = JOB_DONE;
            break;
        }
    }
    return job->state == JOB_STOPPED ? 128 + SIGTSTP : job->status;
}

void job_check_status(JobList *jl, char *notify_buf, size_t max_len) {
    if (!jl) return;
    if (notify_buf && max_len) notify_buf[0] = '\0';
    Job *job = jl->head;
    while (job) {
        Job *next = job->next;
        while (job->state != JOB_DONE) {
            int status;
            pid_t pid = waitpid(-job->pgid, &status, WNOHANG | WUNTRACED | WCONTINUED);
            if (pid > 0) job_update(job, pid, status);
            else if (pid == 0) break;
            else if (errno != EINTR) {
                job->state = JOB_DONE;
                break;
            }
        }
        if (job->state == JOB_DONE) job_remove(jl, job->id);
        job = next;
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
        free(curr->members);
        free(curr->pids);
        free(curr);
        curr = next;
    }
    jl->head = NULL;
}


void job_terminate_all(JobList *jl) {
    for (Job *job = jl->head; job; job = job->next) kill(-job->pgid, SIGKILL);
    for (Job *job = jl->head; job; job = job->next) {
        for (size_t i = 0; i < job->count; i++) {
            if (job->members[i] == JOB_DONE) continue;
            while (waitpid(job->pids[i], NULL, 0) < 0 && errno == EINTR) {}
        }
    }
    job_free_all(jl);
}
