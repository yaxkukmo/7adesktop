/*
 * 7anotify.c - minimalistyczny popup powiadomien dla X11 na bibliotece
 * ui.c/ui.h z tego katalogu.
 *
 * Nowa apka (nie port Xt/Xaw). Pokazuje krotki tekst (z argumentow CLI
 * lub z stdin) w rogu ekranu i automatycznie zamyka sie po N sekundach
 * (domyslnie 5). Uzytkownik moze tez zamknac przez klikniecie lub Escape.
 *
 * Roznice wzgledem 7amessage.c:
 * - Brak przyciskow, brak suwaka (powiadomienia maja byc krotkie).
 * - override_redirect = True: brak dekoracji WM, nie trafia do taskbara.
 * - Pozycjonowanie w rogu ekranu (-p tr/tl/br/bl, domyslnie tr).
 * - Uklad: ikona Info (Material Design) z lewej (-warning: ikona
 *   Warning; zasoby 7aNotify.infoIcon/warningIcon = .svg przez vicon.c,
 *   pusty/bledny = wbudowana .xbm), odstep, box z trescia
 *   rozciagniety na reszte okna (bez UiBox - box ma wypelniac stala
 *   wysokosc okna, a UiBox bierze wysokosc z zawartosci).
 * - Auto-zamkniecie po timeout przez select() na fd polaczenia X (ten sam
 *   wzorzec co 7aweather.c), zamiast XtAppAddTimeOut.
 * - Tekst z argumentow LUB z stdin (gdy brak argumentow).
 * - -db: tresc zapisana takze w ~/.7a/organizer.db (tabela notifications,
 *   pola info/date; tworzona przy pierwszym uzyciu), zakladka "Info" w
 *   7atodo. Zapis PRZED pledge/unveil, wiec te zostaja waskie; brak bazy
 *   to tylko komunikat na stderr - powiadomienie i tak sie pokazuje.
 *
 * Uzycie:
 *   7anotify [-t SEKUNDY] [-p POZYCJA] [-warning] [-db] [tresc powiadomienia...]
 *   echo "tresc" | 7anotify [-t SEKUNDY] [-p POZYCJA] [-warning] [-db]
 *
 * POZYCJA: tl (lewy-gorny), tr (prawy-gorny), bl (lewy-dolny), br
 * (prawy-dolny). Domyslnie tr.
 */

#define _DEFAULT_SOURCE  /* POSIX - ta sama uwaga co w 7aweather.c */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <unistd.h>

#include <sqlite3.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include "../ui.h"
#include "../vicon.h"
#include "icons/notifications_48.xbm"
#include "icons/info_48.xbm"
#include "icons/warning_48.xbm"

#define WIN_W          300
#define WIN_H          80
#define WIN_MARGIN     10   /* odleglosc od krawedzi ekranu */
#define V_MARGIN       6    /* gora/dol boxa */
#define ICON_GAP       10   /* ikona <-> box */
#define BAR_H          4    /* pasek timeoutu */
#define DEFAULT_SECS   5
#define MAX_MSG        4096
#define MAX_LINES      64
#define MEASURE_BUF    512

typedef struct { const char *ptr; int len; } LineSpan;

static char      g_message[MAX_MSG];
static LineSpan  g_lines[MAX_LINES];
static int       g_line_count = 0;
static int       g_warning = 0;  /* -warning: ikona Warning zamiast Info */

/* ikona .svg z zasobu infoIcon/warningIcon; wlasciciel: main (vicon_free
 * przed ui_destroy) */
static Vicon     g_vicon;
static int       g_has_vicon;

/* ------------------------------------------------------------------ */
/* Zawijanie tekstu (uproszczone - bez suwaka, jak w 7amessage.c)     */
/* ------------------------------------------------------------------ */

static int
MeasureWidth(UiCtx *ctx, const char *s, int len)
{
    char buf[MEASURE_BUF];
    int n = len < (int)sizeof(buf) - 1 ? len : (int)sizeof(buf) - 1;

    if (n < 0) n = 0;
    memcpy(buf, s, (size_t)n);
    buf[n] = '\0';
    return ui_text_width(ctx, buf);
}

static void
WrapMessage(UiCtx *ctx, int wrap_w)
{
    const char *p = g_message;

    g_line_count = 0;
    if (wrap_w < 10) wrap_w = 10;

    while (*p && g_line_count < MAX_LINES) {
        const char *para_end = strchr(p, '\n');
        const char *seg_start = p;
        const char *last_break = NULL;
        const char *cur = p;

        if (!para_end) para_end = p + strlen(p);

        if (para_end == p) {
            g_lines[g_line_count].ptr = p;
            g_lines[g_line_count].len = 0;
            g_line_count++;
            p = (*para_end == '\n') ? para_end + 1 : para_end;
            continue;
        }

        while (g_line_count < MAX_LINES) {
            int at_end = (cur == para_end);

            if (at_end || *cur == ' ') {
                int seg_len = (int)(cur - seg_start);

                if (MeasureWidth(ctx, seg_start, seg_len) > wrap_w && last_break) {
                    g_lines[g_line_count].ptr = seg_start;
                    g_lines[g_line_count].len = (int)(last_break - seg_start);
                    g_line_count++;
                    seg_start = last_break + 1;
                    last_break = NULL;
                    continue;
                }
                if (at_end) {
                    g_lines[g_line_count].ptr = seg_start;
                    g_lines[g_line_count].len = (int)(cur - seg_start);
                    g_line_count++;
                    break;
                }
                last_break = cur;
            }
            cur++;
        }
        p = (*para_end == '\n') ? para_end + 1 : para_end;
    }
}

/* wczytuje .svg z zasobu infoIcon albo warningIcon (wg g_warning) do
 * g_vicon; polprzezroczyste wypelnienia mieszane z tlem okna */
static void
load_icon(Display *dpy, UiCtx *ctx)
{
    const char *home = getenv("HOME");
    char raw[1024], path[1024];

    if (g_warning)
        ui_resource_string(dpy, "7aNotify.warningIcon", "7aNotify.WarningIcon",
                           raw, sizeof(raw), "");
    else
        ui_resource_string(dpy, "7aNotify.infoIcon", "7aNotify.InfoIcon",
                           raw, sizeof(raw), "");
    if (!raw[0])
        return;
    if (raw[0] == '~' && (raw[1] == '/' || raw[1] == '\0') && home)
        snprintf(path, sizeof(path), "%s%s", home, raw + 1);
    else
        snprintf(path, sizeof(path), "%s", raw);
    g_has_vicon = vicon_load(dpy, path, ui_theme_bg(ctx), &g_vicon);
    if (!g_has_vicon)
        fprintf(stderr, "7anotify: nie mozna wczytac ikony %s\n", path);
}

/* ------------------------------------------------------------------ */
/* Rysowanie                                                           */
/* ------------------------------------------------------------------ */

static void
draw(UiCtx *ctx, int win_w, int win_h, long ms_left, long total_ms)
{
    static int cache_w = -1;
    int margin = ui_window_margin(ctx);
    int pad = ui_box_padding(ctx);
    int lh = ui_line_height(ctx);
    int text_h, y, i;
    UiRect box_r, bar_r;

    if (lh < 1) lh = 14;

    /* lewo: ikona Info/Warning na tle okna, wysrodkowana w pionie */
    if (g_has_vicon)
        vicon_draw(ctx, &g_vicon,
                   (UiRect){ margin, (win_h - BAR_H - info_48_height) / 2,
                             info_48_width, info_48_height });
    else
        ui_draw_bitmap(ctx, margin, (win_h - BAR_H - info_48_height) / 2,
                       info_48_width, info_48_height,
                       g_warning ? warning_48_bits : info_48_bits,
                       ui_theme_icon_fg(ctx));

    /* prawo: box rozciagniety na reszte okna (szerokosc i wysokosc) */
    box_r.x = margin + info_48_width + ICON_GAP;
    box_r.y = V_MARGIN;
    box_r.w = win_w - box_r.x - margin;
    box_r.h = win_h - BAR_H - 2 * V_MARGIN;
    if (box_r.w < 4) box_r.w = 4;
    if (box_r.h < 4) box_r.h = 4;
    ui_fill_round_rect(ctx, box_r, ui_theme_box_bg(ctx));

    if (cache_w != box_r.w - 2 * pad) {
        cache_w = box_r.w - 2 * pad;
        WrapMessage(ctx, cache_w);
    }

    /* tekst wysrodkowany w pionie; nadmiar linii przyciety do boxa */
    text_h = g_line_count * lh;
    y = box_r.y + (text_h < box_r.h ? (box_r.h - text_h) / 2 : 0);
    ui_set_clip(ctx, box_r);
    for (i = 0; i < g_line_count && y < box_r.y + box_r.h; i++, y += lh) {
        char buf[MEASURE_BUF];
        int len = g_lines[i].len;
        UiRect row = { box_r.x + pad, y, cache_w, lh };

        if (len > (int)sizeof(buf) - 1) len = (int)sizeof(buf) - 1;
        memcpy(buf, g_lines[i].ptr, (size_t)len);
        buf[len] = '\0';
        ui_label(ctx, row, buf);
    }
    ui_clear_clip(ctx);

    /* pasek postepu timeoutu na dole okna */
    if (total_ms > 0) {
        double frac = (double)ms_left / (double)total_ms;
        bar_r = (UiRect){ 0, win_h - BAR_H, win_w, BAR_H };
        ui_fill_rect(ctx, bar_r, ui_theme_bg(ctx));
        bar_r.w = (int)(win_w * frac);
        ui_fill_rect(ctx, bar_r, ui_theme_accent(ctx));
    }
}

/* ------------------------------------------------------------------ */
/* -db: zapis do ~/.7a/organizer.db (wspolnej z 7atodo/7acal)          */
/* ------------------------------------------------------------------ */

static void
SaveToDatabase(const char *msg)
{
    const char *home = getenv("HOME");
    char path[1024];
    sqlite3 *db = NULL;
    sqlite3_stmt *stmt;

    snprintf(path, sizeof(path), "%s/.7a/organizer.db", home ? home : ".");
    /* bez SQLITE_OPEN_CREATE - baze tworzy 7aconfigurator -f (patrz 7atodo.c) */
    if (sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) {
        fprintf(stderr, "7anotify: cannot open %s: %s\n", path, sqlite3_errmsg(db));
        sqlite3_close(db);
        return;
    }
    sqlite3_exec(db, "PRAGMA busy_timeout=5000;", NULL, NULL, NULL);
    sqlite3_exec(db, "CREATE TABLE IF NOT EXISTS notifications ("
                     " id INTEGER PRIMARY KEY,"
                     " info TEXT NOT NULL,"
                     " date TEXT NOT NULL);", NULL, NULL, NULL);
    if (sqlite3_prepare_v2(db, "INSERT INTO notifications (info, date)"
                               " VALUES (?1, datetime('now', 'localtime'));",
                           -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, msg, -1, SQLITE_STATIC);
        if (sqlite3_step(stmt) != SQLITE_DONE)
            fprintf(stderr, "7anotify: insert failed: %s\n", sqlite3_errmsg(db));
        sqlite3_finalize(stmt);
    } else {
        fprintf(stderr, "7anotify: %s\n", sqlite3_errmsg(db));
    }
    sqlite3_close(db);
}

/* ------------------------------------------------------------------ */

static long
now_ms(void)
{
    struct timeval tv;

    gettimeofday(&tv, NULL);
    return tv.tv_sec * 1000L + tv.tv_usec / 1000L;
}

int
main(int argc, char **argv)
{
    Display *dpy;
    int screen;
    Window root, win;
    GC gc;
    UiCtx *ctx;
    XSetWindowAttributes wa;
    int win_w = WIN_W, win_h = WIN_H;
    int win_x = 0, win_y = 0;
    int secs = DEFAULT_SECS;
    int pos_x_neg = 1, pos_y_neg = 0; /* domyslnie tr = prawy-gorny */
    int i, running, redraw;
    int save_db = 0;
    long deadline_ms, total_ms;
    char app_name[64] = "7aNotify";
    char app_title[64] = "";
    XEvent ev;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) {
            secs = atoi(argv[++i]);
            if (secs <= 0) secs = DEFAULT_SECS;
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            const char *pos = argv[++i];

            pos_x_neg = (pos[1] == 'r') ? 1 : 0;
            pos_y_neg = (pos[0] == 'b') ? 1 : 0;
        } else if (strcmp(argv[i], "-name") == 0 && i + 1 < argc) {
            snprintf(app_name, sizeof(app_name), "%s", argv[++i]);
        } else if (strcmp(argv[i], "-title") == 0 && i + 1 < argc) {
            snprintf(app_title, sizeof(app_title), "%s", argv[++i]);
        } else if (strcmp(argv[i], "-warning") == 0) {
            g_warning = 1;
        } else if (strcmp(argv[i], "-db") == 0) {
            save_db = 1;
        } else {
            /* argumenty nie-opcyjne: tresc powiadomienia */
            size_t off = strlen(g_message);

            if (off > 0 && off < MAX_MSG - 1)
                g_message[off++] = ' ';
            snprintf(g_message + off, MAX_MSG - off, "%s", argv[i]);
        }
    }

    /* brak argumentow = czytaj ze stdin */
    if (g_message[0] == '\0') {
        ssize_t n = read(STDIN_FILENO, g_message, MAX_MSG - 1);

        if (n > 0) {
            g_message[n] = '\0';
            /* odetnij trailing newline */
            while (n > 0 && (g_message[n-1] == '\n' || g_message[n-1] == '\r'))
                g_message[--n] = '\0';
        }
    }

    if (g_message[0] == '\0') {
        fprintf(stderr, "Uzycie: %s [-t SEKUNDY] [-p tl|tr|bl|br] [-warning] [-db] [tresc...]\n", argv[0]);
        return 1;
    }

    if (save_db)
        SaveToDatabase(g_message);

    dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "7anotify: brak polaczenia z X11\n");
        return 1;
    }

    screen = DefaultScreen(dpy);
    root   = RootWindow(dpy, screen);

    /* oblicz pozycje w rogu po poznaniu rozmiaru ekranu */
    win_x = pos_x_neg
        ? DisplayWidth(dpy, screen)  - win_w - WIN_MARGIN
        : WIN_MARGIN;
    win_y = pos_y_neg
        ? DisplayHeight(dpy, screen) - win_h - WIN_MARGIN
        : WIN_MARGIN;

    wa.override_redirect = True;
    win = XCreateWindow(dpy, root, win_x, win_y, win_w, win_h, 0,
                        CopyFromParent, InputOutput, CopyFromParent,
                        CWOverrideRedirect, &wa);
    XSelectInput(dpy, win, ExposureMask | ButtonPressMask | ButtonReleaseMask |
                           KeyPressMask | StructureNotifyMask);
    XStoreName(dpy, win, app_title[0] ? app_title : app_name);
    {
        XClassHint *ch = XAllocClassHint();
        ch->res_name  = app_name;
        ch->res_class = "7aNotify";
        XSetClassHint(dpy, win, ch);
        XFree(ch);
    }
    XMapRaised(dpy, win);

    gc  = XCreateGC(dpy, win, 0, NULL);
    ctx = ui_init(dpy, win, gc, "-misc-fixed-medium-r-normal--13-*-*-*-*-*-iso10646-1", win_w, win_h);
    if (!ctx) {
        fprintf(stderr, "7anotify: ui_init nie powiodlo sie\n");
        XFreeGC(dpy, gc);
        XCloseDisplay(dpy);
        return 1;
    }
    ui_set_window_icon(ctx, notifications_48_width, notifications_48_height, notifications_48_bits);
    load_icon(dpy, ctx);

#ifdef __OpenBSD__
    /* po ui_init i load_icon - plik .svg ikony moze lezec poza ponizszymi
     * sciezkami (np. ~/.fvwm) */
    {
        const char *home = getenv("HOME");
        char home_fontcfg[1024];
        char xauth_buf[1024];
        const char *xauth_path;

        snprintf(home_fontcfg, sizeof(home_fontcfg), "%s/.fontconfig", home ? home : ".");
        if (unveil("/usr", "r") == -1) { perror("unveil"); return 1; }
        if (unveil("/etc", "r") == -1) { perror("unveil"); return 1; }
        if (unveil("/var", "r") == -1) { perror("unveil"); return 1; }
        if (unveil("/tmp/.X11-unix", "rw") == -1) { perror("unveil"); return 1; }
        if (unveil(home_fontcfg, "r") == -1) { perror("unveil"); return 1; }
        xauth_path = getenv("XAUTHORITY");
        if (!xauth_path) {
            snprintf(xauth_buf, sizeof(xauth_buf), "%s/.Xauthority", home ? home : ".");
            xauth_path = xauth_buf;
        }
        if (unveil(xauth_path, "r") == -1) { perror("unveil"); return 1; }
        if (unveil(NULL, NULL) == -1) { perror("unveil"); return 1; }
        if (pledge("stdio rpath unix prot_exec", NULL) == -1) {
            perror("pledge");
            return 1;
        }
    }
#endif

    total_ms   = (long)secs * 1000L;
    deadline_ms = now_ms() + total_ms;

    ui_begin_frame(ctx);
    draw(ctx, win_w, win_h, total_ms, total_ms);
    ui_end_frame(ctx);

    running    = 1;
    redraw     = 1;

    while (running) {
        long now   = now_ms();
        long ms_left = deadline_ms - now;
        int xfd    = ConnectionNumber(dpy);
        fd_set fds;
        struct timeval tv;

        if (ms_left <= 0)
            break;

        /* odswiezaj co 100ms (pasek timeoutu) gdy brak eventow */
        if (!XPending(dpy)) {
            long wait = ms_left < 100 ? ms_left : 100;

            FD_ZERO(&fds);
            FD_SET(xfd, &fds);
            tv.tv_sec  = wait / 1000;
            tv.tv_usec = (wait % 1000) * 1000;
            select(xfd + 1, &fds, NULL, NULL, &tv);
            redraw = 1;
        }

        while (XPending(dpy)) {
            XNextEvent(dpy, &ev);
            ui_feed_event(ctx, &ev);

            switch (ev.type) {
            case Expose:
                if (ev.xexpose.count == 0) redraw = 1;
                break;
            case ButtonPress:
                running = 0;
                break;
            case KeyPress: {
                char keybuf[16];
                KeySym ks;

                XLookupString(&ev.xkey, keybuf, sizeof(keybuf), &ks, NULL);
                if (ks == XK_Escape || ks == XK_Return || ks == XK_space)
                    running = 0;
                break;
            }
            case ConfigureNotify:
                if (ev.xconfigure.width != win_w || ev.xconfigure.height != win_h) {
                    win_w = ev.xconfigure.width;
                    win_h = ev.xconfigure.height;
                    ui_resize(ctx, win_w, win_h);
                }
                redraw = 1;
                break;
            }
        }

        if (redraw && running) {
            long ms_rem = deadline_ms - now_ms();

            if (ms_rem < 0) ms_rem = 0;
            ui_begin_frame(ctx);
            draw(ctx, win_w, win_h, ms_rem, total_ms);
            ui_end_frame(ctx);
            redraw = 0;
        }
    }

    vicon_free(dpy, &g_vicon);
    ui_destroy(ctx);
    XFreeGC(dpy, gc);
    XCloseDisplay(dpy);
    return 0;
}
