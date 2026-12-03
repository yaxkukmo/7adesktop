/*
 * 7adisplay.c - ustawienia monitorow przez RandR, na bibliotece ui.c/ui.h
 * z tego katalogu.
 *
 * Nowa apka (nie port Xt/Xaw). RandR przez libXrandr wprost (bez forka
 * xrandr i parsowania jego wyjscia); wymaga RandR >= 1.3
 * (XRRGetScreenResourcesCurrent, XRRGetOutputPrimary).
 *
 * Uklad jak w 7awifi.c / 7amount.c: po lewej box z lista wyjsc
 * (naglowek Output/Mode/Rate/State, VISIBLE_ROWS wierszy, kolko myszy i
 * scrollbar ze strzalkami + kropkami stron), po prawej kolumna: box
 * informacyjny (boxInfoBackground) z ikona (computer_48.xbm albo
 * .xbm/.xpm/.svg z zasobu 7aDisplay.boxIcon), pod nim nazwa zaznaczonego
 * wyjscia i jego stan; na dole box informacyjny z komunikatami.
 *
 * Lista nie jest odpytywana co N sekund: XRRSelectInput na root i
 * odswiezenie na RRScreenChangeNotify (po XRRUpdateConfiguration) oraz
 * RRNotify (zmiana wyjscia/CRTC). Zaznaczenie trzymane po RROutput, wiec
 * przetrwa zmiane kolejnosci.
 */

#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/select.h>

#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/xpm.h>
#include <X11/extensions/Xrandr.h>
#include "../ui.h"
#include "../vicon.h"

#include "icons/computer_48.xbm"

#define ROW_H        22
#define BTN_GAP      4
#define COL_GAP       6
#define BOX_GAP       6
#define BOX_MARGIN_TB 6
#define LINE_LEN    256
#define NAME_LEN     32
#define MAX_OUTS     16
#define VISIBLE_ROWS  4
#define ICON_SIZE    48
#define SCROLLBAR_W  ROW_H
#define SCROLL_DOT_PITCH 14
#define SCROLL_DOT_R  4
#define MAX_MODES    64
#define MAX_CRTCS    16
#define CONFIRM_SEC  15

typedef struct {
    RRMode   id;
    unsigned w, h;
    double   rate;
} ModeInfo;

typedef struct {
    RROutput id;
    char     name[NAME_LEN];
    int      connected;
    RRCrtc   crtc;            /* None = wylaczone */
    RRMode   mode;
    int      x, y, w, h;
    double   rate;
    Rotation rot;
    int      primary;
    unsigned long mm_w, mm_h;
    char     mode_text[24];
    char     rate_text[16];
    ModeInfo modes[MAX_MODES];  /* kolejnosc serwera: preferowany pierwszy */
    int      nmodes;
} Out;

static Display *g_dpy;
static Window   g_root;
static int      g_rr_event;          /* baza zdarzen RandR */

static Out    g_out[MAX_OUTS];
static int    g_nout;
static int    g_sel = -1;
static RROutput g_sel_id = None;
static int    g_scroll;
static UiRect g_list_r;

static char g_status[LINE_LEN] = "Ready";

/* ikona boxu info; wlasciciel: main (XFreePixmap / vicon_free) */
static Pixmap g_icon = None;
static Vicon g_vicon;
static int g_has_vicon = 0;

static UiBoxStyle g_list_style, g_info_style, g_status_style, g_adj_style;
static int g_mode_w, g_rate_w, g_state_w, g_info_w, g_key_w;

/* Jasnosc: wlasciwosc RandR Backlight wyjscia, a bez niej dla panelu
 * laptopa doas -n wsconsctl display.brightness (OpenBSD), w ostatecznosci
 * rampa gamma CRTC. Temperatura zawsze przez gamma. Stan per wyjscie
 * tylko w pamieci; temperatura startuje z 6500 K (neutralnie), bo gammy
 * nie da sie wiarygodnie odczytac z powrotem na kelwiny. */
#define MAX_ADJ     (2 * MAX_OUTS)
#define BRIGHT_MIN   5
#define BRIGHT_STEP  5
#define TEMP_MIN  3000
#define TEMP_MAX  6500
#define TEMP_STEP  100
#define KNOB_R       7          /* galka suwaka, jak w 7avol.c */

enum { BL_RANDR, BL_WSCONS, BL_GAMMA };
enum { ADJ_BRIGHT, ADJ_TEMP, ADJ_N };

typedef struct {
    RROutput id;
    int      method;            /* BL_* */
    long     bl_min, bl_max;    /* zakres Backlight, tylko BL_RANDR */
    int      bright;            /* % */
    int      temp;              /* K */
} Adj;

static Adj    g_adj[MAX_ADJ];
static int    g_nadj;
static Atom   g_bl_atom = None;
static int    g_wscons = -1;    /* % z wsconsctl przy starcie, -1 = brak */
static int    g_drag;           /* ADJ_* + 1, 0 = brak przeciagania */
static UiRect g_adj_r[ADJ_N];

/* ------------------------------------------------------------------ */
/* RandR: odczyt                                                         */
/* ------------------------------------------------------------------ */

static const XRRModeInfo *
find_mode(const XRRScreenResources *res, RRMode id)
{
    int i;

    for (i = 0; i < res->nmode; i++)
        if (res->modes[i].id == id)
            return &res->modes[i];
    return NULL;
}

static double
mode_rate(const XRRModeInfo *m)
{
    double v = (double)m->hTotal * (double)m->vTotal;

    if (v <= 0)
        return 0;
    if (m->modeFlags & RR_DoubleScan)
        v *= 2;
    if (m->modeFlags & RR_Interlace)
        v /= 2;
    return (double)m->dotClock / v;
}

static void
fill_crtc(Out *o, const XRRScreenResources *res, XRROutputInfo *oi)
{
    XRRCrtcInfo *ci = XRRGetCrtcInfo(g_dpy, (XRRScreenResources *)res, oi->crtc);
    const XRRModeInfo *m;

    if (!ci)
        return;
    if (ci->mode != None) {
        o->crtc = oi->crtc;
        o->mode = ci->mode;
        o->x = ci->x;
        o->y = ci->y;
        o->w = (int)ci->width;
        o->h = (int)ci->height;
        o->rot = ci->rotation;
        m = find_mode(res, ci->mode);
        if (m) {
            o->rate = mode_rate(m);
            snprintf(o->mode_text, sizeof(o->mode_text), "%ux%u", m->width, m->height);
            snprintf(o->rate_text, sizeof(o->rate_text), "%.2f", o->rate);
        }
    }
    XRRFreeCrtcInfo(ci);
}

static void
add_output(const XRRScreenResources *res, RROutput id, RROutput primary)
{
    XRROutputInfo *oi;
    const XRRModeInfo *m;
    Out *o;
    int i;

    if (g_nout >= MAX_OUTS)
        return;
    oi = XRRGetOutputInfo(g_dpy, (XRRScreenResources *)res, id);
    if (!oi)
        return;
    o = &g_out[g_nout++];
    memset(o, 0, sizeof(*o));
    o->id = id;
    snprintf(o->name, sizeof(o->name), "%.*s", oi->nameLen, oi->name);
    o->connected = oi->connection == RR_Connected;
    o->primary = id == primary;
    o->mm_w = oi->mm_width;
    o->mm_h = oi->mm_height;
    o->rot = RR_Rotate_0;
    snprintf(o->mode_text, sizeof(o->mode_text), "-");
    snprintf(o->rate_text, sizeof(o->rate_text), "-");
    if (oi->crtc != None)
        fill_crtc(o, res, oi);
    for (i = 0; i < oi->nmode && o->nmodes < MAX_MODES; i++) {
        m = find_mode(res, oi->modes[i]);
        if (m)
            o->modes[o->nmodes++] = (ModeInfo){ m->id, m->width, m->height,
                                                mode_rate(m) };
    }
    XRRFreeOutputInfo(oi);
}

/* rozlaczone bez CRTC nic nie wnosza - pomijane */
static int
worth_listing(const Out *o)
{
    return o->connected || o->crtc != None;
}

static void
read_outputs(void)
{
    XRRScreenResources *res = XRRGetScreenResourcesCurrent(g_dpy, g_root);
    RROutput primary = XRRGetOutputPrimary(g_dpy, g_root);
    int i;

    g_nout = 0;
    g_sel = -1;
    if (!res) {
        snprintf(g_status, sizeof(g_status), "Cannot read screen resources");
        return;
    }
    for (i = 0; i < res->noutput; i++) {
        add_output(res, res->outputs[i], primary);
        if (g_nout > 0 && !worth_listing(&g_out[g_nout - 1]))
            g_nout--;
    }
    XRRFreeScreenResources(res);
    for (i = 0; i < g_nout; i++)
        if (g_out[i].id == g_sel_id)
            g_sel = i;
    if (g_sel < 0 && g_nout > 0) {
        g_sel = 0;
        g_sel_id = g_out[0].id;
    }
}

static void
select_out(int idx)
{
    if (idx < 0 || idx >= g_nout)
        return;
    g_sel = idx;
    g_sel_id = g_out[idx].id;
}

static const char *
out_state(const Out *o)
{
    if (!o->connected)
        return "Unplugged";
    if (o->crtc == None)
        return "Off";
    return o->primary ? "Primary" : "On";
}

/* ------------------------------------------------------------------ */
/* Jasnosc i temperatura                                                 */
/* ------------------------------------------------------------------ */

static int
in_rect(UiRect r, int x, int y)
{
    return r.w > 0 && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

static int
is_panel(const char *name)
{
    return strncmp(name, "eDP", 3) == 0 || strncmp(name, "LVDS", 4) == 0
        || strncmp(name, "DSI", 3) == 0;
}

/* zakres wlasciwosci Backlight wyjscia; 0 = wyjscie jej nie ma */
static int
bl_query(RROutput id, long *min, long *max)
{
    XRRPropertyInfo *pi;
    int ok;

    if (g_bl_atom == None)
        return 0;
    pi = XRRQueryOutputProperty(g_dpy, id, g_bl_atom);
    if (!pi)
        return 0;
    ok = pi->range && pi->num_values == 2 && pi->values[1] > pi->values[0];
    if (ok) {
        *min = pi->values[0];
        *max = pi->values[1];
    }
    XFree(pi);
    return ok;
}

static int
bl_get(RROutput id, long *v)
{
    unsigned char *data = NULL;
    unsigned long n, after;
    Atom type;
    int fmt, ok;

    if (XRRGetOutputProperty(g_dpy, id, g_bl_atom, 0, 4, False, False, None,
                             &type, &fmt, &n, &after, &data) != Success)
        return 0;
    ok = data && type == XA_INTEGER && fmt == 32 && n == 1;
    if (ok)
        *v = *(long *)data;
    if (data)
        XFree(data);
    return ok;
}

/* jasnosc panelu z wsconsctl w %, -1 = niedostepna (brak reguly doas,
 * brak wsdisplay albo nie OpenBSD); czytana raz przy starcie */
static int
wscons_read(void)
{
    FILE *p = popen("doas -n wsconsctl -n display.brightness 2>/dev/null", "r");
    double v = -1;
    int ok;

    if (!p)
        return -1;
    ok = fscanf(p, "%lf", &v) == 1;
    if (pclose(p) != 0 || !ok || v < 0 || v > 100)
        return -1;
    return (int)(v + 0.5);
}

/* fire-and-forget; dziecko zbiera SIGCHLD = SIG_IGN z main */
static void
wscons_set(int pct)
{
    char arg[48];
    pid_t pid;
    int fd;

    snprintf(arg, sizeof(arg), "display.brightness=%d", pct);
    pid = fork();
    if (pid == 0) {
        fd = open("/dev/null", O_WRONLY);
        if (fd >= 0)
            dup2(fd, STDOUT_FILENO);
        execlp("doas", "doas", "-n", "wsconsctl", arg, (char *)NULL);
        _exit(127);
    }
    if (pid < 0)
        snprintf(g_status, sizeof(g_status), "fork: %s", strerror(errno));
}

static void
adj_sync(Adj *a)
{
    long v;

    if (a->method == BL_RANDR && bl_get(a->id, &v))
        a->bright = (int)((v - a->bl_min) * 100 / (a->bl_max - a->bl_min));
}

static Adj *
adj_for(const Out *o)
{
    Adj *a;
    int i;

    for (i = 0; i < g_nadj; i++)
        if (g_adj[i].id == o->id)
            return &g_adj[i];
    if (g_nadj >= MAX_ADJ)
        return NULL;
    a = &g_adj[g_nadj++];
    a->id = o->id;
    a->bright = 100;
    a->temp = TEMP_MAX;
    if (bl_query(o->id, &a->bl_min, &a->bl_max)) {
        a->method = BL_RANDR;
        adj_sync(a);
    } else if (is_panel(o->name) && g_wscons >= 0) {
        a->method = BL_WSCONS;
        a->bright = g_wscons;
    } else {
        a->method = BL_GAMMA;
    }
    return a;
}

/* Tanner Helland (przyblizenie krzywej ciala doskonale czarnego), tylko
 * galaz t <= 66 - zakres TEMP_MIN..TEMP_MAX lezy cale ponizej 6600 K;
 * czerwony zawsze 1 */
static double
temp_green(int k)
{
    return 99.4708025861 * log(k / 100.0) - 161.1195681661;
}

static double
temp_blue(int k)
{
    double t = k / 100.0;

    return t <= 19 ? 0 : 138.5177312231 * log(t - 10) - 305.0447927307;
}

static double
clamp01(double v)
{
    return v < 0 ? 0 : v > 1 ? 1 : v;
}

/* rampa gamma CRTC: temperatura (6500 K = neutralnie) razy jasnosc, gdy
 * wyjscie nie ma podswietlenia sterowanego inaczej */
static void
apply_gamma(const Out *o, const Adj *a)
{
    double f = a->method == BL_GAMMA ? a->bright / 100.0 : 1.0;
    double cg = clamp01(temp_green(a->temp) / temp_green(TEMP_MAX));
    double cb = clamp01(temp_blue(a->temp) / temp_blue(TEMP_MAX));
    XRRCrtcGamma *g;
    double v;
    int n, i;

    if (o->crtc == None)
        return;
    n = XRRGetCrtcGammaSize(g_dpy, o->crtc);
    if (n < 2 || !(g = XRRAllocGamma(n)))
        return;
    for (i = 0; i < n; i++) {
        v = 65535.0 * i / (n - 1) * f;
        g->red[i]   = (unsigned short)(v + 0.5);
        g->green[i] = (unsigned short)(v * cg + 0.5);
        g->blue[i]  = (unsigned short)(v * cb + 0.5);
    }
    XRRSetCrtcGamma(g_dpy, o->crtc, g);
    XRRFreeGamma(g);
}

static const char *
method_name(int m)
{
    return m == BL_RANDR ? "backlight" : m == BL_WSCONS ? "wsconsctl" : "gamma";
}

/* final = koniec przeciagania; wsconsctl (fork) tylko wtedy */
static void
apply_adj(int id, const Out *o, const Adj *a, int final)
{
    long v;

    if (id == ADJ_TEMP) {
        apply_gamma(o, a);
    } else if (a->method == BL_RANDR) {
        v = a->bl_min + (a->bl_max - a->bl_min) * a->bright / 100;
        XRRChangeOutputProperty(g_dpy, o->id, g_bl_atom, XA_INTEGER, 32,
                                PropModeReplace, (unsigned char *)&v, 1);
    } else if (a->method == BL_WSCONS) {
        if (final)
            wscons_set(a->bright);
    } else {
        apply_gamma(o, a);
    }
    XFlush(g_dpy);
    if (final && id == ADJ_TEMP)
        snprintf(g_status, sizeof(g_status), "%s: temperature %d K", o->name, a->temp);
    else if (final)
        snprintf(g_status, sizeof(g_status), "%s: brightness %d%% (%s)",
                 o->name, a->bright, method_name(a->method));
}

/* suwak dziala tylko dla wlaczonego wyjscia (gamma potrzebuje CRTC) */
static Adj *
adj_current(const Out **op)
{
    const Out *o = g_sel >= 0 ? &g_out[g_sel] : NULL;

    if (!o || o->crtc == None)
        return NULL;
    *op = o;
    return adj_for(o);
}

static int *
adj_value(Adj *a, int id)
{
    return id == ADJ_TEMP ? &a->temp : &a->bright;
}

static int
adj_clamp(int id, int v)
{
    int lo = id == ADJ_TEMP ? TEMP_MIN : BRIGHT_MIN;
    int hi = id == ADJ_TEMP ? TEMP_MAX : 100;

    return v < lo ? lo : v > hi ? hi : v;
}

static void
adj_step(int id, int dir)
{
    const Out *o;
    Adj *a = adj_current(&o);
    int *v;

    if (!a)
        return;
    v = adj_value(a, id);
    *v = adj_clamp(id, *v + dir * (id == ADJ_TEMP ? TEMP_STEP : BRIGHT_STEP));
    apply_adj(id, o, a, 1);
}

/* galka miedzy x+KNOB_R a x+w-KNOB_R, jak ValueAt w 7avol.c */
static int
adj_at(UiRect r, int id, int mx)
{
    int span = r.w - 2 * KNOB_R;
    double frac = span > 0 ? clamp01((double)(mx - r.x - KNOB_R) / span) : 0;

    if (id == ADJ_TEMP)
        return TEMP_MIN + (int)(frac * (TEMP_MAX - TEMP_MIN) / TEMP_STEP + 0.5) * TEMP_STEP;
    return BRIGHT_MIN + (int)(frac * (100 - BRIGHT_MIN) + 0.5);
}

/* "najpierw stan, potem rysowanie" jak UpdateDrag w 7avol.c */
static void
update_drag(UiCtx *ctx)
{
    int id = g_drag - 1, mx, down, v, *cur;
    const Out *o;
    Adj *a;

    if (!g_drag)
        return;
    a = adj_current(&o);
    if (!a) {
        g_drag = 0;
        return;
    }
    ui_mouse_state(ctx, &mx, NULL, &down);
    cur = adj_value(a, id);
    v = adj_at(g_adj_r[id], id, mx);
    if (v != *cur) {
        *cur = v;
        apply_adj(id, o, a, 0);
    }
    if (!down) {
        g_drag = 0;
        apply_adj(id, o, a, 1);
    }
}

/* ------------------------------------------------------------------ */
/* Ikona                                                                 */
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
load_icon(UiCtx *ctx, Display *dpy, Window win, unsigned depth, char *path)
{
    Pixmap src = None, mask = None;
    XpmAttributes attrs;
    GC gc;
    int ox, oy;
    size_t len = strlen(path);

    if (len > 4 && strcmp(path + len - 4, ".svg") == 0) {
        g_has_vicon = vicon_load(dpy, path, ui_theme_box_info_bg(ctx), &g_vicon);
        if (!g_has_vicon)
            fprintf(stderr, "7adisplay: cannot load box icon %s\n", path);
        return;
    }
    memset(&attrs, 0, sizeof(attrs));
    if (XpmReadFileToPixmap(dpy, win, path, &src, &mask, &attrs) != XpmSuccess) {
        fprintf(stderr, "7adisplay: cannot load box icon %s\n", path);
        return;
    }
    if (attrs.width <= ICON_SIZE && attrs.height <= ICON_SIZE) {
        ox = (ICON_SIZE - (int) attrs.width) / 2;
        oy = (ICON_SIZE - (int) attrs.height) / 2;
        gc = XCreateGC(dpy, win, 0, NULL);
        g_icon = XCreatePixmap(dpy, win, ICON_SIZE, ICON_SIZE, depth);
        XSetForeground(dpy, gc, ui_theme_box_info_bg(ctx)->pixel);
        XFillRectangle(dpy, g_icon, gc, 0, 0, ICON_SIZE, ICON_SIZE);
        if (mask != None) {
            XSetClipMask(dpy, gc, mask);
            XSetClipOrigin(dpy, gc, ox, oy);
        }
        XCopyArea(dpy, src, g_icon, gc, 0, 0, attrs.width, attrs.height, ox, oy);
        XFreeGC(dpy, gc);
    } else {
        fprintf(stderr, "7adisplay: box icon %s larger than 48x48\n", path);
    }
    XFreePixmap(dpy, src);
    if (mask != None)
        XFreePixmap(dpy, mask);
    XpmFreeAttributes(&attrs);
}

/* ------------------------------------------------------------------ */
/* Rysowanie: lista                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    UiRect name, mode, rate, state;
} RowLayout;

static int
max_text(UiCtx *ctx, const char *const *s, int n)
{
    int i, w = 0;

    for (i = 0; i < n; i++)
        if (ui_text_width(ctx, s[i]) > w)
            w = ui_text_width(ctx, s[i]);
    return w + 2 * UI_CELL_PAD;
}

static void
init_style(UiCtx *ctx)
{
    static const char *const mode_s[]  = { "Mode", "3840x2160" };
    static const char *const rate_s[]  = { "Rate", "144.00" };
    static const char *const state_s[] = { "State", "Unplugged", "Primary" };
    static const char *const info_s[]  = { "Unplugged", "000x000 mm" };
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

    g_list_style = s;
    g_list_style.margin_l = ui_window_margin(ctx);
    g_list_style.margin_r = BOX_GAP / 2;
    g_list_style.bg_color = *ui_theme_box_bg(ctx);

    g_info_style = s;
    g_info_style.margin_l = BOX_GAP - BOX_GAP / 2;
    g_info_style.margin_r = ui_window_margin(ctx);
    g_info_style.bg_color = *ui_theme_box_info_bg(ctx);

    g_status_style = g_info_style;
    g_status_style.margin_l = ui_window_margin(ctx);

    g_adj_style = g_status_style;
    g_adj_style.bg_color = *ui_theme_box_bg(ctx);

    g_key_w = ui_bold_text_width(ctx, "Temperature") + ui_box_padding(ctx);

    g_mode_w  = max_text(ctx, mode_s, 2);
    g_rate_w  = max_text(ctx, rate_s, 2);
    g_state_w = max_text(ctx, state_s, 3);

    w = max_text(ctx, info_s, 2);
    if (ui_bold_text_width(ctx, "No selection") > w)
        w = ui_bold_text_width(ctx, "No selection");
    if (ICON_SIZE + 2 * ui_box_padding(ctx) + 2 > w)
        w = ICON_SIZE + 2 * ui_box_padding(ctx) + 2;
    g_info_w = w + g_info_style.margin_l + g_info_style.margin_r;
}

static RowLayout
layout_row(UiRect row)
{
    RowLayout lo;
    int name_w = row.w - g_mode_w - g_rate_w - g_state_w;

    if (name_w < 0)
        name_w = 0;
    lo.name  = (UiRect) { row.x, row.y, name_w, row.h };
    lo.mode  = (UiRect) { lo.name.x + lo.name.w, row.y, g_mode_w, row.h };
    lo.rate  = (UiRect) { lo.mode.x + lo.mode.w, row.y, g_rate_w, row.h };
    lo.state = (UiRect) { lo.rate.x + lo.rate.w, row.y, g_state_w, row.h };
    return lo;
}

static UiRect
cell_text(UiRect c)
{
    c.x += UI_CELL_PAD;
    c.w -= 2 * UI_CELL_PAD;
    return c;
}

static void
draw_header(UiCtx *ctx, UiBox *box, UiRect hdr, int lo_w)
{
    UiRect strip = ui_box_header_strip(box, hdr);
    RowLayout lo;
    int right = strip.x + strip.w;

    hdr.w = lo_w;
    lo = layout_row(hdr);
    ui_header_cell(ctx, (UiRect) { strip.x, strip.y, lo.mode.x - strip.x, strip.h },
                   lo.name.x + UI_CELL_PAD, "Output");
    ui_header_cell(ctx, (UiRect) { lo.mode.x - 1, strip.y, lo.mode.w + 1, strip.h },
                   lo.mode.x + UI_CELL_PAD, "Mode");
    ui_header_cell(ctx, (UiRect) { lo.rate.x - 1, strip.y, lo.rate.w + 1, strip.h },
                   lo.rate.x + UI_CELL_PAD, "Rate");
    ui_header_cell(ctx, (UiRect) { lo.state.x - 1, strip.y, right - lo.state.x + 1, strip.h },
                   lo.state.x + UI_CELL_PAD, "State");
}

static void
draw_out(UiCtx *ctx, UiRect row, int idx, int mx, int my)
{
    const Out *o = &g_out[idx];
    RowLayout lo = layout_row(row);
    int bold;

    if (ui_hit_test(ctx, row))
        select_out(idx);
    if (idx == g_sel ||
        (mx >= row.x && mx < row.x + row.w && my >= row.y && my < row.y + row.h))
        ui_fill_round_rect(ctx, row, ui_theme_accent(ctx));
    bold = ui_set_bold(ctx, o->primary);
    ui_label_ellipsis(ctx, cell_text(lo.name), o->name);
    ui_set_bold(ctx, bold);
    ui_label_ellipsis(ctx, cell_text(lo.mode), o->mode_text);
    ui_label_ellipsis(ctx, cell_text(lo.rate), o->rate_text);
    ui_label_ellipsis(ctx, cell_text(lo.state), out_state(o));
}

static int
max_scroll(void)
{
    return g_nout > VISIBLE_ROWS ? g_nout - VISIBLE_ROWS : 0;
}

static void
scroll_list(int delta)
{
    g_scroll += delta;
    if (g_scroll > max_scroll())
        g_scroll = max_scroll();
    if (g_scroll < 0)
        g_scroll = 0;
}

/* kropki stron - jak w 7awifi.c / 7atube.c */
static int
dots_current(int pages)
{
    if (g_scroll >= max_scroll())
        return pages - 1;
    return (g_scroll + VISIBLE_ROWS / 2) / VISIBLE_ROWS;
}

static int
dots_start(int visible, int pages, int current)
{
    int start = current - visible / 2;

    if (start > pages - visible)
        start = pages - visible;
    if (start < 0)
        start = 0;
    return start;
}

static void
draw_scroll_dots(UiCtx *ctx, UiRect track)
{
    int pages = 1 + (max_scroll() + VISIBLE_ROWS - 1) / VISIBLE_ROWS;
    int visible = track.h / SCROLL_DOT_PITCH;
    int current, start, y0, i;

    if (visible < 1)
        return;
    if (visible > pages)
        visible = pages;
    y0 = track.y + (track.h - visible * SCROLL_DOT_PITCH) / 2;

    start = dots_start(visible, pages, dots_current(pages));
    for (i = 0; i < visible; i++) {
        UiRect cell = { track.x, y0 + i * SCROLL_DOT_PITCH, track.w, SCROLL_DOT_PITCH };
        if (ui_hit_test(ctx, cell)) {
            g_scroll = (start + i) * VISIBLE_ROWS;
            scroll_list(0);
            break;
        }
    }

    current = dots_current(pages);
    start = dots_start(visible, pages, current);
    for (i = 0; i < visible; i++) {
        int cx = track.x + track.w / 2;
        int cy = y0 + i * SCROLL_DOT_PITCH + SCROLL_DOT_PITCH / 2;
        int more = (i == 0 && start > 0)
                || (i == visible - 1 && start + visible < pages);
        int r = more ? SCROLL_DOT_R / 2 : SCROLL_DOT_R;

        if (start + i == current)
            ui_fill_circle(ctx, cx, cy, r, ui_theme_fg(ctx));
        else
            ui_draw_circle(ctx, cx, cy, r, 1, ui_theme_fg(ctx));
    }
}

static void
draw_scrollbar(UiCtx *ctx, UiRect sb)
{
    UiRect up_r    = { sb.x, sb.y, sb.w, ROW_H };
    UiRect down_r  = { sb.x, sb.y + sb.h - ROW_H, sb.w, ROW_H };
    UiRect track_r = { sb.x, sb.y + ROW_H, sb.w, sb.h - 2 * ROW_H };
    int up = ui_arrow_button(ctx, up_r, UI_ARROW_UP);
    int down = ui_arrow_button(ctx, down_r, UI_ARROW_DOWN);

    scroll_list(up ? -1 : down ? 1 : 0);
    if (track_r.h > 0)
        draw_scroll_dots(ctx, track_r);
}

static void
draw_list(UiCtx *ctx, int w)
{
    UiBox *box;
    UiRect hdr, row;
    int i, mx, my, rows_w, list_h;

    ui_mouse_state(ctx, &mx, &my, NULL);
    box = ui_box_begin(ctx, "list", 0, 0, w, &g_list_style);
    hdr = ui_box_next_rect(box, ROW_H);
    rows_w = hdr.w - SCROLLBAR_W - COL_GAP;
    list_h = VISIBLE_ROWS * ROW_H + (VISIBLE_ROWS - 1) * g_list_style.gap;
    g_list_r = (UiRect) { hdr.x, hdr.y + ROW_H + g_list_style.gap, hdr.w, list_h };
    draw_header(ctx, box, hdr, rows_w);
    draw_scrollbar(ctx, (UiRect) { hdr.x + hdr.w - SCROLLBAR_W, g_list_r.y,
                                   SCROLLBAR_W, list_h });
    for (i = 0; i < VISIBLE_ROWS; i++) {
        row = ui_box_next_rect(box, ROW_H);
        row.w = rows_w;
        if (g_scroll + i < g_nout)
            draw_out(ctx, row, g_scroll + i, mx, my);
    }
    ui_box_end(box);
}

/* ------------------------------------------------------------------ */
/* Ustawienia wyjscia: formularz (pending) i Apply z Keep/Revert         */
/* ------------------------------------------------------------------ */

enum { POS_SAME, POS_LEFT, POS_RIGHT, POS_ABOVE, POS_BELOW, POS_N };

static const Rotation rot_val[4] = {
    RR_Rotate_0, RR_Rotate_90, RR_Rotate_180, RR_Rotate_270
};
static const char *const rot_name[4] = { "Normal", "Left", "Inverted", "Right" };
static const char *const pos_name[POS_N] = {
    "Same as", "Left of", "Right of", "Above", "Below"
};

/* zmiany w formularzu dla zaznaczonego wyjscia, dopoki nie ma Apply */
typedef struct {
    RROutput id;                /* None = do ustawienia od nowa */
    int      on, primary;
    RRMode   mode;
    int      rot;               /* indeks rot_val */
    int      pos;               /* POS_* wzgledem ref_out */
} Pend;

/* jeden CRTC: tryb, pozycja, obrot i wyjscia */
typedef struct {
    RRCrtc   id;
    RRMode   mode;              /* None = wylaczony */
    int      x, y;
    unsigned w, h;              /* po obrocie */
    Rotation rot;
    RROutput outs[MAX_OUTS];
    int      nouts;
} CrtcCfg;

/* cala konfiguracja ekranu; c[] w kolejnosci res->crtcs */
typedef struct {
    CrtcCfg  c[MAX_CRTCS];
    int      n;
    int      w, h, mm_w, mm_h;
    RROutput primary;
} Layout;

static Pend      g_pend;
static Layout    g_saved;       /* stan sprzed Apply, do Revert */
static long long g_confirm_ms;  /* termin Keep, 0 = nic nie czeka */
static int       g_xerr;

static long long
now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* sekundy do automatycznego Revert, w gore */
static int
confirm_left(void)
{
    long long left = g_confirm_ms - now_ms();

    return left > 0 ? (int)((left + 999) / 1000) : 0;
}

static const ModeInfo *
out_mode(const Out *o, RRMode id)
{
    int i;

    for (i = 0; i < o->nmodes; i++)
        if (o->modes[i].id == id)
            return &o->modes[i];
    return NULL;
}

/* pierwsze inne wlaczone wyjscie = punkt odniesienia dla pozycji */
static const Out *
ref_out(RROutput self)
{
    int i;

    for (i = 0; i < g_nout; i++)
        if (g_out[i].id != self && g_out[i].crtc != None)
            return &g_out[i];
    return NULL;
}

static int
pos_of(const Out *o)
{
    const Out *r = ref_out(o->id);

    if (!r || o->crtc == None || o->x >= r->x + r->w)
        return POS_RIGHT;
    if (o->x + o->w <= r->x)
        return POS_LEFT;
    if (o->y >= r->y + r->h)
        return POS_BELOW;
    if (o->y + o->h <= r->y)
        return POS_ABOVE;
    return POS_SAME;
}

static int
rot_index(Rotation r)
{
    int i;

    for (i = 0; i < 4; i++)
        if ((r & 0xf) == rot_val[i])
            return i;
    return 0;
}

static void
pend_reset(const Out *o)
{
    memset(&g_pend, 0, sizeof(g_pend));
    g_pend.id = o->id;
    g_pend.on = o->crtc != None;
    g_pend.primary = o->primary;
    if (o->crtc != None)
        g_pend.mode = o->mode;
    else
        g_pend.mode = o->nmodes > 0 ? o->modes[0].id : None;
    g_pend.rot = rot_index(o->rot);
    g_pend.pos = pos_of(o);
}

static int
pend_dirty(const Out *o)
{
    if (g_pend.on != (o->crtc != None) || g_pend.primary != o->primary)
        return 1;
    return g_pend.on && (g_pend.mode != o->mode || g_pend.rot != rot_index(o->rot)
                         || g_pend.pos != pos_of(o));
}

static int
same_size(const ModeInfo *a, const ModeInfo *b)
{
    return a->w == b->w && a->h == b->h;
}

/* poprzedni/nastepny rozmiar (pierwsze wystapienie kazdego rozmiaru w
 * kolejnosci serwera), z odswiezaniem najblizszym biezacemu */
static void
cycle_size(const Out *o, int dir)
{
    const ModeInfo *cur = out_mode(o, g_pend.mode);
    int sizes[MAX_MODES], n = 0, at = 0, i, j, best = -1;
    double d, bd = 0;

    for (i = 0; i < o->nmodes; i++) {
        for (j = 0; j < i && !same_size(&o->modes[i], &o->modes[j]); j++)
            ;
        if (j < i)
            continue;
        if (cur && same_size(&o->modes[i], cur))
            at = n;
        sizes[n++] = i;
    }
    at += dir;
    if (at < 0 || at >= n)
        return;
    for (i = 0; i < o->nmodes; i++) {
        if (!same_size(&o->modes[i], &o->modes[sizes[at]]))
            continue;
        d = fabs(o->modes[i].rate - (cur ? cur->rate : 60.0));
        if (best < 0 || d < bd) {
            best = i;
            bd = d;
        }
    }
    g_pend.mode = o->modes[best].id;
}

static void
cycle_rate(const Out *o, int dir)
{
    const ModeInfo *cur = out_mode(o, g_pend.mode);
    int i;

    if (!cur)
        return;
    for (i = (int)(cur - o->modes) + dir; i >= 0 && i < o->nmodes; i += dir)
        if (same_size(&o->modes[i], cur) && o->modes[i].rate != cur->rate) {
            g_pend.mode = o->modes[i].id;
            return;
        }
}

static void
layout_read(Layout *l, XRRScreenResources *res)
{
    int scr = DefaultScreen(g_dpy), i, k;
    XRRCrtcInfo *ci;
    CrtcCfg *c;

    memset(l, 0, sizeof(*l));
    l->w = DisplayWidth(g_dpy, scr);
    l->h = DisplayHeight(g_dpy, scr);
    l->mm_w = DisplayWidthMM(g_dpy, scr);
    l->mm_h = DisplayHeightMM(g_dpy, scr);
    l->primary = XRRGetOutputPrimary(g_dpy, g_root);
    for (i = 0; i < res->ncrtc && l->n < MAX_CRTCS; i++) {
        c = &l->c[l->n++];
        c->id = res->crtcs[i];
        c->rot = RR_Rotate_0;
        ci = XRRGetCrtcInfo(g_dpy, res, c->id);
        if (!ci)
            continue;
        c->mode = ci->mode;
        c->x = ci->x;
        c->y = ci->y;
        c->w = ci->width;
        c->h = ci->height;
        c->rot = ci->rotation;
        for (k = 0; k < ci->noutput && k < MAX_OUTS; k++)
            c->outs[k] = ci->outputs[k];
        c->nouts = k;
        XRRFreeCrtcInfo(ci);
    }
}

static CrtcCfg *
crtc_of(Layout *l, RROutput id)
{
    int i, k;

    for (i = 0; i < l->n; i++)
        for (k = 0; k < l->c[i].nouts; k++)
            if (l->c[i].outs[k] == id)
                return &l->c[i];
    return NULL;
}

/* wolny CRTC, ktory moze obsluzyc wyjscie */
static CrtcCfg *
free_crtc(Layout *l, XRRScreenResources *res, RROutput id)
{
    XRROutputInfo *oi = XRRGetOutputInfo(g_dpy, res, id);
    CrtcCfg *c = NULL;
    int i, k;

    for (i = 0; oi && i < oi->ncrtc && !c; i++)
        for (k = 0; k < l->n && !c; k++)
            if (l->c[k].id == oi->crtcs[i] && l->c[k].mode == None
                && l->c[k].nouts == 0)
                c = &l->c[k];
    if (oi)
        XRRFreeOutputInfo(oi);
    return c;
}

static void
place(CrtcCfg *c, const CrtcCfg *ref, int pos)
{
    c->x = ref ? ref->x : 0;
    c->y = ref ? ref->y : 0;
    if (!ref)
        return;
    if (pos == POS_LEFT)
        c->x = ref->x - (int)c->w;
    else if (pos == POS_RIGHT)
        c->x = ref->x + (int)ref->w;
    else if (pos == POS_ABOVE)
        c->y = ref->y - (int)c->h;
    else if (pos == POS_BELOW)
        c->y = ref->y + (int)ref->h;
}

/* wpisuje g_pend do l; NULL = ok, inaczej komunikat bledu */
static const char *
layout_set_output(Layout *l, XRRScreenResources *res, const Pend *p)
{
    CrtcCfg *c = crtc_of(l, p->id), *ref;
    const Out *ro = ref_out(p->id);
    const XRRModeInfo *m;

    l->primary = p->primary && p->on ? p->id
               : l->primary == p->id ? None : l->primary;
    if (!p->on) {
        if (c) {
            c->mode = None;
            c->nouts = 0;
        }
        return NULL;
    }
    if (!c)
        c = free_crtc(l, res, p->id);
    if (!c)
        return "No free CRTC for this output";
    m = find_mode(res, p->mode);
    if (!m)
        return "Mode not available";
    c->mode = p->mode;
    c->rot = rot_val[p->rot];
    c->w = p->rot & 1 ? m->height : m->width;
    c->h = p->rot & 1 ? m->width : m->height;
    c->outs[0] = p->id;
    c->nouts = 1;
    ref = ro ? crtc_of(l, ro->id) : NULL;
    place(c, ref != c ? ref : NULL, p->pos);
    return NULL;
}

/* przesuwa wszystko do (0,0) i liczy rozmiar ekranu (mm przy tym samym DPI) */
static const char *
layout_fit(Layout *l, const Layout *cur)
{
    int minx = 0, miny = 0, w = 0, h = 0, any = 0, i;
    int smin_w, smin_h, smax_w, smax_h;
    CrtcCfg *c;

    for (i = 0; i < l->n; i++) {
        c = &l->c[i];
        if (c->mode == None)
            continue;
        if (!any || c->x < minx)
            minx = c->x;
        if (!any || c->y < miny)
            miny = c->y;
        any = 1;
    }
    if (!any)
        return "Cannot turn off the last output";
    for (i = 0; i < l->n; i++) {
        c = &l->c[i];
        if (c->mode == None)
            continue;
        c->x -= minx;
        c->y -= miny;
        if (c->x + (int)c->w > w)
            w = c->x + (int)c->w;
        if (c->y + (int)c->h > h)
            h = c->y + (int)c->h;
    }
    if (XRRGetScreenSizeRange(g_dpy, g_root, &smin_w, &smin_h, &smax_w, &smax_h)) {
        if (w > smax_w || h > smax_h)
            return "Screen would be too large";
        w = w < smin_w ? smin_w : w;
        h = h < smin_h ? smin_h : h;
    }
    l->w = w;
    l->h = h;
    l->mm_w = cur->w > 0 ? (int)((double)w * cur->mm_w / cur->w + 0.5) : w * 254 / 960;
    l->mm_h = cur->h > 0 ? (int)((double)h * cur->mm_h / cur->h + 0.5) : h * 254 / 960;
    return NULL;
}

static int
crtc_differs(const CrtcCfg *a, const CrtcCfg *b)
{
    if (a->mode != b->mode || a->nouts != b->nouts)
        return 1;
    return a->mode != None
        && (a->x != b->x || a->y != b->y || a->rot != b->rot
            || memcmp(a->outs, b->outs, (size_t)a->nouts * sizeof(a->outs[0])) != 0);
}

static int
xerror(Display *dpy, XErrorEvent *e)
{
    (void)dpy;
    g_xerr = e->error_code ? e->error_code : 1;
    return 0;
}

/* Kolejnosc jak w xrandr: wylacza zmieniane CRTC, ustawia rozmiar
 * ekranu, wlacza je w nowej konfiguracji. Pod XGrabServer, bledy X
 * zbierane wlasnym handlerem zamiast zabijac apke. 0 = ok. */
static int
layout_apply(const Layout *want, XRRScreenResources *res)
{
    int (*old)(Display *, XErrorEvent *);
    Layout cur;
    const CrtcCfg *c;
    int i, fail = 0;

    layout_read(&cur, res);
    XSync(g_dpy, False);
    g_xerr = 0;
    old = XSetErrorHandler(xerror);
    XGrabServer(g_dpy);
    for (i = 0; i < want->n && i < cur.n; i++)
        if (crtc_differs(&cur.c[i], &want->c[i]) && cur.c[i].mode != None)
            fail |= XRRSetCrtcConfig(g_dpy, res, cur.c[i].id, CurrentTime, 0, 0,
                                     None, RR_Rotate_0, NULL, 0) != RRSetConfigSuccess;
    XRRSetScreenSize(g_dpy, g_root, want->w, want->h, want->mm_w, want->mm_h);
    for (i = 0; i < want->n && i < cur.n; i++) {
        c = &want->c[i];
        if (crtc_differs(&cur.c[i], c) && c->mode != None)
            fail |= XRRSetCrtcConfig(g_dpy, res, c->id, CurrentTime, c->x, c->y,
                                     c->mode, c->rot, (RROutput *)c->outs,
                                     c->nouts) != RRSetConfigSuccess;
    }
    if (want->primary != cur.primary)
        XRRSetOutputPrimary(g_dpy, g_root, want->primary);
    XUngrabServer(g_dpy);
    XSync(g_dpy, False);
    XSetErrorHandler(old);
    return fail || g_xerr;
}

static void
apply_pending(void)
{
    XRRScreenResources *res = XRRGetScreenResourcesCurrent(g_dpy, g_root);
    const char *err;
    Layout want;

    if (!res) {
        snprintf(g_status, sizeof(g_status), "Cannot read screen resources");
        return;
    }
    layout_read(&g_saved, res);
    want = g_saved;
    err = layout_set_output(&want, res, &g_pend);
    if (!err)
        err = layout_fit(&want, &g_saved);
    if (!err && layout_apply(&want, res)) {
        layout_apply(&g_saved, res);
        err = "Server rejected the configuration";
    }
    XRRFreeScreenResources(res);
    g_pend.id = None;
    if (err)
        snprintf(g_status, sizeof(g_status), "%s", err);
    else
        g_confirm_ms = now_ms() + CONFIRM_SEC * 1000;
}

static void
revert_layout(const char *why)
{
    XRRScreenResources *res = XRRGetScreenResourcesCurrent(g_dpy, g_root);

    g_confirm_ms = 0;
    g_pend.id = None;
    if (!res || layout_apply(&g_saved, res))
        snprintf(g_status, sizeof(g_status), "Revert failed");
    else
        snprintf(g_status, sizeof(g_status), "%s", why);
    if (res)
        XRRFreeScreenResources(res);
}

/* ------------------------------------------------------------------ */
/* Rysowanie: prawa kolumna, status                                      */
/* ------------------------------------------------------------------ */

static int
below_box(UiCtx *ctx, const char *id, int y)
{
    return y + g_info_style.margin_t + ui_box_height(ctx, id) + g_info_style.margin_b;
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
        ui_draw_bitmap(ctx, r.x + (r.w - computer_48_width) / 2, r.y + 2,
                       computer_48_width, computer_48_height, computer_48_bits,
                       ui_theme_icon_fg(ctx));
    ui_box_end(box);
}

static const Out *
sel_out(void)
{
    return g_sel >= 0 && g_sel < g_nout ? &g_out[g_sel] : NULL;
}

/* formularz sledzi zaznaczone wyjscie; po zmianie zaznaczenia od nowa */
static void
pend_sync(void)
{
    const Out *o = sel_out();

    if (!o)
        g_pend.id = None;
    else if (g_pend.id != o->id)
        pend_reset(o);
}

/* Enabled/Primary pod info, dolny rowno z dolem listy */
static void
draw_toggles(UiCtx *ctx, const Out *o, UiRect r)
{
    int on = g_pend.on, primary = g_pend.primary;

    if (!o || g_confirm_ms || (o->nmodes == 0 && o->crtc == None))
        return;
    r.y = g_list_r.y + g_list_r.h - 2 * ROW_H - g_list_style.gap;
    if (ui_checkbox(ctx, r, "Enabled", &on)) {
        g_pend.on = on;
        if (!on)
            g_pend.primary = 0;
    }
    r.y += ROW_H + g_list_style.gap;
    if (ui_checkbox(ctx, r, "Primary", &primary) && g_pend.on)
        g_pend.primary = primary;
}

static void
draw_info(UiCtx *ctx, int x, int w)
{
    const Out *o = sel_out();
    char size[32];
    UiRect r;
    int bold;

    draw_icon_box(ctx, x, w);
    r = (UiRect) { x + g_info_style.margin_l, below_box(ctx, "icon", 0),
                   w - g_info_style.margin_l - g_info_style.margin_r, ROW_H };
    bold = ui_set_bold(ctx, 1);
    ui_label_ellipsis(ctx, r, o ? o->name : "No selection");
    ui_set_bold(ctx, bold);
    draw_toggles(ctx, o, r);
    if (!o)
        return;
    r.y += ROW_H;
    ui_label_centered(ctx, r, out_state(o));
    if (o->mm_w > 0 && o->mm_h > 0) {
        snprintf(size, sizeof(size), "%lux%lu mm", o->mm_w, o->mm_h);
        r.y += ROW_H;
        ui_label_centered(ctx, r, size);
    }
}

/* Suwak jak DrawSlider w 7avol.c: tor wygladajacy jak ui_meter,
 * wypelniony od poczatku do galki, wartosc od lewej pod galka, galka =
 * trojkat ostrzem w dol (tlo okna, obwodka kolorem tekstu). frac < 0 =
 * pusty tor bez galki (brak wlaczonego wyjscia). */
static void
draw_slider(UiCtx *ctx, UiRect r, double frac, const char *value)
{
    int span = r.w - 2 * KNOB_R;
    int kx = r.x + KNOB_R + (span > 0 && frac > 0 ? (int)(span * frac + 0.5) : 0);
    int cy = r.y + r.h / 2;
    int pad = ui_box_padding(ctx);
    UiRect fill = { r.x, r.y, kx - r.x, r.h };
    XPoint knob[3];

    ui_fill_round_rect(ctx, r, ui_theme_bar_inactive_bg(ctx));
    if (frac >= 0 && fill.w > 0)
        ui_fill_round_rect(ctx, fill, ui_theme_bar_active_bg(ctx));
    ui_draw_bevel(ctx, r, 1, ui_theme_line_fg(ctx), 1);
    ui_draw_inner_bevel(ctx, r, 1, ui_theme_line_fg(ctx),
                        ui_theme_bar_inactive_bg(ctx), 1);
    ui_label(ctx, (UiRect){ r.x + pad, r.y, r.w - 2 * pad, r.h }, value);
    if (frac < 0)
        return;
    knob[0] = (XPoint){ (short)(kx - KNOB_R), (short)(cy - KNOB_R) };
    knob[1] = (XPoint){ (short)(kx + KNOB_R), (short)(cy - KNOB_R) };
    knob[2] = (XPoint){ (short)kx, (short)(cy + KNOB_R) };
    ui_fill_triangle(ctx, knob[0].x, knob[0].y, knob[1].x, knob[1].y,
                     knob[2].x, knob[2].y, ui_theme_bg(ctx));
    ui_draw_polyline(ctx, knob, 3, 1, ui_theme_fg(ctx));
}

static void
draw_adj_row(UiCtx *ctx, UiRect row, int id, const Adj *a)
{
    static const char *const keys[ADJ_N] = { "Brightness", "Temperature" };
    UiRect sr = { row.x + g_key_w, row.y, row.w - g_key_w, row.h };
    char text[48];
    int bold = ui_set_bold(ctx, 1);

    ui_label(ctx, (UiRect){ row.x, row.y, g_key_w, row.h }, keys[id]);
    ui_set_bold(ctx, bold);
    g_adj_r[id] = a ? sr : (UiRect){ 0, 0, 0, 0 };
    if (!a)
        draw_slider(ctx, sr, -1, "-");
    else if (id == ADJ_TEMP) {
        snprintf(text, sizeof(text), "%d K", a->temp);
        draw_slider(ctx, sr, (double)(a->temp - TEMP_MIN) / (TEMP_MAX - TEMP_MIN), text);
    } else {
        snprintf(text, sizeof(text), "%d%% (%s)", a->bright, method_name(a->method));
        draw_slider(ctx, sr, (double)(a->bright - BRIGHT_MIN) / (100 - BRIGHT_MIN), text);
    }
}

static void
draw_adj(UiCtx *ctx, int y, int w)
{
    const Out *o;
    const Adj *a;
    UiBox *box;
    int id;

    update_drag(ctx);
    a = adj_current(&o);
    box = ui_box_begin(ctx, "adj", 0, y, w, &g_adj_style);
    for (id = 0; id < ADJ_N; id++)
        draw_adj_row(ctx, ui_box_next_rect(box, ROW_H), id, a);
    ui_box_end(box);
}

/* [<] tekst [>]; zwraca -1/+1 po kliknieciu strzalki, bez strzalek gdy
 * !active. Strzalka rysowana PO przycisku, inaczej tlo ja zakryje. */
static int
spinner(UiCtx *ctx, UiRect r, const char *text, int active)
{
    UiRect left = { r.x, r.y, ROW_H, r.h };
    UiRect right = { r.x + r.w - ROW_H, r.y, ROW_H, r.h };
    int step = 0;

    ui_label_centered(ctx, (UiRect){ r.x + ROW_H, r.y, r.w - 2 * ROW_H, r.h }, text);
    if (!active)
        return 0;
    if (ui_button(ctx, left, ""))
        step = -1;
    ui_draw_arrow(ctx, left, UI_ARROW_LEFT);
    if (ui_button(ctx, right, ""))
        step = 1;
    ui_draw_arrow(ctx, right, UI_ARROW_RIGHT);
    return step;
}

static int
field(UiCtx *ctx, UiRect r, const char *key, const char *text, int active)
{
    int bold = ui_set_bold(ctx, 1);

    ui_label(ctx, (UiRect){ r.x, r.y, g_key_w, r.h }, key);
    ui_set_bold(ctx, bold);
    return spinner(ctx, (UiRect){ r.x + g_key_w, r.y, r.w - g_key_w, r.h }, text, active);
}

static void
draw_mode_row(UiCtx *ctx, UiRect row, const Out *o, int active)
{
    const ModeInfo *m = o ? out_mode(o, g_pend.mode) : NULL;
    int half = (row.w - BOX_GAP) / 2, d;
    char size[24] = "-", rate[16] = "-";

    if (m) {
        snprintf(size, sizeof(size), "%dx%d", m->w, m->h);
        snprintf(rate, sizeof(rate), "%.2f Hz", m->rate);
    }
    d = field(ctx, (UiRect){ row.x, row.y, half, row.h }, "Resolution", size, active && m);
    if (d)
        cycle_size(o, d);
    d = field(ctx, (UiRect){ row.x + row.w - half, row.y, half, row.h }, "Rate", rate,
              active && m);
    if (d)
        cycle_rate(o, d);
}

static void
draw_place_row(UiCtx *ctx, UiRect row, const Out *o, int active)
{
    const Out *ref = o ? ref_out(o->id) : NULL;
    int half = (row.w - BOX_GAP) / 2, d;
    char pos[48] = "-";

    if (ref)
        snprintf(pos, sizeof(pos), "%s %s", pos_name[g_pend.pos], ref->name);
    d = field(ctx, (UiRect){ row.x, row.y, half, row.h }, "Rotation",
              active ? rot_name[g_pend.rot] : "-", active);
    if (d)
        g_pend.rot = (g_pend.rot + 4 + d) % 4;
    d = field(ctx, (UiRect){ row.x + row.w - half, row.y, half, row.h }, "Position", pos,
              active && ref);
    if (d)
        g_pend.pos = (g_pend.pos + POS_N + d) % POS_N;
}

/* Apply/Reset, a po Apply pytanie Keep/Revert z odliczaniem */
static void
draw_apply_row(UiCtx *ctx, UiRect row, const Out *o)
{
    int bw_keep = ui_button_width(ctx, "Revert"), bw_apply = ui_button_width(ctx, "Apply");
    UiRect b2, b1;
    char text[64];

    if (ui_button_width(ctx, "Keep") > bw_keep)
        bw_keep = ui_button_width(ctx, "Keep");
    if (ui_button_width(ctx, "Reset") > bw_apply)
        bw_apply = ui_button_width(ctx, "Reset");
    if (g_confirm_ms) {
        b2 = (UiRect){ row.x + row.w - bw_keep, row.y, bw_keep, row.h };
        b1 = (UiRect){ b2.x - BOX_GAP - bw_keep, row.y, bw_keep, row.h };
        snprintf(text, sizeof(text), "Keep this configuration? Reverting in %d s",
                 confirm_left());
        ui_label_ellipsis(ctx, (UiRect){ row.x, row.y, b1.x - BOX_GAP - row.x, row.h }, text);
        if (ui_button(ctx, b1, "Revert"))
            revert_layout("Reverted");
        if (g_confirm_ms && ui_button(ctx, b2, "Keep")) {
            g_confirm_ms = 0;
            snprintf(g_status, sizeof(g_status), "Configuration kept");
        }
        return;
    }
    if (!o || !pend_dirty(o))
        return;
    b2 = (UiRect){ row.x + row.w - bw_apply, row.y, bw_apply, row.h };
    b1 = (UiRect){ b2.x - BOX_GAP - bw_apply, row.y, bw_apply, row.h };
    if (ui_button(ctx, b1, "Reset"))
        pend_reset(o);
    if (ui_button(ctx, b2, "Apply"))
        apply_pending();
}

static void
draw_settings(UiCtx *ctx, int y, int w)
{
    const Out *o = sel_out();
    int active = o && g_pend.on && !g_confirm_ms;
    UiBox *box = ui_box_begin(ctx, "set", 0, y, w, &g_adj_style);

    draw_mode_row(ctx, ui_box_next_rect(box, ROW_H), o, active);
    draw_place_row(ctx, ui_box_next_rect(box, ROW_H), o, active);
    draw_apply_row(ctx, ui_box_next_rect(box, ROW_H), o);
    ui_box_end(box);
}

static void
draw(UiCtx *ctx, int win_w)
{
    UiBox *box;
    UiRect r;
    int list_w = win_w - g_info_w, h;

    pend_sync();
    draw_list(ctx, list_w);
    draw_info(ctx, list_w, g_info_w);
    h = below_box(ctx, "list", 0);
    draw_settings(ctx, h, win_w);
    h = below_box(ctx, "set", h);
    draw_adj(ctx, h, win_w);
    h = below_box(ctx, "adj", h);
    box = ui_box_begin(ctx, "status", 0, h, win_w, &g_status_style);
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

/* jak window_height w 7awifi.c: box listy + box statusu */
static int
window_height(void)
{
    return BOX_MARGIN_TB + 2 + 4 + (VISIBLE_ROWS + 1) * ROW_H + VISIBLE_ROWS * 2
         + BOX_MARGIN_TB
         + BOX_MARGIN_TB + 2 + 4 + 3 * ROW_H + 2 * 2 + BOX_MARGIN_TB
         + BOX_MARGIN_TB + 2 + 4 + ADJ_N * ROW_H + (ADJ_N - 1) * 2 + BOX_MARGIN_TB
         + BOX_MARGIN_TB + 2 + 4 + ROW_H + BOX_MARGIN_TB;
}

static void
usage(void)
{
    fprintf(stderr, "Usage: 7adisplay [-geometry GEOM] [-title TEXT] [-name NAME]\n");
}

/* zdarzenia RandR: zwraca 1, gdy konfiguracja sie zmienila */
static int
handle_randr(XEvent *ev)
{
    if (ev->type == g_rr_event + RRScreenChangeNotify) {
        XRRUpdateConfiguration(ev);
        return 1;
    }
    return ev->type == g_rr_event + RRNotify;
}

int
main(int argc, char **argv)
{
    Display *dpy;
    Window   win, root;
    GC       gc;
    UiCtx   *ctx;
    XEvent   ev;
    int      screen, win_w, win_h, win_x = 0, win_y = 0, min_w, min_h;
    int      geom_x = 0, geom_y = 0, geom_mask = 0, running = 1, redraw = 1, i;
    int      rr_err, rr_major = 0, rr_minor = 0, reread = 1, shown_left = -1;
    unsigned geom_w = 0, geom_h = 0;
    char     title[128]   = "7adisplay";
    char     app_name[64] = "7adisplay";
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
            usage();
            return 1;
        }
    }

    dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "7adisplay: XOpenDisplay failed\n");
        return 1;
    }
    if (!XRRQueryExtension(dpy, &g_rr_event, &rr_err)
        || !XRRQueryVersion(dpy, &rr_major, &rr_minor)
        || rr_major < 1 || (rr_major == 1 && rr_minor < 3)) {
        fprintf(stderr, "7adisplay: RandR 1.3 or newer required\n");
        XCloseDisplay(dpy);
        return 1;
    }
    screen = DefaultScreen(dpy);
    root   = RootWindow(dpy, screen);
    g_dpy  = dpy;
    g_root = root;
    XRRSelectInput(dpy, root, RRScreenChangeNotifyMask | RRCrtcChangeNotifyMask
                   | RROutputChangeNotifyMask | RROutputPropertyNotifyMask);
    g_bl_atom = XInternAtom(dpy, "Backlight", True);
    if (g_bl_atom == None)
        g_bl_atom = XInternAtom(dpy, "BACKLIGHT", True);
    /* popen przed SIG_IGN - pclose potrzebuje statusu dziecka */
    g_wscons = wscons_read();
    signal(SIGCHLD, SIG_IGN);
    ui_resource_string(dpy, "7aDisplay.boxIcon", "7aDisplay.BoxIcon",
                       icon_raw, sizeof(icon_raw), "");
    expand_home(icon_raw, icon_path, sizeof(icon_path));

    win_w = 560;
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
        ch->res_class = "7adisplay";
        XSetClassHint(dpy, win, ch);
        XFree(ch);
    }

    gc  = XCreateGC(dpy, win, 0, NULL);  /* zwalniany XFreeGC na koncu main */
    ctx = ui_init(dpy, win, gc, "-misc-fixed-medium-r-normal--13-*-*-*-*-*-iso10646-1",
                  win_w, win_h);
    if (!ctx) {
        fprintf(stderr, "7adisplay: ui_init failed\n");
        XFreeGC(dpy, gc);
        XCloseDisplay(dpy);
        return 1;
    }
    init_style(ctx);
    if (icon_path[0])
        load_icon(ctx, dpy, win, (unsigned)DefaultDepth(dpy, screen), icon_path);

    min_w = 440;
    min_h = win_h;
    if (geom_mask & WidthValue)
        win_w = (int)geom_w < min_w ? min_w : (int)geom_w;
    if (geom_mask & XValue)
        win_x = (geom_mask & XNegative) ? DisplayWidth(dpy, screen) - win_w + geom_x : geom_x;
    if (geom_mask & YValue)
        win_y = (geom_mask & YNegative) ? DisplayHeight(dpy, screen) - win_h + geom_y : geom_y;
    XMoveResizeWindow(dpy, win, win_x, win_y, (unsigned)win_w, (unsigned)win_h);
    ui_resize(ctx, win_w, win_h);
    {
        /* wysokosc stala - liczba wierszy listy nie zalezy od okna */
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
        sh->min_height = min_h;
        sh->max_width  = 32000;
        sh->max_height = min_h;
        XSetWMNormalHints(dpy, win, sh);
        XFree(sh);
    }
    XMapWindow(dpy, win);
    ui_set_window_icon(ctx, computer_48_width, computer_48_height, computer_48_bits);

    while (running) {
        while (XPending(dpy)) {
            XNextEvent(dpy, &ev);
            if (handle_randr(&ev)) {
                reread = 1;
                continue;
            }
            if (ev.type == ButtonPress
                && (ev.xbutton.button == Button4 || ev.xbutton.button == Button5)) {
                for (i = 0; i < ADJ_N; i++)
                    if (in_rect(g_adj_r[i], ev.xbutton.x, ev.xbutton.y))
                        adj_step(i, ev.xbutton.button == Button4 ? 1 : -1);
                if (ev.xbutton.x >= g_list_r.x && ev.xbutton.x < g_list_r.x + g_list_r.w
                    && ev.xbutton.y >= g_list_r.y && ev.xbutton.y < g_list_r.y + g_list_r.h)
                    scroll_list(ev.xbutton.button == Button4 ? -1 : 1);
                redraw = 1;
                continue;
            }
            if (ev.type == ButtonRelease
                && (ev.xbutton.button == Button4 || ev.xbutton.button == Button5))
                continue;
            ui_feed_event(ctx, &ev);
            switch (ev.type) {
            case Expose:
                if (ev.xexpose.count == 0)
                    redraw = 1;
                break;
            case KeyPress: {
                KeySym sym = XLookupKeysym(&ev.xkey, 0);
                if (sym == XK_q || sym == XK_Escape)
                    running = 0;
                else if ((sym == XK_j || sym == XK_Down) && g_sel + 1 < g_nout)
                    select_out(g_sel + 1);
                else if ((sym == XK_k || sym == XK_Up) && g_sel > 0)
                    select_out(g_sel - 1);
                if (g_sel >= 0 && g_sel < g_scroll)
                    g_scroll = g_sel;
                if (g_sel >= g_scroll + VISIBLE_ROWS)
                    g_scroll = g_sel - VISIBLE_ROWS + 1;
                redraw = 1;
                break;
            }
            case ButtonPress:
                for (i = 0; i < ADJ_N; i++)
                    if (ev.xbutton.button == Button1
                        && in_rect(g_adj_r[i], ev.xbutton.x, ev.xbutton.y))
                        g_drag = i + 1;
                redraw = 1;
                break;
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

        if (reread) {
            /* niezatwierdzone zmiany w formularzu przetrwaja odswiezenie */
            const Out *o = sel_out();
            int keep = o && g_pend.id == o->id && pend_dirty(o);

            read_outputs();
            if (!keep)
                g_pend.id = None;
            scroll_list(0);
            /* wlasne zmiany Backlight w trakcie przeciagania tez tu wracaja */
            for (i = 0; i < g_nadj && !g_drag; i++)
                adj_sync(&g_adj[i]);
            reread = 0;
            redraw = 1;
        }
        if (g_confirm_ms) {
            if (confirm_left() == 0)
                revert_layout("No answer - reverted");
            if (confirm_left() != shown_left) {
                shown_left = confirm_left();
                redraw = 1;
            }
        }
        if (redraw) {
            /* druga klatka pokazuje stan zmieniony klikiem w pierwszej */
            frame(ctx, win_w);
            frame(ctx, win_w);
            redraw = 0;
        }

        {
            fd_set rfds;
            int xfd = ConnectionNumber(dpy);
            struct timeval tick = { 0, 200000 };

            if (XPending(dpy))
                continue;
            FD_ZERO(&rfds);
            FD_SET(xfd, &rfds);
            if (select(xfd + 1, &rfds, NULL, NULL, g_confirm_ms ? &tick : NULL) < 0
                && errno != EINTR)
                break;
        }
    }

    /* zamkniecie okna bez Keep = jak brak odpowiedzi */
    if (g_confirm_ms)
        revert_layout("Reverted");
    if (g_icon != None)
        XFreePixmap(dpy, g_icon);
    vicon_free(dpy, &g_vicon);
    ui_destroy(ctx);
    XFreeGC(dpy, gc);
    XCloseDisplay(dpy);
    return 0;
}
