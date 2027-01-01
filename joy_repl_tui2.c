#include <curses.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "joy_callback.h"
#include "joy.h"

#define INPUT_BUF_SIZE 4096
#define STACK_COL_WIDTH 32

/* PDCurses Windows */
static WINDOW *win_banner = NULL;
static WINDOW *win_out_box = NULL;
static WINDOW *win_out = NULL;
static WINDOW *win_stack_box = NULL;
static WINDOW *win_stack = NULL;
static WINDOW *win_input = NULL;
static WINDOW *win_stats = NULL;

#ifdef JOY_REPL_STATS
static int64_t S_pop = 0, S_push = 0, S_def = 0;
#endif

/* =========================================================================
 * UI Rendering & Formatting Helpers
 * ========================================================================= */

static void draw_stats(const joy_vm_t *vm) {
    if (!win_stats) return;
    werase(win_stats);
    wbkgd(win_stats, COLOR_PAIR(2));
#ifdef JOY_REPL_STATS
    mvwprintw(win_stats, 0, 1,
              "PUSH (%8" PRId64 ") - POP (%8" PRId64 ") - LEN (%8zu) - DEF (%8" PRId64 ")",
              S_push, S_pop, joy_stack_depth(vm), S_def);
#else
    mvwprintw(win_stats, 0, 1,
              "LEN (%8zu) | Compile with -DJOY_REPL_STATS for push/pop/def counters",
              joy_stack_depth(vm));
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
        /* Note: In Joy VM, index 0 is top of stack (verify if your API uses depth-1 as top) */
        for (size_t i = 0; i < depth && (int)i < max_y; i++) {
            joy_value_t v;
            if (joy_stack_peek(vm, i, &v) == JOY_OK) {
                wmove(win_stack, (int)i, 0);
                wattron(win_stack, A_DIM);
                wprintw(win_stack, "%2zu: ", i);
                wattroff(win_stack, A_DIM);
                wprint_joy_value(win_stack, vm, v);
            }
        }
        if ((int)depth > max_y) {
            mvwprintw(win_stack, max_y - 1, 0, "... (%zu more)", depth - (size_t)(max_y - 1));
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

/* Creates/resizes all 4 panes + banner to fit terminal dimensions */
static void layout_ui(const joy_vm_t *vm) {
    int rows, cols;
    getmaxyx(stdscr, rows, cols);

    /* Guard against tiny terminal windows */
    if (rows < 10 || cols < 45) return;

    if (win_banner)    delwin(win_banner);
    if (win_out)       delwin(win_out);
    if (win_out_box)   delwin(win_out_box);
    if (win_stack)     delwin(win_stack);
    if (win_stack_box) delwin(win_stack_box);
    if (win_input)     delwin(win_input);
    if (win_stats)     delwin(win_stats);

    int banner_h = 2;
    int input_h  = 3;
    int stats_h  = 1;
    int mid_h    = rows - banner_h - input_h - stats_h;
    int stack_w  = (cols > 80) ? STACK_COL_WIDTH : (cols / 3);
    int out_w    = cols - stack_w;

    /* Title & Help Banner */
    win_banner = newwin(banner_h, cols, 0, 0);
    wbkgd(win_banner, COLOR_PAIR(1));
    werase(win_banner);
    wattron(win_banner, A_BOLD);
    mvwaddstr(win_banner, 0, 1, "Joy Language Interactive REPL");
    wattroff(win_banner, A_BOLD);
    mvwaddstr(win_banner, 1, 1, "Enter Joy expressions | Type 'quit' or 'exit' to close");
    wrefresh(win_banner);

    /* Pane 2: Output & Display (Border + Inner Scrolling Subwindow) */
    win_out_box = newwin(mid_h, out_w, banner_h, 0);
    box(win_out_box, 0, 0);
    mvwaddstr(win_out_box, 0, 2, " Output & Display ");
    wrefresh(win_out_box);

    win_out = derwin(win_out_box, mid_h - 2, out_w - 2, 1, 1);
    scrollok(win_out, TRUE);
    wrefresh(win_out);

    /* Pane 3: Stack View (Border + Inner Subwindow) */
    win_stack_box = newwin(mid_h, stack_w, banner_h, out_w);
    box(win_stack_box, 0, 0);
    mvwaddstr(win_stack_box, 0, 2, " Stack (Top) ");
    wrefresh(win_stack_box);

    win_stack = derwin(win_stack_box, mid_h - 2, stack_w - 2, 1, 1);
    draw_stack(vm);

    /* Pane 1: Input Line (Bordered 3-row box = 1 inner input line) */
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
    S_pop++;
    draw_stats((const joy_vm_t *)vvm);
}
static void repl_cb_push(void *vvm, void *val) {
    (void)val;
    S_push++;
    draw_stats((const joy_vm_t *)vvm);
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
    }
}
static void prim_pushes_set(joy_vm_t *vm) {
    int64_t val;
    if (JOY_OK == joy_stack_pop_int(vm, &val)) {
        S_push = val;
        draw_stats(vm);
    }
}
#endif

/* =========================================================================
 * Custom Line Reader for Pane 1 (Handles Backspace & Window Resize)
 * ========================================================================= */
static int read_repl_line(const joy_vm_t *vm, char *buf, size_t max_len) {
    size_t len = 0;
    buf[0] = '\0';

    keypad(win_input, TRUE);
    while (1) {
        int max_x = getmaxx(win_input);
        int prompt_x = 1;
        mvwaddstr(win_input, 1, prompt_x, "joy> ");
        int text_start = prompt_x + 5;
        int avail = max_x - text_start - 1;

        /* Clear text area and render tail of buffer if line exceeds width */
        mvwhline(win_input, 1, text_start, ' ', avail);
        const char *visible = (len > (size_t)avail) ? (buf + len - avail) : buf;
        mvwaddstr(win_input, 1, text_start, visible);
        wmove(win_input, 1, text_start + (int)strlen(visible));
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
        if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (len > 0) {
                buf[--len] = '\0';
            }
        } else if (ch >= 32 && ch <= 126 && len + 1 < max_len) {
            buf[len++] = (char)ch;
            buf[len] = '\0';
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
        init_pair(1, COLOR_WHITE, COLOR_BLUE);  /* Banner */
        init_pair(2, COLOR_BLACK, COLOR_CYAN);  /* Stats bar */
        init_pair(3, COLOR_RED,   -1);          /* Errors */
        init_pair(4, COLOR_GREEN, -1);          /* Echoed input */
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
        draw_stats(vm);
    }

    /* Main REPL Loop */
    char line[INPUT_BUF_SIZE];
    while (read_repl_line(vm, line, sizeof(line))) {
        if (strlen(line) == 0) continue;

        if (strcmp(line, "quit") == 0 || strcmp(line, "exit") == 0) {
            break;
        }

        out_printf(4, "joy> %s\n", line);

        joy_status_t status = joy_execute_string(vm, line);
        if (status != JOY_OK) {
            out_printf(3, "Error: %s\n", joy_error_string(vm));
        }

        draw_stack(vm);
        draw_stats(vm);
    }

    /* Clean up PDCurses before exiting */
    endwin();

    joy_destroy(vm);
    jipc_mm_destroy(mm);
    return 0;
}
