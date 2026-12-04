/*
 * 7aclip.c - historia schowka dla X11 na bibliotece ui.c/ui.h z tego
 * katalogu.
 *
 * Nowa apka (nie port Xt/Xaw). Sledzi zawartosc PRIMARY i CLIPBOARD:
 * co sekunde pyta wlascicieli obu selekcji o UTF-8 przez XConvertSelection
 * (protokol ICCCM - ten sam wzorzec co utils/7afm.c), dodaje nowe
 * wpisy do listy historii (max HIST_MAX, bez duplikatow). Klikniecie
 * pozycji na liscie: apka staje sie wlascicielem obu selekcji i serwuje
 * zawartosc kazdemu klientowi, ktory zada (SelectionRequest).
 *
 * Kazda selekcja ma wlasna property odpowiedzi, zeby sie nie nadpisywaly.
 * Wpis trafia do historii tylko, gdy tresc selekcji zmienila sie od
 * ostatniego odpytania (g_last) - inaczej ta sama tresc co sekunde
 * wedrowalaby na gore i zdejmowala zaznaczenie. Selekcji, ktorej jestesmy
 * wlascicielem, nie odpytujemy. Serwowana tresc to osobna kopia
 * (g_served), wiec CLIPBOARD dalej dziala, gdy ktos przejmie tylko PRIMARY.
 *
 * Tryb wiersza polecen (dla vi/nvim/tmux, bez xclip/xsel):
 *   7aclip -put  - stdin do historii dzialajacego 7aclip, ktory od razu
 *                  przejmuje PRIMARY+CLIPBOARD. Okno 7aclip to wlasciciel
 *                  selekcji _7ACLIP_MANAGER; tekst zapisywany w jego
 *                  property _7ACLIP_PUT, odbierany przez PropertyNotify.
 *   7aclip -get  - CLIPBOARD (gdy nie ma wlasciciela - PRIMARY) na stdout.
 *
 * Mechanizm odpytywania selekcji przez XConvertSelection:
 *   1. apka wywoluje XConvertSelection(dpy, PRIMARY, UTF8_STRING, ..., win)
 *   2. czeka na SelectionNotify w petli eventow
 *   3. jesli xselection.property != None, czyta przez XGetWindowProperty
 *   4. usuwa property przez XDeleteProperty (protokol INCR nie obslugiwany -
 *      bardzo dlugie selekcje beda pominiete, rzadki przypadek dla schowka)
 *
 * Bez XFixes - zero nowych zaleznosci poza X11.
 */

#define _DEFAULT_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <unistd.h>

#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include "../ui.h"
#include "icons/content_paste_48.xbm"

#define ROW_H          20
#define HIST_MAX       40
#define HIST_ITEM_W    2048   /* max dlugosc jednego wpisu historii */
#define ITEMS_PER_PAGE 10     /* wierszy na strone (paginacja) */
#define POLL_MS        1000   /* jak czesto pytac o selekcje */
#define GET_TIMEOUT_MS 2000   /* -get: max czekania na wlasciciela */
#define GET_CHUNK      4096   /* -get: porcja XGetWindowProperty (w 32-bit) */

/* ------------------------------------------------------------------ */
/* Historia                                                            */
/* ------------------------------------------------------------------ */

static char g_hist[HIST_MAX][HIST_ITEM_W];
static int  g_hist_n        = 0;
static int  g_selected      = -1;  /* zaznaczony wpis (serwowany jako selekcja) */
static int  g_page          = 0;   /* aktualna strona (paginacja) */
static int  g_claim_pending = 0;   /* flaga: draw() wykryl klikniecie, main() realizuje XSetSelectionOwner */
static char g_served[HIST_ITEM_W]; /* tresc serwowana, gdy jestesmy wlascicielem */
static char g_last[2][HIST_ITEM_W]; /* ostatnio odczytana tresc: [0] PRIMARY, [1] CLIPBOARD */

/* Dodaje wpis na poczatek historii (najnowszy na gorze), usuwa duplikaty.
 * Zwraca 1, gdy wpis jest teraz w g_hist[0]; 0 dla pustego tekstu. */
static int
HistPush(const char *text)
{
    int i, len;

    if (!text || !text[0]) return 0;

    /* Tresc zapisywana bez zmian - koncowe '\n' to dla vi/nvim znak,
     * ze tekst jest liniowy (yy/V); po obcieciu "+p wklejalby go
     * w srodek biezacej linii. Pomijane sa tylko same biale znaki.
     * Przyciecie do rozmiaru wpisu, zeby g_hist[i][len] ponizej nie
     * wyszedl poza wiersz. */
    len = (int)strnlen(text, HIST_ITEM_W - 1);
    if (strspn(text, " \t\r\n") >= (size_t)len) return 0;

    /* usun istniejacy duplikat */
    for (i = 0; i < g_hist_n; i++) {
        if (strncmp(g_hist[i], text, (size_t)len) == 0
            && g_hist[i][len] == '\0') {
            /* przesuń wpis na poczatek */
            char tmp[HIST_ITEM_W];
            snprintf(tmp, sizeof(tmp), "%s", g_hist[i]);
            memmove(g_hist[1], g_hist[0],
                    (size_t)i * sizeof(g_hist[0]));
            snprintf(g_hist[0], HIST_ITEM_W, "%s", tmp);
            g_selected = -1;
            return 1;
        }
    }

    /* przesuń w dół, dodaj na górze */
    if (g_hist_n < HIST_MAX) g_hist_n++;
    memmove(g_hist[1], g_hist[0],
            (size_t)(g_hist_n - 1) * sizeof(g_hist[0]));
    snprintf(g_hist[0], HIST_ITEM_W, "%.*s", len, text);
    g_selected = -1;
    return 1;
}

/* ------------------------------------------------------------------ */
/* Atomy X11                                                           */
/* ------------------------------------------------------------------ */

static Atom a_utf8;        /* UTF8_STRING                                */
static Atom a_clipboard;   /* CLIPBOARD                                  */
static Atom a_prop[2];     /* _7ACLIP_PRIMARY/_7ACLIP_CLIPBOARD: odpowiedzi */
static Atom a_targets;     /* TARGETS                                    */
static Atom a_incr;        /* INCR (do detekcji, nie obslugujemy)        */
static Atom a_manager;     /* _7ACLIP_MANAGER: jej wlasciciel = okno 7aclip */
static Atom a_put;         /* _7ACLIP_PUT: tekst od `7aclip -put`        */
static Atom g_sel[2];      /* sledzone selekcje: [0] PRIMARY, [1] CLIPBOARD */

static void
InitAtoms(Display *dpy)
{
    a_utf8      = XInternAtom(dpy, "UTF8_STRING", False);
    a_clipboard = XInternAtom(dpy, "CLIPBOARD", False);
    a_prop[0]   = XInternAtom(dpy, "_7ACLIP_PRIMARY", False);
    a_prop[1]   = XInternAtom(dpy, "_7ACLIP_CLIPBOARD", False);
    a_targets   = XInternAtom(dpy, "TARGETS", False);
    a_incr      = XInternAtom(dpy, "INCR", False);
    a_manager   = XInternAtom(dpy, "_7ACLIP_MANAGER", False);
    a_put       = XInternAtom(dpy, "_7ACLIP_PUT", False);
    g_sel[0]    = XA_PRIMARY;
    g_sel[1]    = a_clipboard;
}

/* ------------------------------------------------------------------ */
/* Odpytywanie selekcji o zawartosc (krok 1: wyslij zadanie)          */
/* ------------------------------------------------------------------ */

/* Selekcji, ktora nalezy do nas (albo do nikogo), nie odpytujemy. */
static void
RequestSelections(Display *dpy, Window win)
{
    int i;
    Window owner;

    for (i = 0; i < 2; i++) {
        owner = XGetSelectionOwner(dpy, g_sel[i]);
        if (owner != None && owner != win)
            XConvertSelection(dpy, g_sel[i], a_utf8, a_prop[i], win,
                              CurrentTime);
    }
}

/* Obsługa SelectionNotify (krok 2: odbierz wynik zapytania). */
static void
HandleSelectionNotify(Display *dpy, Window win, XSelectionEvent *ev)
{
    Atom actual_type;
    int actual_fmt, i;
    unsigned long nitems, bytes_left;
    unsigned char *data = NULL;

    for (i = 0; i < 2; i++)
        if (ev->selection == g_sel[i]) break;
    if (i == 2) return;                     /* nie to co pytalismy */
    if (ev->property != a_prop[i]) return;  /* None = wlasciciel odrzucil */

    if (XGetWindowProperty(dpy, win, ev->property, 0, (HIST_ITEM_W / 4),
                           True, AnyPropertyType,
                           &actual_type, &actual_fmt,
                           &nitems, &bytes_left, &data) != Success)
        return;

    /* INCR - zbyt duze, pomijamy (rzadki przypadek dla schowka) */
    if (actual_type != a_incr && actual_fmt == 8 && data && nitems > 0
        && strncmp(g_last[i], (char *)data, HIST_ITEM_W - 1) != 0) {
        snprintf(g_last[i], HIST_ITEM_W, "%s", (char *)data);
        HistPush((char *)data);
    }
    if (data) XFree(data);
}

/* ------------------------------------------------------------------ */
/* Serwowanie selekcji (SelectionRequest od innych klientow)          */
/* ------------------------------------------------------------------ */

static void
HandleSelectionRequest(Display *dpy, XSelectionRequestEvent *req)
{
    XSelectionEvent reply;
    /* Stare klienty podaja property None - ICCCM: uzyj wtedy targetu. */
    Atom prop = req->property != None ? req->property : req->target;

    reply.type      = SelectionNotify;
    reply.display   = req->display;
    reply.requestor = req->requestor;
    reply.selection = req->selection;
    reply.target    = req->target;
    reply.property  = None;
    reply.time      = req->time;

    if (g_served[0] && (req->selection == g_sel[0]
                        || req->selection == g_sel[1])) {
        if (req->target == a_targets) {
            Atom supported[3] = { a_targets, a_utf8, XA_STRING };
            XChangeProperty(dpy, req->requestor, prop,
                            XA_ATOM, 32, PropModeReplace,
                            (unsigned char *)supported, 3);
            reply.property = prop;
        } else if (req->target == a_utf8 || req->target == XA_STRING) {
            XChangeProperty(dpy, req->requestor, prop,
                            req->target, 8, PropModeReplace,
                            (unsigned char *)g_served,
                            (int)strlen(g_served));
            reply.property = prop;
        }
    }

    XSendEvent(dpy, req->requestor, False, 0, (XEvent *)&reply);
}

/* ------------------------------------------------------------------ */
/* Przejecie obu selekcji                                              */
/* ------------------------------------------------------------------ */

/* Serwuje zaznaczony wpis. g_last = ta sama tresc, zeby po utracie
 * selekcji ponowne zaznaczenie poprzedniego tekstu zostalo zauwazone. */
static void
ClaimSelections(Display *dpy, Window win)
{
    if (g_selected < 0 || g_selected >= g_hist_n) return;
    snprintf(g_served, sizeof(g_served), "%s", g_hist[g_selected]);
    snprintf(g_last[0], HIST_ITEM_W, "%s", g_served);
    snprintf(g_last[1], HIST_ITEM_W, "%s", g_served);
    XSetSelectionOwner(dpy, g_sel[0], win, CurrentTime);
    XSetSelectionOwner(dpy, g_sel[1], win, CurrentTime);
}

/* Tekst od `7aclip -put` (property _7ACLIP_PUT na naszym oknie). */
static void
HandlePut(Display *dpy, Window win)
{
    Atom actual_type;
    int actual_fmt;
    unsigned long nitems, bytes_left;
    unsigned char *data = NULL;

    if (XGetWindowProperty(dpy, win, a_put, 0, (HIST_ITEM_W / 4), True,
                           AnyPropertyType, &actual_type, &actual_fmt,
                           &nitems, &bytes_left, &data) != Success)
        return;
    if (actual_fmt == 8 && data && nitems > 0 && HistPush((char *)data)) {
        g_selected = 0;
        g_page     = 0;
        ClaimSelections(dpy, win);
    }
    if (data) XFree(data);
}

/* ------------------------------------------------------------------ */
/* Rysowanie                                                           */
/* ------------------------------------------------------------------ */

static void
draw(UiCtx *ctx, int win_w, int win_h)
{
    static UiBoxStyle style;
    static int ready = 0;
    int y = 0;
    int i, n_pages, page_start, page_end;

    if (!ready) {
        style = (UiBoxStyle){0};
        style.margin_l = style.margin_r = ui_window_margin(ctx);
        style.margin_t = style.margin_b = 0;
        style.padding_l = style.padding_r = ui_box_padding(ctx);
        style.padding_t = style.padding_b = 4;
        style.border_w = 1;
        style.gap = 2;
        style.border_color = *ui_theme_line_fg(ctx);
        style.bg_color = *ui_theme_box_bg(ctx);
        ready = 1;
    }

    n_pages = (g_hist_n + ITEMS_PER_PAGE - 1) / ITEMS_PER_PAGE;
    if (n_pages < 1) n_pages = 1;
    if (g_page >= n_pages) g_page = n_pages - 1;
    if (g_page < 0) g_page = 0;

    page_start = g_page * ITEMS_PER_PAGE;
    page_end   = page_start + ITEMS_PER_PAGE;
    if (page_end > g_hist_n) page_end = g_hist_n;

    /* --- naglowek: przyciski stron + licznik --- */
    y += 6;
    {
        UiRect hdr = { style.margin_l, y, win_w - 2 * style.margin_l, ROW_H };
        UiRect prev_r, center_r, next_r;
        int prev_clicked, next_clicked;
        char page_label[64]; /* "History (%d-%d of %d)" - 32 bylo za ciasne na worst-case z trzema int */

        snprintf(page_label, sizeof(page_label), "History (%d-%d of %d)",
                 g_hist_n > 0 ? page_start + 1 : 0, page_end, g_hist_n);
        ui_rect_split3(hdr, ROW_H, ROW_H, 4, &prev_r, &center_r, &next_r);
        prev_clicked = ui_button(ctx, prev_r, "");
        next_clicked = ui_button(ctx, next_r, "");
        ui_draw_arrow(ctx, prev_r, UI_ARROW_LEFT);
        ui_draw_arrow(ctx, next_r, UI_ARROW_RIGHT);
        if (prev_clicked && g_page > 0) g_page--;
        if (next_clicked && g_page < n_pages - 1) g_page++;
        ui_label_centered(ctx, center_r, page_label);
        y += ROW_H + 4;
    }

    /* --- lista wpisow --- */
    {
        UiBox *box = ui_box_begin(ctx, "hist", 0, y, win_w, &style);

        /* Zawsze ITEMS_PER_PAGE slotow - tak samo jak 7atodo.c.
         * Puste sloty tylko wywoluja ui_box_next_rect (domkniecie boxa
         * do stalej wysokosci), ale nie rysuja nic - dzieki temu
         * ui_box_height("hist") jest stale niezaleznie od ilosci wpisow,
         * a okno nie ma zmiennego pustego obszaru na dole. */
        for (i = 0; i < ITEMS_PER_PAGE; i++) {
            int idx = page_start + i;
            UiRect row  = ui_box_next_rect(box, ROW_H);

            if (g_hist_n == 0 && i == 0) {
                ui_label_fg(ctx, row,
                            "(history empty - select some text)",
                            ui_theme_line_fg(ctx));
                continue;
            }
            if (idx >= g_hist_n)
                continue; /* pusty slot */

            /* zaznaczenie klikniecia PRZED rysowaniem (wzorzec "stan przed rysowaniem").
             * UiCtx jest opaque - nie mozna tu wywolac ClaimSelections(ctx->dpy,...).
             * Ustawiamy g_selected i g_claim_pending; main() realizuje XSetSelectionOwner
             * po zakonczeniu klatki. */
            if (ui_hit_test(ctx, row)) {
                g_selected      = idx;
                g_claim_pending = 1;
            }
            {
                UiRect mark_r, label_r;

                ui_rect_split3(row, ROW_H, 0, 4, &mark_r, &label_r, NULL);
                ui_selection_mark(ctx, mark_r, idx == g_selected);
                ui_label_ellipsis(ctx, label_r, g_hist[idx]);
            }
        }

        ui_box_end(box);
        y += ui_box_height(ctx, "hist");
    }

    /* --- Clear --- */
    y += 10;
    {
        int btn_w = ui_text_width(ctx, "Clear") + 20;
        UiRect clear_r = { style.margin_l, y, btn_w, ROW_H };

        if (ui_button(ctx, clear_r, "Clear")) {
            g_hist_n   = 0;
            g_selected = -1;
            g_page     = 0;
        }
    }

    (void)win_h;
}

/* ------------------------------------------------------------------ */

static long
now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec * 1000L + tv.tv_usec / 1000L;
}

static Display *g_dpy;
static Window   g_win;

/* ------------------------------------------------------------------ */
/* Tryb wiersza polecen: -put / -get                                   */
/* ------------------------------------------------------------------ */

/* `7aclip -put`: stdin do property _7ACLIP_PUT okna dzialajacego 7aclip. */
static int
CliPut(Display *dpy)
{
    static char buf[HIST_ITEM_W];
    size_t n = 0, r;
    Window owner;

    while (n < sizeof(buf) - 1
           && (r = fread(buf + n, 1, sizeof(buf) - 1 - n, stdin)) > 0)
        n += r;
    if (n == sizeof(buf) - 1 && getchar() != EOF)
        fprintf(stderr, "7aclip: input truncated to %d bytes\n",
                HIST_ITEM_W - 1);

    owner = XGetSelectionOwner(dpy, a_manager);
    if (owner == None) {
        fprintf(stderr, "7aclip: 7aclip is not running\n");
        return 1;
    }
    XChangeProperty(dpy, owner, a_put, a_utf8, 8, PropModeReplace,
                    (unsigned char *)buf, (int)n);
    XSync(dpy, False);
    return 0;
}

/* Czeka na SelectionNotify najwyzej GET_TIMEOUT_MS. */
static int
WaitSelectionNotify(Display *dpy, XEvent *ev)
{
    long deadline = now_ms() + GET_TIMEOUT_MS, left;
    int xfd = ConnectionNumber(dpy);
    fd_set fds;
    struct timeval tv;

    for (;;) {
        while (XPending(dpy)) {
            XNextEvent(dpy, ev);
            if (ev->type == SelectionNotify)
                return 1;
        }
        left = deadline - now_ms();
        if (left <= 0)
            return 0;
        FD_ZERO(&fds);
        FD_SET(xfd, &fds);
        tv.tv_sec  = left / 1000;
        tv.tv_usec = (left % 1000) * 1000;
        select(xfd + 1, &fds, NULL, NULL, &tv);
    }
}

/* Wypisuje property na stdout porcjami GET_CHUNK (dowolna dlugosc). */
static int
DumpProperty(Display *dpy, Window win, Atom prop)
{
    Atom actual_type;
    int actual_fmt;
    unsigned long nitems, bytes_left;
    unsigned char *data;
    long offset = 0;

    do {
        data = NULL;
        if (XGetWindowProperty(dpy, win, prop, offset, GET_CHUNK, False,
                               AnyPropertyType, &actual_type, &actual_fmt,
                               &nitems, &bytes_left, &data) != Success)
            return 1;
        if (actual_type == a_incr || actual_fmt != 8) {
            if (data) XFree(data);
            fprintf(stderr, "7aclip: unsupported selection format\n");
            return 1;
        }
        if (data && nitems > 0)
            fwrite(data, 1, nitems, stdout);
        offset += (long)(nitems / 4);
        if (data) XFree(data);
    } while (bytes_left > 0);
    return 0;
}

/* `7aclip -get`: CLIPBOARD (albo PRIMARY, gdy CLIPBOARD nie ma
 * wlasciciela) na stdout; z `-primary` zawsze PRIMARY (zaznaczenie
 * mysza). */
static int
CliGet(Display *dpy, int primary)
{
    Atom sel = g_sel[primary ? 0 : 1];
    Window win;
    XEvent ev;
    int ret = 1;

    if (XGetSelectionOwner(dpy, sel) == None)
        sel = g_sel[0];
    if (XGetSelectionOwner(dpy, sel) == None)
        return 1;

    win = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, 1, 1, 0,
                              0, 0);
    XConvertSelection(dpy, sel, a_utf8, a_prop[0], win, CurrentTime);
    XFlush(dpy);
    if (!WaitSelectionNotify(dpy, &ev))
        fprintf(stderr, "7aclip: selection owner did not respond\n");
    else if (ev.xselection.property != None)
        ret = DumpProperty(dpy, win, ev.xselection.property);
    XDestroyWindow(dpy, win);
    return ret;
}

int
main(int argc, char **argv)
{
    int screen;
    Window root;
    GC gc;
    UiCtx *ctx;
    XSizeHints *sizehints;
    int win_w = 420, win_h = 294;
    int win_x = 200, win_y = 200;
    int geom_x = 0, geom_y = 0, geom_mask = 0;
    unsigned int geom_w = 0, geom_h = 0;
    int i, running, redraw, cli = 0, primary = 0;
    long next_poll;
    char app_name[64] = "7aClip";
    char app_title[64] = "";
    XEvent ev;

    for (i = 1; i < argc; i++) {
        if ((strcmp(argv[i], "-geometry") == 0 || strcmp(argv[i], "-geom") == 0)
            && i + 1 < argc) {
            geom_mask = XParseGeometry(argv[i + 1], &geom_x, &geom_y,
                                       &geom_w, &geom_h);
            i++;
        } else if (strcmp(argv[i], "-name") == 0 && i + 1 < argc) {
            snprintf(app_name, sizeof(app_name), "%s", argv[i + 1]);
            i++;
        } else if (strcmp(argv[i], "-title") == 0 && i + 1 < argc) {
            snprintf(app_title, sizeof(app_title), "%s", argv[i + 1]);
            i++;
        } else if (strcmp(argv[i], "-put") == 0) {
            cli = 'p';
        } else if (strcmp(argv[i], "-get") == 0) {
            cli = 'g';
        } else if (strcmp(argv[i], "-primary") == 0) {
            primary = 1;
        }
    }

#ifdef __OpenBSD__
    {
        const char *home = getenv("HOME");
        char home_fontcfg[1024];
        char xauth_buf[1024];
        const char *xauth_path;

        snprintf(home_fontcfg, sizeof(home_fontcfg), "%s/.fontconfig",
                 home ? home : ".");
        if (unveil("/usr", "r")            == -1) { perror("unveil"); return 1; }
        if (unveil("/etc", "r")            == -1) { perror("unveil"); return 1; }
        if (unveil("/var", "r")            == -1) { perror("unveil"); return 1; }
        if (unveil("/tmp/.X11-unix", "rw") == -1) { perror("unveil"); return 1; }
        if (unveil(home_fontcfg, "r")      == -1) { perror("unveil"); return 1; }
        xauth_path = getenv("XAUTHORITY");
        if (!xauth_path) {
            snprintf(xauth_buf, sizeof(xauth_buf), "%s/.Xauthority",
                     home ? home : ".");
            xauth_path = xauth_buf;
        }
        if (unveil(xauth_path, "r")        == -1) { perror("unveil"); return 1; }
        if (unveil(NULL, NULL)             == -1) { perror("unveil"); return 1; }
        if (pledge("stdio rpath unix prot_exec", NULL) == -1) {
            perror("pledge");
            return 1;
        }
    }
#endif

    g_dpy = XOpenDisplay(NULL);
    if (!g_dpy) {
        fprintf(stderr, "7aclip: brak polaczenia z X11\n");
        return 1;
    }

    screen = DefaultScreen(g_dpy);
    root   = RootWindow(g_dpy, screen);

    InitAtoms(g_dpy);

    if (cli) {
        int ret = cli == 'p' ? CliPut(g_dpy) : CliGet(g_dpy, primary);

        XCloseDisplay(g_dpy);
        return ret;
    }

    if (geom_mask & WidthValue)  win_w = (int)geom_w;
    if (geom_mask & HeightValue) win_h = (int)geom_h;
    if (geom_mask & XValue)
        win_x = (geom_mask & XNegative)
              ? DisplayWidth(g_dpy, screen) - win_w + geom_x : geom_x;
    if (geom_mask & YValue)
        win_y = (geom_mask & YNegative)
              ? DisplayHeight(g_dpy, screen) - win_h + geom_y : geom_y;

    g_win = XCreateSimpleWindow(g_dpy, root, win_x, win_y, win_w, win_h, 0,
                                 BlackPixel(g_dpy, screen),
                                 WhitePixel(g_dpy, screen));
    XSelectInput(g_dpy, g_win,
                 ExposureMask | ButtonPressMask | ButtonReleaseMask |
                 PointerMotionMask | StructureNotifyMask | KeyPressMask |
                 PropertyChangeMask);
    /* Po tej selekcji `7aclip -put` znajduje nasze okno. */
    XSetSelectionOwner(g_dpy, a_manager, g_win, CurrentTime);
    XStoreName(g_dpy, g_win, app_title[0] ? app_title : app_name);
    XSetIconName(g_dpy, g_win, app_title[0] ? app_title : app_name);
    {
        XClassHint *ch = XAllocClassHint();
        ch->res_name  = app_name;
        ch->res_class = "7aClip";
        XSetClassHint(g_dpy, g_win, ch);
        XFree(ch);
    }

    sizehints = XAllocSizeHints();
    sizehints->flags     = PMinSize;
    sizehints->min_width  = 240;
    sizehints->min_height = 150;
    XSetWMNormalHints(g_dpy, g_win, sizehints);
    XFree(sizehints);

    XMapWindow(g_dpy, g_win);

    gc  = XCreateGC(g_dpy, g_win, 0, NULL);
    ctx = ui_init(g_dpy, g_win, gc, "-misc-fixed-medium-r-normal--13-*-*-*-*-*-iso10646-1", win_w, win_h);
    if (!ctx) {
        fprintf(stderr, "7aclip: ui_init nie powiodlo sie\n");
        XFreeGC(g_dpy, gc);
        XCloseDisplay(g_dpy);
        return 1;
    }
    ui_set_window_icon(ctx, content_paste_48_width, content_paste_48_height, content_paste_48_bits);

    /* Dwie klatki PRZED petla glowna, zeby zapelnic cache wysokosci boxa
     * zanim cokolwiek jest widoczne - patrz komentarz w utils/7aping.c
     * (ten sam wzorzec) i architektura w CLAUDE.md. Bez tego box
     * pokazywalby sie bez tla/bordera az do pierwszego X eventu. */
    ui_begin_frame(ctx);
    draw(ctx, win_w, win_h);
    ui_end_frame(ctx);
    ui_begin_frame(ctx);
    draw(ctx, win_w, win_h);
    ui_end_frame(ctx);

    next_poll = now_ms();  /* odpytaj od razu na starcie */
    running   = 1;
    redraw    = 1;

    while (running) {
        int xfd = ConnectionNumber(g_dpy);
        fd_set fds;
        struct timeval tv;
        long now, ms_left;

        if (!XPending(g_dpy)) {
            now      = now_ms();
            ms_left  = next_poll - now;

            if (ms_left <= 0) {
                RequestSelections(g_dpy, g_win);
                next_poll = now + POLL_MS;
                ms_left   = POLL_MS;
            }

            FD_ZERO(&fds);
            FD_SET(xfd, &fds);
            tv.tv_sec  = ms_left / 1000;
            tv.tv_usec = (ms_left % 1000) * 1000;
            select(xfd + 1, &fds, NULL, NULL, &tv);
        }

        while (XPending(g_dpy)) {
            XNextEvent(g_dpy, &ev);

            /* Selekcja: wyslana odpowiedz na nasze XConvertSelection */
            if (ev.type == SelectionNotify) {
                HandleSelectionNotify(g_dpy, g_win, &ev.xselection);
                redraw = 1;
                continue;
            }

            /* Tekst od `7aclip -put` */
            if (ev.type == PropertyNotify) {
                if (ev.xproperty.atom == a_put
                    && ev.xproperty.state == PropertyNewValue) {
                    HandlePut(g_dpy, g_win);
                    redraw = 1;
                }
                continue;
            }

            /* Ktos pyta nas o zawartosc selekcji */
            if (ev.type == SelectionRequest) {
                HandleSelectionRequest(g_dpy, &ev.xselectionrequest);
                continue;
            }

            /* Stracilismy wlasnosc selekcji (ktos inny skopiował cos) */
            if (ev.type == SelectionClear) {
                /* nie resetujemy g_selected - tylko przygotuj sie do odpytania */
                next_poll = now_ms(); /* odpytaj zaraz */
                continue;
            }

            ui_feed_event(ctx, &ev);

            switch (ev.type) {
            case Expose:
                if (ev.xexpose.count == 0) redraw = 1;
                break;
            case ButtonPress:
            case ButtonRelease:
            case MotionNotify:
                redraw = 1;
                break;
            case KeyPress: {
                char keybuf[16];
                KeySym ks;
                XLookupString(&ev.xkey, keybuf, sizeof(keybuf), &ks, NULL);
                if (ks == XK_Escape || ks == XK_q)
                    running = 0;
                if (ks == XK_Delete && g_selected >= 0 && g_selected < g_hist_n) {
                    /* usuń zaznaczony wpis */
                    memmove(g_hist[g_selected], g_hist[g_selected + 1],
                            (size_t)(g_hist_n - g_selected - 1) * sizeof(g_hist[0]));
                    g_hist_n--;
                    if (g_selected >= g_hist_n) g_selected = g_hist_n - 1;
                    redraw = 1;
                }
                break;
            }
            case MapNotify:
                XSetInputFocus(g_dpy, g_win, RevertToParent, CurrentTime);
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

        if (redraw) {
            ui_begin_frame(ctx);
            draw(ctx, win_w, win_h);
            ui_end_frame(ctx);
            redraw = 0;
        }

        /* Klikniecie wykryte w draw() (ui_hit_test); selekcje przejmujemy
         * od razu po klatce, zanim kolejne odpytanie PRIMARY zapyta
         * poprzedniego wlasciciela i zdejmie zaznaczenie. */
        if (g_claim_pending) {
            ClaimSelections(g_dpy, g_win);
            g_claim_pending = 0;
        }
    }

    ui_destroy(ctx);
    XFreeGC(g_dpy, gc);
    XCloseDisplay(g_dpy);
    return 0;
}
