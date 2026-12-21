#ifndef X11_GUI_H
#define X11_GUI_H

#include "common.h"
#include "tab.h"
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>

typedef struct {
    Display *dpy;
    int screen;
    Window win;
    Pixmap backbuffer;
    GC gc;
    XFontStruct *font;

    /* Theme colors */
    unsigned long col_bg;
    unsigned long col_fg;
    unsigned long col_prompt;
    unsigned long col_tab_bg;
    unsigned long col_tab_active;
    unsigned long col_tab_text;
    unsigned long col_tab_border;
    unsigned long col_cursor;
    unsigned long col_highlight;

    /* Dimensions */
    int win_width;
    int win_height;
    int char_width;
    int char_height;
    int font_ascent;
    int tab_bar_height;

    /* Tabs */
    Tab *tabs[MAX_TABS];
    int tab_count;
    int active_tab_idx;
    int next_tab_id;
    ExecMode exec_mode;

    /* Clipboard */
    char clipboard_buffer[MAX_CMD_LEN];
    Atom atom_clipboard;
    Atom atom_wm_delete;
    Atom atom_targets;
    Atom atom_utf8_string;
    Atom atom_paste_property;
    bool clipboard_string_fallback;

    /* Mouse text selection in the active tab's scrollback buffer. */
    bool selecting_text;
    bool has_selection;
    int selection_tab_idx;
    int selection_start_line;
    int selection_start_col;
    int selection_end_line;
    int selection_end_col;

    bool running;
} Gui;

extern Gui g_gui;

bool gui_init(ExecMode mode);
void gui_run(void);
void gui_cleanup(void);
void gui_new_tab(void);
void gui_close_tab(int tab_idx);
void gui_switch_tab(int tab_idx);
void gui_redraw(void);
void gui_copy_selection(const char *text);
void gui_paste_clipboard(void);
void gui_notify_child_exit(pid_t pid, int status);

#endif /* X11_GUI_H */
