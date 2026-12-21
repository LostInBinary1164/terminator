#include "config.h"

Config g_config;

static const struct {
    KeyAction action;
    const char *name;
    const char *default_combo;
    KeySym keysym;
    unsigned int modifiers;
} DEFAULT_BINDINGS[] = {
    { ACTION_MOVE_LEFT,     "MOVE_LEFT",      "Left",             XK_Left,      0 },
    { ACTION_MOVE_RIGHT,    "MOVE_RIGHT",     "Right",            XK_Right,     0 },
    { ACTION_MOVE_HOME,     "MOVE_HOME",      "Ctrl+A",           XK_a,         ControlMask },
    { ACTION_MOVE_END,      "MOVE_END",       "Ctrl+E",           XK_e,         ControlMask },
    { ACTION_HIST_UP,       "HIST_UP",        "Up",               XK_Up,        0 },
    { ACTION_HIST_DOWN,     "HIST_DOWN",      "Down",             XK_Down,      0 },
    { ACTION_DEL_TO_START,  "DEL_TO_START",   "Ctrl+U",           XK_u,         ControlMask },
    { ACTION_DEL_TO_END,    "DEL_TO_END",     "Ctrl+K",           XK_k,         ControlMask },
    { ACTION_DEL_PREV_WORD, "DEL_PREV_WORD",  "Ctrl+W",           XK_w,         ControlMask },
    { ACTION_CLEAR_SCREEN,  "CLEAR_SCREEN",   "Ctrl+L",           XK_l,         ControlMask },
    { ACTION_EOF_OR_EXIT,   "EOF_OR_EXIT",    "Ctrl+D",           XK_d,         ControlMask },
    { ACTION_COPY,          "COPY",           "Ctrl+Shift+C",     XK_C,         ControlMask | ShiftMask },
    { ACTION_PASTE,         "PASTE",          "Ctrl+Shift+V",     XK_V,         ControlMask | ShiftMask },
    { ACTION_HIST_SEARCH,   "HIST_SEARCH",    "Ctrl+R",           XK_r,         ControlMask },
    { ACTION_NEW_TAB,       "NEW_TAB",        "Ctrl+Shift+T",     XK_T,         ControlMask | ShiftMask },
    { ACTION_CLOSE_TAB,     "CLOSE_TAB",      "Ctrl+Shift+W",     XK_W,         ControlMask | ShiftMask },
    { ACTION_NEXT_TAB,      "NEXT_TAB",       "Ctrl+Tab",         XK_Tab,       ControlMask },
    { ACTION_PREV_TAB,      "PREV_TAB",       "Ctrl+Shift+Tab",   XK_ISO_Left_Tab, ControlMask | ShiftMask }
};

/* Convert a string such as Ctrl+Shift+C into an X11 key and modifier mask. */
static bool parse_key_combo(const char *combo, KeySym *out_sym, unsigned int *out_mod) {
    if (!combo || !out_sym || !out_mod) return false;
    *out_sym = NoSymbol;
    *out_mod = 0;

    char buf[128];
    strncpy(buf, combo, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';

    char *saveptr = NULL;
    char *token = strtok_r(buf, "+", &saveptr);
    char *last_token = NULL;

    while (token != NULL) {
        char *next = strtok_r(NULL, "+", &saveptr);
        if (next == NULL) {
            last_token = token;
            break;
        }

        if (strcasecmp(token, "Ctrl") == 0 || strcasecmp(token, "Control") == 0) {
            *out_mod |= ControlMask;
        } else if (strcasecmp(token, "Shift") == 0) {
            *out_mod |= ShiftMask;
        } else if (strcasecmp(token, "Alt") == 0 || strcasecmp(token, "Mod1") == 0) {
            *out_mod |= Mod1Mask;
        } else {
            return false;
        }
        token = next;
    }

    if (!last_token) return false;

    if (strcasecmp(last_token, "Left") == 0) {
        *out_sym = XK_Left;
    } else if (strcasecmp(last_token, "Right") == 0) {
        *out_sym = XK_Right;
    } else if (strcasecmp(last_token, "Up") == 0) {
        *out_sym = XK_Up;
    } else if (strcasecmp(last_token, "Down") == 0) {
        *out_sym = XK_Down;
    } else if (strcasecmp(last_token, "Tab") == 0) {
        if (*out_mod & ShiftMask) {
            *out_sym = XK_ISO_Left_Tab;
        } else {
            *out_sym = XK_Tab;
        }
    } else if (strlen(last_token) == 1) {
        char c = last_token[0];
        if (*out_mod & ShiftMask) {
            c = toupper((unsigned char)c);
        } else {
            c = tolower((unsigned char)c);
        }
        char key[] = {c, '\0'};
        *out_sym = XStringToKeysym(key);
        if (*out_sym == NoSymbol) {
            *out_sym = (KeySym)(unsigned char)c;
        }
    } else {
        *out_sym = XStringToKeysym(last_token);
    }

    return (*out_sym != NoSymbol);
}

/* Load default bindings, choose the config path, then apply saved overrides. */
void config_init(const char *custom_path) {
    memset(&g_config, 0, sizeof(g_config));

    size_t count = sizeof(DEFAULT_BINDINGS) / sizeof(DEFAULT_BINDINGS[0]);
    for (size_t i = 0; i < count; i++) {
        KeyAction act = DEFAULT_BINDINGS[i].action;
        g_config.bindings[act].action = act;
        g_config.bindings[act].name = DEFAULT_BINDINGS[i].name;
        g_config.bindings[act].default_combo = DEFAULT_BINDINGS[i].default_combo;
        g_config.bindings[act].keysym = DEFAULT_BINDINGS[i].keysym;
        g_config.bindings[act].modifiers = DEFAULT_BINDINGS[i].modifiers;
        strncpy(g_config.bindings[act].custom_combo, DEFAULT_BINDINGS[i].default_combo, sizeof(g_config.bindings[act].custom_combo) - 1);
    }

    if (custom_path && custom_path[0]) {
        strncpy(g_config.config_path, custom_path, sizeof(g_config.config_path) - 1);
    } else {
        const char *home = getenv("HOME");
        if (home) {
            snprintf(g_config.config_path, sizeof(g_config.config_path), "%s/.terminatorrc", home);
        } else {
            strncpy(g_config.config_path, ".terminatorrc", sizeof(g_config.config_path) - 1);
        }
    }

    config_load();
}

/* Check whether another action already owns this key combination. */
static bool check_conflict(KeyAction target_action, KeySym sym, unsigned int mod) {
    for (int i = 1; i < (int)ACTION_COUNT; i++) {
        if ((KeyAction)i == target_action) continue;
        if (g_config.bindings[i].keysym == sym && g_config.bindings[i].modifiers == mod) {
            return true;
        }
    }
    return false;
}

/* Validate and apply a new key binding without allowing conflicts. */
bool config_set_binding(const char *action_name, const char *combo_str, char *err_msg, size_t err_len) {
    KeyAction target = ACTION_NONE;
    for (int i = 1; i < (int)ACTION_COUNT; i++) {
        if (strcasecmp(g_config.bindings[i].name, action_name) == 0) {
            target = (KeyAction)i;
            break;
        }
    }

    if (target == ACTION_NONE) {
        if (err_msg) snprintf(err_msg, err_len, "Unknown action: %s", action_name);
        return false;
    }

    KeySym sym = NoSymbol;
    unsigned int mod = 0;
    if (!parse_key_combo(combo_str, &sym, &mod)) {
        if (err_msg) snprintf(err_msg, err_len, "Invalid key combination: %s", combo_str);
        return false;
    }

    if ((mod == ControlMask && (sym == XK_c || sym == XK_z)) || check_conflict(target, sym, mod)) {
        if (err_msg) snprintf(err_msg, err_len, "Conflict: key '%s' is already bound to another action", combo_str);
        return false;
    }

    g_config.bindings[target].keysym = sym;
    g_config.bindings[target].modifiers = mod;
    strncpy(g_config.bindings[target].custom_combo, combo_str, sizeof(g_config.bindings[target].custom_combo) - 1);
    return true;
}

/* Read ACTION=COMBO entries from the config file and apply valid bindings. */
void config_load(void) {
    FILE *fp = fopen(g_config.config_path, "r");
    if (!fp) {
        /* If ~/.terminatorrc does not exist, check local .terminatorrc */
        fp = fopen(".terminatorrc", "r");
        if (!fp) return;
    }

    char line[256];
    int line_num = 0;
    while (fgets(line, sizeof(line), fp)) {
        line_num++;
        char *trimmed = trim_whitespace(line);
        if (*trimmed == '#' || *trimmed == '\0') continue;

        char *eq = strchr(trimmed, '=');
        if (!eq) continue;
        *eq = '\0';
        char *act_name = trim_whitespace(trimmed);
        char *combo = trim_whitespace(eq + 1);

        char err[128];
        if (!config_set_binding(act_name, combo, err, sizeof(err))) {
            fprintf(stderr, "terminator config warning [%s:%d]: %s, falling back to default\n",
                    g_config.config_path, line_num, err);
        }
    }
    fclose(fp);
}

/* Write the current key bindings to the user's config file. */
bool config_save(void) {
    FILE *fp = fopen(g_config.config_path, "w");
    if (!fp) return false;

    fprintf(fp, "# Terminator Configuration File (~/.terminatorrc)\n");
    fprintf(fp, "# Format: ACTION_NAME=Combo (e.g. MOVE_HOME=Ctrl+A)\n\n");

    for (int i = 1; i < (int)ACTION_COUNT; i++) {
        fprintf(fp, "%s=%s\n", g_config.bindings[i].name, g_config.bindings[i].custom_combo);
    }

    return fclose(fp) == 0;
}

/* Map an X11 key event to its configured action. */
KeyAction config_lookup(KeySym keysym, unsigned int state) {
    unsigned int clean_state = state & (ControlMask | ShiftMask | Mod1Mask);

    for (int i = 1; i < (int)ACTION_COUNT; i++) {
        KeyBinding *b = &g_config.bindings[i];
        if (b->keysym == keysym) {
            /* Case-insensitive key match for letters */
            if (clean_state == b->modifiers) {
                return b->action;
            }
        } else if (keysym <= UCHAR_MAX && b->keysym <= UCHAR_MAX &&
                   isalpha((unsigned char)keysym) && isalpha((unsigned char)b->keysym)) {
            KeySym lower = tolower((int)keysym);
            KeySym b_lower = tolower((int)b->keysym);
            if (lower == b_lower && clean_state == b->modifiers) {
                return b->action;
            }
        }
    }
    return ACTION_NONE;
}

/* Return the printable name for a key action. */
const char *config_get_action_name(KeyAction action) {
    if (action >= 1 && action < ACTION_COUNT) {
        return g_config.bindings[action].name;
    }
    return "UNKNOWN";
}
