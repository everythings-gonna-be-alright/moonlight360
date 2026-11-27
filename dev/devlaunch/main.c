/*
 * devlaunch: the console side of dev/devserver.py.
 *
 * devlaunch.txt beside the .xex: "<Mac IP> <port>", e.g. "192.168.1.20 7380". Optional further lines:
 *   noreboot            never reboot the console automatically
 *   home <path>         what Back starts instead of the dashboard, e.g. "home hdd:/Aurora/Aurora.xex" (for when
 *                       DashLaunch's Default is this launcher, so Back still gets to Aurora)
 *
 * The screen: a headline saying what is happening and what to press, the Mac, the network and the target, a short
 * menu (D-pad and A; the rarer items behind "More"), and the log's last lines (RB: the whole log). Shortcuts: X runs
 * the target, Y asks the server now, Back leaves for home (or the dashboard), B cancels a countdown. The server is
 * asked every 2 s by a thread of its own, so a Mac that is off never freezes the screen.
 *
 * On start it waits for the network (wait_for_network: as DashLaunch's Default it starts before the network is up,
 * and when the network won't come it starts itself over, as a fresh title gets XAM's network again), makes itself
 * DashLaunch's Default (make_default), uploads every *.log beside it (except its own), then shows the server's target.
 * Running the target downloads its files beside it and launches it, passing this .xex's path so the program comes
 * back here when it ends (app/src/platform/devreturn.c).
 *
 * Auto-run: when the manifest's "run" number differs from the last one run (kept in devlaunch.run beside the .xex),
 * it counts down 3 s (B cancels) and runs the target by itself. The number is saved before launching, so a program
 * that crashes or comes back never runs twice for one number.
 *
 * Auto-reboot: when the server can't be reached for about half a minute (the console's network dies under some
 * tests and only a reboot brings it back), it counts down 10 s (B cancels) and reboots the console. At most twice
 * in a row without reaching the server in between (kept in devlaunch.reboots), so a Mac that is simply off doesn't
 * make it reboot for ever.
 */
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <sys/socket.h>
#include <unistd.h>

#include "xsdk/gpu.h"
#include "xsdk/kernel.h"
#include "xsdk/net.h"
#include "xsdk/present.h"
#include "xsdk/text.h"
#include "xsdk/xam.h"

const XsdkNetworkLimits xsdk_network_limits = {
    .stream_sockets = 64, .datagram_sockets = 16, .receive_kb = 63, .send_kb = 63,
};

enum { MAX_FILES = 16 };
/* What a slow or failed wait for the network at boot saw (wait_for_network); uploaded with the other logs. */
#define NETBOOT_LOG "netboot.log"

static char server_ip[64];
static int server_port;
static bool auto_reboot = true;
static bool auto_run = true;
static char home_path[160];
static uint32_t width, height;
static bool boot_log_on;   /* say() also appends to netboot.log (wait_for_network) */

/* --- the screen ----------------------------------------------------------------------------------------------------
 * A grid of the font's 10x20 cells, 128 by 36 at 1280x720, kept two rows and four columns in from the edges for TVs
 * that crop. Left, the Status and Menu boxes; right, the Log box (RB widens it over the left for scrolling back). The
 * banner row under them says what is happening and what to press: a bar of colour while something runs, with its
 * progress at the right end. Boxes are the font's box-drawing characters, bars its full block. */

enum {
    CELL_W = XSDK_TEXT_CELL_WIDTH, CELL_H = XSDK_TEXT_CELL_HEIGHT,
    LEFT_COL = 4, LEFT_W = 58,                 /* status and menu */
    RIGHT_COL = 63, RIGHT_W = 62,              /* the log */
    FULL_W = RIGHT_COL + RIGHT_W - LEFT_COL,
    TOP_ROW = 4, STATUS_H = 9, MENU_ROW = TOP_ROW + STATUS_H, BOTTOM_ROW = 32,
    BANNER_ROW = 33, HINT_ROW = 34,
    LOG_COLS = RIGHT_W - 4, LOG_LINES = 256, LOG_SHOWN = BOTTOM_ROW - TOP_ROW - 1,
    BAR_CELLS = 24,
    LINE_BYTES = 256,
};

static const uint32_t
    COLOR_BACK = 0xFF0F1318, COLOR_BORDER = 0xFF39434E, COLOR_TEXT = 0xFFE6EAEE, COLOR_DIM = 0xFF8994A0,
    COLOR_FAINT = 0xFF4A545F, COLOR_TITLE = 0xFFFFFFFF, COLOR_ACCENT = 0xFFFF8A1E, COLOR_GOOD = 0xFF4CC38A,
    COLOR_BAD = 0xFFE5534B, COLOR_SELECT = 0xFFF2F4F6, COLOR_ON_SELECT = 0xFF0F1318;

static char log_lines[LOG_LINES][LOG_COLS * 3 + 1];   /* UTF-8, up to three bytes a cell */
static int log_count;                                  /* lines ever added; the ring holds the last LOG_LINES */
static bool log_view;                                  /* RB: the log box over the whole width */
static int log_scroll;                                 /* lines the log view is scrolled back */

/* The banner while something is happening (a download, a countdown, the wait for the network), with a dim hint
 * after it ("B cancel") and a progress bar at its right end, 0 to 1; below 0 for none. Empty: the idle sentence. */
static char banner[LINE_BYTES];
static char banner_hint[64];
static uint32_t banner_argb;
static float banner_progress = -1;

/* The network as the status lines show it. */
static char net_text[LINE_BYTES] = "not started";
static uint32_t net_argb = 0xFF4A545F;

static void set_banner(uint32_t argb, float progress, const char *hint, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));
static void set_banner(uint32_t argb, float progress, const char *hint, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vsnprintf(banner, sizeof banner, fmt, args);
    va_end(args);
    snprintf(banner_hint, sizeof banner_hint, "%s", hint ? hint : "");
    banner_argb = argb;
    banner_progress = progress;
}

static void clear_banner(void)
{
    banner[0] = 0;
    banner_progress = -1;
}

static void set_net(uint32_t argb, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void set_net(uint32_t argb, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vsnprintf(net_text, sizeof net_text, fmt, args);
    va_end(args);
    net_argb = argb;
}

/* The bytes of the first cells UTF-8 characters of text (all of it if shorter). */
static size_t utf8_prefix(const char *text, int cells)
{
    size_t i = 0;
    for (int c = 0; text[i] && c < cells; c++) {
        i++;
        while ((text[i] & 0xC0) == 0x80)
            i++;
    }
    return i;
}

static int utf8_cells(const char *text)
{
    int cells = 0;
    for (; *text; text++)
        cells += (*text & 0xC0) != 0x80;
    return cells;
}

static void log_add(const char *line)
{
    /* Wrapped at the log's width, continuation lines indented. */
    bool first = true;
    do {
        const int room = first ? LOG_COLS : LOG_COLS - 2;
        size_t n = utf8_prefix(line, room);
        if (line[n]) {   /* cut at the last space that fits, unless that leaves too little */
            size_t space = n;
            while (space > 0 && line[space] != ' ')
                space--;
            if (space > n / 2)
                n = space + 1;
        }
        snprintf(log_lines[log_count % LOG_LINES], sizeof log_lines[0], "%s%.*s", first ? "" : "  ", (int)n, line);
        log_count++;
        line += n;
        first = false;
    } while (*line);
}

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
    char line[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof line, fmt, args);
    va_end(args);
    printf("%s\n", line);
    if (boot_log_on) {   /* line by line: the wait may end in a power-off or in Aurora, not in this code */
        FILE *f = fopen(NETBOOT_LOG, "a");
        if (f) {
            fprintf(f, "%s\n", line);
            fclose(f);
        }
    }
    log_add(line);
}

static void put(int col, int row, uint32_t argb, const char *text)
{
    xsdk_text_draw(col * CELL_W, row * CELL_H, 1, argb, text);
}

/* text cut to cells, with "…" when cut. */
static void put_fit(int col, int row, int cells, uint32_t argb, const char *text)
{
    char line[LINE_BYTES * 3];
    if (utf8_cells(text) <= cells)
        snprintf(line, sizeof line, "%s", text);
    else
        snprintf(line, sizeof line, "%.*s…", (int)utf8_prefix(text, cells - 1), text);
    put(col, row, argb, line);
}

/* A line of cells of one character (UTF-8), e.g. a bar of full blocks. */
static void repeat(int col, int row, int cells, uint32_t argb, const char *ch)
{
    char line[128 * 3 + 1];
    const size_t n = strlen(ch);
    size_t at = 0;
    for (int i = 0; i < cells && at + n < sizeof line; i++, at += n)
        memcpy(&line[at], ch, n);
    line[at] = 0;
    put(col, row, argb, line);
}

static void box(int col, int row, int w, int h, const char *title)
{
    const int gap = title ? utf8_cells(title) + 2 : 0;   /* the title sits in a gap of the top edge */
    repeat(col + 1, row, 1, COLOR_BORDER, "─");
    repeat(col + 2 + gap, row, w - 3 - gap, COLOR_BORDER, "─");
    repeat(col + 1, row + h - 1, w - 2, COLOR_BORDER, "─");
    put(col, row, COLOR_BORDER, "┌");
    put(col + w - 1, row, COLOR_BORDER, "┐");
    put(col, row + h - 1, COLOR_BORDER, "└");
    put(col + w - 1, row + h - 1, COLOR_BORDER, "┘");
    char side[40 * 4];
    size_t at = 0;
    for (int i = 1; i < h - 1 && at + 5 < sizeof side; i++) {
        memcpy(&side[at], "│\n", 4);
        at += 4;
    }
    side[at] = 0;
    put(col, row + 1, COLOR_BORDER, side);
    put(col + w - 1, row + 1, COLOR_BORDER, side);
    if (title) {
        char label[64];
        snprintf(label, sizeof label, " %s ", title);
        put(col + 2, row, COLOR_ACCENT, label);
    }
}

/* text cut to cells from the left, with "…" when cut: for paths, whose end says most. */
static void put_fit_tail(int col, int row, int cells, uint32_t argb, const char *text)
{
    char line[LINE_BYTES * 3];
    const int over = utf8_cells(text) - cells;
    if (over <= 0)
        snprintf(line, sizeof line, "%s", text);
    else
        snprintf(line, sizeof line, "…%s", text + utf8_prefix(text, over + 1));
    put(col, row, argb, line);
}

/* The menu: a short list, and the rarer and riskier items behind "More". */
typedef enum {
    ITEM_RUN, ITEM_UPLOAD, ITEM_AUTORUN, ITEM_MORE,
    ITEM_REFRESH, ITEM_AUTOREBOOT, ITEM_NET_RESTART, ITEM_RELAUNCH, ITEM_REBOOT,   /* behind More */
    ITEM_HOME, ITEMS
} Item;
static Item selected = ITEM_RUN;
static bool more_open;

static bool item_hidden(Item item)
{
    return !more_open && item > ITEM_MORE && item < ITEM_HOME;
}

/* The next shown item from selected, by step (1 down, -1 up), wrapping round. */
static Item step_item(Item from, int step)
{
    Item item = from;
    do
        item = (Item)((item + ITEMS + step) % ITEMS);
    while (item_hidden(item));
    return item;
}

/* The server, as the polling thread last saw it. Main reads a copy under the lock. */
typedef struct {
    long run;
    char args[256];
    char target[64];
    char launch[64];
    char files[MAX_FILES][64];
    long sizes[MAX_FILES];
    int count;
} Manifest;

typedef struct {
    bool have;            /* m is a manifest the server sent */
    bool reached;         /* the last ask got an answer */
    unsigned asked;       /* asks so far, answered or not */
    int failures;         /* unanswered asks in a row */
    Manifest m;
} Server;

static pthread_mutex_t server_lock = PTHREAD_MUTEX_INITIALIZER;
static Server server;
static volatile bool ask_now;      /* Y: ask without waiting out the 2 s */
static volatile bool asking_paused;

static Server server_copy(void)
{
    pthread_mutex_lock(&server_lock);
    Server s = server;
    pthread_mutex_unlock(&server_lock);
    return s;
}

static long last_run(void);

/* A status line: a label, a coloured dot, the text, and dim words after it. */
static void status_line(int row, const char *label, uint32_t dot, const char *text, const char *dim)
{
    const int value = LEFT_COL + 13, room = LEFT_W - 15;
    put(LEFT_COL + 2, row, COLOR_DIM, label);
    put(value, row, dot, "●");
    put_fit(value + 2, row, room - 2, COLOR_TEXT, text);
    const int used = utf8_cells(text) + 4;
    if (dim && dim[0] && used < room - 4)
        put_fit(value + used, row, room - used, COLOR_DIM, dim);
}

static void draw_status(const Server *s)
{
    char text[LINE_BYTES + 64], more[LINE_BYTES + 64];
    int row = TOP_ROW + 1;
    box(LEFT_COL, TOP_ROW, LEFT_W, STATUS_H, "Status");
    if (!server_ip[0]) {
        status_line(row, "Server", COLOR_BAD, "no devlaunch.txt", NULL);
    } else {
        snprintf(text, sizeof text, "%s:%d", server_ip, server_port);
        if (s->reached)
            snprintf(more, sizeof more, "answering");
        else if (s->asked)
            snprintf(more, sizeof more, "no answer for %d s", s->failures * 2);
        else
            snprintf(more, sizeof more, "not asked yet");
        status_line(row, "Server", !s->asked ? COLOR_FAINT : s->reached ? COLOR_GOOD : COLOR_BAD, text, more);
    }
    row++;
    status_line(row, "Network", net_argb, net_text, NULL);
    row += 2;
    if (s->have) {
        const bool fresh = s->m.run != last_run();
        snprintf(more, sizeof more, "run %ld%s", s->m.run, fresh ? ", not run yet" : "");
        status_line(row, "Target", fresh ? COLOR_ACCENT : COLOR_GOOD, s->m.target, more);
        long bytes = 0;
        for (int i = 0; i < s->m.count; i++)
            bytes += s->m.sizes[i];
        snprintf(text, sizeof text, "%d file%s, %.1f MB%s%s", s->m.count, s->m.count == 1 ? "" : "s",
                 bytes / 1048576.0, s->m.args[0] ? " · " : "", s->m.args);
        put_fit(LEFT_COL + 15, row + 1, LEFT_W - 17, COLOR_DIM, text);
    } else {
        status_line(row, "Target", COLOR_FAINT, "—", NULL);
    }
    row += 3;
    put(LEFT_COL + 2, row, COLOR_DIM, "Home");
    put_fit_tail(LEFT_COL + 15, row, LEFT_W - 17, home_path[0] ? COLOR_TEXT : COLOR_DIM,
                 home_path[0] ? home_path : "the dashboard");
}

static int reboots_in_a_row(void);
enum { MAX_REBOOTS_IN_A_ROW = 2 };

static void item_text(Item item, const Server *s, char *text, size_t size)
{
    switch (item) {
    case ITEM_RUN:
        snprintf(text, size, s->have ? "Run %s" : "Run%s", s->have ? s->m.target : " (no target yet)");
        break;
    case ITEM_UPLOAD:
        snprintf(text, size, "Upload logs");
        break;
    case ITEM_AUTORUN:
        snprintf(text, size, "Auto-run new builds      %s", auto_run ? "on" : "off");
        break;
    case ITEM_MORE:
        snprintf(text, size, more_open ? "Less" : "More…");
        break;
    case ITEM_REFRESH:
        snprintf(text, size, "Ask the Mac again");
        break;
    case ITEM_AUTOREBOOT:
        snprintf(text, size, "Auto-reboot when dead    %s", !auto_reboot ? "off"
                 : reboots_in_a_row() >= MAX_REBOOTS_IN_A_ROW ? "paused" : "on");
        break;
    case ITEM_NET_RESTART:
        snprintf(text, size, "Restart the network");
        break;
    case ITEM_RELAUNCH:
        snprintf(text, size, "Restart the launcher");
        break;
    case ITEM_REBOOT:
        snprintf(text, size, "Reboot the console");
        break;
    case ITEM_HOME:
    default:
        if (home_path[0]) {   /* home's name: its file's, without .xex */
            const char *name = home_path + strlen(home_path);
            while (name > home_path && name[-1] != '\\' && name[-1] != '/')
                name--;
            snprintf(text, size, "Exit to %.*s", (int)strcspn(name, "."), name);
        } else {
            snprintf(text, size, "Exit to the dashboard");
        }
        break;
    }
}

static const char *const ITEM_HELP[ITEMS] = {
    [ITEM_RUN] = "Downloads the target's files and starts it.",
    [ITEM_UPLOAD] = "Sends every .log beside the launcher to the Mac.",
    [ITEM_AUTORUN] = "Starts each new run (devserver.py --bump) by itself.",
    [ITEM_MORE] = "Network, reboot and the other rarer tools.",
    [ITEM_REFRESH] = "Asks dev/devserver.py for its target now.",
    [ITEM_AUTOREBOOT] = "Reboots when the Mac stops answering for ~30 s.",
    [ITEM_NET_RESTART] = "Starts XAM's network over, as a new title would.",
    [ITEM_RELAUNCH] = "Starts the launcher again: a fresh network start.",
    [ITEM_REBOOT] = "Reboots the console after 10 s; B cancels.",
    [ITEM_HOME] = "Leaves for home in devlaunch.txt, else the dashboard.",
};

static void draw_menu(const Server *s)
{
    char text[LINE_BYTES];
    box(LEFT_COL, MENU_ROW, LEFT_W, BOTTOM_ROW - MENU_ROW + 1, "Menu");
    int row = MENU_ROW + 2;
    for (int i = 0; i < ITEMS; i++) {
        const Item item = (Item)i;
        if (item_hidden(item))
            continue;
        if (item == ITEM_HOME)
            row++;   /* a row apart, so a slip of the D-pad doesn't leave */
        item_text(item, s, text, sizeof text);
        const bool inner = item > ITEM_MORE && item < ITEM_HOME;
        const bool on = item == selected;
        const bool off = item == ITEM_RUN && !s->have;
        if (on) {
            repeat(LEFT_COL + 2, row, LEFT_W - 4, COLOR_SELECT, "█");
            put(LEFT_COL + 1, row, COLOR_ACCENT, "▐");
        }
        const char *key = item == ITEM_RUN ? "X" : item == ITEM_REFRESH ? "Y" : item == ITEM_HOME ? "Back" : "";
        put_fit(LEFT_COL + 4 + (inner ? 2 : 0), row, LEFT_W - 12, on ? COLOR_ON_SELECT : off ? COLOR_FAINT : COLOR_TEXT,
                text);
        if (key[0])
            put(LEFT_COL + LEFT_W - 3 - (int)strlen(key), row, on ? COLOR_ON_SELECT : COLOR_DIM, key);
        row++;
    }
    repeat(LEFT_COL + 2, BOTTOM_ROW - 2, LEFT_W - 4, COLOR_BORDER, "┄");
    put_fit(LEFT_COL + 2, BOTTOM_ROW - 1, LEFT_W - 4, COLOR_DIM, ITEM_HELP[selected]);
}

static uint32_t log_color(const char *line, uint32_t normal)
{
    return strstr(line, "FAIL") || strstr(line, "failed") || strstr(line, "No answer") ? COLOR_BAD : normal;
}

/* The log box: on the right, or over the whole width scrolled back log_scroll lines (RB). */
static void draw_log(void)
{
    const int col = log_view ? LEFT_COL : RIGHT_COL, w = log_view ? FULL_W : RIGHT_W;
    box(col, TOP_ROW, w, BOTTOM_ROW - TOP_ROW + 1, log_view ? "Log · ↑↓ scroll" : "Log");
    const int kept = log_count < LOG_LINES ? log_count : LOG_LINES;
    if (!log_view)
        log_scroll = 0;
    if (log_scroll > kept - LOG_SHOWN)
        log_scroll = kept - LOG_SHOWN > 0 ? kept - LOG_SHOWN : 0;
    const int last = log_count - log_scroll;
    const int first = last - LOG_SHOWN > log_count - kept ? last - LOG_SHOWN : log_count - kept;
    for (int i = first; i < last; i++) {
        const char *line = log_lines[i % LOG_LINES];
        put(col + 2, TOP_ROW + 1 + (i - first), log_color(line, i == log_count - 1 ? COLOR_TEXT : COLOR_DIM), line);
    }
    if (log_scroll) {
        char more[32];
        snprintf(more, sizeof more, " ▾ %d more ", log_scroll);
        put(col + w - 3 - utf8_cells(more), BOTTOM_ROW, COLOR_ACCENT, more);
    }
}

/* The headline when nothing is happening: what the launcher is doing by itself, and what to press. */
static void idle_headline(const Server *s, char *text, size_t size, uint32_t *argb)
{
    *argb = COLOR_DIM;
    if (!server_ip[0]) {
        snprintf(text, size, "Put \"<Mac IP> <port>\" in devlaunch.txt beside the launcher.");
        *argb = COLOR_BAD;
    } else if (!s->asked) {
        snprintf(text, size, "Looking for the Mac…");
    } else if (!s->reached) {
        snprintf(text, size, "The Mac doesn't answer. Is dev/devserver.py running?");
        *argb = COLOR_BAD;
    } else if (auto_run) {
        snprintf(text, size, "Ready. New builds from the Mac start by themselves.");
    } else {
        snprintf(text, size, "Ready. X runs %s.", s->m.target);
    }
}

static void draw_banner(const Server *s)
{
    char text[LINE_BYTES + 80];
    if (!banner[0]) {   /* nothing running: the idle sentence, plain */
        uint32_t argb;
        idle_headline(s, text, sizeof text, &argb);
        put_fit(LEFT_COL + 2, BANNER_ROW, FULL_W - 4, argb, text);
        return;
    }
    repeat(LEFT_COL, BANNER_ROW, FULL_W, banner_argb, "█");
    const int bar = banner_progress >= 0 ? BAR_CELLS + 2 : 0;
    snprintf(text, sizeof text, "%s%s%s", banner, banner_hint[0] ? "    " : "", banner_hint);
    put_fit(LEFT_COL + 2, BANNER_ROW, FULL_W - 4 - bar, COLOR_ON_SELECT, text);
    if (bar) {   /* a gauge drawn on the bar in dark: done heavy, the rest light, then the percentage */
        const float p = banner_progress > 1 ? 1 : banner_progress;
        const int done = (int)(p * (BAR_CELLS - 5) + 0.5f), at = LEFT_COL + FULL_W - 2 - BAR_CELLS;
        repeat(at, BANNER_ROW, BAR_CELLS - 5, 0x80000000, "─");
        repeat(at, BANNER_ROW, done, COLOR_ON_SELECT, "━");
        snprintf(text, sizeof text, "%3d%%", (int)(p * 100 + 0.5f));
        put(at + BAR_CELLS - 4, BANNER_ROW, COLOR_ON_SELECT, text);
    }
}

static void draw(void)
{
    uint32_t address;
    if (!NT_SUCCESS(xsdk_present_begin(&address, 5000)))
        return;
    xsdk_gpu_set_target(width, height);
    const Server s = server_copy();

    xsdk_text_draw(LEFT_COL * CELL_W, 1 * CELL_H, 2, COLOR_TITLE, "Moonlight 360");
    xsdk_text_draw((LEFT_COL + 28) * CELL_W, 1 * CELL_H + 18, 1, COLOR_ACCENT, "dev launcher");
    put(RIGHT_COL + RIGHT_W - 27, 2, COLOR_DIM, "build " __DATE__ " " __TIME__);
    if (!log_view) {
        draw_status(&s);
        draw_menu(&s);
    }
    draw_log();
    draw_banner(&s);
    put(LEFT_COL, HINT_ROW, COLOR_DIM, log_view ? "↑↓ scroll   RB or B back"
        : "↑↓ move   A choose   X run   Y ask again   RB log   Back exit");
    xsdk_gpu_resolve(address, width, height, COLOR_BACK);
    xsdk_present_end();
}

static void close_screen(void)
{
    xsdk_present_close();
    xsdk_text_close();
    xsdk_gpu_close();
}

static bool open_screen(void)
{
    return NT_SUCCESS(xsdk_gpu_open()) && NT_SUCCESS(xsdk_text_open()) &&
           NT_SUCCESS(xsdk_present_open(XSDK_DISPLAY_720P, 2, 1, &width, &height));
}

/* --- HTTP/1.0 over a plain socket ---------------------------------------------------------------------------------- */

static volatile int connect_errno;   /* why the last http_open failed: errno, negated when socket() failed */

static int http_open(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        connect_errno = -errno;
        return -1;
    }
    struct timeval tv = { .tv_sec = 10 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(server_port) };
    inet_pton(AF_INET, server_ip, &a.sin_addr);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) != 0) {
        connect_errno = errno;
        close(fd);
        return -1;
    }
    connect_errno = 0;
    return fd;
}

static int send_all(int fd, const void *data, size_t size)
{
    const char *p = data;
    while (size) {
        ssize_t n = send(fd, p, size, 0);
        if (n <= 0)
            return -1;
        p += n;
        size -= (size_t)n;
    }
    return 0;
}

/* Sends the request line and headers (a body, if any, follows with send_all). */
static int http_start(int fd, const char *method, const char *path, size_t body_bytes)
{
    char request[512];
    snprintf(request, sizeof request, "%s %s HTTP/1.0\r\nHost: %s\r\nContent-Length: %u\r\n\r\n", method, path,
             server_ip, (unsigned)body_bytes);
    return send_all(fd, request, strlen(request));
}

static int http_read_head(int fd, long *content_length)
{
    char head[2048];
    size_t n = 0;
    while (n + 1 < sizeof head) {
        if (recv(fd, &head[n], 1, 0) != 1)
            return -1;
        n++;
        if (n >= 4 && !memcmp(&head[n - 4], "\r\n\r\n", 4))
            break;
    }
    head[n] = 0;
    int status = 0;
    sscanf(head, "HTTP/%*s %d", &status);
    char *cl = strstr(head, "Content-Length:");
    *content_length = cl ? strtol(cl + 15, NULL, 10) : -1;
    return status;
}

/* GET into memory (out_size bytes at most, zero-terminated). Returns the status or -1. */
static int http_get_text(const char *path, char *out, size_t out_size)
{
    int fd = http_open();
    if (fd < 0)
        return -1;
    long length;
    if (http_start(fd, "GET", path, 0) != 0) {
        close(fd);
        return -1;
    }
    int status = http_read_head(fd, &length);
    size_t got = 0;
    ssize_t n;
    while (got + 1 < out_size && (n = recv(fd, out + got, out_size - 1 - got, 0)) > 0)
        got += (size_t)n;
    out[got] = 0;
    close(fd);
    return status;
}

static void download_progress(const char *file, long got, long length);

/* GET into a file, through a temporary name. Returns bytes written or -1. */
static long http_get_file(const char *path, const char *file)
{
    int fd = http_open();
    if (fd < 0)
        return -1;
    long length;
    if (http_start(fd, "GET", path, 0) != 0 || http_read_head(fd, &length) != 200) {
        close(fd);
        return -1;
    }
    char temp[128];
    snprintf(temp, sizeof temp, "%s.part", file);
    FILE *f = fopen(temp, "wb");
    if (!f) {
        close(fd);
        return -1;
    }
    static char buf[64 * 1024];
    long total = 0, shown = 0;
    ssize_t n;
    while ((n = recv(fd, buf, sizeof buf, 0)) > 0) {
        fwrite(buf, 1, (size_t)n, f);
        total += n;
        if (total - shown >= 512 * 1024) {
            download_progress(file, total, length);
            shown = total;
        }
    }
    fclose(f);
    close(fd);
    if (length >= 0 && total != length) {
        remove(temp);
        return -1;
    }
    remove(file);
    if (rename(temp, file) != 0)
        return -1;
    return total;
}

static int http_post_file(const char *path, const char *file)
{
    FILE *f = fopen(file, "rb");
    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *data = malloc(size > 0 ? (size_t)size : 1);
    size_t got = data ? fread(data, 1, (size_t)size, f) : 0;
    fclose(f);
    int fd = data ? http_open() : -1;
    long length;
    int status = -1;
    if (fd >= 0 && http_start(fd, "POST", path, got) == 0 && send_all(fd, data, got) == 0)
        status = http_read_head(fd, &length);
    if (fd >= 0)
        close(fd);
    free(data);
    return status;
}

/* --- the launcher ------------------------------------------------------------------------------------------------ */

static void upload_logs(void)
{
    DIR *dir = opendir(".");
    if (!dir) {
        say("cannot list this folder (errno %d)", errno);
        return;
    }
    struct dirent *e;
    int uploaded = 0;
    while ((e = readdir(dir))) {
        size_t n = strlen(e->d_name);
        if (n < 5 || strcasecmp(e->d_name + n - 4, ".log") || !strcasecmp(e->d_name, "devlaunch.log") ||
            e->d_name[0] == '.')
            continue;
        set_banner(COLOR_TEXT, -1, NULL, "Uploading %s…", e->d_name);
        draw();
        char path[300];
        snprintf(path, sizeof path, "/logs/%s", e->d_name);
        int status = http_post_file(path, e->d_name);
        say("uploaded %s: %s", e->d_name, status == 200 ? "ok" : "FAILED");
        uploaded += status == 200;
        if (status == 200 && !strcasecmp(e->d_name, NETBOOT_LOG))
            remove(NETBOOT_LOG);   /* told: the next slow start begins a new one */
    }
    closedir(dir);
    clear_banner();
    if (!uploaded)
        say("no logs to upload");
}

static int fetch_manifest(Manifest *m)
{
    char text[4096];
    int status = http_get_text("/manifest", text, sizeof text);
    if (status != 200)
        return -1;
    memset(m, 0, sizeof *m);
    char *save = NULL;
    for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (!strncmp(line, "args ", 5))
            snprintf(m->args, sizeof m->args, "%s", line + 5);
        else if (!strncmp(line, "run ", 4))
            m->run = strtol(line + 4, NULL, 10);
        else if (!strncmp(line, "target ", 7))
            snprintf(m->target, sizeof m->target, "%s", line + 7);
        else if (!strncmp(line, "launch ", 7))
            snprintf(m->launch, sizeof m->launch, "%s", line + 7);
        else if (!strncmp(line, "file ", 5) && m->count < MAX_FILES &&
                 sscanf(line + 5, "%63s %ld", m->files[m->count], &m->sizes[m->count]) == 2)
            m->count++;
    }
    return m->launch[0] ? 0 : -1;
}

/* The thread that asks the server: every 2 s, or at once after Y. A connect to a Mac that is off can take seconds,
 * which is why this isn't on the drawing thread. */
static void *ask_server(void *unused)
{
    (void)unused;
    for (;;) {
        if (!asking_paused) {
            Manifest fresh;
            const bool ok = fetch_manifest(&fresh) == 0;
            pthread_mutex_lock(&server_lock);
            server.asked++;
            server.reached = ok;
            server.failures = ok ? 0 : server.failures + 1;
            if (ok) {
                server.m = fresh;
                server.have = true;
            }
            pthread_mutex_unlock(&server_lock);
        }
        for (int i = 0; i < 20 && !ask_now; i++)
            usleep(100 * 1000);
        ask_now = false;
    }
    return NULL;
}

#define RUN_STATE "devlaunch.run"

static long last_run(void)
{
    long run = -1;
    FILE *f = fopen(RUN_STATE, "r");
    if (f) {
        if (fscanf(f, "%ld", &run) != 1)
            run = -1;
        fclose(f);
    }
    return run;
}

static void save_run(long run)
{
    FILE *f = fopen(RUN_STATE, "w");
    if (f) {
        fprintf(f, "%ld\n", run);
        fclose(f);
    }
}

static void download_progress(const char *file, long got, long length)
{
    if (length > 0)
        set_banner(COLOR_TEXT, (float)got / (float)length, NULL, "Downloading %s · %.1f of %.1f MB", file,
                   got / 1048576.0, length / 1048576.0);
    else
        set_banner(COLOR_TEXT, -1, NULL, "Downloading %s · %.1f MB", file, got / 1048576.0);
    draw();
}

static void download_and_launch(const Manifest *m)
{
    save_run(m->run);   /* before anything can crash: one launch per run number */
    asking_paused = true;
    for (int i = 0; i < m->count; i++) {
        say("Downloading %s...", m->files[i]);
        download_progress(m->files[i], 0, m->sizes[i]);
        char path[128];
        snprintf(path, sizeof path, "/files/%s", m->files[i]);
        long got = http_get_file(path, m->files[i]);
        if (got < 0) {
            say("Download of %s FAILED. Try again from the menu.", m->files[i]);
            clear_banner();
            asking_paused = false;
            return;
        }
    }
    char game_path[128];
    snprintf(game_path, sizeof game_path, "game:\\%s", m->launch);
    const char *self = ExLoadedImageName ? ExLoadedImageName : "";
    /* Launch data: this launcher's path (to come back to), a NUL, then the server's test arguments if any. */
    static char data[XSDK_LAUNCH_DATA_MAX_BYTES];
    size_t self_len = strlen(self) + 1, args_len = strlen(m->args) + 1;
    if (self_len + args_len > sizeof data)
        args_len = 0;
    memcpy(data, self, self_len);
    memcpy(data + self_len, m->args, args_len);
    say("Launching %s%s%s...", m->launch, m->args[0] ? " with " : "", m->args);
    set_banner(COLOR_GOOD, 1, NULL, "Starting %s…", m->launch);
    draw();
    close_screen();
    fflush(stdout);
    xsdk_launch(game_path, data, self_len + args_len);
    /* Only on failure: */
    printf("launch of %s failed (errno %d)\n", game_path, errno);
    exit(1);
}

#define REBOOT_STATE "devlaunch.reboots"
enum { FAILURES_BEFORE_REBOOT = 3, REBOOT_COUNTDOWN_FRAMES = 600 };

static int reboots_in_a_row(void)
{
    int n = 0;
    FILE *f = fopen(REBOOT_STATE, "r");
    if (f) {
        if (fscanf(f, "%d", &n) != 1)
            n = 0;
        fclose(f);
    }
    return n;
}

static void set_reboots_in_a_row(int n)
{
    FILE *f = fopen(REBOOT_STATE, "w");
    if (f) {
        fprintf(f, "%d\n", n);
        fclose(f);
    }
}

/* Reboots the console: xboxkrnl's HalReturnToFirmware, ordinal 0x28 (xsdk SCOPE.md, from Xenia's export table),
 * with routine 1, HalRebootRoutine (the value Xenia's xboxkrnl_hal.cc expects). Looked up at run time, as xsdk
 * has no import for it. Returns only if the lookup fails. */
static void reboot_console(void)
{
    HANDLE kernel = 0;
    void *address = NULL;
    uint32_t found = XexGetModuleHandle("xboxkrnl.exe", &kernel);
    NTSTATUS status = found == 0 ? XexGetProcedureAddress(kernel, 0x28, &address) : (NTSTATUS)found;
    printf("reboot: XexGetModuleHandle 0x%08X, XexGetProcedureAddress 0x%08X, address %p\n", (unsigned)found,
           (unsigned)status, address);
    fflush(stdout);
    if (found != 0 || !NT_SUCCESS(status) || !address)
        return;
    close_screen();
    ((void (*)(uint32_t))address)(1);
}

/* ---- starting over ----
 * A title's start is what brings XAM's network up for it, and xsdk starts its sockets once per title and keeps a
 * failed start (third_party/xsdk/src/socket.c, start_network under pthread_once): once that failed, no socket works
 * until the title starts again. Starting this launcher over is that fresh start. Its launch data counts the tries,
 * so a network that never comes doesn't make it start over for ever. */
#define RESTART_MARK "devlaunch:restart="
enum { MAX_RESTARTS = 3 };
static int restarts;   /* how many times in a row this launcher started itself over for the network */

static void read_restarts(void)
{
    char data[64] = { 0 };
    const size_t n = xsdk_launch_data(data, sizeof data - 1);
    data[n < sizeof data ? n : sizeof data - 1] = 0;
    if (!strncmp(data, RESTART_MARK, strlen(RESTART_MARK)))
        restarts = atoi(data + strlen(RESTART_MARK));
}

static void restart_launcher(const char *why)
{
    const char *self = ExLoadedImageName ? ExLoadedImageName : "";
    const char *slash = strrchr(self, '\\');
    char path[128], data[64];
    snprintf(path, sizeof path, "game:\\%s", slash ? slash + 1 : self);
    const int n = snprintf(data, sizeof data, RESTART_MARK "%d", restarts + 1) + 1;
    say("Starting the launcher over (%s), try %d of %d...", why, restarts + 1, MAX_RESTARTS);
    set_banner(COLOR_ACCENT, -1, NULL, "Starting the launcher over: %s", why);
    draw();
    close_screen();
    fflush(stdout);
    xsdk_launch(path, data, (size_t)n);
    /* Only on failure: */
    if (!open_screen())
        exit(1);
    clear_banner();
    say("Starting %s FAILED (errno %d)", path, errno);
}

/* ---- the network at boot ----
 * As DashLaunch's Default this starts with the console: the link and the address can take a while to come up, and
 * talking to the Mac before then only fails (and used to count toward an automatic reboot). So it waits, showing why,
 * for up to NETWORK_WAIT_FRAMES, then goes on either way.
 *
 * On Wi-Fi the network has been seen to stay down here until Aurora was started once (2026-11-24). Two causes fit,
 * and each gets its cure: xsdk's start failed and is kept (the launcher starts itself over at once), or XAM's network
 * came up too late for this title (XAM's network is started over a few times, then the launcher itself). What it saw
 * goes to netboot.log, which goes to the Mac with the next upload. */
enum {
    NETWORK_WAIT_FRAMES = 120 * 60,
    BOOT_LOG_FROM_FRAMES = 3 * 60,    /* a wait this long is worth a netboot.log */
    STACK_FAILED_FRAMES = 4 * 60,     /* xsdk's start failed for this long: start the launcher over */
    POKE_FRAMES = 12 * 60,            /* a datagram sent, in case the stack waits for a first use */
    FIRST_KICK_FRAMES = 20 * 60,      /* the network started over: plain, with the "bypass security" flag, plain */
    KICK_EVERY_FRAMES = 10 * 60,
    RESTART_FRAMES = 45 * 60,         /* still nothing: start the launcher over */
    UNREACHED_RESTART_FRAMES = 10 * 60, /* an address this long but no traffic: start the launcher over */
};
static bool network_waited;   /* the wait took long enough, or failed */
static bool leave_now;        /* Back while waiting: straight to home */

/* WSACleanup, XNetCleanup, XNetStartup, WSAStartup: what a title's start does (xsdk src/socket.c builds the 13-byte
 * XNetStartupParams the same way; its second byte is cfgFlags, 1 for XNET_STARTUP_BYPASS_SECURITY). */
static void restart_network(int try, uint8_t flags)
{
    const uint8_t params[13] = { [0] = 13, [1] = flags, [2] = xsdk_network_limits.datagram_sockets,
                                 [3] = xsdk_network_limits.stream_sockets, [4] = xsdk_network_limits.receive_kb,
                                 [5] = xsdk_network_limits.send_kb };
    static uint8_t wsadata[400];
    const int32_t wsa_cleanup = NetDll_WSACleanup(XNCALLER_TITLE);
    const int32_t xnet_cleanup = NetDll_XNetCleanup(XNCALLER_TITLE, NULL);
    const int32_t xnet_startup = NetDll_XNetStartup(XNCALLER_TITLE, params);
    const int32_t wsa_startup = NetDll_WSAStartup(XNCALLER_TITLE, 0x0202, wsadata);
    say("  network started again, try %d, flags %u (cleanup %d %d, startup %d %d)", try, (unsigned)flags,
        (int)wsa_cleanup, (int)xnet_cleanup, (int)xnet_startup, (int)wsa_startup);
}

/* One datagram to the server's discard port. */
static void poke_network(void)
{
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        say("  poke: no socket (errno %d)", errno);
        return;
    }
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(9) };
    inet_pton(AF_INET, server_ip, &to.sin_addr);
    const ssize_t sent = sendto(fd, "devlaunch", 9, 0, (struct sockaddr *)&to, sizeof to);
    say("  poke: a datagram to %s:9 gave %d (errno %d)", server_ip, (int)sent, sent < 0 ? errno : 0);
    close(fd);
}

/* The network now: -1 xsdk's start failed, 0 no link, 1 getting an address, 2 no address, 3 up. */
static int network_state(uint32_t *link, struct in_addr *address)
{
    *link = 0;
    address->s_addr = 0;
    if (xsdk_net_link(link) != 0)
        return -1;
    if (!(*link & XSDK_NET_LINK_ACTIVE))
        return 0;
    const int ret = xsdk_net_address(address);
    return ret == EAGAIN ? 1 : ret != 0 || !address->s_addr ? 2 : 3;
}

static const char *link_kind(uint32_t link)
{
    return link & 0x20 ? "Wi-Fi" : "Ethernet";
}

/* The status panel's network line, from network_state. */
static void show_network(int state, uint32_t link, struct in_addr address)
{
    char text[INET_ADDRSTRLEN];
    switch (state) {
    case 3:
        inet_ntop(AF_INET, &address, text, sizeof text);
        set_net(COLOR_GOOD, "%s · %s", text, link_kind(link));
        break;
    case 2:
        set_net(COLOR_BAD, "%s up, no address", link_kind(link));
        break;
    case 1:
        set_net(COLOR_ACCENT, "%s up, getting an address", link_kind(link));
        break;
    case 0:
        set_net(COLOR_BAD, "no link yet");
        break;
    default:
        set_net(COLOR_BAD, "network start failed");
        break;
    }
}

/* ---- testing the console's network stack ----
 * An address isn't a working stack: after a cold boot over Wi-Fi the console has shown its address while no traffic
 * got through at all, until Aurora had run once (2026-11-26). The fault is in the console, but the only way to see it
 * is real traffic, so the wait goes on until a TCP connection opens, to the Mac as the one host known to answer. A
 * refused one counts too: packets went both ways. Each try runs on its own thread, as a connect that gets no answer
 * takes about 20 s. */
enum { PROBE_IDLE, PROBE_RUNNING, PROBE_REACHED, PROBE_FAILED };
static volatile int probe_state = PROBE_IDLE;
static volatile int probe_errno;
static volatile int probe_ms;

static void *probe_server(void *unused)
{
    (void)unused;
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    const int fd = http_open();
    clock_gettime(CLOCK_MONOTONIC, &end);
    probe_ms = (int)((end.tv_sec - start.tv_sec) * 1000 + (end.tv_nsec - start.tv_nsec) / 1000000);
    probe_errno = fd >= 0 ? 0 : connect_errno;
    if (fd >= 0)
        close(fd);
    probe_state = fd >= 0 || probe_errno == ECONNREFUSED ? PROBE_REACHED : PROBE_FAILED;
    return NULL;
}

static bool start_probe(void)
{
    pthread_t thread;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64 * 1024);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    probe_state = PROBE_RUNNING;
    const bool ok = pthread_create(&thread, &attr, probe_server, NULL) == 0;
    pthread_attr_destroy(&attr);
    if (!ok)
        probe_state = PROBE_IDLE;
    return ok;
}

static const char *const STATE_TEXT[] = { "the network won't start", "no link yet (cable or Wi-Fi)",
                                          "link up, getting an address...", "link up, no address", "up" };

static bool wait_for_network(void)
{
    if (restarts)
        say("Started over for the network, try %d of %d", restarts, MAX_RESTARTS);
    say("Waiting for the network... (B: skip)");
    int last = -2, kicks = 0, address_frame = -1, probe_fails = 0, next_probe = 0;
    uint32_t last_link = ~0u, last_status = ~0u;
    for (int frame = 0; frame < NETWORK_WAIT_FRAMES; frame++) {
        uint32_t link;
        struct in_addr address;
        const int state = network_state(&link, &address);
        if (state == 3) {
            if (address_frame < 0) {
                char text[INET_ADDRSTRLEN];
                inet_ntop(AF_INET, &address, text, sizeof text);
                say("  %2d s: address %s, link 0x%02X (%s); testing traffic...", frame / 60, text, (unsigned)link,
                    link_kind(link));
                address_frame = frame;
            }
            if (probe_state == PROBE_REACHED) {
                char text[INET_ADDRSTRLEN];
                inet_ntop(AF_INET, &address, text, sizeof text);
                say("Network up: %s, link 0x%02X (%s), the Mac %s after %d s%s", text, (unsigned)link,
                    link_kind(link), probe_errno ? "refused (is devserver.py running?)" : "answered", frame / 60,
                    restarts ? " (after starting over)" : "");
                probe_state = PROBE_IDLE;
                show_network(state, link, address);
                clear_banner();
                network_waited = frame >= BOOT_LOG_FROM_FRAMES || restarts;
                return true;
            }
            if (probe_state == PROBE_FAILED) {
                probe_fails++;
                say("  %2d s: no traffic gets through, try %d: errno %d after %d ms", frame / 60, probe_fails,
                    probe_errno, probe_ms);
                probe_state = PROBE_IDLE;
                next_probe = frame + 2 * 60;
                /* First the stack started over inside this title, then a fresh title start: what going through
                 * Aurora does. */
                if (probe_fails == 1) {
                    kicks++;
                    restart_network(kicks, 0);
                }
                if (probe_fails >= 2 && frame - address_frame >= UNREACHED_RESTART_FRAMES && restarts < MAX_RESTARTS)
                    restart_launcher("an address, but no traffic gets through");
            }
            if (probe_state == PROBE_IDLE && frame >= next_probe)
                start_probe();
        }
        if (frame == BOOT_LOG_FROM_FRAMES && !boot_log_on) {
            /* Slow: from here every line also goes to netboot.log, after what the log has so far. */
            FILE *f = fopen(NETBOOT_LOG, "a");
            if (f) {
                fprintf(f, "---- a start of the launcher (build " __DATE__ " " __TIME__ ", restarts %d) ----\n",
                        restarts);
                const int first = log_count > LOG_LINES ? log_count - LOG_LINES : 0;
                for (int i = first; i < log_count; i++)
                    fprintf(f, "%s\n", log_lines[i % LOG_LINES]);
                fclose(f);
            }
            boot_log_on = true;
        }
        /* XAM's own answer, with its bits: 0 pending, 0x04 static, 0x08 DHCP, 0x20 a gateway, 0x40 DNS... */
        XNADDR raw = { 0 };
        const uint32_t status = state < 0 ? ~0u : NetDll_XNetGetTitleXnAddr(XNCALLER_TITLE, &raw);
        if (state != last || link != last_link || status != last_status) {
            say("  %2d s: %s (link 0x%02X, address status 0x%02X)", frame / 60, STATE_TEXT[state + 1],
                (unsigned)link, (unsigned)status);
            last = state;
            last_link = link;
            last_status = status;
        }
        show_network(state, link, address);
        char what[LINE_BYTES];
        snprintf(what, sizeof what, "%s", net_text);
        set_net(net_argb, "%s · %d s", what, frame / 60);
        if (state == 3)
            set_net(COLOR_ACCENT, "%s · no traffic yet", what);
        set_banner(COLOR_ACCENT, (float)frame / RESTART_FRAMES > 1 ? -1 : (float)frame / RESTART_FRAMES,
                   "B go on without it   Back exit",
                   state == 3 ? "Testing the network · %d s" : "Waiting for the network · %d s", frame / 60);
        if (state < 0 && frame >= STACK_FAILED_FRAMES && restarts < MAX_RESTARTS)
            restart_launcher("xsdk's network start failed");
        if (state >= 0 && state < 3 && frame == POKE_FRAMES)
            poke_network();
        if (state >= 0 && state < 3 && frame >= FIRST_KICK_FRAMES &&
            (frame - FIRST_KICK_FRAMES) % KICK_EVERY_FRAMES == 0 && kicks < 3) {
            kicks++;
            restart_network(kicks, kicks == 2 ? 1 : 0);
        }
        if (frame == RESTART_FRAMES && state < 3 && restarts < MAX_RESTARTS)
            restart_launcher("no network after 45 s");
        INPUT_STATE input = { 0 };
        const uint16_t buttons = XamInputGetState(0, 0, &input) == ERROR_SUCCESS ? input.gamepad.buttons : 0;
        if (buttons & INPUT_GAMEPAD_B) {
            say("  skipped with B after %d s", frame / 60);
            break;
        }
        if (buttons & INPUT_GAMEPAD_BACK) {
            clear_banner();
            leave_now = true;
            return false;
        }
        draw();
    }
    clear_banner();
    if (address_frame >= 0)
        say("The console has an address but no traffic gets through. Going on; if it stays so, Back to Aurora and "
            "start the launcher again.");
    else
        say("No network yet: going on. \"Restart the launcher\" in the menu tries again.");
    network_waited = true;
    return false;
}

/* ---- DashLaunch's Default: boot straight into this launcher ----
 * DashLaunch reads launch.ini from the first drive holding one, USB before the hard disk before internal storage
 * (consolemods.org, DashLaunch). Its Default names the program the console boots into, with DashLaunch's own drive
 * names. Those names aren't xsdk's, so rather than guess one, the launcher takes it from the Default already there:
 * it finds which drive holds that file, and if this .xex is on the same drive, points Default at it under the same
 * name. The old Default becomes "home" in devlaunch.txt, which Back starts. launch.ini is kept as
 * launch.ini.devlaunch.bak first, and a copy of the result goes to the Mac as launch_ini.log. */

typedef struct {
    const char *device;   /* as the kernel names it */
} Drive;

static const Drive drives[] = {
    { "\\Device\\Mass0" }, { "\\Device\\Mass1" }, { "\\Device\\Mass2" }, { "\\Device\\Harddisk0\\Partition1" },
    { "\\Device\\BuiltInMuUsb\\Storage" }, { "\\Device\\BuiltInMuSfc" }, { "\\Device\\Mu0" }, { "\\Device\\Mu1" },
};
enum { DRIVES = sizeof drives / sizeof drives[0], INI_BYTES = 64 * 1024 };

static bool file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f)
        fclose(f);
    return f != NULL;
}

static void note(const char *line)
{
    FILE *f = fopen("launch_ini.log", "a");
    if (f) {
        fprintf(f, "%s\n", line);
        fclose(f);
    }
    say("%s", line);
}

/* The drive of a kernel path: its index, and where the rest starts (after the backslash). */
static int drive_of(const char *path, const char **rest)
{
    for (int i = 0; i < DRIVES; i++) {
        const size_t n = strlen(drives[i].device);
        if (!strncasecmp(path, drives[i].device, n) && path[n] == '\\') {
            *rest = path + n + 1;
            return i;
        }
    }
    return -1;
}

static void make_default(void)
{
    remove("launch_ini.log");
    char line[300];
    /* This launcher as Aurora starts it: devlaunch.xex beside this .xex, also while devlaunch_new.xex installs itself. */
    char self[200];
    snprintf(self, sizeof self, "%s", ExLoadedImageName ? ExLoadedImageName : "");
    char *slash = strrchr(self, '\\');
    if (slash)
        snprintf(slash + 1, sizeof self - (size_t)(slash + 1 - self), "devlaunch.xex");
    const char *self_rest;
    const int self_drive = drive_of(self, &self_rest);
    int ini_drive = -1;
    char ini_path[200];
    for (int i = 0; i < DRIVES && ini_drive < 0; i++) {
        snprintf(ini_path, sizeof ini_path, "%s\\launch.ini", drives[i].device);
        if (file_exists(ini_path))
            ini_drive = i;
    }
    if (ini_drive < 0 || self_drive < 0) {
        snprintf(line, sizeof line, "Default: %s; not changed", ini_drive < 0 ? "no launch.ini found" : "this launcher's drive isn't known");
        note(line);
        return;
    }
    static char ini[INI_BYTES + 1];
    FILE *f = fopen(ini_path, "rb");
    const size_t size = f ? fread(ini, 1, INI_BYTES, f) : 0;
    if (f)
        fclose(f);
    ini[size] = 0;

    /* The Default line: "Default = <drive>:\<path>", under [Paths]. */
    char *at = NULL;
    for (char *p = ini; *p;) {
        char *eol = p + strcspn(p, "\r\n");
        char *k = p;
        while (*k == ' ' || *k == '\t')
            k++;
        if (!strncasecmp(k, "Default", 7) && (k[7] == ' ' || k[7] == '\t' || k[7] == '=')) {
            at = p;
            break;
        }
        p = *eol ? eol + 1 : eol;
    }
    char value[200] = "";
    if (at) {
        const char *eq = strchr(at, '=');
        const char *eol = at + strcspn(at, "\r\n");
        if (eq && eq < eol) {
            eq++;
            while (*eq == ' ' || *eq == '\t')
                eq++;
            size_t n = (size_t)(eol - eq);
            while (n && (eq[n - 1] == ' ' || eq[n - 1] == '\t'))
                n--;
            snprintf(value, sizeof value, "%.*s", (int)n, eq);
        }
    }
    snprintf(line, sizeof line, "launch.ini: %s; Default now: %s", ini_path, value[0] ? value : "(none)");
    note(line);
    if (!value[0]) {
        note("Default: no Default line to learn DashLaunch's drive name from; not changed");
        return;
    }
    const char *colon = strchr(value, ':');
    if (!colon || colon[1] != '\\') {
        note("Default: not in DashLaunch's drive:\\path form; not changed");
        return;
    }
    if (strstr(value, self_rest) && !strcasecmp(value + strlen(value) - strlen(self_rest), self_rest)) {
        note("Default: already this launcher");
        return;
    }
    /* Which drive holds the current Default: that drive is the one its name stands for. */
    const char *default_rest = colon + 2;
    int default_drive = -1;
    char probe[300];
    for (int i = 0; i < DRIVES && default_drive < 0; i++) {
        snprintf(probe, sizeof probe, "%s\\%s", drives[i].device, default_rest);
        if (file_exists(probe))
            default_drive = i;
    }
    if (default_drive < 0) {
        note("Default: its program isn't on any drive found; not changed");
        return;
    }
    if (default_drive != self_drive) {
        snprintf(line, sizeof line, "Default: its program is on %s, this launcher on %s, whose DashLaunch name isn't "
                 "known; not changed", drives[default_drive].device, drives[self_drive].device);
        note(line);
        return;
    }
    char name[32];
    snprintf(name, sizeof name, "%.*s", (int)(colon - value), value);
    char new_value[220];
    snprintf(new_value, sizeof new_value, "%s:\\%s", name, self_rest);

    /* Back up once, then write the file with only Default's value changed. */
    char backup[220];
    snprintf(backup, sizeof backup, "%s.devlaunch.bak", ini_path);
    if (!file_exists(backup)) {
        FILE *b = fopen(backup, "wb");
        if (!b || fwrite(ini, 1, size, b) != size) {
            if (b)
                fclose(b);
            note("Default: could not write the backup; not changed");
            return;
        }
        fclose(b);
    }
    const char *eq = strchr(at, '=') + 1;
    while (*eq == ' ' || *eq == '\t')
        eq++;
    const char *eol = at + strcspn(at, "\r\n");
    char temp[220];
    snprintf(temp, sizeof temp, "%s.new", ini_path);
    FILE *o = fopen(temp, "wb");
    bool ok = o && fwrite(ini, 1, (size_t)(eq - ini), o) == (size_t)(eq - ini) &&
              fputs(new_value, o) >= 0 && fwrite(eol, 1, strlen(eol), o) == strlen(eol);
    if (o)
        ok = fclose(o) == 0 && ok;
    if (!ok || (remove(ini_path) != 0) || rename(temp, ini_path) != 0) {
        note("Default: writing launch.ini failed; the backup is beside it");
        return;
    }
    snprintf(line, sizeof line, "Default: now %s (was %s)", new_value, value);
    note(line);

    /* The old Default becomes home, as a kernel path xsdk launches, unless devlaunch.txt has one. */
    snprintf(probe, sizeof probe, "%s\\%s", drives[default_drive].device, default_rest);
    if (!home_path[0]) {
        FILE *t = fopen("devlaunch.txt", "a");
        if (t) {
            fprintf(t, "\nhome %s\n", probe);
            fclose(t);
            snprintf(home_path, sizeof home_path, "%.150s", probe);
            snprintf(line, sizeof line, "home: %s (Back starts it)", probe);
            note(line);
        }
    }
}

/* Updating the launcher itself: the server's "devlaunch" target sends it as devlaunch_new.xex, which on start
 * copies itself over devlaunch.xex (not running now), so Aurora's entry starts the new one from then on. */
static void install_self_if_new(void)
{
    const char *self = ExLoadedImageName ? ExLoadedImageName : "";
    const char *slash = strrchr(self, '\\');
    if (strcasecmp(slash ? slash + 1 : self, "devlaunch_new.xex"))
        return;
    FILE *in = fopen("devlaunch_new.xex", "rb");
    FILE *out = in ? fopen("devlaunch.xex.part", "wb") : NULL;
    bool ok = in && out;
    static char buf[64 * 1024];
    size_t n;
    while (ok && (n = fread(buf, 1, sizeof buf, in)) > 0)
        ok = fwrite(buf, 1, n, out) == n;
    if (in)
        fclose(in);
    if (out)
        fclose(out);
    if (ok) {
        remove("devlaunch.xex");
        ok = rename("devlaunch.xex.part", "devlaunch.xex") == 0;
    }
    say(ok ? "Launcher updated: devlaunch.xex is now this build." : "Launcher update FAILED (errno %d)", errno);
}

static void choose(Item item, const Server *s, int *reboot_countdown)
{
    switch (item) {
    case ITEM_RUN:
        if (s->have)
            download_and_launch(&s->m);
        else
            say("No target yet: is dev/devserver.py running on the Mac?");
        break;
    case ITEM_MORE:
        more_open = !more_open;
        break;
    case ITEM_REFRESH:
        say("Asking %s:%d...", server_ip, server_port);
        ask_now = true;
        break;
    case ITEM_UPLOAD:
        upload_logs();
        break;
    case ITEM_AUTORUN:
        auto_run = !auto_run;
        if (auto_run && s->have)
            save_run(s->m.run);   /* from the next run on, not whatever was bumped while it was off */
        say("Auto-run %s.", auto_run ? "on" : "off");
        break;
    case ITEM_AUTOREBOOT:
        auto_reboot = !auto_reboot;
        if (auto_reboot)
            set_reboots_in_a_row(0);
        say("Auto-reboot %s until the launcher starts again.", auto_reboot ? "on" : "off");
        break;
    case ITEM_NET_RESTART:
        restart_network(0, 0);
        ask_now = true;
        break;
    case ITEM_RELAUNCH:
        restarts = 0;
        restart_launcher("chosen in the menu");
        break;
    case ITEM_REBOOT:
        say("Rebooting the console in 10 s. B: cancel");
        *reboot_countdown = REBOOT_COUNTDOWN_FRAMES;
        break;
    case ITEM_HOME:
    default:
        leave_now = true;
        break;
    }
}

int main(void)
{
    if (!open_screen())
        return 1;
    say("build " __DATE__ " " __TIME__);
    read_restarts();
    install_self_if_new();
    FILE *f = fopen("devlaunch.txt", "r");
    char option[200];
    if (f && fscanf(f, "%63s %d", server_ip, &server_port) == 2) {
        while (fscanf(f, " %199[^\r\n]", option) == 1) {
            if (!strcmp(option, "noreboot"))
                auto_reboot = false;
            else if (!strncmp(option, "home ", 5))
                snprintf(home_path, sizeof home_path, "%.150s", option + 5);
        }
    } else {
        server_ip[0] = 0;
        say("devlaunch.txt missing: put \"<Mac IP> <port>\" in it, e.g. \"192.168.1.20 7380\".");
    }
    if (f)
        fclose(f);

    if (server_ip[0]) {
        say("Server %s:%d", server_ip, server_port);
        wait_for_network();
        if (!leave_now) {
            make_default();
            upload_logs();
            pthread_t thread;
            pthread_attr_t attr;
            pthread_attr_init(&attr);
            pthread_attr_setstacksize(&attr, 256 * 1024);
            if (pthread_create(&thread, &attr, ask_server, NULL) != 0)
                say("Could not start asking the server (errno %d)", errno);
            pthread_attr_destroy(&attr);
            say("Asking %s:%d for the current build...", server_ip, server_port);
        }
    }

    uint16_t previous = 0;
    int held = 0;                /* frames up or down has been held */
    unsigned frame = 0;
    int countdown = -1;          /* frames left before an automatic launch; -1 none */
    int reboot_countdown = -1;   /* frames left before a reboot; -1 none */
    unsigned seen_asks = 0;      /* the server's asks already looked at */
    bool was_reached = false;
    long shown_run = -2;
    char shown_target[64] = "";
    while (!leave_now) {
        draw();
        frame++;
        const Server s = server_copy();
        INPUT_STATE in = { 0 };
        const uint16_t buttons = XamInputGetState(0, 0, &in) == ERROR_SUCCESS ? in.gamepad.buttons : 0;
        const uint16_t pressed = buttons & ~previous;
        previous = buttons;

        /* The network line, once a second. */
        if (frame % 60 == 1) {
            uint32_t link;
            struct in_addr address;
            const int state = network_state(&link, &address);
            show_network(state, link, address);
            if (state < 0)
                set_net(COLOR_BAD, "start failed: Restart the launcher");
        }

        /* What the server said since the last frame. */
        if (s.asked != seen_asks) {
            const bool first = seen_asks == 0;
            seen_asks = s.asked;
            if (first && boot_log_on) {
                say("  first answer from the Mac: %s", s.reached ? "yes" : "none");
                boot_log_on = false;
            }
            if (s.reached != was_reached || first)
                say(s.reached ? "The Mac answers." : "No answer. Is dev/devserver.py running on the Mac?");
            was_reached = s.reached;
            if (s.reached) {
                set_reboots_in_a_row(0);
                if (last_run() < 0)
                    save_run(s.m.run);   /* first start: don't run whatever was last bumped, only what comes next */
                if (s.m.run != shown_run || strcmp(s.m.target, shown_target)) {
                    say("Target %s, run %ld: %d file%s", s.m.target, s.m.run, s.m.count, s.m.count == 1 ? "" : "s");
                    shown_run = s.m.run;
                    snprintf(shown_target, sizeof shown_target, "%s", s.m.target);
                }
                if (auto_run && countdown < 0 && reboot_countdown < 0 && s.m.run != last_run()) {
                    say("New run %ld from the Mac: %s starts in 3 s. B: cancel", s.m.run, s.m.target);
                    countdown = 180;
                }
            } else if (auto_reboot && reboot_countdown < 0 && s.failures >= FAILURES_BEFORE_REBOOT &&
                       reboots_in_a_row() < MAX_REBOOTS_IN_A_ROW) {
                say("The Mac can't be reached (%d tries): the network is probably dead.", s.failures);
                say("Rebooting the console in 10 s. B: cancel");
                reboot_countdown = REBOOT_COUNTDOWN_FRAMES;
            }
        }

        if (reboot_countdown >= 0) {
            if (pressed & INPUT_GAMEPAD_B) {
                reboot_countdown = -1;
                clear_banner();
                if (s.failures >= FAILURES_BEFORE_REBOOT)
                    auto_reboot = false;   /* the automatic one: don't ask again every 2 s */
                say("Reboot cancelled.%s", auto_reboot ? "" : " Auto-reboot is off until the launcher restarts.");
            } else if (reboot_countdown-- == 0) {
                set_reboots_in_a_row(reboots_in_a_row() + 1);
                say("Rebooting...");
                set_banner(COLOR_BAD, -1, NULL, "Rebooting…");
                draw();
                reboot_console();   /* returns only if the kernel's routine wasn't found; the screen is still open */
                clear_banner();
                say("The reboot call FAILED (see devlaunch.log). Reboot by hand.");
                auto_reboot = false;
            } else {
                set_banner(COLOR_BAD, 1.0f - (float)reboot_countdown / REBOOT_COUNTDOWN_FRAMES, "B cancel",
                           "Rebooting the console in %d s", reboot_countdown / 60 + 1);
            }
            continue;
        }
        if (countdown >= 0) {
            if (pressed & INPUT_GAMEPAD_B) {
                save_run(s.m.run);
                countdown = -1;
                clear_banner();
                say("Auto-run cancelled.");
            } else if (countdown-- == 0) {
                clear_banner();
                download_and_launch(&s.m);
            } else {
                set_banner(COLOR_ACCENT, 1.0f - countdown / 180.0f, "B cancel", "New build: %s starts in %d s",
                           s.m.target, countdown / 60 + 1);
            }
            continue;
        }

        /* Up and down repeat while held: after 0.4 s, then every 0.1 s. */
        const uint16_t vertical = buttons & (INPUT_GAMEPAD_DPAD_UP | INPUT_GAMEPAD_DPAD_DOWN);
        held = vertical ? held + 1 : 0;
        const bool step = (pressed & vertical) || (held > 24 && held % 6 == 0);
        const int direction = !step ? 0 : (vertical & INPUT_GAMEPAD_DPAD_UP) ? -1 : 1;

        if (pressed & INPUT_GAMEPAD_RIGHT_SHOULDER) {
            log_view = !log_view;
            log_scroll = 0;
            continue;
        }
        if (log_view) {
            if (pressed & (INPUT_GAMEPAD_B | INPUT_GAMEPAD_BACK))
                log_view = false;
            log_scroll -= direction;   /* up goes back */
            if (log_scroll < 0)
                log_scroll = 0;
            continue;
        }
        if (direction)
            selected = step_item(selected, direction);
        if ((pressed & INPUT_GAMEPAD_BACK) || ((pressed & INPUT_GAMEPAD_A) && selected == ITEM_HOME))
            break;
        if (!server_ip[0])
            continue;   /* nothing else works without a server */
        if (pressed & INPUT_GAMEPAD_A)
            choose(selected, &s, &reboot_countdown);
        else if (pressed & INPUT_GAMEPAD_X)
            choose(ITEM_RUN, &s, &reboot_countdown);
        else if (pressed & INPUT_GAMEPAD_Y)
            choose(ITEM_REFRESH, &s, &reboot_countdown);
    }
    close_screen();
    if (home_path[0]) {
        fflush(stdout);
        xsdk_launch(home_path, NULL, 0);
        printf("launch of %s failed (errno %d)\n", home_path, errno);
    }
    return 0;
}
