#include "autocomplete.h"
#include "shell.h"

/* Clear autocomplete state for a newly created tab. */
void autocomplete_init(AutocompleteState *ac) {
    if (!ac) return;
    memset(ac, 0, sizeof(AutocompleteState));
}

/* Forget the previous matches and selection. */
void autocomplete_reset(AutocompleteState *ac) {
    if (!ac) return;
    memset(ac, 0, sizeof(AutocompleteState));
}

/* Sort directory matches alphabetically. */
static int compare_strings(const void *a, const void *b) {
    return strcmp((const char *)a, (const char *)b);
}

/* Find the shared starting characters across all matches. */
static void compute_lcp(char matches[][256], int count, char *lcp_out, size_t max_len) {
    if (count <= 0 || !lcp_out || max_len == 0) return;
    strncpy(lcp_out, matches[0], max_len - 1);
    lcp_out[max_len - 1] = '\0';

    for (int i = 1; i < count; i++) {
        size_t j = 0;
        while (lcp_out[j] && matches[i][j] && lcp_out[j] == matches[i][j]) {
            j++;
        }
        lcp_out[j] = '\0';
    }
}

/* Return whether a completed path refers to a directory. */
static bool is_directory(const char *path) {
    struct stat st;
    if (stat(path, &st) == 0) {
        return S_ISDIR(st.st_mode);
    }
    return false;
}

static bool replace_word(char *line, int *cursor, int start, int end, const char *completion) {
    size_t len = strlen(completion);
    size_t tail = strlen(line + end);
    if ((size_t)start + len + tail >= MAX_LINE_LEN) return false;
    memmove(line + start + len, line + end, tail + 1);
    memcpy(line + start, completion, len);
    *cursor = start + (int)len;
    return true;
}

/* Find a shell word boundary without splitting escaped or quoted spaces. */
static int word_start(const char *line, int cursor) {
    char quote = 0;
    int start = 0;
    for (int i = 0; i < cursor; i++) {
        char c = line[i];
        if (c == '\\' && quote != '\'' && i + 1 < cursor &&
            (quote != '"' || strchr("$\x60\"\\\n", line[i + 1]))) {
            i++;
        } else if ((c == '\'' || c == '"') && (!quote || c == quote)) {
            quote = quote ? 0 : c;
        } else if (!quote && (isspace((unsigned char)c) || strchr("|<>&;", c))) {
            start = i + 1;
        }
    }
    return start;
}

static bool complete_path(AutocompleteState *ac, char *line, int *cursor, const char *name, char suffix) {
    char path[PATH_MAX + 256];
    int len = snprintf(path, sizeof(path), "%s%s", ac->dir_part, name);
    if (len < 0 || (size_t)len >= sizeof(path)) return false;

    char completion[MAX_LINE_LEN];
    size_t used = 0;
    for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
        if (used + 4 >= sizeof(completion)) return false;
        if (*p == '\n') {
            completion[used++] = '\'';
            completion[used++] = '\n';
            completion[used++] = '\'';
        } else {
            if (isspace(*p) || strchr("\\'\"$\x60|<>&;*?[](){}!#~", *p))
                completion[used++] = '\\';
            completion[used++] = (char)*p;
        }
    }
    if (suffix) completion[used++] = suffix;
    completion[used] = '\0';
    return replace_word(line, cursor, ac->word_start, ac->word_end, completion);
}

/* Complete the word before the cursor or prepare numbered choices for matches. */
bool autocomplete_trigger(AutocompleteState *ac, const char *cwd, char *line, int *cursor, char *hint_out, size_t hint_len) {
    if (!ac || !line || !cursor || *cursor < 0 || (size_t)*cursor > strlen(line)) return false;
    autocomplete_reset(ac);
    if (hint_out && hint_len) hint_out[0] = '\0';
    if (cwd) strncpy(ac->cwd, cwd, sizeof(ac->cwd) - 1);

    int cur = *cursor;
    int start = word_start(line, cur);
    ac->word_start = start;
    ac->word_end = cur;

    char word[MAX_LINE_LEN];
    size_t word_len = (size_t)(cur - start);
    if (word_len >= sizeof(word)) return false;
    memcpy(word, line + start, word_len);
    word[word_len] = '\0';
    shell_unquote_word(word);

    char search_dir[PATH_MAX];
    char file_prefix[256];
    char *slash = strrchr(word, '/');
    if (slash) {
        int dir_len = slash - word + 1;
        strncpy(ac->dir_part, word, dir_len);
        ac->dir_part[dir_len] = '\0';
        if (strlen(slash + 1) >= sizeof(file_prefix)) return false;
        strncpy(file_prefix, slash + 1, sizeof(file_prefix) - 1);
        file_prefix[sizeof(file_prefix) - 1] = '\0';

        if (word[0] == '/') {
            strncpy(search_dir, ac->dir_part, sizeof(search_dir) - 1);
        } else {
            snprintf(search_dir, sizeof(search_dir), "%s/%s", cwd ? cwd : ".", ac->dir_part);
        }
    } else {
        ac->dir_part[0] = '\0';
        if (strlen(word) >= sizeof(file_prefix)) return false;
        strncpy(file_prefix, word, sizeof(file_prefix) - 1);
        file_prefix[sizeof(file_prefix) - 1] = '\0';
        strncpy(search_dir, cwd ? cwd : ".", sizeof(search_dir) - 1);
    }
    search_dir[sizeof(search_dir) - 1] = '\0';
    strncpy(ac->prefix, file_prefix, sizeof(ac->prefix) - 1);

    DIR *dir = opendir(search_dir);
    if (!dir) return false;

    struct dirent *entry;
    int prefix_len = strlen(file_prefix);
    while ((entry = readdir(dir)) != NULL && ac->match_count < MAX_AUTOCOMPLETE_MATCHES) {
        if (prefix_len == 0 && entry->d_name[0] == '.') continue;
        if (prefix_len > 0 && file_prefix[0] != '.' && entry->d_name[0] == '.') continue;

        if (strncmp(entry->d_name, file_prefix, prefix_len) == 0) {
            strncpy(ac->matches[ac->match_count], entry->d_name, sizeof(ac->matches[0]) - 1);
            ac->matches[ac->match_count][sizeof(ac->matches[0]) - 1] = '\0';
            ac->match_count++;
        }
    }
    closedir(dir);

    if (ac->match_count == 0) {
        return false;
    }

    qsort(ac->matches, ac->match_count, sizeof(ac->matches[0]), compare_strings);

    /* Single match */
    if (ac->match_count == 1) {
        char full_entry[PATH_MAX];
        snprintf(full_entry, sizeof(full_entry), "%s/%s", search_dir, ac->matches[0]);
        bool is_dir = is_directory(full_entry);

        return complete_path(ac, line, cursor, ac->matches[0], is_dir ? '/' : ' ');
    }

    /* Multiple matches */
    char lcp[256];
    compute_lcp(ac->matches, ac->match_count, lcp, sizeof(lcp));
    int lcp_len = strlen(lcp);

    if (lcp_len > prefix_len) {
        if (!complete_path(ac, line, cursor, lcp, 0)) return false;
        ac->word_end = *cursor;
        strncpy(ac->prefix, lcp, sizeof(ac->prefix) - 1);
    }

    /* Build numbered options list */
    if (hint_out && hint_len > 0) {
        hint_out[0] = '\0';
        for (int i = 0; i < ac->match_count && i < 9; i++) {
            char item[300];
            snprintf(item, sizeof(item), "%d. %s  ", i + 1, ac->matches[i]);
            if (strlen(hint_out) + strlen(item) < hint_len) {
                strcat(hint_out, item);
            }
        }
        strncat(hint_out, "<- press number", hint_len - strlen(hint_out) - 1);
    }

    ac->is_selecting = true;
    return true;
}

/* Replace the pending word when the user chooses one of the numbered matches. */
bool autocomplete_handle_key(AutocompleteState *ac, char c, char *line, int *cursor) {
    if (!ac || !ac->is_selecting || !line || !cursor) return false;

    if (c >= '1' && c <= '9') {
        int idx = ac->page_start + c - '1';
        if (idx < ac->match_count) {
            char search_dir[PATH_MAX];
            /* Resolve relative choices against the tab directory used for matching. */
            if (ac->dir_part[0] == '/') {
                snprintf(search_dir, sizeof(search_dir), "%s", ac->dir_part);
            } else {
                snprintf(search_dir, sizeof(search_dir), "%s/%s", ac->cwd[0] ? ac->cwd : ".",
                         ac->dir_part[0] ? ac->dir_part : "");
            }
            char full_entry[PATH_MAX];
            snprintf(full_entry, sizeof(full_entry), "%s/%s", search_dir, ac->matches[idx]);
            bool is_dir = is_directory(full_entry);

            bool replaced = complete_path(ac, line, cursor, ac->matches[idx], is_dir ? '/' : ' ');
            ac->is_selecting = false;
            return replaced;
        }
    }

    ac->is_selecting = false;
    return false;
}
