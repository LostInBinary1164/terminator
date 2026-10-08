#ifndef SHELL_H
#define SHELL_H

#include "common.h"

struct Tab;

bool shell_is_line_incomplete(const char *line);
void shell_expand_substitutions_and_vars(const char *input, char *output, size_t max_len, const char *cwd, int last_status);
int shell_execute_line(const char *line, int out_fd, int in_fd, struct Tab *tab);
bool shell_is_builtin(const char *cmd);
int shell_execute_builtin(int argc, char **argv, int out_fd, struct Tab *tab);

#endif /* SHELL_H */
