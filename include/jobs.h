#ifndef JOBS_H
#define JOBS_H

#include "common.h"

typedef enum {
    JOB_RUNNING,
    JOB_STOPPED,
    JOB_DONE
} JobState;

typedef struct Job {
    int id;
    pid_t pgid;
    char command[512];
    JobState state;
    struct Job *next;
} Job;

typedef struct JobList {
    Job *head;
    int next_id;
    int current_id;
    int previous_id;
} JobList;

void job_list_init(JobList *jl);
Job *job_add(JobList *jl, pid_t pgid, const char *cmd, JobState state);
Job *job_find(JobList *jl, int id);
Job *job_find_by_pgid(JobList *jl, pid_t pgid);
Job *job_get_current(JobList *jl);
void job_remove(JobList *jl, int id);
void job_check_status(JobList *jl, char *notify_buf, size_t max_len);
void job_format_list(JobList *jl, char *output, size_t max_len);
void job_free_all(JobList *jl);

#endif /* JOBS_H */
