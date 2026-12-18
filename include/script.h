#ifndef SCRIPT_H
#define SCRIPT_H

#include "common.h"

struct Tab;

typedef struct {
    char name[128];
    char value[1024];
} ScriptVar;

typedef struct {
    ScriptVar vars[MAX_VARS];
    int var_count;
    int last_exit_status;
    char *args[64];
    int arg_count;
    char script_path[PATH_MAX];
} ScriptContext;

void script_ctx_init(ScriptContext *ctx, const char *script_path, int argc, char **argv, int last_status);
void script_ctx_free(ScriptContext *ctx);
void script_set_var(ScriptContext *ctx, const char *name, const char *val);
const char *script_get_var(ScriptContext *ctx, const char *name);
void script_expand_line(ScriptContext *ctx, const char *input, char *output, size_t max_len);
int script_evaluate_test(ScriptContext *ctx, const char *expr, const char *cwd);
bool script_check_syntax(const char *content, char *err_buf, size_t err_len);
int script_execute_file(const char *filepath, int argc, char **argv, int out_fd, const char *cwd, ScriptContext *opt_ctx, struct Tab *tab);

#endif /* SCRIPT_H */
