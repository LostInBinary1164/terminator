#ifndef AUTOCOMPLETE_H
#define AUTOCOMPLETE_H

#include "common.h"

#define MAX_AUTOCOMPLETE_MATCHES 64

typedef struct {
    char matches[MAX_AUTOCOMPLETE_MATCHES][256];
    int match_count;
    int page_start;
    char prefix[256];
    char dir_part[PATH_MAX];
    char cwd[PATH_MAX];
    int word_start;
    int word_end;
    bool is_selecting;
} AutocompleteState;

void autocomplete_init(AutocompleteState *ac);
void autocomplete_reset(AutocompleteState *ac);
bool autocomplete_trigger(AutocompleteState *ac, const char *cwd, char *line, int *cursor, char *hint_out, size_t hint_len);
bool autocomplete_handle_key(AutocompleteState *ac, char c, char *line, int *cursor);

#endif /* AUTOCOMPLETE_H */
