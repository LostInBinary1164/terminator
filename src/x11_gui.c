#include "x11_gui.h"
#include "config.h"
#include "history.h"
#include "shell.h"
#include <poll.h>

Gui g_gui;

/* Convert a hex color string to an allocated X11 pixel value. */
static unsigned long parse_color(Display *dpy, int screen, const char *hex) {
    XColor col;
    Colormap cm = DefaultColormap(dpy, screen);
    if (XParseColor(dpy, cm, hex, &col) && XAllocColor(dpy, cm, &col)) {
        return col.pixel;
    }
    return (hex[1] == '0' || hex[1] == '1') ? BlackPixel(dpy, screen) : WhitePixel(dpy, screen);
}

/* Recreate the off-screen drawing surface after a size change. */
static void update_backbuffer(void) {
    if (g_gui.backbuffer) {
        XFreePixmap(g_gui.dpy, g_gui.backbuffer);
    }
    g_gui.backbuffer = XCreatePixmap(g_gui.dpy, g_gui.win, g_gui.win_width, g_gui.win_height,
                                     DefaultDepth(g_gui.dpy, g_gui.screen));
}

/* Open the X display, create the window, load drawing resources, and start tab 1. */
bool gui_init(ExecMode mode) {
    memset(&g_gui, 0, sizeof(Gui));
    g_gui.exec_mode = mode;
    g_gui.win_width = 860;
    g_gui.win_height = 540;
    g_gui.next_tab_id = 1;
    g_gui.running = true;

    g_gui.dpy = XOpenDisplay(NULL);
    if (!g_gui.dpy) {
        fprintf(stderr, "terminator: cannot open X11 display\n");
        return false;
    }

    g_gui.screen = DefaultScreen(g_gui.dpy);

    /* Setup modern theme colors */
    g_gui.col_bg         = parse_color(g_gui.dpy, g_gui.screen, "#1e1e2e");
    g_gui.col_fg         = parse_color(g_gui.dpy, g_gui.screen, "#cdd6f4");
    g_gui.col_prompt     = parse_color(g_gui.dpy, g_gui.screen, "#a6e3a1");
    g_gui.col_tab_bg     = parse_color(g_gui.dpy, g_gui.screen, "#181825");
    g_gui.col_tab_active = parse_color(g_gui.dpy, g_gui.screen, "#313244");
    g_gui.col_tab_text   = parse_color(g_gui.dpy, g_gui.screen, "#a6adc8");
    g_gui.col_tab_border = parse_color(g_gui.dpy, g_gui.screen, "#45475a");
    g_gui.col_cursor     = parse_color(g_gui.dpy, g_gui.screen, "#f5e0dc");
    g_gui.col_highlight  = parse_color(g_gui.dpy, g_gui.screen, "#89b4fa");

    /* Create main window */
    g_gui.win = XCreateSimpleWindow(
        g_gui.dpy,
        RootWindow(g_gui.dpy, g_gui.screen),
        100, 100,
        g_gui.win_width, g_gui.win_height,
        1,
        g_gui.col_tab_border,
        g_gui.col_bg
    );

    g_gui.atom_wm_delete = XInternAtom(g_gui.dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(g_gui.dpy, g_gui.win, &g_gui.atom_wm_delete, 1);

    /* Set window title and properties */
    XStoreName(g_gui.dpy, g_gui.win, "Terminator");
    XClassHint class_hint = { "terminator", "Terminator" };
    XSetClassHint(g_gui.dpy, g_gui.win, &class_hint);

    /* Select input events */
    XSelectInput(g_gui.dpy, g_gui.win,
                 ExposureMask | KeyPressMask | ButtonPressMask |
                 ButtonReleaseMask | Button1MotionMask |
                 StructureNotifyMask | FocusChangeMask);

    /* Load font */
    g_gui.font = XLoadQueryFont(g_gui.dpy, "fixed");
    if (!g_gui.font) {
        g_gui.font = XLoadQueryFont(g_gui.dpy, "9x15");
    }
    if (!g_gui.font) {
        g_gui.font = XLoadQueryFont(g_gui.dpy, "*");
    }

    if (!g_gui.font) {
        fprintf(stderr, "terminator: no usable X11 font\n");
        gui_cleanup();
        return false;
    }

    {
        g_gui.font_ascent = g_gui.font->ascent;
        g_gui.char_height = g_gui.font->ascent + g_gui.font->descent + 3;
        g_gui.char_width = XTextWidth(g_gui.font, "W", 1);
        if (g_gui.char_width <= 0) g_gui.char_width = 8;
    }

    g_gui.tab_bar_height = g_gui.char_height + 12;

    /* Graphics Context */
    g_gui.gc = XCreateGC(g_gui.dpy, g_gui.win, 0, NULL);
    if (g_gui.font) {
        XSetFont(g_gui.dpy, g_gui.gc, g_gui.font->fid);
    }

    /* Atoms for clipboard */
    g_gui.atom_clipboard = XInternAtom(g_gui.dpy, "CLIPBOARD", False);
    g_gui.atom_targets = XInternAtom(g_gui.dpy, "TARGETS", False);
    g_gui.atom_utf8_string = XInternAtom(g_gui.dpy, "UTF8_STRING", False);
    g_gui.atom_paste_property = XInternAtom(g_gui.dpy, "TERMINATOR_PASTE", False);

    /* Map window and create off-screen pixmap */
    XMapWindow(g_gui.dpy, g_gui.win);
    update_backbuffer();

    /* Create initial tab */
    gui_new_tab();
    if (!g_gui.tab_count) {
        gui_cleanup();
        return false;
    }
    return true;
}

/* Create a tab with a unique ID and select it. */
void gui_new_tab(void) {
    if (g_gui.tab_count >= MAX_TABS) return;

    const char *initial_cwd = NULL;
    if (g_gui.tab_count > 0 && g_gui.tabs[g_gui.active_tab_idx]) {
        initial_cwd = g_gui.tabs[g_gui.active_tab_idx]->display_cwd;
    }

    Tab *tab = tab_create(g_gui.next_tab_id++, g_gui.exec_mode, initial_cwd, g_gui.tabs, g_gui.tab_count);
    if (!tab) return;

    g_gui.has_selection = g_gui.selecting_text = false;
    g_gui.tabs[g_gui.tab_count] = tab;
    g_gui.active_tab_idx = g_gui.tab_count;
    g_gui.tab_count++;

    gui_redraw();
}

/* Stop and remove a tab, then select a remaining tab or end the app. */
void gui_close_tab(int idx) {
    if (idx < 0 || idx >= g_gui.tab_count) return;
    g_gui.has_selection = false;
    g_gui.selecting_text = false;

    int previous_active_idx = g_gui.active_tab_idx;
    tab_destroy(g_gui.tabs[idx], g_gui.exec_mode);

    for (int i = idx; i < g_gui.tab_count - 1; i++) {
        g_gui.tabs[i] = g_gui.tabs[i + 1];
    }
    g_gui.tab_count--;

    if (g_gui.tab_count == 0) {
        g_gui.running = false;
        return;
    }

    if (previous_active_idx > idx) {
        g_gui.active_tab_idx = previous_active_idx - 1;
    } else if (previous_active_idx == idx) {
        g_gui.active_tab_idx = (idx < g_gui.tab_count) ? idx : g_gui.tab_count - 1;
    } else {
        g_gui.active_tab_idx = previous_active_idx;
    }

    /* Tab IDs are stable: keep the remaining tabs' numbers and let the next
     * click on [+] use the next unused ID from gui_new_tab().
     */
    if (g_gui.active_tab_idx >= g_gui.tab_count) {
        g_gui.active_tab_idx = g_gui.tab_count - 1;
    }

    gui_redraw();
}

/* Select an existing tab by its position in the tab array. */
void gui_switch_tab(int idx) {
    if (idx >= 0 && idx < g_gui.tab_count) {
        if (idx != g_gui.active_tab_idx) {
            g_gui.has_selection = false;
            g_gui.selecting_text = false;
        }
        g_gui.active_tab_idx = idx;
        gui_redraw();
    }
}

/* Store text and claim X11's primary and clipboard selections. */
void gui_copy_selection(const char *text) {
    if (!text) return;
    strncpy(g_gui.clipboard_buffer, text, sizeof(g_gui.clipboard_buffer) - 1);
    g_gui.clipboard_buffer[sizeof(g_gui.clipboard_buffer) - 1] = '\0';

    XSetSelectionOwner(g_gui.dpy, XA_PRIMARY, g_gui.win, CurrentTime);
    XSetSelectionOwner(g_gui.dpy, g_gui.atom_clipboard, g_gui.win, CurrentTime);
}

/* Insert received clipboard bytes at the active tab's input cursor. */
static void insert_paste_text(const char *text) {
    if (g_gui.active_tab_idx < 0 || g_gui.active_tab_idx >= g_gui.tab_count) return;
    Tab *tab = g_gui.tabs[g_gui.active_tab_idx];
    if (!tab) return;

    if (!text || text[0] == '\0') return;

    size_t plen = strlen(text);
    size_t cur_len = strlen(tab->input_line);

    if (cur_len + plen < sizeof(tab->input_line) - 1) {
        memmove(tab->input_line + tab->cursor_pos + plen,
                tab->input_line + tab->cursor_pos,
                cur_len - tab->cursor_pos + 1);
        memcpy(tab->input_line + tab->cursor_pos, text, plen);
        tab->cursor_pos += plen;
        gui_redraw();
    }
}

/* Use our saved selection directly or ask the current X11 clipboard owner for UTF-8. */
void gui_paste_clipboard(void) {
    if (g_gui.active_tab_idx < 0 || g_gui.active_tab_idx >= g_gui.tab_count) return;
    if (XGetSelectionOwner(g_gui.dpy, g_gui.atom_clipboard) == g_gui.win) {
        insert_paste_text(g_gui.clipboard_buffer);
        return;
    }
    g_gui.clipboard_string_fallback = true;
    XConvertSelection(g_gui.dpy, g_gui.atom_clipboard, g_gui.atom_utf8_string,
                      g_gui.atom_paste_property, g_gui.win, CurrentTime);
}

/* Draw tab labels, close targets, and the [+] control. */
static void draw_tab_bar(void) {
    /* Fill tab bar background */
    XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_tab_bg);
    XFillRectangle(g_gui.dpy, g_gui.backbuffer, g_gui.gc, 0, 0, g_gui.win_width, g_gui.tab_bar_height);

    /* Bottom divider line */
    XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_tab_border);
    XDrawLine(g_gui.dpy, g_gui.backbuffer, g_gui.gc, 0, g_gui.tab_bar_height - 1, g_gui.win_width, g_gui.tab_bar_height - 1);

    int cur_x = 8;
    int tab_y = 4;
    int tab_h = g_gui.tab_bar_height - 8;

    for (int i = 0; i < g_gui.tab_count; i++) {
        Tab *t = g_gui.tabs[i];
        char label[160];
        snprintf(label, sizeof(label), "[ %s ]", t->title);
        int text_w = XTextWidth(g_gui.font, label, strlen(label));
        int tab_w = text_w + 32; /* space for close x */

        if (i == g_gui.active_tab_idx) {
            XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_tab_active);
            XFillRectangle(g_gui.dpy, g_gui.backbuffer, g_gui.gc, cur_x, tab_y, tab_w, tab_h);

            XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_highlight);
            XDrawRectangle(g_gui.dpy, g_gui.backbuffer, g_gui.gc, cur_x, tab_y, tab_w, tab_h);
            XDrawString(g_gui.dpy, g_gui.backbuffer, g_gui.gc, cur_x + 8, tab_y + g_gui.font_ascent + 2, label, strlen(label));

            /* Close icon [x] */
            XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_tab_text);
            XDrawString(g_gui.dpy, g_gui.backbuffer, g_gui.gc, cur_x + tab_w - 18, tab_y + g_gui.font_ascent + 2, "x", 1);
        } else {
            XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_tab_bg);
            XFillRectangle(g_gui.dpy, g_gui.backbuffer, g_gui.gc, cur_x, tab_y, tab_w, tab_h);

            XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_tab_border);
            XDrawRectangle(g_gui.dpy, g_gui.backbuffer, g_gui.gc, cur_x, tab_y, tab_w, tab_h);

            XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_tab_text);
            XDrawString(g_gui.dpy, g_gui.backbuffer, g_gui.gc, cur_x + 8, tab_y + g_gui.font_ascent + 2, label, strlen(label));

            /* Close icon */
            XDrawString(g_gui.dpy, g_gui.backbuffer, g_gui.gc, cur_x + tab_w - 18, tab_y + g_gui.font_ascent + 2, "x", 1);
        }

        cur_x += tab_w + 6;
    }

    /* Draw [ + ] button */
    int plus_w = 32;
    XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_tab_border);
    XDrawRectangle(g_gui.dpy, g_gui.backbuffer, g_gui.gc, cur_x, tab_y, plus_w, tab_h);
    XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_tab_text);
    XDrawString(g_gui.dpy, g_gui.backbuffer, g_gui.gc, cur_x + 10, tab_y + g_gui.font_ascent + 2, "+", 1);
}

/* Paint the tab bar, terminal output, prompt, and input buffer. */
void gui_redraw(void) {
    if (!g_gui.backbuffer) return;

    /* Clear main area with background color */
    XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_bg);
    XFillRectangle(g_gui.dpy, g_gui.backbuffer, g_gui.gc, 0, 0, g_gui.win_width, g_gui.win_height);

    draw_tab_bar();

    if (g_gui.active_tab_idx < 0 || g_gui.active_tab_idx >= g_gui.tab_count) {
        XCopyArea(g_gui.dpy, g_gui.backbuffer, g_gui.win, g_gui.gc, 0, 0, g_gui.win_width, g_gui.win_height, 0, 0);
        XFlush(g_gui.dpy);
        return;
    }

    Tab *tab = g_gui.tabs[g_gui.active_tab_idx];
    tab_update_title(tab);

    int text_top = g_gui.tab_bar_height + 8;
    int available_height = g_gui.win_height - text_top - 10;
    int visible_rows = available_height / g_gui.char_height;
    if (visible_rows < 2) visible_rows = 2;

    int prompt_lines = 1;
    if (tab->autocomplete.is_selecting) prompt_lines++;
    int hist_visible_rows = visible_rows - prompt_lines;

    /* Render scrollback lines */
    int total_lines = tab->line_count;
    int start_line = total_lines - hist_visible_rows - tab->scroll_offset;
    if (start_line < 0) start_line = 0;
    int end_line = start_line + hist_visible_rows;
    if (end_line > total_lines) end_line = total_lines;

    int draw_y = text_top + g_gui.font_ascent;

    XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_fg);
    for (int i = start_line; i < end_line; i++) {
        if (tab->lines[i]) {
            const char *line = tab->lines[i];
            int line_len = (int)strlen(line);
            int sel_start = 0, sel_end = 0;
            bool selected = g_gui.has_selection && g_gui.selection_tab_idx == g_gui.active_tab_idx;
            int first_line = g_gui.selection_start_line;
            int last_line = g_gui.selection_end_line;
            int first_col = g_gui.selection_start_col;
            int last_col = g_gui.selection_end_col;
            if (first_line > last_line || (first_line == last_line && first_col > last_col)) {
                int tmp = first_line; first_line = last_line; last_line = tmp;
                tmp = first_col; first_col = last_col; last_col = tmp;
            }
            if (selected && i >= first_line && i <= last_line) {
                sel_start = (i == first_line) ? first_col : 0;
                sel_end = (i == last_line) ? last_col : line_len;
                if (sel_start < 0) sel_start = 0;
                if (sel_end > line_len) sel_end = line_len;
            }
            if (sel_end > sel_start) {
                XDrawString(g_gui.dpy, g_gui.backbuffer, g_gui.gc, 10, draw_y, line, sel_start);
                int selected_x = 10 + XTextWidth(g_gui.font, line, sel_start);
                int selected_w = XTextWidth(g_gui.font, line + sel_start, sel_end - sel_start);
                XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_highlight);
                XFillRectangle(g_gui.dpy, g_gui.backbuffer, g_gui.gc, selected_x,
                               draw_y - g_gui.font_ascent, selected_w, g_gui.char_height);
                XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_bg);
                XDrawString(g_gui.dpy, g_gui.backbuffer, g_gui.gc, selected_x, draw_y,
                            line + sel_start, sel_end - sel_start);
                XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_fg);
                XDrawString(g_gui.dpy, g_gui.backbuffer, g_gui.gc,
                            selected_x + selected_w, draw_y, line + sel_end, line_len - sel_end);
            } else {
                XDrawString(g_gui.dpy, g_gui.backbuffer, g_gui.gc, 10, draw_y, line, line_len);
            }
        }
        draw_y += g_gui.char_height;
    }

    if (tab->output_len && !tab->scroll_offset && draw_y + g_gui.char_height < g_gui.win_height) {
        XDrawString(g_gui.dpy, g_gui.backbuffer, g_gui.gc, 10, draw_y,
                    tab->output_line, (int)tab->output_len);
        draw_y += g_gui.char_height;
    }

    /* Draw autocomplete suggestions if active */
    if (tab->autocomplete.is_selecting) {
        char hint_buf[512] = {0};
        int start = tab->autocomplete.page_start;
        for (int i = start; i < tab->autocomplete.match_count && i < start + 9; i++) {
            char item[64];
            snprintf(item, sizeof(item), "%d. %s  ", i - start + 1, tab->autocomplete.matches[i]);
            strncat(hint_buf, item, sizeof(hint_buf) - strlen(hint_buf) - 1);
        }
        const char *hint = tab->autocomplete.match_count > 9 ? "Tab for more" : "<- press number";
        strncat(hint_buf, hint, sizeof(hint_buf) - strlen(hint_buf) - 1);

        XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_highlight);
        XDrawString(g_gui.dpy, g_gui.backbuffer, g_gui.gc, 10, draw_y, hint_buf, strlen(hint_buf));
        draw_y += g_gui.char_height;
    }

    /* Draw prompt and input line */
    char prompt[128];
    if (tab->awaiting_command && !tab->in_hist_search) {
        prompt[0] = '\0';
    } else if (tab->in_hist_search) {
        snprintf(prompt, sizeof(prompt), "Enter search term: ");
    } else if (tab->in_multiline) {
        snprintf(prompt, sizeof(prompt), "> ");
    } else {
        const char *user = getenv("USER");
        snprintf(prompt, sizeof(prompt), "%s@terminator> ", user ? user : "user");
    }

    int prompt_w = XTextWidth(g_gui.font, prompt, strlen(prompt));

    XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_prompt);
    XDrawString(g_gui.dpy, g_gui.backbuffer, g_gui.gc, 10, draw_y, prompt, strlen(prompt));

    const char *input_str = tab->in_hist_search ? tab->hist_search_term : tab->input_line;
    int cursor = tab->in_hist_search ? tab->hist_search_cursor : tab->cursor_pos;

    XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_fg);
    XDrawString(g_gui.dpy, g_gui.backbuffer, g_gui.gc, 10 + prompt_w, draw_y, input_str, strlen(input_str));

    /* Draw cursor */
    int cursor_offset = XTextWidth(g_gui.font, input_str, cursor);
    int cursor_x = 10 + prompt_w + cursor_offset;
    int cursor_y = draw_y - g_gui.font_ascent;

    XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_cursor);
    XFillRectangle(g_gui.dpy, g_gui.backbuffer, g_gui.gc, cursor_x, cursor_y, g_gui.char_width, g_gui.char_height);

    /* Draw character under cursor inverted */
    if (cursor < (int)strlen(input_str)) {
        XSetForeground(g_gui.dpy, g_gui.gc, g_gui.col_bg);
        XDrawString(g_gui.dpy, g_gui.backbuffer, g_gui.gc, cursor_x, draw_y, &input_str[cursor], 1);
    }

    /* Flip backbuffer to screen */
    XCopyArea(g_gui.dpy, g_gui.backbuffer, g_gui.win, g_gui.gc, 0, 0, g_gui.win_width, g_gui.win_height, 0, 0);
    XFlush(g_gui.dpy);
}

/* Convert a terminal-body mouse location to a visible scrollback line and column. */
static bool selection_position(Tab *tab, int x, int y, int *line_out, int *col_out) {
    if (!tab || !line_out || !col_out) return false;
    int text_top = g_gui.tab_bar_height + 8;
    int available_height = g_gui.win_height - text_top - 10;
    int visible_rows = available_height / g_gui.char_height;
    if (visible_rows < 2) visible_rows = 2;
    int prompt_lines = 1 + (tab->autocomplete.is_selecting ? 1 : 0);
    int history_rows = visible_rows - prompt_lines;
    if (history_rows <= 0 || y < text_top || y >= text_top + history_rows * g_gui.char_height) return false;

    int start_line = tab->line_count - history_rows - tab->scroll_offset;
    if (start_line < 0) start_line = 0;
    int line = start_line + (y - text_top) / g_gui.char_height;
    if (line >= tab->line_count) return false;

    const char *text = tab->lines[line] ? tab->lines[line] : "";
    int len = (int)strlen(text);
    int target_x = x - 10;
    if (target_x < 0) target_x = 0;
    int col = 0;
    while (col < len && XTextWidth(g_gui.font, text, col + 1) <= target_x) col++;
    if (col < len && XTextWidth(g_gui.font, text, col + 1) - target_x < g_gui.char_width / 2) col++;
    *line_out = line;
    *col_out = col;
    return true;
}

/* Copy the selected scrollback range, preserving line breaks. */
static bool copy_active_text_selection(void) {
    if (!g_gui.has_selection || g_gui.selection_tab_idx != g_gui.active_tab_idx || g_gui.selection_tab_idx < 0 || g_gui.selection_tab_idx >= g_gui.tab_count) return false;
    Tab *tab = g_gui.tabs[g_gui.selection_tab_idx];
    if (!tab || tab->line_count == 0) return false;

    int first_line = g_gui.selection_start_line, last_line = g_gui.selection_end_line;
    int first_col = g_gui.selection_start_col, last_col = g_gui.selection_end_col;
    if (first_line > last_line || (first_line == last_line && first_col > last_col)) {
        int tmp = first_line; first_line = last_line; last_line = tmp;
        tmp = first_col; first_col = last_col; last_col = tmp;
    }
    if (first_line < 0 || last_line >= tab->line_count) return false;

    size_t used = 0;
    g_gui.clipboard_buffer[0] = '\0';
    for (int i = first_line; i <= last_line; i++) {
        const char *line = tab->lines[i] ? tab->lines[i] : "";
        size_t len = strlen(line);
        size_t begin = (i == first_line && first_col >= 0) ? (size_t)first_col : 0;
        size_t end = (i == last_line && last_col >= 0) ? (size_t)last_col : len;
        if (begin > len) begin = len;
        if (end > len) end = len;
        if (end < begin) end = begin;
        size_t take = end - begin;
        if (take > sizeof(g_gui.clipboard_buffer) - used - 1) take = sizeof(g_gui.clipboard_buffer) - used - 1;
        memcpy(g_gui.clipboard_buffer + used, line + begin, take);
        used += take;
        if (i < last_line && used < sizeof(g_gui.clipboard_buffer) - 1) g_gui.clipboard_buffer[used++] = '\n';
    }
    g_gui.clipboard_buffer[used] = '\0';
    XSetSelectionOwner(g_gui.dpy, XA_PRIMARY, g_gui.win, CurrentTime);
    XSetSelectionOwner(g_gui.dpy, g_gui.atom_clipboard, g_gui.win, CurrentTime);
    return true;
}

/* Route mouse clicks to tab selection, close/new controls, or scrolling. */
static void handle_click(int x, int y, int button) {
    if (y < g_gui.tab_bar_height) {
        int cur_x = 8;

        for (int i = 0; i < g_gui.tab_count; i++) {
            Tab *t = g_gui.tabs[i];
            char label[160];
            snprintf(label, sizeof(label), "[ %s ]", t->title);
            int tab_w = XTextWidth(g_gui.font, label, strlen(label)) + 32;

            if (x >= cur_x && x < cur_x + tab_w) {
                if (button == Button1) {
                    /* Check close x click */
                    if (x >= cur_x + tab_w - 22) {
                        gui_close_tab(i);
                    } else {
                        gui_switch_tab(i);
                    }
                    return;
                } else if (button == Button2) {
                    /* Middle click closes tab */
                    gui_close_tab(i);
                    return;
                }
            }
            cur_x += tab_w + 6;
        }

        /* Check [ + ] button click */
        if (x >= cur_x && x <= cur_x + 32 && button == Button1) {
            gui_new_tab();
            return;
        }
    } else {
        /* Terminal body click or scroll */
        if (g_gui.active_tab_idx >= 0 && g_gui.active_tab_idx < g_gui.tab_count) {
            Tab *tab = g_gui.tabs[g_gui.active_tab_idx];
            if (button == Button1) {
                int line, col;
                bool had_selection = g_gui.has_selection;
                g_gui.has_selection = false;
                if (selection_position(tab, x, y, &line, &col)) {
                    g_gui.selecting_text = true;
                    g_gui.selection_tab_idx = g_gui.active_tab_idx;
                    g_gui.selection_start_line = g_gui.selection_end_line = line;
                    g_gui.selection_start_col = g_gui.selection_end_col = col;
                } else {
                    g_gui.selecting_text = false;
                }
                if (had_selection) gui_redraw();
            } else if (button == Button4) {
                /* Scroll up */
                if (tab->scroll_offset + 3 < tab->line_count) {
                    tab->scroll_offset += 3;
                    gui_redraw();
                }
            } else if (button == Button5) {
                /* Scroll down */
                if (tab->scroll_offset > 0) {
                    tab->scroll_offset = (tab->scroll_offset >= 3) ? tab->scroll_offset - 3 : 0;
                    gui_redraw();
                }
            }
        }
    }
}

/* Finish history search, collect multiline input, or submit a command. */
static void handle_enter_key(Tab *tab) {
    if (tab->in_hist_search) {
        char search_results[10][HIST_MAX_CMD_LEN];
        int count = history_search(tab->hist_search_term, search_results, 10);

        char prompt_line[512];
        snprintf(prompt_line, sizeof(prompt_line), "Enter search term: %s", tab->hist_search_term);
        tab_append_line(tab, prompt_line);

        if (count > 0) {
            for (int i = 0; i < count; i++) {
                tab_append_line(tab, search_results[i]);
            }
        } else {
            tab_append_line(tab, "No match for search term in history");
        }

        tab->in_hist_search = false;
        tab->hist_search_term[0] = '\0';
        tab->hist_search_cursor = 0;
        tab->input_line[0] = '\0';
        tab->cursor_pos = 0;
        gui_redraw();
        return;
    }

    if (tab->awaiting_command) {
        if (tab->command_input_write >= 0) {
            char input[MAX_LINE_LEN + 1];
            int len = snprintf(input, sizeof(input), "%s\n", tab->input_line);
            if (write(tab->command_input_write, input, len) == len) {
                tab_flush_output(tab);
                tab_append_line(tab, tab->input_line);
                tab->input_line[0] = '\0';
                tab->cursor_pos = 0;
                gui_redraw();
            }
        }
        return;
    }

    /* Normal command execution or multiline continuation */
    if (tab->in_multiline) {
        if (strlen(tab->multiline_buf) + strlen(tab->input_line) + 2 > sizeof(tab->multiline_buf)) {
            tab_append_line(tab, "terminator: command is too long");
            tab->in_multiline = false;
            tab->multiline_buf[0] = tab->input_line[0] = '\0';
            tab->cursor_pos = 0;
            gui_redraw();
            return;
        }
        strncat(tab->multiline_buf, "\n", sizeof(tab->multiline_buf) - strlen(tab->multiline_buf) - 1);
        strncat(tab->multiline_buf, tab->input_line, sizeof(tab->multiline_buf) - strlen(tab->multiline_buf) - 1);

        char echo_line[MAX_LINE_LEN + 16];
        snprintf(echo_line, sizeof(echo_line), "> %s", tab->input_line);
        tab_append_line(tab, echo_line);
    } else {
        strncpy(tab->multiline_buf, tab->input_line, sizeof(tab->multiline_buf) - 1);
        tab->multiline_buf[sizeof(tab->multiline_buf) - 1] = '\0';

        const char *user = getenv("USER");
        char echo_line[MAX_LINE_LEN + 64];
        snprintf(echo_line, sizeof(echo_line), "%s@terminator> %s", user ? user : "user", tab->input_line);
        tab_append_line(tab, echo_line);
    }

    if (shell_is_line_incomplete(tab->multiline_buf)) {
        tab->in_multiline = true;
        tab->input_line[0] = '\0';
        tab->cursor_pos = 0;
        gui_redraw();
        return;
    }

    /* Full command is ready */
    char full_cmd[MAX_CMD_LEN];
    strncpy(full_cmd, tab->multiline_buf, sizeof(full_cmd) - 1);
    full_cmd[sizeof(full_cmd) - 1] = '\0';

    history_add(full_cmd);

    tab->in_multiline = false;
    tab->multiline_buf[0] = '\0';
    tab->input_line[0] = '\0';
    tab->cursor_pos = 0;
    tab->hist_browse_idx = -1;
    tab->autocomplete.is_selecting = false;

    const char *command = full_cmd;
    while (isspace((unsigned char)*command)) command++;
    if (!strncmp(command, "bindkey", 7) && (command[7] == '\0' || isspace((unsigned char)command[7]))) {
        char action[128], combo[128], extra;
        char error[256];
        if (sscanf(command + 7, "%127s %127s %c", action, combo, &extra) != 2) {
            tab_append_line(tab, "Usage: bindkey ACTION KeyCombo");
        } else if (!config_set_binding(action, combo, error, sizeof(error))) {
            tab_append_line(tab, error);
        } else if (!config_save()) {
            tab_append_line(tab, "terminator: updated binding could not be saved");
        } else {
            tab_append_line(tab, "Key binding updated and saved.");
        }
    } else if (*command && !tab_send_input(tab, full_cmd)) {
        tab_append_line(tab, "terminator: could not send command to tab");
    }

    gui_redraw();
}

/* Apply key bindings and edit the active tab's input line. */
static void handle_keypress(XKeyEvent *ev) {
    if (g_gui.active_tab_idx < 0 || g_gui.active_tab_idx >= g_gui.tab_count) return;
    Tab *tab = g_gui.tabs[g_gui.active_tab_idx];
    if (!tab) return;

    KeySym keysym = NoSymbol;
    char str_buf[64] = {0};
    int char_count = XLookupString(ev, str_buf, sizeof(str_buf) - 1, &keysym, NULL);

    /* 1. Signals: Ctrl+C and Ctrl+Z */
    if ((ev->state & (ControlMask | ShiftMask | Mod1Mask)) == ControlMask &&
        (keysym == XK_c || keysym == XK_C)) {
        if (tab->awaiting_command) tab->control->cancel = true;
        pid_t pgid = tab->control->fg_pid;
        if (pgid > 0) kill(-pgid, SIGINT);
        tab->in_hist_search = false;
        tab->in_multiline = false;
        tab->multiline_buf[0] = '\0';
        tab->input_line[0] = '\0';
        tab->cursor_pos = 0;
        tab->autocomplete.is_selecting = false;
        tab_append_line(tab, "^C");
        gui_redraw();
        return;
    }

    if ((ev->state & (ControlMask | ShiftMask | Mod1Mask)) == ControlMask &&
        (keysym == XK_z || keysym == XK_Z)) {
        pid_t pgid = tab->control->fg_pid;
        if (pgid > 0 && !tab->control->capturing) kill(-pgid, SIGTSTP);
        gui_redraw();
        return;
    }

    /* 2. Autocomplete number selection */
    if (tab->autocomplete.is_selecting) {
        if (keysym == XK_Tab && !(ev->state & (ControlMask | ShiftMask | Mod1Mask))) {
            tab->autocomplete.page_start += 9;
            if (tab->autocomplete.page_start >= tab->autocomplete.match_count)
                tab->autocomplete.page_start = 0;
            gui_redraw();
            return;
        }
        if (char_count == 1 && str_buf[0] >= '1' && str_buf[0] <= '9') {
            if (autocomplete_handle_key(&tab->autocomplete, str_buf[0], tab->input_line, &tab->cursor_pos)) {
                gui_redraw();
                return;
            }
        }
        tab->autocomplete.is_selecting = false;
    }

    /* 3. Hotkeys lookup */
    KeyAction action = config_lookup(keysym, ev->state);

    if (action == ACTION_NEW_TAB) {
        gui_new_tab();
        return;
    } else if (action == ACTION_CLOSE_TAB) {
        gui_close_tab(g_gui.active_tab_idx);
        return;
    } else if (action == ACTION_NEXT_TAB) {
        gui_switch_tab((g_gui.active_tab_idx + 1) % g_gui.tab_count);
        return;
    } else if (action == ACTION_PREV_TAB) {
        gui_switch_tab((g_gui.active_tab_idx - 1 + g_gui.tab_count) % g_gui.tab_count);
        return;
    } else if (action == ACTION_COPY) {
        if (!copy_active_text_selection()) gui_copy_selection(tab->input_line);
        return;
    } else if (action == ACTION_PASTE) {
        gui_paste_clipboard();
        return;
    } else if (action == ACTION_HIST_SEARCH) {
        tab->in_hist_search = true;
        tab->hist_search_term[0] = '\0';
        tab->hist_search_cursor = 0;
        gui_redraw();
        return;
    } else if (action == ACTION_CLEAR_SCREEN) {
        g_gui.has_selection = g_gui.selecting_text = false;
        tab_clear_screen(tab);
        gui_redraw();
        return;
    } else if (action == ACTION_EOF_OR_EXIT) {
        if (tab->awaiting_command && tab->input_line[0] == '\0') {
            if (tab->command_input_write >= 0) close(tab->command_input_write);
            tab->command_input_write = -1;
        } else if (tab->input_line[0] == '\0') {
            gui_close_tab(g_gui.active_tab_idx);
        } else {
            /* Delete char under cursor */
            int len = strlen(tab->input_line);
            if (tab->cursor_pos < len) {
                memmove(tab->input_line + tab->cursor_pos, tab->input_line + tab->cursor_pos + 1, len - tab->cursor_pos);
                gui_redraw();
            }
        }
        return;
    } else if (action == ACTION_MOVE_LEFT) {
        if (tab->in_hist_search) {
            if (tab->hist_search_cursor > 0) tab->hist_search_cursor--;
        } else {
            if (tab->cursor_pos > 0) tab->cursor_pos--;
        }
        gui_redraw();
        return;
    } else if (action == ACTION_MOVE_RIGHT) {
        if (tab->in_hist_search) {
            if (tab->hist_search_cursor < (int)strlen(tab->hist_search_term)) tab->hist_search_cursor++;
        } else {
            if (tab->cursor_pos < (int)strlen(tab->input_line)) tab->cursor_pos++;
        }
        gui_redraw();
        return;
    } else if (action == ACTION_MOVE_HOME) {
        if (tab->in_hist_search) tab->hist_search_cursor = 0;
        else tab->cursor_pos = 0;
        gui_redraw();
        return;
    } else if (action == ACTION_MOVE_END) {
        if (tab->in_hist_search) tab->hist_search_cursor = strlen(tab->hist_search_term);
        else tab->cursor_pos = strlen(tab->input_line);
        gui_redraw();
        return;
    } else if (action == ACTION_DEL_TO_START) {
        if (tab->in_hist_search) {
            tab->hist_search_term[0] = '\0';
            tab->hist_search_cursor = 0;
        } else {
            memmove(tab->input_line, tab->input_line + tab->cursor_pos, strlen(tab->input_line) - tab->cursor_pos + 1);
            tab->cursor_pos = 0;
        }
        gui_redraw();
        return;
    } else if (action == ACTION_DEL_TO_END) {
        if (tab->in_hist_search) {
            tab->hist_search_term[tab->hist_search_cursor] = '\0';
        } else {
            tab->input_line[tab->cursor_pos] = '\0';
        }
        gui_redraw();
        return;
    } else if (action == ACTION_DEL_PREV_WORD) {
        if (!tab->in_hist_search && tab->cursor_pos > 0) {
            int pos = tab->cursor_pos;
            while (pos > 0 && isspace((unsigned char)tab->input_line[pos - 1])) pos--;
            while (pos > 0 && !isspace((unsigned char)tab->input_line[pos - 1])) pos--;
            memmove(tab->input_line + pos, tab->input_line + tab->cursor_pos, strlen(tab->input_line) - tab->cursor_pos + 1);
            tab->cursor_pos = pos;
            gui_redraw();
        }
        return;
    } else if (action == ACTION_HIST_UP) {
        int total = history_count();
        if (total > 0) {
            if (tab->hist_browse_idx == -1) {
                strncpy(tab->saved_input, tab->input_line, sizeof(tab->saved_input) - 1);
                tab->hist_browse_idx = total - 1;
            } else if (tab->hist_browse_idx > 0) {
                tab->hist_browse_idx--;
            }
            if (history_get(tab->hist_browse_idx, tab->input_line, sizeof(tab->input_line))) {
                tab->cursor_pos = strlen(tab->input_line);
                gui_redraw();
            }
        }
        return;
    } else if (action == ACTION_HIST_DOWN) {
        int total = history_count();
        if (tab->hist_browse_idx != -1) {
            tab->hist_browse_idx++;
            if (tab->hist_browse_idx >= total) {
                tab->hist_browse_idx = -1;
                strncpy(tab->input_line, tab->saved_input, sizeof(tab->input_line) - 1);
            } else {
                history_get(tab->hist_browse_idx, tab->input_line, sizeof(tab->input_line));
            }
            tab->cursor_pos = strlen(tab->input_line);
            gui_redraw();
        }
        return;
    }

    /* 4. Tab key (Autocomplete) */
    if (keysym == XK_Tab) {
        if (!tab->in_hist_search) {
            char hint[512] = {0};
            if (autocomplete_trigger(&tab->autocomplete, tab->display_cwd, tab->input_line, &tab->cursor_pos, hint, sizeof(hint))) {
                gui_redraw();
            }
        }
        return;
    }

    /* 5. Backspace */
    if (keysym == XK_BackSpace) {
        if (tab->in_hist_search) {
            if (tab->hist_search_cursor > 0) {
                int len = strlen(tab->hist_search_term);
                memmove(tab->hist_search_term + tab->hist_search_cursor - 1,
                        tab->hist_search_term + tab->hist_search_cursor,
                        len - tab->hist_search_cursor + 1);
                tab->hist_search_cursor--;
                gui_redraw();
            }
        } else {
            if (tab->cursor_pos > 0) {
                int len = strlen(tab->input_line);
                memmove(tab->input_line + tab->cursor_pos - 1,
                        tab->input_line + tab->cursor_pos,
                        len - tab->cursor_pos + 1);
                tab->cursor_pos--;
                gui_redraw();
            }
        }
        return;
    }

    /* 6. Return / Enter */
    if (keysym == XK_Return || keysym == XK_KP_Enter) {
        handle_enter_key(tab);
        return;
    }

    /* 7. Regular printable characters */
    if (char_count > 0 && (unsigned char)str_buf[0] >= 32) {
        if (tab->in_hist_search) {
            size_t slen = strlen(tab->hist_search_term);
            if (slen + char_count < sizeof(tab->hist_search_term) - 1) {
                memmove(tab->hist_search_term + tab->hist_search_cursor + char_count,
                        tab->hist_search_term + tab->hist_search_cursor,
                        slen - tab->hist_search_cursor + 1);
                memcpy(tab->hist_search_term + tab->hist_search_cursor, str_buf, char_count);
                tab->hist_search_cursor += char_count;
                gui_redraw();
            }
        } else {
            size_t ilen = strlen(tab->input_line);
            if (ilen + char_count < sizeof(tab->input_line) - 1) {
                memmove(tab->input_line + tab->cursor_pos + char_count,
                        tab->input_line + tab->cursor_pos,
                        ilen - tab->cursor_pos + 1);
                memcpy(tab->input_line + tab->cursor_pos, str_buf, char_count);
                tab->cursor_pos += char_count;
                gui_redraw();
            }
        }
    }
}

/* Process X11 events and tab output until the window is closed. */
void gui_run(void) {
    int x11_fd = ConnectionNumber(g_gui.dpy);

    while (g_gui.running) {
        while (XPending(g_gui.dpy)) {
            XEvent ev;
            XNextEvent(g_gui.dpy, &ev);

            switch (ev.type) {
                case Expose:
                    gui_redraw();
                    break;
                case ConfigureNotify:
                    if (ev.xconfigure.width != g_gui.win_width || ev.xconfigure.height != g_gui.win_height) {
                        g_gui.win_width = ev.xconfigure.width;
                        g_gui.win_height = ev.xconfigure.height;
                        update_backbuffer();
                        gui_redraw();
                    }
                    break;
                case ButtonPress:
                    handle_click(ev.xbutton.x, ev.xbutton.y, ev.xbutton.button);
                    break;
                case MotionNotify:
                    if (g_gui.selecting_text && (ev.xmotion.state & Button1Mask) &&
                        g_gui.selection_tab_idx == g_gui.active_tab_idx) {
                        Tab *tab = g_gui.tabs[g_gui.active_tab_idx];
                        int line, col;
                        if (selection_position(tab, ev.xmotion.x, ev.xmotion.y, &line, &col)) {
                            g_gui.selection_end_line = line;
                            g_gui.selection_end_col = col;
                            g_gui.has_selection = line != g_gui.selection_start_line ||
                                                  col != g_gui.selection_start_col;
                            gui_redraw();
                        }
                    }
                    break;
                case ButtonRelease:
                    if (ev.xbutton.button == Button1 && g_gui.selecting_text) {
                        g_gui.selecting_text = false;
                        gui_redraw();
                    }
                    break;
                case KeyPress:
                    handle_keypress(&ev.xkey);
                    break;
                case SelectionRequest: {
                    XSelectionRequestEvent *req = &ev.xselectionrequest;
                    XSelectionEvent reply;
                    memset(&reply, 0, sizeof(reply));
                    reply.type = SelectionNotify;
                    reply.display = req->display;
                    reply.requestor = req->requestor;
                    reply.selection = req->selection;
                    reply.target = req->target;
                    reply.property = req->property == None ? req->target : req->property;
                    reply.time = req->time;

                    if (req->target == XA_STRING || req->target == g_gui.atom_utf8_string) {
                        XChangeProperty(g_gui.dpy, req->requestor, reply.property,
                                        req->target, 8, PropModeReplace,
                                        (unsigned char *)g_gui.clipboard_buffer,
                                        strlen(g_gui.clipboard_buffer));
                    } else if (req->target == g_gui.atom_targets) {
                        Atom targets[] = { g_gui.atom_targets, XA_STRING, g_gui.atom_utf8_string };
                        XChangeProperty(g_gui.dpy, req->requestor, reply.property,
                                        XA_ATOM, 32, PropModeReplace,
                                        (unsigned char *)targets, 3);
                    } else {
                        reply.property = None;
                    }
                    XSendEvent(g_gui.dpy, req->requestor, False, 0, (XEvent *)&reply);
                    break;
                }
                case SelectionNotify: {
                    if (ev.xselection.property == None) {
                        /* Some older clipboard owners expose only the legacy STRING target. */
                        if (g_gui.clipboard_string_fallback) {
                            g_gui.clipboard_string_fallback = false;
                            XConvertSelection(g_gui.dpy, g_gui.atom_clipboard, XA_STRING,
                                              g_gui.atom_paste_property, g_gui.win, CurrentTime);
                        }
                        break;
                    }
                    Atom actual_type;
                    int actual_format;
                    unsigned long nitems, bytes_after;
                    unsigned char *data = NULL;
                    if (XGetWindowProperty(g_gui.dpy, g_gui.win, g_gui.atom_paste_property,
                                           0, MAX_CMD_LEN / 4, True, AnyPropertyType,
                                           &actual_type, &actual_format, &nitems, &bytes_after,
                                           &data) == Success && data && actual_format == 8) {
                        size_t text_len = nitems < MAX_CMD_LEN - 1 ? nitems : MAX_CMD_LEN - 1;
                        char text[MAX_CMD_LEN];
                        memcpy(text, data, text_len);
                        text[text_len] = '\0';
                        insert_paste_text(text);
                    }
                    g_gui.clipboard_string_fallback = false;
                    if (data) XFree(data);
                    break;
                }
                case ClientMessage:
                    if (ev.xclient.format == 32 &&
                        (Atom)ev.xclient.data.l[0] == g_gui.atom_wm_delete)
                        g_gui.running = false;
                    break;
                case DestroyNotify:
                    g_gui.win = None;
                    g_gui.running = false;
                    break;
            }
        }

        if (!g_gui.running) break;

        /* Non-busy waiting: wait on X11 connection and tab pipes */
        struct pollfd streams[MAX_TABS + 1];
        streams[0] = (struct pollfd){ .fd = x11_fd, .events = POLLIN };
        for (int i = 0; i < g_gui.tab_count; i++) {
            streams[i + 1] = (struct pollfd){
                .fd = g_gui.tabs[i]->from_tab_pipe[0], .events = POLLIN
            };
        }
        int ready = poll(streams, g_gui.tab_count + 1, 20);

        bool need_redraw = false;

        /* Read output from tab pipes */
        for (int i = 0; i < g_gui.tab_count; i++) {
            Tab *t = g_gui.tabs[i];
            if (!t || t->is_closed) continue;

            bool complete = t->awaiting_command && !atomic_load(&t->control->busy);
            if (complete || (ready > 0 && streams[i + 1].revents)) {
                char buf[4096];
                for (int chunk = 0; chunk < 16; chunk++) {
                    ssize_t n = read(t->from_tab_pipe[0], buf, sizeof(buf));
                    if (n <= 0) {
                        if (n == 0) t->is_closed = true;
                        break;
                    }
                    if (t->line_count == MAX_BUFFER_LINES && g_gui.selection_tab_idx == i)
                        g_gui.has_selection = g_gui.selecting_text = false;
                    tab_append_output(t, buf, (size_t)n);
                    if (i == g_gui.active_tab_idx) need_redraw = true;
                }
            }
            if (complete) {
                tab_flush_output(t);
                if (t->command_input_write >= 0) close(t->command_input_write);
                t->command_input_write = -1;
                t->awaiting_command = false;
                memcpy(t->display_cwd, t->control->cwd, sizeof(t->display_cwd));
                tab_update_title(t);
                need_redraw = true;
            }
            if (t->control->done || (t->tab_pid > 0 && waitpid(t->tab_pid, NULL, WNOHANG) == t->tab_pid))
                t->is_closed = true;
        }

        /* Clean up closed tabs */
        for (int i = g_gui.tab_count - 1; i >= 0; i--) {
            if (g_gui.tabs[i]->is_closed) {
                gui_close_tab(i);
                need_redraw = true;
            }
        }

        if (need_redraw) {
            gui_redraw();
        }
    }
}

/* Destroy tabs and release X11 fonts, graphics, windows, and display resources. */
void gui_cleanup(void) {
    for (int i = 0; i < g_gui.tab_count; i++) {
        tab_destroy(g_gui.tabs[i], g_gui.exec_mode);
    }
    g_gui.tab_count = 0;

    if (g_gui.backbuffer) {
        XFreePixmap(g_gui.dpy, g_gui.backbuffer);
    }
    if (g_gui.gc) {
        XFreeGC(g_gui.dpy, g_gui.gc);
    }
    if (g_gui.font) {
        XFreeFont(g_gui.dpy, g_gui.font);
    }
    if (g_gui.win) {
        XDestroyWindow(g_gui.dpy, g_gui.win);
    }
    if (g_gui.dpy) {
        XCloseDisplay(g_gui.dpy);
    }
}
