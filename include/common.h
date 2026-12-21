#ifndef COMMON_H
#define COMMON_H

#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/select.h>
#include <sys/mman.h>

#ifndef MAP_ANONYMOUS
#ifdef MAP_ANON
#define MAP_ANONYMOUS MAP_ANON
#else
#define MAP_ANONYMOUS 0x1000
#endif
#endif
#include <signal.h>
#include <errno.h>
#include <ctype.h>
#include <limits.h>
#include <time.h>
#include <pthread.h>
#include <semaphore.h>
#include <dirent.h>
#include <glob.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define MAX_TABS 16
#define MAX_LINE_LEN 4096
#define MAX_CMD_LEN 8192
#define MAX_BUFFER_LINES 4000
#define HISTORY_MAX_ENTRIES 10000
#define HISTORY_DISPLAY_COUNT 1000
#define MAX_ARGS 256
#define MAX_JOBS 128
#define MAX_VARS 512

typedef enum {
    EXEC_MODE_THREAD = 0,
    EXEC_MODE_PROCESS = 1
} ExecMode;

/* Trim leading/trailing whitespace in place and return the first nonspace character. */
static inline char *trim_whitespace(char *str) {
    if (!str) return NULL;
    while (isspace((unsigned char)*str)) str++;
    if (*str == 0) return str;
    char *end = str + strlen(str) - 1;
    while (end > str && isspace((unsigned char)*end)) end--;
    end[1] = '\0';
    return str;
}

#endif /* COMMON_H */
