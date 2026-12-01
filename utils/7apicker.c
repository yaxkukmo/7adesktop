/*
 * 7apicker.c - probnik koloru z ekranu, na bibliotece ui.c/ui.h z tego
 * katalogu.
 *
 * Nowa apka (nie port Xt/Xaw). Przycisk Pick (albo klawisz p, albo flaga
 * -pick przy starcie - pod skrot klawiszowy w menedzerze okien) przechwytuje
 * mysz i klawiature na oknie root (XGrabPointer/XGrabKeyboard, kursor
 * krzyzyk): ruch myszy na zywo podglada kolor piksela pod kursorem, lewy
 * klik zatwierdza, prawy klik albo Esc anuluje (wraca poprzedni kolor).
 * Piksel czytany przez XGetImage 1x1 z roota, RGB przez XQueryColor na
 * domyslnej mapie kolorow - okno apki jest na tej samej domyslnej wizualce,
 * wiec ten sam numer piksela rysuje probke bez alokacji koloru.
 *
 * Uklad: po lewej (bez boxa, rowno z krawedzia windowMargin) duza probka i czterema formatami (Hex #rrggbb,
 * RGB, HSV, X11 rgb:rr/gg/bb - ten ostatni wprost do .Xresources), kazdy
 * z przyciskiem Copy; po prawej box informacyjny (boxInfoBackground) z
 * ikona (colorize_48.xbm albo .xpm/.svg z zasobu 7aPicker.boxIcon, jak w
 * 7amount.c), pod nim przycisk Pick rowno z dolem lewego boxa. Pod spodem
 * box z historia (ostatnie MAX_HIST kolorow, klik = wybor), na dole box
 * informacyjny (boxInfoBackground) z linia statusu.
 *
 * Schowek: po zatwierdzeniu kolor w formacie Hex trafia od razu do PRIMARY
 * i CLIPBOARD (surowe ICCCM jak w 7aclip.c: TARGETS/UTF8_STRING/STRING);
 * Copy przy formacie podmienia tresc. Apka musi dzialac, zeby schowek byl
 * dostepny (brak menedzera schowka - mozna uzyc 7aclip). Historia tylko w
 * pamieci, wszystko w stalych buforach, bez malloc.
 *
 * Klawiatura: p = Pick, c = kopiuj Hex, q/Esc = wyjscie.
 */

#define _DEFAULT_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>
#include <X11/xpm.h>
#include "../ui.h"
#include "../vicon.h"

#include "icons/colorize_48.xbm"

#define ROW_H        22
#define COL_GAP       6
#define BOX_GAP       6
#define BOX_MARGIN_TB 6
#define BOX_ROW_GAP   2
#define ICON_SIZE    48
#define MAX_HIST     16
#define HIST_SW      24
#define HIST_GAP      4
#define NFORMATS      4
#define TEXT_LEN     64

typedef struct {
    XColor c;      /* pixel + 16-bitowe RGB z XQueryColor */
    int    valid;
} Pick;

static Display *g_dpy;
static Window   g_win, g_root;

static Pick g_cur;
static Pick g_before;              /* kolor sprzed Pick - do anulowania */
static Pick g_hist[MAX_HIST];
static int  g_nhist;
static int  g_picking;
static int  g_want_pick;

static char g_clip[TEXT_LEN];      /* tresc serwowana jako PRIMARY/CLIPBOARD */
static Atom a_clipboard, a_utf8, a_targets;

static char g_status[128] = "Press Pick and click anywhere on the screen";

/* ikona boxu info; wlasciciel: main (XFreePixmap / vicon_free) */
static Pixmap g_icon = None;
static Vicon  g_vicon;
static int    g_has_vicon = 0;

static UiBoxStyle g_left_style, g_info_style, g_wide_style, g_status_style;
static int g_info_w, g_label_w;

static const char *const g_format_names[NFORMATS] = { "Hex", "RGB", "HSV", "X11" };

/* ------------------------------------------------------------------ */
/* Kolor                                                                 */
/* ------------------------------------------------------------------ */

static void
rgb8(const XColor *c, int *r, int *g, int *b)
{
    *r = c->red >> 8;
    *g = c->green >> 8;
    *b = c->blue >> 8;
}

static void
rgb_to_hsv(int r, int g, int b, int *h, int *s, int *v)
{
    int max = r > g ? (r > b ? r : b) : (g > b ? g : b);
    int min = r < g ? (r < b ? r : b) : (g < b ? g : b);
    int d = max - min;

    *v = max * 100 / 255;
    *s = max ? d * 100 / max : 0;
    if (d == 0)
        *h = 0;
    else if (max == r)
        *h = (60 * (g - b) / d + 360) % 360;
    else if (max == g)
        *h = 60 * (b - r) / d + 120;
    else
        *h = 60 * (r - g) / d + 240;
}

static void
format_color(const XColor *c, int fmt, char *out, size_t cap)
{
    int r, g, b, h, s, v;

    rgb8(c, &r, &g, &b);
    switch (fmt) {
    case 0:
        snprintf(out, cap, "#%02x%02x%02x", r, g, b);
        break;
    case 1:
        snprintf(out, cap, "%d, %d, %d", r, g, b);
        break;
    case 2:
        rgb_to_hsv(r, g, b, &h, &s, &v);
        snprintf(out, cap, "%d\xc2\xb0, %d%%, %d%%", h, s, v);
        break;
    default:
        snprintf(out, cap, "rgb:%02x/%02x/%02x", r, g, b);
        break;
    }
}

/* piksel roota pod (x, y); 0 = poza ekranem albo blad XGetImage */
static int
sample(int x, int y, Pick *out)
{
    XImage *img;
    int sw = DisplayWidth(g_dpy, DefaultScreen(g_dpy));
    int sh = DisplayHeight(g_dpy, DefaultScreen(g_dpy));

    if (x < 0 || y < 0 || x >= sw || y >= sh)
        return 0;
    img = XGetImage(g_dpy, g_root, x, y, 1, 1, AllPlanes, ZPixmap);
    if (!img)
        return 0;
    memset(&out->c, 0, sizeof(out->c));
    out->c.pixel = XGetPixel(img, 0, 0);
    XDestroyImage(img);
    XQueryColor(g_dpy, DefaultColormap(g_dpy, DefaultScreen(g_dpy)), &out->c);
    out->valid = 1;
    return 1;
}

static int
same_color(const Pick *a, const Pick *b)
{
    return a->c.red == b->c.red && a->c.green == b->c.green && a->c.blue == b->c.blue;
}

/* na poczatek historii; ten sam kolor wczesniej - przesuniety na poczatek */
static void
hist_push(const Pick *p)
{
    int i, n = g_nhist < MAX_HIST ? g_nhist : MAX_HIST - 1;

    for (i = 0; i < g_nhist; i++)
        if (same_color(&g_hist[i], p))
            break;
    if (i < g_nhist)
        n = i;
    memmove(&g_hist[1], &g_hist[0], (size_t)n * sizeof(g_hist[0]));
    g_hist[0] = *p;
    if (i == g_nhist && g_nhist < MAX_HIST)
        g_nhist++;
}

/* ------------------------------------------------------------------ */
/* Schowek - jak w 7aclip.c                                              */
/* ------------------------------------------------------------------ */

static void
copy_text(const char *text)
{
    snprintf(g_clip, sizeof(g_clip), "%s", text);
    XSetSelectionOwner(g_dpy, XA_PRIMARY, g_win, CurrentTime);
    XSetSelectionOwner(g_dpy, a_clipboard, g_win, CurrentTime);
    if (XGetSelectionOwner(g_dpy, a_clipboard) == g_win)
        snprintf(g_status, sizeof(g_status), "Copied %s", g_clip);
    else
        snprintf(g_status, sizeof(g_status), "Cannot own the clipboard");
}

static void
copy_format(int fmt)
{
    char text[TEXT_LEN];

    if (!g_cur.valid)
        return;
    format_color(&g_cur.c, fmt, text, sizeof(text));
    copy_text(text);
}

static void
handle_selection_request(XSelectionRequestEvent *req)
{
    XSelectionEvent reply;
    Atom supported[3];

    memset(&reply, 0, sizeof(reply));
    reply.type      = SelectionNotify;
    reply.display   = req->display;
    reply.requestor = req->requestor;
    reply.selection = req->selection;
    reply.target    = req->target;
    reply.property  = None;
    reply.time      = req->time;

    if (g_clip[0] && req->property != None) {
        if (req->target == a_targets) {
            supported[0] = a_targets;
            supported[1] = a_utf8;
            supported[2] = XA_STRING;
            XChangeProperty(g_dpy, req->requestor, req->property, XA_ATOM, 32,
                            PropModeReplace, (unsigned char *)supported, 3);
            reply.property = req->property;
        } else if (req->target == a_utf8 || req->target == XA_STRING) {
            XChangeProperty(g_dpy, req->requestor, req->property, req->target, 8,
                            PropModeReplace, (unsigned char *)g_clip,
                            (int)strlen(g_clip));
            reply.property = req->property;
        }
    }
    XSendEvent(g_dpy, req->requestor, False, 0, (XEvent *)&reply);
}

/* ------------------------------------------------------------------ */
/* Probkowanie                                                           */
/* ------------------------------------------------------------------ */

static void
start_pick(Cursor cross)
{
    unsigned mask = ButtonPressMask | PointerMotionMask;

    g_want_pick = 0;
    if (g_picking)
        return;
    if (XGrabPointer(g_dpy, g_root, False, mask, GrabModeAsync, GrabModeAsync,
                     None, cross, CurrentTime) != GrabSuccess) {
        snprintf(g_status, sizeof(g_status), "Cannot grab the pointer");
        return;
    }
    XGrabKeyboard(g_dpy, g_root, False, GrabModeAsync, GrabModeAsync, CurrentTime);
    g_before  = g_cur;
    g_picking = 1;
    snprintf(g_status, sizeof(g_status),
             "Click to pick, right click or Esc to cancel");
}

static void
end_pick(int commit)
{
    char hex[TEXT_LEN];

    XUngrabPointer(g_dpy, CurrentTime);
    XUngrabKeyboard(g_dpy, CurrentTime);
    g_picking = 0;
    if (!commit || !g_cur.valid) {
        g_cur = g_before;
        snprintf(g_status, sizeof(g_status), "Cancelled");
        return;
    }
    hist_push(&g_cur);
    format_color(&g_cur.c, 0, hex, sizeof(hex));
    copy_text(hex);
}

/* zdarzenia w trakcie grab - wspolrzedne wzgledem roota, nie dla ui */
static void
pick_event(XEvent *ev)
{
    switch (ev->type) {
    case MotionNotify:
        sample(ev->xmotion.x_root, ev->xmotion.y_root, &g_cur);
        break;
    case ButtonPress:
        if (ev->xbutton.button == Button1)
            end_pick(sample(ev->xbutton.x_root, ev->xbutton.y_root, &g_cur));
        else if (ev->xbutton.button == Button3)
            end_pick(0);
        break;
    case KeyPress:
        if (XLookupKeysym(&ev->xkey, 0) == XK_Escape)
            end_pick(0);
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Ikona - jak w 7amount.c                                               */
/* ------------------------------------------------------------------ */

static void
expand_home(const char *in, char *out, size_t outsz)
{
    const char *home = getenv("HOME");

    if (in[0] == '~' && (in[1] == '/' || in[1] == '\0') && home)
        snprintf(out, outsz, "%s%s", home, in + 1);
    else
        snprintf(out, outsz, "%s", in);
}

static void
load_icon(UiCtx *ctx, unsigned depth, char *path)
{
    Pixmap src = None, mask = None;
    XpmAttributes attrs;
    GC gc;
    int ox, oy;
    size_t len = strlen(path);

    if (len > 4 && strcmp(path + len - 4, ".svg") == 0) {
        g_has_vicon = vicon_load(g_dpy, path, ui_theme_box_info_bg(ctx), &g_vicon);
        if (!g_has_vicon)
            fprintf(stderr, "7apicker: cannot load box icon %s\n", path);
        return;
    }
    memset(&attrs, 0, sizeof(attrs));
    if (XpmReadFileToPixmap(g_dpy, g_win, path, &src, &mask, &attrs) != XpmSuccess) {
        fprintf(stderr, "7apicker: cannot load box icon %s\n", path);
        return;
    }
    if (attrs.width <= ICON_SIZE && attrs.height <= ICON_SIZE) {
        ox = (ICON_SIZE - (int) attrs.width) / 2;
        oy = (ICON_SIZE - (int) attrs.height) / 2;
        gc = XCreateGC(g_dpy, g_win, 0, NULL);
        g_icon = XCreatePixmap(g_dpy, g_win, ICON_SIZE, ICON_SIZE, depth);
        XSetForeground(g_dpy, gc, ui_theme_box_info_bg(ctx)->pixel);
        XFillRectangle(g_dpy, g_icon, gc, 0, 0, ICON_SIZE, ICON_SIZE);
        if (mask != None) {
            XSetClipMask(g_dpy, gc, mask);
            XSetClipOrigin(g_dpy, gc, ox, oy);
        }
        XCopyArea(g_dpy, src, g_icon, gc, 0, 0, attrs.width, attrs.height, ox, oy);
        XFreeGC(g_dpy, gc);
    } else {
        fprintf(stderr, "7apicker: box icon %s larger than 48x48\n", path);
    }
    XFreePixmap(g_dpy, src);
    if (mask != None)
        XFreePixmap(g_dpy, mask);
    XpmFreeAttributes(&attrs);
}

/* ------------------------------------------------------------------ */
/* Rysowanie                                                             */
/* ------------------------------------------------------------------ */

static void
init_style(UiCtx *ctx)
{
    UiBoxStyle s = {0};
    int i, w, bold;

    s.margin_t   = BOX_MARGIN_TB;
    s.margin_b   = BOX_MARGIN_TB;
    s.padding_l  = ui_box_padding(ctx);
    s.padding_r  = ui_box_padding(ctx);
    s.padding_t  = 2;
    s.padding_b  = 2;
    s.gap        = BOX_ROW_GAP;
    s.border_w   = 1;
    s.border_color = *ui_theme_line_fg(ctx);

    g_left_style = s;
    g_left_style.margin_l = ui_window_margin(ctx);
    g_left_style.margin_r = BOX_GAP / 2;
    g_left_style.bg_color = *ui_theme_box_bg(ctx);

    g_info_style = s;
    g_info_style.margin_l = BOX_GAP - BOX_GAP / 2;
    g_info_style.margin_r = ui_window_margin(ctx);
    g_info_style.bg_color = *ui_theme_box_info_bg(ctx);

    g_wide_style = g_left_style;
    g_wide_style.margin_r = ui_window_margin(ctx);

    g_status_style = g_wide_style;
    g_status_style.bg_color = *ui_theme_box_info_bg(ctx);

    /* bez boxa: tylko uklad, tresc od krawedzi wyznaczonej przez windowMargin */
    g_left_style.transparent = 1;
    g_left_style.border_w  = 0;
    g_left_style.padding_l = 0;
    g_left_style.padding_r = 0;

    w = ui_button_width(ctx, "Pick");
    if (ICON_SIZE + 2 * ui_box_padding(ctx) + 2 > w)
        w = ICON_SIZE + 2 * ui_box_padding(ctx) + 2;
    g_info_w = w + g_info_style.margin_l + g_info_style.margin_r;

    bold = ui_set_bold(ctx, 1);
    g_label_w = 0;
    for (i = 0; i < NFORMATS; i++)
        if (ui_text_width(ctx, g_format_names[i]) > g_label_w)
            g_label_w = ui_text_width(ctx, g_format_names[i]);
    ui_set_bold(ctx, bold);
}

static int
below_box(UiCtx *ctx, const char *id, int y)
{
    return y + BOX_MARGIN_TB + ui_box_height(ctx, id) + BOX_MARGIN_TB;
}

static void
draw_swatch(UiCtx *ctx, UiRect r, const Pick *p)
{
    if (p->valid)
        ui_fill_rect(ctx, r, &p->c);
    ui_draw_border(ctx, r, 1, ui_theme_line_fg(ctx));
}

static void
draw_format_row(UiCtx *ctx, UiRect r, int fmt)
{
    char text[TEXT_LEN];
    int bold, bw = ui_button_width(ctx, "Copy");
    UiRect val = { r.x + g_label_w + COL_GAP, r.y,
                   r.w - g_label_w - 2 * COL_GAP - bw, r.h };

    bold = ui_set_bold(ctx, 1);
    ui_label(ctx, (UiRect) { r.x, r.y, g_label_w, r.h }, g_format_names[fmt]);
    ui_set_bold(ctx, bold);
    if (!g_cur.valid) {
        ui_label(ctx, val, "-");
        return;
    }
    format_color(&g_cur.c, fmt, text, sizeof(text));
    if (val.w > 0)
        ui_label_ellipsis(ctx, val, text);
    if (!g_picking && ui_button(ctx, (UiRect) { r.x + r.w - bw, r.y, bw, r.h }, "Copy"))
        copy_format(fmt);
}

/* lewy box: kwadratowa probka na wysokosc wszystkich wierszy + formaty */
static void
draw_color(UiCtx *ctx, int w)
{
    UiBox *box = ui_box_begin(ctx, "color", 0, 0, w, &g_left_style);
    int side = NFORMATS * ROW_H + (NFORMATS - 1) * BOX_ROW_GAP;
    UiRect r;
    int i;

    for (i = 0; i < NFORMATS; i++) {
        r = ui_box_next_rect(box, ROW_H);
        if (i == 0)
            draw_swatch(ctx, (UiRect) { r.x, r.y, side, side }, &g_cur);
        r.x += side + COL_GAP;
        r.w -= side + COL_GAP;
        draw_format_row(ctx, r, i);
    }
    ui_box_end(box);
}

static void
draw_icon_box(UiCtx *ctx, int x, int w)
{
    UiBox *box = ui_box_begin(ctx, "icon", x, 0, w, &g_info_style);
    UiRect r = ui_box_next_rect(box, ICON_SIZE + 4);
    UiRect ir = { r.x + (r.w - ICON_SIZE) / 2, r.y + 2, ICON_SIZE, ICON_SIZE };

    if (g_has_vicon)
        vicon_draw(ctx, &g_vicon, ir);
    else if (g_icon != None)
        ui_draw_pixmap(ctx, ir, g_icon);
    else
        ui_draw_bitmap(ctx, r.x + (r.w - colorize_48_width) / 2, r.y + 2,
                       colorize_48_width, colorize_48_height, colorize_48_bits,
                       ui_theme_icon_fg(ctx));
    ui_box_end(box);
}

/* prawa kolumna: ikona, Pick dolna krawedzia rowno z dolem lewego boxa */
static void
draw_info(UiCtx *ctx, int x, int w)
{
    UiRect r;

    draw_icon_box(ctx, x, w);
    r.x = x + g_info_style.margin_l;
    r.w = w - g_info_style.margin_l - g_info_style.margin_r;
    r.h = ROW_H;
    r.y = BOX_MARGIN_TB + ui_box_height(ctx, "color") - ROW_H;
    if (!g_picking && ui_button(ctx, r, "Pick"))
        g_want_pick = 1;
}

static void
draw_history(UiCtx *ctx, int y, int w)
{
    UiBox *box = ui_box_begin(ctx, "history", 0, y, w, &g_wide_style);
    UiRect r = ui_box_next_rect(box, HIST_SW + 4), sw;
    char hex[TEXT_LEN];
    int i, mx, my;

    ui_mouse_state(ctx, &mx, &my, NULL);
    for (i = 0; i < g_nhist; i++) {
        sw = (UiRect) { r.x + 2 + i * (HIST_SW + HIST_GAP), r.y + 2, HIST_SW, HIST_SW };
        if (sw.x + sw.w > r.x + r.w)
            break;
        if (!g_picking && ui_hit_test(ctx, sw)) {
            g_cur = g_hist[i];
            format_color(&g_cur.c, 0, hex, sizeof(hex));
            copy_text(hex);
        }
        draw_swatch(ctx, sw, &g_hist[i]);
        if (same_color(&g_hist[i], &g_cur)
            || (mx >= sw.x && mx < sw.x + sw.w && my >= sw.y && my < sw.y + sw.h))
            ui_draw_border(ctx, (UiRect) { sw.x - 2, sw.y - 2, sw.w + 4, sw.h + 4 },
                           1, ui_theme_fg(ctx));
    }
    if (g_nhist == 0)
        ui_label(ctx, (UiRect) { r.x, r.y + (r.h - ROW_H) / 2, r.w, ROW_H },
                 "No history yet");
    ui_box_end(box);
}

static void
draw(UiCtx *ctx, int win_w)
{
    UiBox *box;
    UiRect r;
    int left_w = win_w - g_info_w, y;

    draw_color(ctx, left_w);
    draw_info(ctx, left_w, g_info_w);
    y = below_box(ctx, "color", 0);
    draw_history(ctx, y - BOX_MARGIN_TB, win_w);
    y = below_box(ctx, "history", y - BOX_MARGIN_TB);
    box = ui_box_begin(ctx, "status", 0, y - BOX_MARGIN_TB, win_w, &g_status_style);
    r = ui_box_next_rect(box, ROW_H);
    if (r.w > 0)
        ui_label_ellipsis(ctx, r, g_status);
    ui_box_end(box);
}

/* ------------------------------------------------------------------ */
/* main                                                                  */
/* ------------------------------------------------------------------ */

static void
frame(UiCtx *ctx, int win_w)
{
    ui_begin_frame(ctx);
    draw(ctx, win_w);
    ui_end_frame(ctx);
}

/* boxy stykaja sie marginesem (jeden BOX_MARGIN_TB miedzy kolejnymi) */
static int
window_height(void)
{
    int color = NFORMATS * ROW_H + (NFORMATS - 1) * BOX_ROW_GAP;

    return BOX_MARGIN_TB
         + 4 + color + BOX_MARGIN_TB
         + 2 + 4 + HIST_SW + 4 + BOX_MARGIN_TB
         + 2 + 4 + ROW_H + BOX_MARGIN_TB;
}

static void
usage(void)
{
    fprintf(stderr, "Usage: 7apicker [-pick] [-geometry GEOM] [-title TEXT] [-name NAME]\n");
}

int
main(int argc, char **argv)
{
    GC       gc;
    UiCtx   *ctx;
    XEvent   ev;
    Cursor   cross;
    int      screen, win_w, win_h, win_x = 0, win_y = 0, min_w;
    int      geom_x = 0, geom_y = 0, geom_mask = 0, running = 1, i;
    unsigned geom_w = 0, geom_h = 0;
    char     title[128]   = "7apicker";
    char     app_name[64] = "7apicker";
    char     icon_raw[512], icon_path[512];

    for (i = 1; i < argc; i++) {
        if ((strcmp(argv[i], "-geometry") == 0 || strcmp(argv[i], "-geom") == 0)
            && i + 1 < argc) {
            geom_mask = XParseGeometry(argv[++i], &geom_x, &geom_y, &geom_w, &geom_h);
        } else if (strcmp(argv[i], "-title") == 0 && i + 1 < argc) {
            snprintf(title, sizeof(title), "%s", argv[++i]);
        } else if (strcmp(argv[i], "-name") == 0 && i + 1 < argc) {
            snprintf(app_name, sizeof(app_name), "%s", argv[++i]);
        } else if (strcmp(argv[i], "-pick") == 0) {
            g_want_pick = 1;
        } else {
            usage();
            return 1;
        }
    }

    g_dpy = XOpenDisplay(NULL);
    if (!g_dpy) {
        fprintf(stderr, "7apicker: XOpenDisplay failed\n");
        return 1;
    }
    screen = DefaultScreen(g_dpy);
    g_root = RootWindow(g_dpy, screen);
    a_clipboard = XInternAtom(g_dpy, "CLIPBOARD", False);
    a_utf8      = XInternAtom(g_dpy, "UTF8_STRING", False);
    a_targets   = XInternAtom(g_dpy, "TARGETS", False);
    ui_resource_string(g_dpy, "7aPicker.boxIcon", "7aPicker.BoxIcon",
                       icon_raw, sizeof(icon_raw), "");
    expand_home(icon_raw, icon_path, sizeof(icon_path));

    win_w = 400;
    win_h = window_height();
    g_win = XCreateSimpleWindow(g_dpy, g_root, 0, 0, (unsigned)win_w, (unsigned)win_h,
                                0, BlackPixel(g_dpy, screen), WhitePixel(g_dpy, screen));
    XSelectInput(g_dpy, g_win, ExposureMask | ButtonPressMask | ButtonReleaseMask |
                 PointerMotionMask | StructureNotifyMask | KeyPressMask);
    XStoreName(g_dpy, g_win, title);
    XSetIconName(g_dpy, g_win, title);
    {
        XClassHint *ch = XAllocClassHint();
        ch->res_name  = app_name;
        ch->res_class = "7apicker";
        XSetClassHint(g_dpy, g_win, ch);
        XFree(ch);
    }

    gc  = XCreateGC(g_dpy, g_win, 0, NULL);  /* zwalniany XFreeGC na koncu main */
    ctx = ui_init(g_dpy, g_win, gc, "-misc-fixed-medium-r-normal--13-*-*-*-*-*-iso10646-1",
                  win_w, win_h);
    if (!ctx) {
        fprintf(stderr, "7apicker: ui_init failed\n");
        XFreeGC(g_dpy, gc);
        XCloseDisplay(g_dpy);
        return 1;
    }
    init_style(ctx);
    if (icon_path[0])
        load_icon(ctx, (unsigned)DefaultDepth(g_dpy, screen), icon_path);
    cross = XCreateFontCursor(g_dpy, XC_crosshair);  /* XFreeCursor na koncu */

    min_w = 320;
    if (geom_mask & WidthValue)
        win_w = (int)geom_w < min_w ? min_w : (int)geom_w;
    if (geom_mask & XValue)
        win_x = (geom_mask & XNegative) ? DisplayWidth(g_dpy, screen) - win_w + geom_x : geom_x;
    if (geom_mask & YValue)
        win_y = (geom_mask & YNegative) ? DisplayHeight(g_dpy, screen) - win_h + geom_y : geom_y;
    XMoveResizeWindow(g_dpy, g_win, win_x, win_y, (unsigned)win_w, (unsigned)win_h);
    ui_resize(ctx, win_w, win_h);
    {
        /* wysokosc stala - zawartosc nie zalezy od okna */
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
        XSetWMNormalHints(g_dpy, g_win, sh);
        XFree(sh);
    }
    XMapWindow(g_dpy, g_win);
    ui_set_window_icon(ctx, colorize_48_width, colorize_48_height, colorize_48_bits);
    if (g_want_pick)
        start_pick(cross);

    while (running) {
        XNextEvent(g_dpy, &ev);
        if (ev.type == SelectionRequest) {
            handle_selection_request(&ev.xselectionrequest);
            continue;
        }
        if (g_picking && (ev.type == MotionNotify || ev.type == ButtonPress
                          || ev.type == KeyPress)) {
            pick_event(&ev);
        } else {
            ui_feed_event(ctx, &ev);
            switch (ev.type) {
            case KeyPress: {
                KeySym sym = XLookupKeysym(&ev.xkey, 0);
                if (sym == XK_q || sym == XK_Escape)
                    running = 0;
                else if (sym == XK_p)
                    g_want_pick = 1;
                else if (sym == XK_c)
                    copy_format(0);
                break;
            }
            case ConfigureNotify:
                if (ev.xconfigure.width != win_w || ev.xconfigure.height != win_h) {
                    win_w = ev.xconfigure.width;
                    win_h = ev.xconfigure.height;
                    ui_resize(ctx, win_w, win_h);
                }
                break;
            }
        }
        if (!running || XPending(g_dpy))
            continue;
        /* druga klatka pokazuje stan zmieniony klikiem w pierwszej */
        frame(ctx, win_w);
        frame(ctx, win_w);
        if (g_want_pick) {
            start_pick(cross);
            frame(ctx, win_w);
        }
    }

    if (g_picking) {
        XUngrabPointer(g_dpy, CurrentTime);
        XUngrabKeyboard(g_dpy, CurrentTime);
    }
    XFreeCursor(g_dpy, cross);
    if (g_icon != None)
        XFreePixmap(g_dpy, g_icon);
    vicon_free(g_dpy, &g_vicon);
    ui_destroy(ctx);
    XFreeGC(g_dpy, gc);
    XCloseDisplay(g_dpy);
    return 0;
}
