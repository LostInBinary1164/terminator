#ifndef CONFIG_H
#define CONFIG_H

#include "common.h"
#include <X11/Xlib.h>
#include <X11/keysym.h>

typedef enum {
    ACTION_NONE = 0,
    ACTION_MOVE_LEFT,
    ACTION_MOVE_RIGHT,
    ACTION_MOVE_HOME,
    ACTION_MOVE_END,
    ACTION_HIST_UP,
    ACTION_HIST_DOWN,
    ACTION_DEL_TO_START,
    ACTION_DEL_TO_END,
    ACTION_DEL_PREV_WORD,
    ACTION_CLEAR_SCREEN,
    ACTION_EOF_OR_EXIT,
    ACTION_COPY,
    ACTION_PASTE,
    ACTION_HIST_SEARCH,
    ACTION_NEW_TAB,
    ACTION_CLOSE_TAB,
    ACTION_NEXT_TAB,
    ACTION_PREV_TAB,
    ACTION_COUNT
} KeyAction;

typedef struct {
    KeyAction action;
    const char *name;
    const char *default_combo;
    KeySym keysym;
    unsigned int modifiers;
    char custom_combo[64];
} KeyBinding;

typedef struct {
    KeyBinding bindings[ACTION_COUNT];
    char config_path[PATH_MAX];
} Config;

extern Config g_config;

void config_init(const char *custom_path);
void config_load(void);
bool config_save(void);
KeyAction config_lookup(KeySym keysym, unsigned int state);
bool config_set_binding(const char *action_name, const char *combo_str, char *err_msg, size_t err_len);
const char *config_get_action_name(KeyAction action);

#endif /* CONFIG_H */
