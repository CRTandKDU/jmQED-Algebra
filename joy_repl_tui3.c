#include <curses.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "joy_callback.h"
#include "joy.h"

#define INPUT_BUF_SIZE  4096
#define STACK_COL_WIDTH 30
#define DEPTH_COL_WIDTH 16
#define HISTORY_MAX     100

/* PDCurses Windows */
static WINDOW *win_banner    = NULL;
static WINDOW *win_out_box   = NULL;
static WINDOW *win_out       = NULL;
static WINDOW *win_stack_box = NULL;
static WINDOW *win_stack     = NULL;
static WINDOW *win_depth_box = NULL;
static WINDOW *win_depth     = NULL;
static WINDOW *win_input     = NULL;
static WINDOW *win_stats     = NULL;

static size_t max_seen_depth = 10; /* Auto-scales upward if stack grows taller */

/* Command History State */
static char *history[HISTORY_MAX];
static int   history_count = 0;

#ifdef JOY_REPL_STATS
static int64_t S_pop = 0, S_push = 0, S_def = 0;
#endif

/* =========================================================================
 * Command History Helpers
 * ========================================================================= */

static void history_add(const char *line) {
    if (!line || line[0] == '\0') return;

    /* Skip consecutive duplicate commands */
    if (history_count > 0 && strcmp(history[history_count - 1], line) == 0) {
        return;
    }

    char *copy = (char *)malloc(strlen(line) + 1);
    if (!copy) return;
    strcpy(copy, line);

    if (history_count == HISTORY_MAX) {
        free(history[0]);
        memmove(&history[0], &history[1], sizeof(char *) * (HISTORY_MAX - 1));
        history[HISTORY_MAX - 1] = copy;
    } else {
        history[history_count++] = copy;
    }
}

static void history_free_all(void) {
    for (int i = 0; i < history_count; i++) {
        free(history[i]);
        history[i] = NULL;
    }
    history_count = 0;
}

/* =========================================================================
 * UI Rendering & Formatting Helpers
 * ========================================================================= */

/* Pane 5: Vertical Single-Column Stack Depth Bar Graph */
/* Pane 5: Vertical Stack Bar Graph (Row width reflects joy_value_size(&v)) */
static void draw_depth_bar(const joy_vm_t *vm) {
    if (!win_depth) return;
    werase(win_depth);

    size_t depth = joy_stack_depth(vm);
    int max_y, max_x;
    getmaxyx(win_depth, max_y, max_x);
    if (max_y < 3 || max_x < 4) {
        wrefresh(win_depth);
        return;
    }

    int bar_area_h = max_y - 2;
    size_t visible_count = (depth < (size_t)bar_area_h) ? depth : (size_t)bar_area_h;

    /* Find the maximum element size among visible stack items for horizontal scaling */
    size_t max_elem_size = 1;
    for (size_t i = 0; i < visible_count; i++) {
        joy_value_t v;
        if (joy_stack_peek(vm, i, &v) == JOY_OK) {
            size_t sz = joy_value_size(&v);
            if (sz > max_elem_size) max_elem_size = sz;
        }
    }

    /* Top row: max element size scale; Bottom row: current stack depth (LEN) */
    wattron(win_depth, A_DIM);
    mvwprintw(win_depth, 0, 0, "sz:%" PRIu64, (uint64_t)max_elem_size);
    wattroff(win_depth, A_DIM);

    char num_buf[24];
    snprintf(num_buf, sizeof(num_buf), "%" PRIu64, (uint64_t)depth);
    int num_x = (max_x - (int)strlen(num_buf)) / 2;
    if (num_x < 0) num_x = 0;
    wattron(win_depth, A_BOLD);
    mvwaddstr(win_depth, max_y - 1, num_x, num_buf);
    wattroff(win_depth, A_BOLD);

    /* Draw one horizontal bar per visible stack item, growing upward from the bottom */
    if (bar_area_h > 0 && visible_count > 0) {
        wattron(win_depth, COLOR_PAIR(5) | A_REVERSE);
        for (size_t r = 0; r < visible_count; r++) {
            /* Map r = 0 (bottom of bar) to deepest visible item, top of bar to stack top (index 0) */
            size_t stack_idx = (visible_count - 1) - r;
            joy_value_t v;
            if (joy_stack_peek(vm, stack_idx, &v) == JOY_OK) {
                size_t sz = joy_value_size(&v);
                int bar_w = (int)((sz * (size_t)max_x + max_elem_size - 1) / max_elem_size);
                if (bar_w < 1) bar_w = 1;
                if (bar_w > max_x) bar_w = max_x;

                int y = (max_y - 2) - (int)r;
                mvwhline(win_depth, y, 0, ' ', bar_w);
            }
        }
        wattroff(win_depth, COLOR_PAIR(5) | A_REVERSE);
    }

    wrefresh(win_depth);
}

/* Pane 4: 1-Line Stats Bar */
static void draw_stats(const joy_vm_t *vm) {
    if (!win_stats) return;
    werase(win_stats);
    wbkgd(win_stats, COLOR_PAIR(2));
#ifdef JOY_REPL_STATS
    mvwprintw(win_stats, 0, 1,
              "PUSH (%8" PRId64 ") - POP (%8" PRId64 ") - LEN (%8" PRIu64 ") - DEF (%8" PRId64 ")",
              S_push, S_pop, (uint64_t)joy_stack_depth(vm), S_def);
#else
    mvwprintw(win_stats, 0, 1,
              "LEN (%8" PRIu64 ") | Compile with -DJOY_REPL_STATS for push/pop/def counters",
              (uint64_t)joy_stack_depth(vm));
#endif
    wrefresh(win_stats);
}

/* Recursively formats a joy_value_t into a PDCurses window */
static void wprint_joy_value(WINDOW *win, const joy_vm_t *vm, joy_value_t v) {
    switch (v.type) {
    case JOY_INT:
        wprintw(win, "%" PRId64, v.data.i);
        break;
    case JOY_CHAR:
        if (v.data.c == '\n')      waddstr(win, "'\\n'");
        else if (v.data.c == '\t') waddstr(win, "'\\t'");
        else if (v.data.c == '\\') waddstr(win, "'\\\\'");
        else if (v.data.c == '\'') waddstr(win, "'\\''");
        else                       wprintw(win, "'%c'", v.data.c);
        break;
    case JOY_STRING:
        wprintw(win, "\"%s\"", v.data.s ? v.data.s : "");
        break;
    case JOY_SYMBOL:
        waddstr(win, joy_symbol_name(vm, v.data.sym));
        break;
    case JOY_BOOLEAN:
        waddstr(win, v.data.b ? "true" : "false");
        break;
    case JOY_LIST:
        waddch(win, '[');
        for (joy_list_t *p = v.data.list; p; p = p->tail) {
            if (p != v.data.list) waddch(win, ' ');
            wprint_joy_value(win, vm, p->head);
        }
        waddch(win, ']');
        break;
    case JOY_PRIMITIVE:
        waddstr(win, "<primitive>");
        break;
    }
}

/* Pane 3: Vertical Stack View (Top of stack at row 0) */
static void draw_stack(const joy_vm_t *vm) {
    if (!win_stack) return;
    werase(win_stack);

    size_t depth = joy_stack_depth(vm);
    int max_y, max_x;
    getmaxyx(win_stack, max_y, max_x);
    (void)max_x;

    if (depth == 0) {
        wattron(win_stack, A_DIM);
        mvwaddstr(win_stack, 0, 0, "(empty)");
        wattroff(win_stack, A_DIM);
    } else {
        for (size_t i = 0; i < depth && (int)i < max_y; i++) {
            joy_value_t v;
            if (joy_stack_peek(vm, i, &v) == JOY_OK) {
                wmove(win_stack, (int)i, 0);
                wattron(win_stack, A_DIM);
                wprintw(win_stack, "%2" PRIu64 ": ", (uint64_t)i);
                wattroff(win_stack, A_DIM);
                wprint_joy_value(win_stack, vm, v);
            }
        }
        if ((int)depth > max_y) {
            mvwprintw(win_stack, max_y - 1, 0, "... (%" PRIu64 " more)",
                      (uint64_t)(depth - (size_t)(max_y - 1)));
        }
    }
    wrefresh(win_stack);
}

/* Pane 2: Append formatted text to scrolling output pane */
static void out_printf(int color_pair, const char *fmt, ...) {
    if (!win_out) return;
    if (color_pair > 0) wattron(win_out, COLOR_PAIR(color_pair));

    va_list args;
    va_start(args, fmt);
    vw_printw(win_out, fmt, args);
    va_end(args);

    if (color_pair > 0) wattroff(win_out, COLOR_PAIR(color_pair));
    wrefresh(win_out);
}

/* =========================================================================
 * TUI-Routed I/O Primitives (Routes stdout/stdin to Pane 2)
 * ========================================================================= */

static void tui_prim_getchar(joy_vm_t *vm) {
    if (!win_out) {
        joy_stack_push_bool(vm, 0);
        return;
    }

    wrefresh(win_out);
    int ch = wgetch(win_out);

    if (ch == ERR || ch == 4) { /* EOF or Ctrl+D */
        joy_stack_push_bool(vm, 0);
    } else {
        if (ch == '\r') ch = '\n'; /* Normalize Windows Enter key */
        joy_stack_push_char(vm, (char)ch);
    }
}

static void tui_prim_newline(joy_vm_t *vm) {
    (void)vm;
    if (win_out) {
        waddch(win_out, '\n');
        wrefresh(win_out);
    }
}

static void tui_prim_emit(joy_vm_t *vm) {
    joy_value_t v;
    if (joy_stack_pop_value(vm, &v) != JOY_OK) return;

    if (v.type == JOY_CHAR) {
        if (win_out) {
            waddch(win_out, (chtype)(unsigned char)v.data.c);
            wrefresh(win_out);
        }
    } else if (v.type == JOY_INT) {
        if (win_out) {
            waddch(win_out, (chtype)(unsigned char)v.data.i);
            wrefresh(win_out);
        }
    } else if (v.type == JOY_STRING && v.data.s) {
        if (win_out) {
            waddstr(win_out, v.data.s);
            wrefresh(win_out);
        }
    } else {
        joy_set_error(vm, JOY_ERR_TYPE, "emit expects char, int, or string");
    }
}

/* =========================================================================
 * Layout Manager
 * ========================================================================= */

/* Creates/resizes all 5 panes + banner to fit terminal dimensions */
static void layout_ui(const joy_vm_t *vm) {
    int rows, cols;
    getmaxyx(stdscr, rows, cols);

    if (rows < 10 || cols < 55) return;

    if (win_banner)    delwin(win_banner);
    if (win_out)       delwin(win_out);
    if (win_out_box)   delwin(win_out_box);
    if (win_stack)     delwin(win_stack);
    if (win_stack_box) delwin(win_stack_box);
    if (win_depth)     delwin(win_depth);
    if (win_depth_box) delwin(win_depth_box);
    if (win_input)     delwin(win_input);
    if (win_stats)     delwin(win_stats);

    int banner_h = 2;
    int input_h  = 3;
    int stats_h  = 1;
    int mid_h    = rows - banner_h - input_h - stats_h;

    int depth_w  = DEPTH_COL_WIDTH;
    int stack_w  = (cols > 90) ? STACK_COL_WIDTH : ((cols - depth_w) / 3);
    int out_w    = cols - stack_w - depth_w;

    /* Title & Help Banner */
    win_banner = newwin(banner_h, cols, 0, 0);
    wbkgd(win_banner, COLOR_PAIR(1));
    werase(win_banner);
    wattron(win_banner, A_BOLD);
    mvwaddstr(win_banner, 0, 1, "Joy Language Interactive REPL");
    wattroff(win_banner, A_BOLD);
    mvwaddstr(win_banner, 1, 1, "Up/Down: History | Left/Right: Edit | Type 'quit' or 'exit' to close");
    wrefresh(win_banner);

    /* Pane 2: Output & Display */
    win_out_box = newwin(mid_h, out_w, banner_h, 0);
    box(win_out_box, 0, 0);
    mvwaddstr(win_out_box, 0, 2, " Output & Display ");
    wrefresh(win_out_box);

    win_out = derwin(win_out_box, mid_h - 2, out_w - 2, 1, 1);
    scrollok(win_out, TRUE);
    wrefresh(win_out);

    /* Pane 3: Stack View */
    win_stack_box = newwin(mid_h, stack_w, banner_h, out_w);
    box(win_stack_box, 0, 0);
    mvwaddstr(win_stack_box, 0, 2, " Stack (Top) ");
    wrefresh(win_stack_box);

    win_stack = derwin(win_stack_box, mid_h - 2, stack_w - 2, 1, 1);
    draw_stack(vm);

    /* Pane 5: Vertical Stack Depth Bar Graph */
    win_depth_box = newwin(mid_h, depth_w, banner_h, out_w + stack_w);
    box(win_depth_box, 0, 0);
    mvwaddstr(win_depth_box, 0, 2, " Depth ");
    wrefresh(win_depth_box);

    win_depth = derwin(win_depth_box, mid_h - 2, depth_w - 2, 1, 1);
    draw_depth_bar(vm);

    /* Pane 1: Input Line */
    win_input = newwin(input_h, cols, banner_h + mid_h, 0);
    box(win_input, 0, 0);
    mvwaddstr(win_input, 0, 2, " Input ");
    wrefresh(win_input);

    /* Pane 4: 1-Line Stats Bar */
    win_stats = newwin(stats_h, cols, rows - 1, 0);
    draw_stats(vm);
}

/* =========================================================================
 * VM Callbacks & Primitives (Stats Mode)
 * ========================================================================= */
#ifdef JOY_REPL_STATS
static void repl_cb_pop(void *vvm) {
    const joy_vm_t *vm = (const joy_vm_t *)vvm;
    S_pop++;
    draw_stats(vm);
    draw_depth_bar(vm);
}
static void repl_cb_push(void *vvm, void *val) {
    (void)val;
    const joy_vm_t *vm = (const joy_vm_t *)vvm;
    S_push++;
    draw_stats(vm);
    draw_depth_bar(vm);
}
static void repl_cb_define(void *vvm, void *val) {
    (void)val;
    S_def++;
    draw_stats((const joy_vm_t *)vvm);
}

static void prim_pops(joy_vm_t *vm)   { joy_stack_push_int(vm, S_pop); }
static void prim_pushes(joy_vm_t *vm) { joy_stack_push_int(vm, S_push); }
static void prim_defs(joy_vm_t *vm)   { joy_stack_push_int(vm, S_def); }

static void prim_pops_set(joy_vm_t *vm) {
    int64_t val;
    if (JOY_OK == joy_stack_pop_int(vm, &val)) {
        S_pop = val;
        draw_stats(vm);
        draw_depth_bar(vm);
    }
}
static void prim_pushes_set(joy_vm_t *vm) {
    int64_t val;
    if (JOY_OK == joy_stack_pop_int(vm, &val)) {
        S_push = val;
        draw_stats(vm);
        draw_depth_bar(vm);
    }
}
#endif

/* =========================================================================
 * Line Reader for Pane 1 (Command History + In-Line Cursor Editing + Resize)
 * ========================================================================= */
static int read_repl_line(const joy_vm_t *vm, char *buf, size_t max_len) {
    size_t len    = 0;
    size_t cursor = 0;
    size_t scroll = 0;

    int  hist_idx = history_count; /* history_count == editing current draft */
    char draft[INPUT_BUF_SIZE];
    draft[0] = '\0';
    buf[0]   = '\0';

    keypad(win_input, TRUE);
    while (1) {
        int max_x      = getmaxx(win_input);
        int prompt_x   = 1;
        int text_start = prompt_x + 5;
        int avail      = max_x - text_start - 1;
        if (avail < 1) avail = 1;

        /* Keep cursor inside the visible horizontal viewport */
        if (cursor < scroll) {
            scroll = cursor;
        } else if (cursor >= scroll + (size_t)avail) {
            scroll = cursor - (size_t)avail + 1;
        }

        mvwaddstr(win_input, 1, prompt_x, "joy> ");
        mvwhline(win_input, 1, text_start, ' ', avail);
        mvwaddnstr(win_input, 1, text_start, buf + scroll, avail);
        wmove(win_input, 1, text_start + (int)(cursor - scroll));
        wrefresh(win_input);

        int ch = wgetch(win_input);
        if (ch == KEY_RESIZE) {
            resize_term(0, 0);
            layout_ui(vm);
            keypad(win_input, TRUE);
            continue;
        }
        if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            return 1;
        }
        if (ch == 4) { /* Ctrl+D */
            return 0;
        }

        /* History navigation (Up / Down) */
        if (ch == KEY_UP) {
            if (history_count > 0 && hist_idx > 0) {
                if (hist_idx == history_count) {
                    /* Save current unsubmitted text before browsing history */
                    snprintf(draft, sizeof(draft), "%s", buf);
                }
                hist_idx--;
                snprintf(buf, max_len, "%s", history[hist_idx]);
                len    = strlen(buf);
                cursor = len;
                scroll = 0;
            }
            continue;
        }
        if (ch == KEY_DOWN) {
            if (hist_idx < history_count) {
                hist_idx++;
                if (hist_idx == history_count) {
                    snprintf(buf, max_len, "%s", draft);
                } else {
                    snprintf(buf, max_len, "%s", history[hist_idx]);
                }
                len    = strlen(buf);
                cursor = len;
                scroll = 0;
            }
            continue;
        }

        /* Horizontal cursor movement */
        if (ch == KEY_LEFT) {
            if (cursor > 0) cursor--;
            continue;
        }
        if (ch == KEY_RIGHT) {
            if (cursor < len) cursor++;
            continue;
        }
        if (ch == KEY_HOME || ch == 1) { /* Home or Ctrl+A */
            cursor = 0;
            continue;
        }
        if (ch == KEY_END || ch == 5) { /* End or Ctrl+E */
            cursor = len;
            continue;
        }

        /* Deletion */
        if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (cursor > 0) {
                memmove(buf + cursor - 1, buf + cursor, len - cursor + 1);
                cursor--;
                len--;
            }
            continue;
        }
        if (ch == KEY_DC) { /* Delete key */
            if (cursor < len) {
                memmove(buf + cursor, buf + cursor + 1, len - cursor);
                len--;
            }
            continue;
        }

        /* Printable ASCII character insertion at cursor */
        if (ch >= 32 && ch <= 126 && len + 1 < max_len) {
            memmove(buf + cursor + 1, buf + cursor, len - cursor + 1);
            buf[cursor] = (char)ch;
            cursor++;
            len++;
        }
    }
}

/* =========================================================================
 * Main Entry Point
 * ========================================================================= */
int main(int argc, char **argv) {
    jipc_mm_t *mm = jipc_mm_create_default();
    if (!mm) {
        fprintf(stderr, "Failed to create memory manager\n");
        return 1;
    }

#ifdef JOY_REPL_STATS
    joy_cbapi_ptr cbapi = (joy_cbapi_ptr)malloc(sizeof(joy_cbapi_rec));
    cbapi->cb_pop    = repl_cb_pop;
    cbapi->cb_push   = repl_cb_push;
    cbapi->cb_define = repl_cb_define;
    joy_vm_t *vm = joy_create_cb(mm, cbapi);
#else
    joy_vm_t *vm = joy_create(mm);
#endif

    if (!vm) {
        fprintf(stderr, "Failed to create Joy VM\n");
        jipc_mm_destroy(mm);
        return 1;
    }

    /* Override default stdin/stdout I/O primitives to use Pane 2 */
    joy_register_primitive(vm, "getchar", tui_prim_getchar);
    joy_register_primitive(vm, "newline", tui_prim_newline);
    joy_register_primitive(vm, "emit",    tui_prim_emit);

#ifdef JOY_REPL_STATS
    joy_register_primitive(vm, "stat_pop", prim_pops);
    joy_register_primitive(vm, "stat_push", prim_pushes);
    joy_register_primitive(vm, "stat_def", prim_defs);
    joy_register_primitive(vm, "stat_pop_set", prim_pops_set);
    joy_register_primitive(vm, "stat_push_set", prim_pushes_set);
#endif

    /* Initialize PDCurses */
    initscr();
    cbreak();
    noecho();
    curs_set(1);

    if (has_colors()) {
        start_color();
        use_default_colors();
        init_pair(1, COLOR_WHITE,  COLOR_BLUE);  /* Banner */
        init_pair(2, COLOR_BLACK,  COLOR_CYAN);  /* Stats bar */
        init_pair(3, COLOR_RED,    -1);          /* Errors */
        init_pair(4, COLOR_GREEN,  -1);          /* Echoed input */
        init_pair(5, COLOR_YELLOW, -1);          /* Depth bar fill */
    }

    layout_ui(vm);

    /* Load files passed via command line */
    for (int i = 1; i < argc; i++) {
        out_printf(0, "Loading %s...\n", argv[i]);
        joy_status_t st = joy_load_file(vm, argv[i]);
        if (st != JOY_OK) {
            out_printf(3, "Error loading %s: %s\n", argv[i], joy_error_string(vm));
        } else {
            out_printf(0, "Loaded %s.\n", argv[i]);
        }
        draw_stack(vm);
        draw_depth_bar(vm);
        draw_stats(vm);
    }

    /* Main REPL Loop */
    char line[INPUT_BUF_SIZE];
    while (read_repl_line(vm, line, sizeof(line))) {
        if (strlen(line) == 0) continue;

        history_add(line);

        if (strcmp(line, "quit") == 0 || strcmp(line, "exit") == 0) {
            break;
        }

        /* Ensure the next prompt starts on a fresh line if emit didn't print '\n' */
        if (win_out && getcurx(win_out) > 0) {
            out_printf(0, "\n");
        }
        out_printf(4, "joy> %s\n", line);

        joy_status_t status = joy_execute_string(vm, line);
        if (status != JOY_OK) {
            out_printf(3, "Error: %s\n", joy_error_string(vm));
        }

        draw_stack(vm);
        draw_depth_bar(vm);
        draw_stats(vm);
    }

    /* Clean up PDCurses and history before exiting */
    endwin();
    history_free_all();

    joy_destroy(vm);
    jipc_mm_destroy(mm);
    return 0;
}
