#ifndef MULTIWATCH_H
#define MULTIWATCH_H

#include "common.h"

#define MAX_MULTIWATCH_CMDS 32

bool multiwatch_parse_syntax(const char *input, char commands[MAX_MULTIWATCH_CMDS][512], int *count);
void multiwatch_execute(char commands[MAX_MULTIWATCH_CMDS][512], int count, int out_fd, volatile sig_atomic_t *cancel_flag, const char *cwd);

#endif /* MULTIWATCH_H */
