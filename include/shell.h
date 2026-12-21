#ifndef SHELL_H
#define SHELL_H

#include "common.h"
#include "script.h"

struct Tab;

void shell_reset_child_signals(void);
void shell_normalize_script(char *line);
void shell_unquote_word(char *word);
bool shell_validate_operators(const char *line);
bool shell_has_open_syntax(const char *line);
bool shell_is_line_incomplete(const char *line);
void shell_expand_line(const char *input, char *output, size_t capacity, const char *cwd,
                       int out_fd, struct Tab *tab, ScriptContext *ctx);
int shell_execute_line(const char *line, int out_fd, int in_fd, struct Tab *tab);
bool shell_is_builtin(const char *cmd);
int shell_execute_builtin(int argc, char **argv, int out_fd, struct Tab *tab);

#endif /* SHELL_H */
