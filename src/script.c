#include "script.h"
#include "shell.h"
#include "tab.h"

/* Initialize script variables, arguments, status, and script path. */
void script_ctx_init(ScriptContext *ctx, const char *script_path, int argc, char **argv, int last_status) {
    if (!ctx) return;
    memset(ctx, 0, sizeof(ScriptContext));
    ctx->last_exit_status = last_status;

    if (script_path) {
        strncpy(ctx->script_path, script_path, sizeof(ctx->script_path) - 1);
    }

    ctx->arg_count = argc < 64 ? argc : 64;
    for (int i = 0; i < argc && i < 64; i++) {
        if (argv && argv[i]) {
            ctx->args[i] = strdup(argv[i]);
        }
    }
}

/* Release copied script arguments and reset the argument count. */
void script_ctx_free(ScriptContext *ctx) {
    if (!ctx) return;
    for (int i = 0; i < ctx->arg_count && i < 64; i++) {
        if (ctx->args[i]) {
            free(ctx->args[i]);
            ctx->args[i] = NULL;
        }
    }
    ctx->arg_count = 0;
}

/* Store a script variable, replacing its value if it already exists. */
void script_set_var(ScriptContext *ctx, const char *name, const char *val) {
    if (!ctx || !name) return;
    for (int i = 0; i < ctx->var_count; i++) {
        if (strcmp(ctx->vars[i].name, name) == 0) {
            strncpy(ctx->vars[i].value, val ? val : "", sizeof(ctx->vars[i].value) - 1);
            ctx->vars[i].value[sizeof(ctx->vars[i].value) - 1] = '\0';
            return;
        }
    }
    if (ctx->var_count < MAX_VARS) {
        strncpy(ctx->vars[ctx->var_count].name, name, sizeof(ctx->vars[0].name) - 1);
        ctx->vars[ctx->var_count].name[sizeof(ctx->vars[0].name) - 1] = '\0';
        strncpy(ctx->vars[ctx->var_count].value, val ? val : "", sizeof(ctx->vars[0].value) - 1);
        ctx->vars[ctx->var_count].value[sizeof(ctx->vars[0].value) - 1] = '\0';
        ctx->var_count++;
    }
}

/* Look up a script variable, falling back to the process environment. */
const char *script_get_var(ScriptContext *ctx, const char *name) {
    if (!name) return NULL;
    if (ctx) {
        for (int i = 0; i < ctx->var_count; i++) {
            if (strcmp(ctx->vars[i].name, name) == 0) {
                return ctx->vars[i].value;
            }
        }
    }
    return getenv(name);
}

/* Expand supported variables in one script line while respecting single quotes. */
void script_expand_line(ScriptContext *ctx, const char *input, char *output, size_t max_len) {
    if (!input || !output || max_len == 0) return;
    output[0] = '\0';

    size_t in_len = strlen(input);
    size_t out_idx = 0;
    bool in_single_quote = false;

    for (size_t i = 0; i < in_len && out_idx < max_len - 1; i++) {
        if (input[i] == '\'' && !in_single_quote) {
            in_single_quote = true;
            output[out_idx++] = input[i];
            continue;
        } else if (input[i] == '\'' && in_single_quote) {
            in_single_quote = false;
            output[out_idx++] = input[i];
            continue;
        }

        if (input[i] == '$' && !in_single_quote) {
            i++;
            if (i >= in_len) {
                output[out_idx++] = '$';
                break;
            }

            char var_name[128];
            int vlen = 0;

            if (input[i] == '{') {
                i++;
                while (i < in_len && input[i] != '}' && vlen < (int)sizeof(var_name) - 1) {
                    var_name[vlen++] = input[i++];
                }
                var_name[vlen] = '\0';
            } else if (input[i] == '?') {
                char sbuf[32];
                snprintf(sbuf, sizeof(sbuf), "%d", ctx ? ctx->last_exit_status : 0);
                size_t slen = strlen(sbuf);
                if (out_idx + slen < max_len - 1) {
                    memcpy(output + out_idx, sbuf, slen);
                    out_idx += slen;
                }
                continue;
            } else if (input[i] == '#') {
                char sbuf[32];
                snprintf(sbuf, sizeof(sbuf), "%d", ctx ? ctx->arg_count : 0);
                size_t slen = strlen(sbuf);
                if (out_idx + slen < max_len - 1) {
                    memcpy(output + out_idx, sbuf, slen);
                    out_idx += slen;
                }
                continue;
            } else if (input[i] == '0') {
                const char *val = ctx && ctx->script_path[0] ? ctx->script_path : "terminator";
                size_t vlen2 = strlen(val);
                if (out_idx + vlen2 < max_len - 1) {
                    memcpy(output + out_idx, val, vlen2);
                    out_idx += vlen2;
                }
                continue;
            } else if (isdigit((unsigned char)input[i])) {
                int arg_num = input[i] - '0';
                const char *val = "";
                if (ctx && arg_num > 0 && arg_num <= ctx->arg_count && ctx->args[arg_num - 1]) {
                    val = ctx->args[arg_num - 1];
                }
                size_t vlen2 = strlen(val);
                if (out_idx + vlen2 < max_len - 1) {
                    memcpy(output + out_idx, val, vlen2);
                    out_idx += vlen2;
                }
                continue;
            } else {
                while (i < in_len && (isalnum((unsigned char)input[i]) || input[i] == '_') && vlen < (int)sizeof(var_name) - 1) {
                    var_name[vlen++] = input[i++];
                }
                var_name[vlen] = '\0';
                i--;
            }

            const char *val = script_get_var(ctx, var_name);
            if (val) {
                size_t vlen2 = strlen(val);
                if (out_idx + vlen2 < max_len - 1) {
                    memcpy(output + out_idx, val, vlen2);
                    out_idx += vlen2;
                }
            }
        } else {
            output[out_idx++] = input[i];
        }
    }
    output[out_idx] = '\0';
}

/* Remove one matching pair of outer quotes from a variable value. */
static void unquote(char *str) {
    if (!str) return;
    int len = strlen(str);
    if (len >= 2 && ((str[0] == '"' && str[len - 1] == '"') || (str[0] == '\'' && str[len - 1] == '\''))) {
        memmove(str, str + 1, len - 2);
        str[len - 2] = '\0';
    }
}

/* Evaluate a supported [ ... ] string, integer, or file test. */
int script_evaluate_test(ScriptContext *ctx, const char *expr, const char *cwd) {
    if (!expr) return 1;

    char expanded[MAX_LINE_LEN];
    script_expand_line(ctx, expr, expanded, sizeof(expanded));

    char *clean = trim_whitespace(expanded);
    if (*clean == '[') clean++;
    clean = trim_whitespace(clean);
    int len = strlen(clean);
    if (len > 0 && clean[len - 1] == ']') {
        clean[len - 1] = '\0';
        clean = trim_whitespace(clean);
    }

    char *tokens[32];
    int token_count = 0;
    char *p = clean;
    while (*p && token_count < 32) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;

        if (*p == '"' || *p == '\'') {
            char quote = *p++;
            char *start = p;
            while (*p && *p != quote) p++;
            if (*p == quote) {
                *p++ = '\0';
            }
            tokens[token_count++] = start;
        } else {
            char *start = p;
            while (*p && !isspace((unsigned char)*p)) p++;
            if (*p) *p++ = '\0';
            tokens[token_count++] = start;
        }
    }

    for (int i = 0; i < token_count; i++) {
        unquote(tokens[i]);
    }

    if (token_count == 0) return 1;

    /* Unary tests */
    if (token_count == 2) {
        const char *op = tokens[0];
        const char *arg = tokens[1];

        char path[PATH_MAX];
        if (arg[0] == '/') {
            strncpy(path, arg, sizeof(path) - 1);
        } else {
            snprintf(path, sizeof(path), "%s/%s", cwd ? cwd : ".", arg);
        }
        path[sizeof(path) - 1] = '\0';

        struct stat st;
        if (strcmp(op, "-f") == 0) {
            return (stat(path, &st) == 0 && S_ISREG(st.st_mode)) ? 0 : 1;
        } else if (strcmp(op, "-d") == 0) {
            return (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) ? 0 : 1;
        } else if (strcmp(op, "-e") == 0) {
            return (stat(path, &st) == 0) ? 0 : 1;
        } else if (strcmp(op, "-s") == 0) {
            return (stat(path, &st) == 0 && st.st_size > 0) ? 0 : 1;
        } else if (strcmp(op, "-z") == 0) {
            return (strlen(arg) == 0) ? 0 : 1;
        } else if (strcmp(op, "-n") == 0) {
            return (strlen(arg) > 0) ? 0 : 1;
        }
    }

    /* Binary tests */
    if (token_count == 3) {
        const char *left = tokens[0];
        const char *op = tokens[1];
        const char *right = tokens[2];

        if (strcmp(op, "=") == 0 || strcmp(op, "==") == 0) {
            return (strcmp(left, right) == 0) ? 0 : 1;
        } else if (strcmp(op, "!=") == 0) {
            return (strcmp(left, right) != 0) ? 0 : 1;
        }

        long n1 = atol(left);
        long n2 = atol(right);
        if (strcmp(op, "-eq") == 0) return (n1 == n2) ? 0 : 1;
        if (strcmp(op, "-ne") == 0) return (n1 != n2) ? 0 : 1;
        if (strcmp(op, "-lt") == 0) return (n1 < n2) ? 0 : 1;
        if (strcmp(op, "-le") == 0) return (n1 <= n2) ? 0 : 1;
        if (strcmp(op, "-gt") == 0) return (n1 > n2) ? 0 : 1;
        if (strcmp(op, "-ge") == 0) return (n1 >= n2) ? 0 : 1;
    }

    return 1;
}

/* Detect lexical continuations without consuming separate if/then/fi script lines. */
/* Check script conditional structure and bracket pairs before execution. */
bool script_check_syntax(const char *content, char *err_buf, size_t err_len) {
    if (!content) return false;
    struct { bool needs_then, seen_else; } blocks[32];
    size_t depth = 0;
    char *copy = strdup(content);
    if (!copy) return false;
    char *rest = copy;
    char *line;
    int line_num = 0;
    const char *error = NULL;
    while ((line = strsep(&rest, "\n"))) {
        line_num++;
        char *trimmed = trim_whitespace(line);
        if (!*trimmed || *trimmed == '#') continue;

        if (!strncmp(trimmed, "if ", 3) || !strncmp(trimmed, "elif ", 5)) {
            bool first = trimmed[0] == 'i';
            if (first && depth < 32) {
                blocks[depth].seen_else = false;
                blocks[depth].needs_then = false;
                depth++;
            } else if (first || !depth || blocks[depth - 1].seen_else || blocks[depth - 1].needs_then) {
                error = "unexpected conditional or too many nested blocks";
                break;
            }
            char *test = trim_whitespace(trimmed + (first ? 3 : 5));
            if (*test != '[' || !strrchr(test, ']')) {
                error = "expected a bracket test";
                break;
            }
            char *suffix = trim_whitespace(strrchr(test, ']') + 1);
            if (!strcmp(suffix, "; then") || !strcmp(suffix, ";then")) {
                blocks[depth - 1].needs_then = false;
            } else if (!*suffix) {
                blocks[depth - 1].needs_then = true;
            } else {
                error = "expected 'then' after test";
                break;
            }
        } else if (!strcmp(trimmed, "then")) {
            if (!depth || !blocks[depth - 1].needs_then) {
                error = "unexpected 'then'";
                break;
            }
            blocks[depth - 1].needs_then = false;
        } else if (depth && blocks[depth - 1].needs_then) {
            error = "expected 'then'";
            break;
        } else if (!strcmp(trimmed, "else")) {
            if (!depth || blocks[depth - 1].seen_else) {
                error = "unexpected 'else'";
                break;
            }
            blocks[depth - 1].seen_else = true;
        } else if (!strcmp(trimmed, "fi")) {
            if (!depth) {
                error = "unexpected 'fi'";
                break;
            }
            depth--;
        } else {
            char logical[MAX_CMD_LEN];
            size_t used = strlen(trimmed);
            if (used >= sizeof(logical)) {
                error = "command is too long";
                break;
            }
            memcpy(logical, trimmed, used + 1);
            while (shell_has_open_syntax(logical)) {
                char *next = strsep(&rest, "\n");
                if (!next) {
                    error = "unfinished command";
                    break;
                }
                size_t len = strlen(next);
                if (used + len + 2 > sizeof(logical)) {
                    error = "command is too long";
                    break;
                }
                logical[used++] = '\n';
                memcpy(logical + used, next, len + 1);
                used += len;
                line_num++;
            }
            if (error) break;
            if (!shell_validate_operators(logical)) {
                error = "incomplete pipeline or redirection";
                break;
            }
        }
    }
    free(copy);
    if (!error && depth) error = "unexpected end of file: missing 'fi'";
    if (error) {
        if (err_buf) snprintf(err_buf, err_len, "line %d: %s", line_num, error);
        return false;
    }

    return true;
}

typedef struct {
    bool branch_taken;
    bool active;
} IfBlockState;

/* Validate a script, interpret supported statements, and send command output to out_fd. */
int script_execute_file(const char *filepath, int argc, char **argv, int out_fd, const char *cwd, ScriptContext *opt_ctx, struct Tab *tab) {
    if (!filepath) return 1;
    if (tab && tab->script_depth >= 32) {
        dprintf(out_fd, "terminator: too many nested scripts\n");
        return 1;
    }
    struct stat file_info;
    if (stat(filepath, &file_info) < 0 || !S_ISREG(file_info.st_mode)) {
        dprintf(out_fd, "terminator: %s: expected a regular script file\n", filepath);
        return 1;
    }

    FILE *fp = fopen(filepath, "r");
    if (!fp) {
        char err[512];
        snprintf(err, sizeof(err), "terminator: %s: No such file or directory\n", filepath);
        write(out_fd, err, strlen(err));
        return 1;
    }

    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return 1;
    }
    long fsize = ftell(fp);
    if (fsize < 0 || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return 1;
    }
    char *content = malloc((size_t)fsize + 1);
    if (!content) {
        fclose(fp);
        return 1;
    }
    size_t read_bytes = fread(content, 1, (size_t)fsize, fp);
    bool read_error = ferror(fp) || memchr(content, '\0', read_bytes);
    fclose(fp);
    if (read_error) {
        dprintf(out_fd, "terminator: %s: invalid script file\n", filepath);
        free(content);
        return 2;
    }
    content[read_bytes] = '\0';
    shell_normalize_script(content);

    char err_buf[256];
    if (!script_check_syntax(content, err_buf, sizeof(err_buf))) {
        char full_err[512];
        snprintf(full_err, sizeof(full_err), "terminator: %s: syntax error: %s\n", filepath, err_buf);
        write(out_fd, full_err, strlen(full_err));
        free(content);
        return 2;
    }

    ScriptContext *local_ctx = NULL;
    ScriptContext *ctx = opt_ctx;
    char *saved_args[64] = {0};
    int saved_arg_count = 0;
    char saved_script_path[PATH_MAX] = {0};
    if (!ctx) {
        local_ctx = (ScriptContext *)malloc(sizeof(*local_ctx));
        if (!local_ctx) {
            free(content);
            return 1;
        }
        script_ctx_init(local_ctx, filepath, argc, argv, 0);
        ctx = local_ctx;
    } else {
        /* Temporarily install this script's positional parameters, preserving sourced variables. */
        saved_arg_count = ctx->arg_count;
        if (saved_arg_count > 64) saved_arg_count = 64;
        for (int i = 0; i < saved_arg_count; i++) saved_args[i] = ctx->args[i];
        strncpy(saved_script_path, ctx->script_path, sizeof(saved_script_path) - 1);
        memset(ctx->args, 0, sizeof(ctx->args));
        ctx->arg_count = argc < 64 ? argc : 64;
        for (int i = 0; i < ctx->arg_count; i++) ctx->args[i] = argv && argv[i] ? strdup(argv[i]) : NULL;
        strncpy(ctx->script_path, filepath, sizeof(ctx->script_path) - 1);
    }

    ScriptContext *saved_context = tab ? tab->active_script : NULL;
    char saved_cwd[PATH_MAX];
    if (tab) {
        tab->active_script = ctx;
        tab->script_depth++;
        ctx->last_exit_status = tab->last_exit_status;
        if (local_ctx) memcpy(saved_cwd, tab->cwd, sizeof(saved_cwd));
    }
    IfBlockState if_stack[32];
    int if_top = -1;

    char *saveptr = content;
    char *line = strsep(&saveptr, "\n");
    int script_exit_code = 0;
    bool should_exit = false;

    while (line != NULL && !should_exit && !(tab && tab->control && tab->control->closing)) {
        char logical_line[MAX_CMD_LEN];
        size_t logical_len = strlen(line);
        if (logical_len >= sizeof(logical_line)) logical_len = sizeof(logical_line) - 1;
        memcpy(logical_line, line, logical_len);
        logical_line[logical_len] = '\0';

        /* Keep quoted or substituted text together as one logical script command. */
        while (shell_has_open_syntax(logical_line)) {
            char *continuation = strsep(&saveptr, "\n");
            if (!continuation) break;
            size_t continuation_len = strlen(continuation);
            if (logical_len + continuation_len + 2 >= sizeof(logical_line)) break;
            logical_line[logical_len++] = '\n';
            memcpy(logical_line + logical_len, continuation, continuation_len + 1);
            logical_len += continuation_len;
        }
        char *trimmed = trim_whitespace(logical_line);

        /* Skip comments and empty lines */
        if (*trimmed == '#' || *trimmed == '\0') {
            line = strsep(&saveptr, "\n");
            continue;
        }

        bool currently_active = true;
        for (int i = 0; i <= if_top; i++) {
            if (!if_stack[i].active) {
                currently_active = false;
                break;
            }
        }

        /* Check for IF statement */
        if (strncmp(trimmed, "if ", 3) == 0 || strncmp(trimmed, "if[", 3) == 0) {
            char *cond_start = trimmed + 2;
            char *then_pos = strstr(trimmed, "; then");
            if (!then_pos) then_pos = strstr(trimmed, ";then");

            char cond_part[512];
            if (then_pos) {
                int clen = then_pos - cond_start;
                if (clen >= (int)sizeof(cond_part)) clen = sizeof(cond_part) - 1;
                memcpy(cond_part, cond_start, clen);
                cond_part[clen] = '\0';
            } else {
                strncpy(cond_part, cond_start, sizeof(cond_part) - 1);
                cond_part[sizeof(cond_part) - 1] = '\0';
            }

            if_top++;
            if (currently_active) {
                int test_res = script_evaluate_test(ctx, cond_part, tab ? tab->cwd : cwd);
                if (test_res == 0) {
                    if_stack[if_top].branch_taken = true;
                    if_stack[if_top].active = true;
                } else {
                    if_stack[if_top].branch_taken = false;
                    if_stack[if_top].active = false;
                }
            } else {
                if_stack[if_top].branch_taken = true;
                if_stack[if_top].active = false;
            }

            line = strsep(&saveptr, "\n");
            continue;
        } else if (strncmp(trimmed, "elif ", 5) == 0) {
            char *cond_start = trimmed + 4;
            char *then_pos = strstr(trimmed, "; then");
            if (!then_pos) then_pos = strstr(trimmed, ";then");

            char cond_part[512];
            if (then_pos) {
                int clen = then_pos - cond_start;
                if (clen >= (int)sizeof(cond_part)) clen = sizeof(cond_part) - 1;
                memcpy(cond_part, cond_start, clen);
                cond_part[clen] = '\0';
            } else {
                strncpy(cond_part, cond_start, sizeof(cond_part) - 1);
                cond_part[sizeof(cond_part) - 1] = '\0';
            }

            bool parent_active = true;
            for (int i = 0; i < if_top; i++) {
                if (!if_stack[i].active) {
                    parent_active = false;
                    break;
                }
            }

            if (parent_active && !if_stack[if_top].branch_taken) {
                int test_res = script_evaluate_test(ctx, cond_part, tab ? tab->cwd : cwd);
                if (test_res == 0) {
                    if_stack[if_top].branch_taken = true;
                    if_stack[if_top].active = true;
                } else {
                    if_stack[if_top].active = false;
                }
            } else {
                if_stack[if_top].active = false;
            }

            line = strsep(&saveptr, "\n");
            continue;
        } else if (strcmp(trimmed, "else") == 0) {
            bool parent_active = true;
            for (int i = 0; i < if_top; i++) {
                if (!if_stack[i].active) {
                    parent_active = false;
                    break;
                }
            }

            if (parent_active && !if_stack[if_top].branch_taken) {
                if_stack[if_top].branch_taken = true;
                if_stack[if_top].active = true;
            } else {
                if_stack[if_top].active = false;
            }

            line = strsep(&saveptr, "\n");
            continue;
        } else if (strcmp(trimmed, "then") == 0) {
            line = strsep(&saveptr, "\n");
            continue;
        } else if (strcmp(trimmed, "fi") == 0) {
            if (if_top >= 0) {
                if_top--;
            }
            line = strsep(&saveptr, "\n");
            continue;
        }

        if (currently_active) {
            if (!strncmp(trimmed, "exit", 4) && (!trimmed[4] || isspace((unsigned char)trimmed[4]))) {
                char expanded[MAX_CMD_LEN];
                shell_expand_line(trimmed + 4, expanded, sizeof(expanded), cwd, out_fd, tab, ctx);
                char *arg = trim_whitespace(expanded);
                shell_unquote_word(arg);
                script_exit_code = (*arg ? strtol(arg, NULL, 10) : ctx->last_exit_status) & 255;
                break;
            }

            char *name_end = trimmed;
            if (isalpha((unsigned char)*name_end) || *name_end == '_') {
                while (isalnum((unsigned char)*name_end) || *name_end == '_') name_end++;
            }
            if (name_end > trimmed && *name_end == '=') {
                *name_end = '\0';
                char value[MAX_CMD_LEN];
                shell_expand_line(name_end + 1, value, sizeof(value), cwd, out_fd, tab, ctx);
                shell_unquote_word(value);
                script_set_var(ctx, trimmed, value);
                line = strsep(&saveptr, "\n");
                continue;
            }

            /* Execute line via shell */
            int res = shell_execute_line(trimmed, out_fd, tab ? tab->command_input_fd : -1, tab);
            if (tab) tab->last_exit_status = res;
            ctx->last_exit_status = res;
            script_exit_code = res;
        }

        line = strsep(&saveptr, "\n");
    }

    free(content);
    if (tab) {
        tab->active_script = saved_context;
        tab->script_depth--;
        if (local_ctx) memcpy(tab->cwd, saved_cwd, sizeof(saved_cwd));
    }
    if (local_ctx) {
        script_ctx_free(local_ctx);
        free(local_ctx);
    } else {
        /* Restore the caller's positional parameters after `source` returns. */
        for (int i = 0; i < ctx->arg_count && i < 64; i++) free(ctx->args[i]);
        memset(ctx->args, 0, sizeof(ctx->args));
        for (int i = 0; i < saved_arg_count; i++) ctx->args[i] = saved_args[i];
        ctx->arg_count = saved_arg_count;
        strncpy(ctx->script_path, saved_script_path, sizeof(ctx->script_path) - 1);
        ctx->script_path[sizeof(ctx->script_path) - 1] = '\0';
    }
    return script_exit_code;
}
