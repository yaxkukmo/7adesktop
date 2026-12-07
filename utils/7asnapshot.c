/*
 * 7asnapshot.c - zrzuty ekranu przez xwd + convert (ImageMagick), na
 * bibliotece ui.c/ui.h z tego katalogu.
 *
 * Nowa apka (nie port Xt/Xaw). Sama nie czyta pikseli - cala robote robi
 *     sh -c 'xwd -silent -root|-frame | convert xwd:- "$1"' sh FMT:PLIK
 * (fork+execvp, nazwa pliku jako argument pozycyjny powloki, nigdy
 * wklejana w tresc skryptu - zadnego cytowania/wstrzykiwania). Prefiks
 * "png:"/"jpg:" wymusza format niezaleznie od rozszerzenia w polu.
 * Area "Window": xwd bez -root czeka na klik w okno (kursor krzyzyk),
 * -frame dolacza ramke WM.
 *
 * Uklad (wzorem 7amount.c): po lewej formularz bez boxa, wprost na tle
 * okna - "File:" (pole tekstowe), "Format:" PNG/JPG, "Area:" Screen/Window (radio
 * ui_selection_mark jak w 7ascan.c); po prawej box informacyjny
 * (boxInfoBackground) z ikona apki, pod nim przycisk Take rowno z dolem
 * formularza; na dole box informacyjny z komunikatem (status/bledy).
 *
 * Nazwa domyslna: PREFIX<N>.<ext> z pierwszym wolnym N od 1 (zasob
 * 7aSnapshot.prefix, domyslnie "~/screenshot" -> ~/screenshot1.png,
 * ~/screenshot2.png, ...). Dopoki pole zawiera nazwe wygenerowana
 * automatycznie, po kazdym zrzucie i po zmianie formatu dostaje kolejna
 * wolna; nazwa wpisana recznie zostaje (zmiana formatu podmienia tylko
 * rozszerzenie .png/.jpg/.jpeg). Istniejacy plik: pierwszy Take tylko
 * ostrzega, drugi (bez zmiany nazwy) nadpisuje.
 *
 * Take chowa okno (XUnmapWindow) i odpala xwd dopiero po HIDE_MS, zeby
 * WM/serwer zdazyly odrysowac to, co pod nim; okno wraca (XMapRaised) po
 * zakonczeniu polecenia. Wyjscie polecenia (stdout+stderr) w potoku
 * O_NONBLOCK czytanym w select() razem z fd X, ostatnia linia trafia do
 * statusu przy bledzie - jak w 7amount.c.
 *
 * Ikona w boxie: natywna (screenshot_48.xbm - screenshot.svg z zestawu
 * ~/.fvwm/icons/scalable zrasteryzowany do 1 bitu, ta sama co ikona okna)
 * albo .svg z zasobu 7aSnapshot.boxIcon (vicon.c).
 *
 * Klawiatura: Enter = Take, q/Esc = wyjscie (Esc w polu File tylko
 * zdejmuje z niego fokus).
 */

#define _DEFAULT_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include "../ui.h"
#include "../vicon.h"

#include "icons/screenshot_48.xbm"

#define ROW_H         22
#define COL_GAP        6
#define BOX_GAP        6        /* odstep miedzy formularzem a boxem ikony */
#define BOX_MARGIN_TB  6
#define FORM_GAP       8        /* odstep miedzy wierszami formularza */
#define FORM_ROWS      3
#define ICON_SIZE     48
#define HIDE_MS      400        /* okno schowane, zanim xwd zrobi zrzut */
#define MAX_NUM     9999
#define PATH_LEN    1024
#define LINE_LEN     256

enum { FMT_PNG, FMT_JPG };
enum { AREA_SCREEN, AREA_WINDOW };

static const char *g_fmt_labels[]  = { "PNG", "JPG" };
static const char *g_fmt_ext[]     = { "png", "jpg" };
static const char *g_area_labels[] = { "Screen", "Window" };

static char g_file[PATH_LEN];
static int  g_file_cur;
static char g_auto[PATH_LEN];        /* ostatnia nazwa wygenerowana */
static char g_confirmed[PATH_LEN];   /* nazwa, ktora wolno nadpisac */
static char g_prefix[PATH_LEN];      /* z zasobu, moze zaczynac sie od ~/ */
static int  g_fmt  = FMT_PNG;
static int  g_area = AREA_SCREEN;

/* zrzut: g_shot_at > 0 = okno schowane, czeka na start polecenia */
static long  g_shot_at;
static char  g_shot_path[PATH_LEN + 8];    /* "png:/home/..." */
static pid_t g_job_pid = -1;
static int   g_job_fd  = -1;
static char  g_job_cur[LINE_LEN];
static char  g_job_last[LINE_LEN];

static char g_status[PATH_LEN + 64] = "Ready";   /* miesci g_file + opis */

/* ikona boxu .svg z zasobu boxIcon; wlasciciel: main (vicon_free przed
 * ui_destroy) */
static Vicon g_vicon;
static int   g_has_vicon;

static UiBoxStyle g_form_style, g_info_style, g_status_style;
static int g_info_w, g_label_w;

/* ------------------------------------------------------------------ */
/* Pomocnicze                                                            */
/* ------------------------------------------------------------------ */

static long
now_ms(void)
{
    struct timeval tv;

    gettimeofday(&tv, NULL);
    return tv.tv_sec * 1000L + tv.tv_usec / 1000;
}

/* "~/x" -> "$HOME/x" - tylko prefiks "~/" albo samo "~", jak w 7amount.c */
static void
expand_home(const char *in, char *out, size_t outsz)
{
    const char *home = getenv("HOME");

    if (in[0] == '~' && (in[1] == '/' || in[1] == '\0') && home)
        snprintf(out, outsz, "%s%s", home, in + 1);
    else
        snprintf(out, outsz, "%s", in);
}

static int
file_exists(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0;
}

/* g_prefix<N>.<ext> z pierwszym wolnym N; zostawia "~/" w polu (krotsze),
 * istnienie sprawdzane po rozwinieciu */
static void
next_auto_name(void)
{
    char name[PATH_LEN], path[PATH_LEN];
    int n;

    for (n = 1; n <= MAX_NUM; n++) {
        if (snprintf(name, sizeof(name), "%s%d.%s", g_prefix, n,
                     g_fmt_ext[g_fmt]) >= (int) sizeof(name))
            break;   /* prefiks za dlugi - zostaw obcieta nazwe */
        expand_home(name, path, sizeof(path));
        if (!file_exists(path))
            break;
    }
    snprintf(g_auto, sizeof(g_auto), "%s", name);
    snprintf(g_file, sizeof(g_file), "%s", name);
    g_file_cur = (int)strlen(g_file);
}

static int
is_auto(void)
{
    return strcmp(g_file, g_auto) == 0;
}

/* nazwa reczna: podmienia rozszerzenie .png/.jpg/.jpeg na biezacy format,
 * inne rozszerzenia (albo brak) zostawia */
static void
swap_extension(void)
{
    char *dot = strrchr(g_file, '.');
    size_t base;

    if (!dot || strchr(dot, '/'))
        return;
    if (strcmp(dot, ".png") != 0 && strcmp(dot, ".jpg") != 0 && strcmp(dot, ".jpeg") != 0)
        return;
    base = (size_t)(dot - g_file);
    snprintf(dot, sizeof(g_file) - base, ".%s", g_fmt_ext[g_fmt]);
    g_file_cur = (int)strlen(g_file);
}

static void
format_changed(void)
{
    if (is_auto())
        next_auto_name();
    else
        swap_extension();
}

/* ------------------------------------------------------------------ */
/* Proces xwd | convert                                                  */
/* ------------------------------------------------------------------ */

/* fork+execvp, stdout+stderr dziecka w potoku *out_fd, stdin z /dev/null.
 * -1 = blad (opis w g_status). Jak spawn w 7amount.c. */
static pid_t
spawn(char *const argv[], int *out_fd)
{
    int fds[2], nul;
    pid_t pid;

    if (pipe(fds) < 0) {
        snprintf(g_status, sizeof(g_status), "pipe: %s", strerror(errno));
        return -1;
    }
    pid = fork();
    if (pid < 0) {
        snprintf(g_status, sizeof(g_status), "fork: %s", strerror(errno));
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (pid == 0) {
        nul = open("/dev/null", O_RDONLY);
        if (nul >= 0)
            dup2(nul, 0);
        dup2(fds[1], 1);
        dup2(fds[1], 2);
        close(fds[0]);
        close(fds[1]);
        execvp(argv[0], argv);
        fprintf(stderr, "%s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    close(fds[1]);
    *out_fd = fds[0];
    return pid;
}

/* dokleja kawalek wyjscia do biezacej linii; pelne niepuste linie
 * zapamietywane w g_job_last */
static void
feed_output(const char *buf, ssize_t n)
{
    size_t cur = strlen(g_job_cur);
    ssize_t i;

    for (i = 0; i < n; i++) {
        if (buf[i] == '\n' || buf[i] == '\r') {
            if (cur > 0)
                snprintf(g_job_last, sizeof(g_job_last), "%s", g_job_cur);
            cur = 0;
        } else if (cur + 1 < sizeof(g_job_cur)) {
            g_job_cur[cur++] = buf[i];
        }
        g_job_cur[cur] = '\0';
    }
}

/* okno juz schowane; startuje polecenie, przy bledzie od razu je pokazuje */
static void
start_shot(Display *dpy, Window win)
{
    static char script[] = "xwd -silent \"$1\" | convert xwd:- \"$2\"";
    char *argv[] = { "sh", "-c", script, "sh",
                     g_area == AREA_SCREEN ? "-root" : "-frame", g_shot_path, NULL };
    int fd;
    pid_t pid;

    g_shot_at = 0;
    g_job_cur[0] = g_job_last[0] = '\0';
    pid = spawn(argv, &fd);
    if (pid < 0) {
        XMapRaised(dpy, win);
        return;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    g_job_pid = pid;
    g_job_fd  = fd;
}

static void
finish_shot(Display *dpy, Window win)
{
    int st = 0;
    const char *path = strchr(g_shot_path, ':') + 1;

    feed_output("\n", 1);
    close(g_job_fd);
    g_job_fd = -1;
    while (waitpid(g_job_pid, &st, 0) < 0 && errno == EINTR)
        ;
    g_job_pid = -1;
    XMapRaised(dpy, win);
    if (WIFEXITED(st) && WEXITSTATUS(st) == 0 && file_exists(path)) {
        snprintf(g_status, sizeof(g_status), "Saved %s", path);
        if (is_auto())
            next_auto_name();
    } else {
        snprintf(g_status, sizeof(g_status), "Failed: %s",
                 g_job_last[0] ? g_job_last : "xwd/convert error");
    }
}

/* czyta wszystko co jest w potoku, konczy zrzut na EOF */
static void
read_job(Display *dpy, Window win)
{
    char buf[256];
    ssize_t n;

    for (;;) {
        n = read(g_job_fd, buf, sizeof(buf));
        if (n > 0) {
            feed_output(buf, n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && errno == EAGAIN)
            return;
        finish_shot(dpy, win);
        return;
    }
}

static int
busy(void)
{
    return g_shot_at > 0 || g_job_pid > 0;
}

/* Take: sprawdza nazwe, chowa okno, zrzut startuje po HIDE_MS */
static void
take(Display *dpy, Window win)
{
    char path[PATH_LEN];

    if (busy())
        return;
    if (!g_file[0]) {
        snprintf(g_status, sizeof(g_status), "Enter a file name");
        return;
    }
    expand_home(g_file, path, sizeof(path));
    if (file_exists(path) && strcmp(g_confirmed, g_file) != 0) {
        snprintf(g_confirmed, sizeof(g_confirmed), "%s", g_file);
        snprintf(g_status, sizeof(g_status), "%s exists - Take again to overwrite", g_file);
        return;
    }
    g_confirmed[0] = '\0';
    snprintf(g_shot_path, sizeof(g_shot_path), "%s:%s", g_fmt_ext[g_fmt], path);
    snprintf(g_status, sizeof(g_status), g_area == AREA_WINDOW
             ? "Click the window to capture..." : "Capturing...");
    XUnmapWindow(dpy, win);
    XFlush(dpy);
    g_shot_at = now_ms() + HIDE_MS;
}

/* ------------------------------------------------------------------ */
/* Rysowanie                                                             */
/* ------------------------------------------------------------------ */

static void
init_style(UiCtx *ctx)
{
    UiBoxStyle s = {0};
    int w;

    s.margin_t   = BOX_MARGIN_TB;
    s.margin_b   = BOX_MARGIN_TB;
    s.padding_l  = ui_box_padding(ctx);
    s.padding_r  = ui_box_padding(ctx);
    s.padding_t  = 2;
    s.padding_b  = 2;
    s.gap        = 2;
    s.border_w   = 1;
    s.border_color = *ui_theme_line_fg(ctx);

    g_form_style = s;
    g_form_style.gap      = FORM_GAP;
    g_form_style.margin_l = ui_window_margin(ctx);
    g_form_style.margin_r = BOX_GAP / 2;
    g_form_style.border_w = 0;      /* formularz bez boxa - na tle okna */
    g_form_style.bg_color = *ui_theme_bg(ctx);

    g_info_style = s;
    g_info_style.margin_l = BOX_GAP - BOX_GAP / 2;
    g_info_style.margin_r = ui_window_margin(ctx);
    g_info_style.bg_color = *ui_theme_box_info_bg(ctx);

    g_status_style = g_info_style;
    g_status_style.margin_l = ui_window_margin(ctx);

    g_label_w = ui_bold_text_width(ctx, "Format:") + COL_GAP;

    w = ui_button_width(ctx, "Take");
    if (ICON_SIZE + 2 * ui_box_padding(ctx) + 2 > w)
        w = ICON_SIZE + 2 * ui_box_padding(ctx) + 2;
    g_info_w = w + g_info_style.margin_l + g_info_style.margin_r;
}

/* rzad wylacznych opcji (ui_selection_mark + etykieta), stan przed
 * rysowaniem - jak RadioRow w 7ascan.c; 1 = wybor sie zmienil */
static int
radio_row(UiCtx *ctx, UiRect r, const char **labels, int n, int *sel)
{
    int i, old = *sel;
    UiRect col, mark, text;

    for (i = 0; i < n; i++) {
        col = ui_rect_col(r, i, n, COL_GAP);
        if (ui_hit_test(ctx, col))
            *sel = i;
    }
    for (i = 0; i < n; i++) {
        col = ui_rect_col(r, i, n, COL_GAP);
        mark = (UiRect) { col.x, col.y, ROW_H, ROW_H };
        text = (UiRect) { col.x + ROW_H + 4, col.y, col.w - ROW_H - 4, col.h };
        ui_selection_mark(ctx, mark, *sel == i);
        ui_label(ctx, text, labels[i]);
    }
    return *sel != old;
}

/* etykieta bold po lewej, zwraca reszte wiersza */
static UiRect
form_label(UiCtx *ctx, UiRect r, const char *label)
{
    int bold = ui_set_bold(ctx, 1);

    ui_label(ctx, (UiRect) { r.x, r.y, g_label_w, r.h }, label);
    ui_set_bold(ctx, bold);
    return (UiRect) { r.x + g_label_w, r.y, r.w - g_label_w, r.h };
}

static void
draw_form(UiCtx *ctx, int w)
{
    UiBox *box = ui_box_begin(ctx, "form", 0, 0, w, &g_form_style);
    UiRect r, opts;

    r = form_label(ctx, ui_box_next_rect(box, ROW_H), "File:");
    if (r.w > 0)
        ui_textbox(ctx, r, g_file, (int)sizeof(g_file), &g_file_cur);

    r = form_label(ctx, ui_box_next_rect(box, ROW_H), "Format:");
    opts = (UiRect) { r.x, r.y, r.w < 2 * 90 ? r.w : 2 * 90, r.h };
    if (radio_row(ctx, opts, g_fmt_labels, 2, &g_fmt))
        format_changed();

    r = form_label(ctx, ui_box_next_rect(box, ROW_H), "Area:");
    opts = (UiRect) { r.x, r.y, r.w < 2 * 90 ? r.w : 2 * 90, r.h };
    radio_row(ctx, opts, g_area_labels, 2, &g_area);
    ui_box_end(box);
}

/* prawa kolumna: box z ikona, przycisk Take dolem rowno z formularzem */
static int
draw_info(UiCtx *ctx, int x, int w)
{
    UiBox *box = ui_box_begin(ctx, "icon", x, 0, w, &g_info_style);
    UiRect r = ui_box_next_rect(box, ICON_SIZE + 4);
    UiRect icon = { r.x + (r.w - ICON_SIZE) / 2, r.y + 2, ICON_SIZE, ICON_SIZE };

    if (g_has_vicon)
        vicon_draw(ctx, &g_vicon, icon);
    else
        ui_draw_bitmap(ctx, icon.x, icon.y, screenshot_48_width, screenshot_48_height,
                       screenshot_48_bits, ui_theme_icon_fg(ctx));
    ui_box_end(box);

    r = (UiRect) { x + g_info_style.margin_l,
                   g_form_style.margin_t + ui_box_height(ctx, "form") - ROW_H,
                   w - g_info_style.margin_l - g_info_style.margin_r, ROW_H };
    return ui_button(ctx, r, "Take");
}

/* 1 = klikniety Take */
static int
draw(UiCtx *ctx, int win_w)
{
    UiBox *box;
    UiRect r;
    int form_w = win_w - g_info_w, clicked, y;

    draw_form(ctx, form_w);
    clicked = draw_info(ctx, form_w, g_info_w);
    y = g_form_style.margin_t + ui_box_height(ctx, "form") + g_form_style.margin_b;
    box = ui_box_begin(ctx, "status", 0, y, win_w, &g_status_style);
    r = ui_box_next_rect(box, ROW_H);
    if (r.w > 0)
        ui_label_ellipsis(ctx, r, g_status);
    ui_box_end(box);
    return clicked;
}

/* ------------------------------------------------------------------ */
/* main                                                                  */
/* ------------------------------------------------------------------ */

static int
frame(UiCtx *ctx, int win_w)
{
    int clicked;

    ui_begin_frame(ctx);
    clicked = draw(ctx, win_w);
    ui_end_frame(ctx);
    return clicked;
}

/* formularz (bez ramki: padding + FORM_ROWS wierszy z gap) i box statusu,
 * plus marginesy */
static int
window_height(void)
{
    return BOX_MARGIN_TB + 4 + FORM_ROWS * ROW_H + (FORM_ROWS - 1) * FORM_GAP
         + BOX_MARGIN_TB
         + BOX_MARGIN_TB + 2 + 4 + ROW_H + BOX_MARGIN_TB;
}

int
main(int argc, char **argv)
{
    Display *dpy;
    Window   win, root;
    GC       gc;
    UiCtx   *ctx;
    XEvent   ev;
    int      screen, win_w, win_h, win_x = 0, win_y = 0, min_w;
    int      geom_x = 0, geom_y = 0, geom_mask = 0, running = 1, redraw = 1, i;
    unsigned geom_w = 0, geom_h = 0;
    char     title[128]   = "7asnapshot";
    char     app_name[64] = "7asnapshot";
    char     icon_raw[512], icon_path[512];

    for (i = 1; i < argc; i++) {
        if ((strcmp(argv[i], "-geometry") == 0 || strcmp(argv[i], "-geom") == 0)
            && i + 1 < argc) {
            geom_mask = XParseGeometry(argv[++i], &geom_x, &geom_y, &geom_w, &geom_h);
        } else if (strcmp(argv[i], "-title") == 0 && i + 1 < argc) {
            snprintf(title, sizeof(title), "%s", argv[++i]);
        } else if (strcmp(argv[i], "-name") == 0 && i + 1 < argc) {
            snprintf(app_name, sizeof(app_name), "%s", argv[++i]);
        } else {
            fprintf(stderr, "Usage: 7asnapshot [-geometry GEOM] [-title TEXT] [-name NAME]\n");
            return 1;
        }
    }

    dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "7asnapshot: XOpenDisplay failed\n");
        return 1;
    }
    screen = DefaultScreen(dpy);
    root   = RootWindow(dpy, screen);
    ui_resource_string(dpy, "7aSnapshot.prefix", "7aSnapshot.Prefix",
                       g_prefix, sizeof(g_prefix), "~/screenshot");
    if (!g_prefix[0])
        snprintf(g_prefix, sizeof(g_prefix), "~/screenshot");
    ui_resource_string(dpy, "7aSnapshot.boxIcon", "7aSnapshot.BoxIcon",
                       icon_raw, sizeof(icon_raw), "");
    expand_home(icon_raw, icon_path, sizeof(icon_path));
    next_auto_name();

    win_w = 420;
    win_h = window_height();
    win = XCreateSimpleWindow(dpy, root, 0, 0, (unsigned)win_w, (unsigned)win_h,
                              0, BlackPixel(dpy, screen), WhitePixel(dpy, screen));
    XSelectInput(dpy, win, ExposureMask | ButtonPressMask | ButtonReleaseMask |
                 PointerMotionMask | StructureNotifyMask | KeyPressMask);
    XStoreName(dpy, win, title);
    XSetIconName(dpy, win, title);
    {
        XClassHint *ch = XAllocClassHint();
        ch->res_name  = app_name;
        ch->res_class = "7asnapshot";
        XSetClassHint(dpy, win, ch);
        XFree(ch);
    }

    gc  = XCreateGC(dpy, win, 0, NULL);  /* zwalniany XFreeGC na koncu main */
    ctx = ui_init(dpy, win, gc, "-misc-fixed-medium-r-normal--13-*-*-*-*-*-iso10646-1",
                  win_w, win_h);
    if (!ctx) {
        fprintf(stderr, "7asnapshot: ui_init failed\n");
        XFreeGC(dpy, gc);
        XCloseDisplay(dpy);
        return 1;
    }
    init_style(ctx);
    if (icon_path[0]) {
        g_has_vicon = vicon_load(dpy, icon_path, ui_theme_box_info_bg(ctx), &g_vicon);
        if (!g_has_vicon)
            fprintf(stderr, "7asnapshot: cannot load box icon %s (.svg only)\n", icon_path);
    }

    min_w = 320;
    if (geom_mask & WidthValue)
        win_w = (int)geom_w < min_w ? min_w : (int)geom_w;
    if (geom_mask & XValue)
        win_x = (geom_mask & XNegative) ? DisplayWidth(dpy, screen) - win_w + geom_x : geom_x;
    if (geom_mask & YValue)
        win_y = (geom_mask & YNegative) ? DisplayHeight(dpy, screen) - win_h + geom_y : geom_y;
    XMoveResizeWindow(dpy, win, win_x, win_y, (unsigned)win_w, (unsigned)win_h);
    ui_resize(ctx, win_w, win_h);
    {
        /* wysokosc stala - formularz ma stala liczbe wierszy */
        XSizeHints *sh = XAllocSizeHints();
        sh->flags = PMinSize | PMaxSize;
        if (geom_mask & (XValue | YValue))
            sh->flags |= USPosition;
        if (geom_mask & WidthValue)
            sh->flags |= USSize;
        sh->x = win_x;
        sh->y = win_y;
        sh->width  = win_w;
        sh->height = win_h;
        sh->min_width  = min_w;
        sh->min_height = win_h;
        sh->max_width  = 32000;
        sh->max_height = win_h;
        XSetWMNormalHints(dpy, win, sh);
        XFree(sh);
    }
    XMapWindow(dpy, win);
    ui_set_window_icon(ctx, screenshot_48_width, screenshot_48_height, screenshot_48_bits);

    while (running) {
        int take_now = 0;

        while (XPending(dpy)) {
            XNextEvent(dpy, &ev);
            ui_feed_event(ctx, &ev);
            switch (ev.type) {
            case Expose:
                if (ev.xexpose.count == 0)
                    redraw = 1;
                break;
            case KeyPress: {
                KeySym sym = XLookupKeysym(&ev.xkey, 0);
                if (sym == XK_Return || sym == XK_KP_Enter) {
                    take_now = 1;
                } else if (ui_has_focus(ctx, g_file)) {
                    if (sym == XK_Escape)
                        ui_set_focus(ctx, NULL);
                } else if (sym == XK_q || sym == XK_Escape) {
                    running = 0;
                }
                redraw = 1;
                break;
            }
            case ButtonPress:
            case ButtonRelease:
            case MotionNotify:
                redraw = 1;
                break;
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
        if (!running)
            break;

        if (redraw) {
            /* druga klatka pokazuje stan zmieniony klikiem w pierwszej
             * (radio, status) - klik zerowany w ui_end_frame */
            take_now |= frame(ctx, win_w);
            frame(ctx, win_w);
            redraw = 0;
        }
        if (take_now) {
            take(dpy, win);
            redraw = 1;
            continue;
        }
        if (g_shot_at > 0 && now_ms() >= g_shot_at)
            start_shot(dpy, win);

        {
            fd_set rfds;
            int xfd = ConnectionNumber(dpy), maxfd = xfd;
            struct timeval tv, *tvp = NULL;

            FD_ZERO(&rfds);
            FD_SET(xfd, &rfds);
            if (g_job_fd >= 0) {
                FD_SET(g_job_fd, &rfds);
                if (g_job_fd > maxfd)
                    maxfd = g_job_fd;
            }
            if (g_shot_at > 0) {
                long left = g_shot_at - now_ms();
                if (left < 0)
                    left = 0;
                tv.tv_sec  = left / 1000;
                tv.tv_usec = (left % 1000) * 1000;
                tvp = &tv;
            }
            if (select(maxfd + 1, &rfds, NULL, NULL, tvp) > 0
                && g_job_fd >= 0 && FD_ISSET(g_job_fd, &rfds)) {
                read_job(dpy, win);
                redraw = 1;
            }
        }
    }

    if (g_job_pid > 0) {
        close(g_job_fd);
        waitpid(g_job_pid, NULL, 0);
    }
    vicon_free(dpy, &g_vicon);
    ui_destroy(ctx);
    XFreeGC(dpy, gc);
    XCloseDisplay(dpy);
    return 0;
}
