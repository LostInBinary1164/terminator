#ifndef MULTIWATCH_H
#define MULTIWATCH_H

#include "common.h"

#define MAX_MULTIWATCH_CMDS 32

bool multiwatch_parse_syntax(const char *input, char commands[MAX_MULTIWATCH_CMDS][512], int *count);
int multiwatch_execute(char commands[MAX_MULTIWATCH_CMDS][512], int count, int out_fd, atomic_bool *cancel_flag, const char *cwd);

#endif /* MULTIWATCH_H */
