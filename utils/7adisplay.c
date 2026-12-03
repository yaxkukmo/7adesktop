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
#define TAB_H        22
#define TAB_INDENT    8
#define ADJ_GAP      12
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
#define POLL_MS      1000       /* odczyt jasnosci na zakladce Color */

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

static UiBoxStyle g_list_style, g_info_style, g_status_style;
static UiBoxStyle g_ls_style[2];    /* listy ustawien: lewa, prawa */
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
    int      kept_bright;       /* zatwierdzone Keep, do Revert */
    int      kept_temp;
} Adj;

static Adj    g_adj[MAX_ADJ];
static int    g_nadj;
static Atom   g_bl_atom = None;
static int    g_wscons = -1;    /* % z wsconsctl przy starcie, -1 = brak */
static int    g_drag;           /* ADJ_* + 1, 0 = brak przeciagania */
static UiRect g_adj_r[ADJ_N];
/* zmiana suwaka czeka na Keep jak Apply trybu: brak odpowiedzi albo
 * zamkniecie okna = powrot do kept_* (np. jasnosc 5% = czarny ekran) */
static long long g_adj_confirm_ms;
static RROutput  g_adj_confirm_out;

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

static long long
now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* sekundy do terminu deadline (ms z now_ms), zaokraglone w gore */
static int
secs_left(long long deadline)
{
    long long left = deadline - now_ms();

    return left > 0 ? (int)((left + 999) / 1000) : 0;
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

/* ostatnia komenda uruchomiona forkiem, pokazywana w polu Command */
static char g_cmd[128];

/* fire-and-forget; dziecko zbiera SIGCHLD = SIG_IGN z main */
static void
wscons_set(int pct)
{
    char arg[48];
    pid_t pid;
    int fd;

    snprintf(arg, sizeof(arg), "display.brightness=%d", pct);
    snprintf(g_cmd, sizeof(g_cmd), "doas -n wsconsctl %s", arg);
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
    a->kept_bright = a->bright;
    a->kept_temp = a->temp;
    return a;
}

/* jasnosc zmieniana z zewnatrz (klawisze laptopa) nie daje zdarzenia
 * RandR, wiec na zakladce Color czytana co POLL_MS; nie w trakcie
 * przeciagania ani odliczania Keep. 1 = cos sie zmienilo */
static int
adj_poll(void)
{
    int i, v, changed = 0, ws = -2;
    Adj *a;

    for (i = 0; i < g_nadj; i++) {
        a = &g_adj[i];
        v = a->bright;
        if (a->method == BL_RANDR) {
            adj_sync(a);
        } else if (a->method == BL_WSCONS) {
            if (ws == -2)
                ws = wscons_read();
            if (ws >= 0)
                a->bright = ws;
        }
        if (a->bright != v) {
            a->kept_bright = a->bright;
            changed = 1;
        }
    }
    return changed;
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
    if (final && (a->bright != a->kept_bright || a->temp != a->kept_temp)) {
        g_adj_confirm_ms = now_ms() + CONFIRM_SEC * 1000;
        g_adj_confirm_out = o->id;
    }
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
    if (!a || g_adj_r[id].w <= 2 * KNOB_R) {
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

static Adj *
adj_confirm_target(const Out **op)
{
    int i;

    for (i = 0; i < g_nout; i++)
        if (g_out[i].id == g_adj_confirm_out && g_out[i].crtc != None) {
            *op = &g_out[i];
            return adj_for(&g_out[i]);
        }
    return NULL;
}

static void
adj_keep(void)
{
    const Out *o;
    Adj *a = adj_confirm_target(&o);

    g_adj_confirm_ms = 0;
    if (!a)
        return;
    a->kept_bright = a->bright;
    a->kept_temp = a->temp;
    snprintf(g_status, sizeof(g_status), "%s: color kept", o->name);
}

/* powrot do kept_*; wartosci rowne kept_*, wiec apply_adj nie startuje
 * nowego odliczania */
static void
adj_revert(const char *why)
{
    const Out *o;
    Adj *a = adj_confirm_target(&o);

    g_adj_confirm_ms = 0;
    g_drag = 0;
    if (!a)
        return;
    a->bright = a->kept_bright;
    a->temp = a->kept_temp;
    apply_adj(ADJ_BRIGHT, o, a, 1);
    apply_adj(ADJ_TEMP, o, a, 1);
    snprintf(g_status, sizeof(g_status), "%s: %s", o->name, why);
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
    static const char *const toggle_s[] = { "Enabled", "Primary" };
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

    g_ls_style[0] = g_list_style;
    g_ls_style[1] = g_list_style;
    g_ls_style[1].margin_l = g_info_style.margin_l;
    g_ls_style[1].margin_r = g_info_style.margin_r;

    g_key_w = ui_bold_text_width(ctx, "Temperature") + ui_box_padding(ctx);

    g_mode_w  = max_text(ctx, mode_s, 2);
    g_rate_w  = max_text(ctx, rate_s, 2);
    g_state_w = max_text(ctx, state_s, 3);

    /* checkbox = kwadrat (ROW_H - 4) + 6 px + etykieta, patrz ui_checkbox */
    w = ROW_H - 4 + 6 + max_text(ctx, toggle_s, 2);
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

/* przewijana lista: pierwsza widoczna pozycja, liczba pozycji, wiersze */
typedef struct {
    int *pos;
    int  n, vis;
} Scroll;

static int
max_scroll(Scroll sc)
{
    return sc.n > sc.vis ? sc.n - sc.vis : 0;
}

static void
scroll_by(Scroll sc, int delta)
{
    *sc.pos += delta;
    if (*sc.pos > max_scroll(sc))
        *sc.pos = max_scroll(sc);
    if (*sc.pos < 0)
        *sc.pos = 0;
}

static Scroll
out_scroll(void)
{
    return (Scroll){ &g_scroll, g_nout, VISIBLE_ROWS };
}

/* kropki stron - jak w 7awifi.c / 7atube.c */
static int
dots_current(Scroll sc, int pages)
{
    if (*sc.pos >= max_scroll(sc))
        return pages - 1;
    return (*sc.pos + sc.vis / 2) / sc.vis;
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
draw_scroll_dots(UiCtx *ctx, UiRect track, Scroll sc)
{
    int pages = 1 + (max_scroll(sc) + sc.vis - 1) / sc.vis;
    int visible = track.h / SCROLL_DOT_PITCH;
    int current, start, y0, i;

    if (visible < 1)
        return;
    if (visible > pages)
        visible = pages;
    y0 = track.y + (track.h - visible * SCROLL_DOT_PITCH) / 2;

    start = dots_start(visible, pages, dots_current(sc, pages));
    for (i = 0; i < visible; i++) {
        UiRect cell = { track.x, y0 + i * SCROLL_DOT_PITCH, track.w, SCROLL_DOT_PITCH };
        if (ui_hit_test(ctx, cell)) {
            *sc.pos = (start + i) * sc.vis;
            scroll_by(sc, 0);
            break;
        }
    }

    current = dots_current(sc, pages);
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
draw_scrollbar(UiCtx *ctx, UiRect sb, Scroll sc)
{
    UiRect up_r    = { sb.x, sb.y, sb.w, ROW_H };
    UiRect down_r  = { sb.x, sb.y + sb.h - ROW_H, sb.w, ROW_H };
    UiRect track_r = { sb.x, sb.y + ROW_H, sb.w, sb.h - 2 * ROW_H };
    int up = ui_arrow_button(ctx, up_r, UI_ARROW_UP);
    int down = ui_arrow_button(ctx, down_r, UI_ARROW_DOWN);

    scroll_by(sc, up ? -1 : down ? 1 : 0);
    if (track_r.h > 0)
        draw_scroll_dots(ctx, track_r, sc);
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
                                   SCROLLBAR_W, list_h }, out_scroll());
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

/* listy ustawien pod lista wyjsc, po dwie w wierszu; kazda we wlasnym
 * boxie z naglowkiem, LS_ROWS wierszy, kolkiem i scrollbarem jak lista
 * wyjsc. Klik w wiersz = zmiana w g_pend (do Apply). */
enum { LS_SIZE, LS_RATE, LS_ROT, LS_POS, LS_N };
#define LS_ROWS 4
#define LS_TEXT 48

typedef struct {
    char text[LS_TEXT];
    int  val;                   /* indeks w o->modes albo rot/pos */
} LsItem;

static const char *const ls_title[LS_N] = { "Resolution", "Rate", "Rotation", "Position" };
static int      g_ls_scroll[LS_N];
static int      g_ls_n[LS_N];      /* liczba pozycji z ostatniej klatki */
static int      g_ls_cur[LS_N];    /* biezaca pozycja z ostatniej klatki */
static RROutput g_ls_out[LS_N];    /* wyjscie z ostatniej klatki */
static UiRect   g_ls_r[LS_N];      /* wiersze listy, do kolka myszy */

static Pend      g_pend;
static Layout    g_saved;       /* stan sprzed Apply, do Revert */
static long long g_confirm_ms;  /* termin Keep, 0 = nic nie czeka */
static int       g_xerr;

/* sekundy do automatycznego Revert trybu, w gore */
static int
confirm_left(void)
{
    return secs_left(g_confirm_ms);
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

/* rozmiar trybu o->modes[idx], z odswiezaniem najblizszym biezacemu */
static void
pick_size(const Out *o, int idx)
{
    const ModeInfo *cur = out_mode(o, g_pend.mode);
    int i, best = idx;
    double d, bd = -1;

    for (i = 0; i < o->nmodes; i++) {
        if (!same_size(&o->modes[i], &o->modes[idx]))
            continue;
        d = fabs(o->modes[i].rate - (cur ? cur->rate : 60.0));
        if (bd < 0 || d < bd) {
            best = i;
            bd = d;
        }
    }
    g_pend.mode = o->modes[best].id;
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

/* Enabled/Primary pod boxem z ikona, dolny rowno z dolem listy */
static void
draw_toggles(UiCtx *ctx, int x, int w)
{
    const Out *o = sel_out();
    int on = g_pend.on, primary = g_pend.primary;
    UiRect r = { x + g_info_style.margin_l,
                 g_list_r.y + g_list_r.h - 2 * ROW_H - g_list_style.gap,
                 w - g_info_style.margin_l - g_info_style.margin_r, ROW_H };

    if (!o || g_confirm_ms || (o->nmodes == 0 && o->crtc == None))
        return;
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
    draw_icon_box(ctx, x, w);
    draw_toggles(ctx, x, w);
}

/* wiersz pod boxem listy, wyrownany z jej trescia: nazwa wyjscia
 * pogrubiona, za nia stan i rozmiar w mm */
static void
draw_out_info(UiCtx *ctx, int y)
{
    const Out *o = sel_out();
    char text[64];
    int bold, nw;

    bold = ui_set_bold(ctx, 1);
    nw = ui_text_width(ctx, o ? o->name : "No selection");
    if (nw > g_list_r.w)
        nw = g_list_r.w;
    ui_label_ellipsis(ctx, (UiRect){ g_list_r.x, y, nw, ROW_H },
                      o ? o->name : "No selection");
    ui_set_bold(ctx, bold);
    if (!o || nw + COL_GAP >= g_list_r.w)
        return;
    if (o->mm_w > 0 && o->mm_h > 0)
        snprintf(text, sizeof(text), "%s, %lux%lu mm", out_state(o), o->mm_w, o->mm_h);
    else
        snprintf(text, sizeof(text), "%s", out_state(o));
    ui_label_ellipsis(ctx, (UiRect){ g_list_r.x + nw + COL_GAP, y,
                                     g_list_r.w - nw - COL_GAP, ROW_H }, text);
}

/* pole z ostatnia komenda uruchomiona forkiem, pod wierszem przyciskow.
 * Tylko do odczytu jak DrawCmdRow w 7aroot.c: pole pokazuje kopie g_cmd
 * przepisywana co klatke, a fokus zdejmowany od razu po kliknieciu */
static void
draw_cmd_row(UiCtx *ctx, int y, int win_w)
{
    static char shown[sizeof(g_cmd)];
    int cur = 0;
    int inset = ui_window_margin(ctx) + 1 + ui_box_padding(ctx);
    int bold = ui_set_bold(ctx, 1);
    int lw = ui_text_width(ctx, "Command:");

    memcpy(shown, g_cmd, sizeof(shown));
    ui_label(ctx, (UiRect){ inset, y, lw, ROW_H }, "Command:");
    ui_set_bold(ctx, bold);
    if (win_w - 2 * inset - lw - COL_GAP > 0)
        ui_textbox(ctx, (UiRect){ inset + lw + COL_GAP, y,
                                  win_w - 2 * inset - lw - COL_GAP, ROW_H },
                   shown, (int)sizeof(shown), &cur);
    if (ui_has_focus(ctx, shown))
        ui_set_focus(ctx, NULL);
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

/* pozycje listy pola which dla wyjscia o; *cur = pozycja biezacej wartosci */
static int
ls_items(const Out *o, int which, LsItem *it, int *cur)
{
    const ModeInfo *m = out_mode(o, g_pend.mode), *mi;
    const Out *ref = ref_out(o->id);
    int i, j, n = 0;

    *cur = 0;
    if (which == LS_ROT || which == LS_POS) {
        if (which == LS_POS && !ref)
            return 0;
        n = which == LS_ROT ? 4 : POS_N;
        for (i = 0; i < n; i++) {
            if (which == LS_ROT)
                snprintf(it[i].text, LS_TEXT, "%s", rot_name[i]);
            else
                snprintf(it[i].text, LS_TEXT, "%s %s", pos_name[i], ref->name);
            it[i].val = i;
        }
        *cur = which == LS_ROT ? g_pend.rot : g_pend.pos;
        return n;
    }
    if (!m)
        return 0;
    for (i = 0; i < o->nmodes && n < MAX_MODES; i++) {
        mi = &o->modes[i];
        if (which == LS_RATE && !same_size(mi, m))
            continue;
        /* jedna pozycja na rozmiar (LS_SIZE) albo na odswiezanie (LS_RATE) */
        for (j = 0; j < i; j++)
            if (same_size(&o->modes[j], mi)
                && (which == LS_SIZE || o->modes[j].rate == mi->rate))
                break;
        if (j < i)
            continue;
        if (which == LS_SIZE ? same_size(mi, m) : mi->rate == m->rate)
            *cur = n;
        if (which == LS_SIZE)
            snprintf(it[n].text, LS_TEXT, "%dx%d", mi->w, mi->h);
        else
            snprintf(it[n].text, LS_TEXT, "%.2f Hz", mi->rate);
        it[n++].val = i;
    }
    return n;
}

static void
ls_pick(const Out *o, int which, int val)
{
    const ModeInfo *m = out_mode(o, g_pend.mode);

    if (which == LS_SIZE)
        pick_size(o, val);
    else if (which == LS_RATE && m && o->modes[val].rate != m->rate)
        g_pend.mode = o->modes[val].id;
    else if (which == LS_ROT)
        g_pend.rot = val;
    else if (which == LS_POS)
        g_pend.pos = val;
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
ls_row(UiCtx *ctx, UiRect row, const LsItem *it, int active, int sel, int mx, int my)
{
    if (sel || (active && in_rect(row, mx, my)))
        ui_fill_round_rect(ctx, row, ui_theme_accent(ctx));
    ui_label_ellipsis(ctx, cell_text(row), it->text);
}

/* jedna lista ustawien w boxie (x, y, w) */
static void
draw_ls(UiCtx *ctx, int which, int x, int y, int w, const Out *o, int active)
{
    static const char *const ids[LS_N] = { "ls_size", "ls_rate", "ls_rot", "ls_pos" };
    LsItem it[MAX_MODES];
    Scroll sc = { &g_ls_scroll[which], 0, LS_ROWS };
    const UiBoxStyle *st = which % 2 ? &g_ls_style[1] : &g_ls_style[0];
    UiBox *box;
    UiRect hdr, row, strip;
    int cur = -1, i, mx, my, rows_w;

    if (o)
        sc.n = ls_items(o, which, it, &cur);
    /* nowe wyjscie albo zmiana wartosci: biezaca pozycja ma byc widoczna */
    if (o && (o->id != g_ls_out[which] || cur != g_ls_cur[which])) {
        if (cur < *sc.pos || cur >= *sc.pos + LS_ROWS)
            *sc.pos = cur - LS_ROWS / 2;
        g_ls_out[which] = o->id;
        g_ls_cur[which] = cur;
    }
    scroll_by(sc, 0);
    g_ls_n[which] = sc.n;

    ui_mouse_state(ctx, &mx, &my, NULL);
    box = ui_box_begin(ctx, ids[which], x, y, w, st);
    hdr = ui_box_next_rect(box, ROW_H);
    strip = ui_box_header_strip(box, hdr);
    ui_header_cell(ctx, strip, hdr.x + UI_CELL_PAD, ls_title[which]);
    rows_w = hdr.w - SCROLLBAR_W - COL_GAP;
    g_ls_r[which] = (UiRect){ hdr.x, hdr.y + ROW_H + st->gap, hdr.w,
                              LS_ROWS * ROW_H + (LS_ROWS - 1) * st->gap };
    draw_scrollbar(ctx, (UiRect){ hdr.x + hdr.w - SCROLLBAR_W, g_ls_r[which].y,
                                  SCROLLBAR_W, g_ls_r[which].h }, sc);
    for (i = 0; i < LS_ROWS; i++) {
        row = ui_box_next_rect(box, ROW_H);
        row.w = rows_w;
        if (*sc.pos + i >= sc.n)
            continue;
        if (active && ui_hit_test(ctx, row))
            ls_pick(o, which, it[*sc.pos + i].val);
        ls_row(ctx, row, &it[*sc.pos + i], active, *sc.pos + i == cur, mx, my);
    }
    ui_box_end(box);
}

static int
ls_box_height(void)
{
    return BOX_MARGIN_TB + 2 + 4 + (LS_ROWS + 1) * ROW_H + LS_ROWS * 2 + BOX_MARGIN_TB;
}

/* dwa wiersze po dwie listy; zwraca y pod nimi */
static int
draw_lists(UiCtx *ctx, int y, int w)
{
    const Out *o = sel_out();
    int active = o && g_pend.on && !g_confirm_ms;
    int half = w / 2, i;

    for (i = 0; i < LS_N; i++)
        draw_ls(ctx, i, i % 2 ? half : 0, y + i / 2 * ls_box_height(),
                i % 2 ? w - half : half, o, active);
    return y + 2 * ls_box_height();
}

/* zakladki nad ustawieniami: tryb (listy + Apply) i kolor (suwaki
 * jasnosci/temperatury - dzialaja od razu, bez Apply) */
enum { TAB_MODE, TAB_COLOR, TAB_N };
static int g_tab;

/* Sama gorna krawedz rowka pod zakladkami, wzorem DrawTopLine w
 * utils/7ascan.c. Rysowac PRZED zakladkami (aktywna wymazuje linie). */
static void
draw_top_line(UiCtx *ctx, int win_w, int y)
{
    const UiBoxStyle *st = &g_list_style;
    int bw = st->border_w;
    int x0 = st->margin_l, w = win_w - st->margin_l - g_info_style.margin_r;
    UiRect outer = { x0 - 4 * ROW_H, y, w + 8 * ROW_H, 4 * ROW_H };

    if (bw <= 0)
        return;
    ui_set_clip(ctx, (UiRect){ x0, y, w, 2 * bw + 1 });
    ui_draw_groove(ctx, outer, bw, &st->border_color, ui_theme_bg(ctx));
    ui_clear_clip(ctx);
}

static int
draw_tabs(UiCtx *ctx, int y, int win_w)
{
    static const char *labels[TAB_N] = { "Mode", "Color" };
    UiBoxStyle st = g_list_style;
    UiRect r = { st.margin_l + TAB_INDENT, y,
                 win_w - st.margin_l - g_info_style.margin_r - 2 * TAB_INDENT, TAB_H };

    /* tresc zakladek bez boxa - aktywna w kolorze okna, jak w 7ascan.c */
    st.transparent = 1;
    draw_top_line(ctx, win_w, y + TAB_H);
    ui_tabs(ctx, r, labels, TAB_N, &g_tab, &st);
    return y + TAB_H;
}

static int
apply_row_height(void)
{
    return BOX_MARGIN_TB + ROW_H + BOX_MARGIN_TB;
}

/* zakladka Mode: listy i wiersz Apply bez boxa, wyrownany z trescia boxow */
static void
draw_mode_tab(UiCtx *ctx, int y, int w)
{
    int inset = ui_window_margin(ctx) + 1 + ui_box_padding(ctx);

    y = draw_lists(ctx, y, w);
    draw_apply_row(ctx, (UiRect){ inset, y + BOX_MARGIN_TB, w - 2 * inset, ROW_H },
                   sel_out());
}

/* Keep/Revert pod suwakami jak w draw_apply_row; bez przeciagania, zeby
 * pytanie nie mignelo w trakcie */
static void
draw_adj_confirm(UiCtx *ctx, UiRect row)
{
    int bw = ui_button_width(ctx, "Revert");
    UiRect b2, b1;
    char text[64];

    if (!g_adj_confirm_ms || g_drag)
        return;
    if (ui_button_width(ctx, "Keep") > bw)
        bw = ui_button_width(ctx, "Keep");
    b2 = (UiRect){ row.x + row.w - bw, row.y, bw, row.h };
    b1 = (UiRect){ b2.x - BOX_GAP - bw, row.y, bw, row.h };
    snprintf(text, sizeof(text), "Keep these colors? Reverting in %d s",
             secs_left(g_adj_confirm_ms));
    ui_label_ellipsis(ctx, (UiRect){ row.x, row.y, b1.x - BOX_GAP - row.x, row.h }, text);
    if (ui_button(ctx, b1, "Revert"))
        adj_revert("reverted");
    if (g_adj_confirm_ms && ui_button(ctx, b2, "Keep"))
        adj_keep();
}

/* zakladka Color: suwaki z wyraznym odstepem, bez boxa */
static void
draw_color_tab(UiCtx *ctx, int y, int w)
{
    const Out *o;
    const Adj *a;
    int inset = ui_window_margin(ctx) + 1 + ui_box_padding(ctx);
    UiRect row = { inset, y + ADJ_GAP, w - 2 * inset, ROW_H };
    int id;

    update_drag(ctx);
    a = adj_current(&o);
    for (id = 0; id < ADJ_N; id++) {
        draw_adj_row(ctx, row, id, a);
        row.y += ROW_H + ADJ_GAP;
    }
    draw_adj_confirm(ctx, row);
}

/* box listy wyjsc, wiersz checkboxow, zakladki, tresc zakladki Mode
 * (wyzszej z dwoch), box statusu */
static int
window_height(void)
{
    return BOX_MARGIN_TB + 2 + 4 + (VISIBLE_ROWS + 1) * ROW_H + VISIBLE_ROWS * 2
         + BOX_MARGIN_TB
         + ROW_H + BOX_MARGIN_TB
         + TAB_H
         + 2 * ls_box_height() + apply_row_height()
         + ROW_H + BOX_MARGIN_TB
         + BOX_MARGIN_TB + 2 + 4 + ROW_H + BOX_MARGIN_TB;
}

static void
draw(UiCtx *ctx, int win_w)
{
    UiBox *box;
    UiRect r;
    int list_w = win_w - g_info_w, h, i;

    pend_sync();
    draw_list(ctx, list_w);
    draw_info(ctx, list_w, g_info_w);
    h = below_box(ctx, "list", 0);
    draw_out_info(ctx, h);
    if (g_confirm_ms)
        g_tab = TAB_MODE;       /* Keep/Revert jest na zakladce Mode */
    else if (g_adj_confirm_ms)
        g_tab = TAB_COLOR;      /* a suwakow na Color */
    h = draw_tabs(ctx, h + ROW_H + BOX_MARGIN_TB, win_w);
    for (i = 0; i < LS_N; i++)
        g_ls_r[i] = (UiRect){ 0, 0, 0, 0 };
    if (g_tab == TAB_MODE) {
        /* g_adj_r zerowane tylko tu: na Color update_drag potrzebuje
         * prostokatow z poprzedniej klatki, zanim draw_adj_row je odswiezy */
        for (i = 0; i < ADJ_N; i++)
            g_adj_r[i] = (UiRect){ 0, 0, 0, 0 };
        g_drag = 0;
        draw_mode_tab(ctx, h, win_w);
    } else
        draw_color_tab(ctx, h, win_w);
    h += 2 * ls_box_height() + apply_row_height();
    draw_cmd_row(ctx, h, win_w);
    h += ROW_H + BOX_MARGIN_TB;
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
    int      rr_err, rr_major = 0, rr_minor = 0, reread = 1, shown_left = -1,
             shown_adj_left = -1;
    long long next_poll = 0;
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
                for (i = 0; i < LS_N; i++)
                    if (in_rect(g_ls_r[i], ev.xbutton.x, ev.xbutton.y))
                        scroll_by((Scroll){ &g_ls_scroll[i], g_ls_n[i], LS_ROWS },
                                  ev.xbutton.button == Button4 ? -1 : 1);
                for (i = 0; i < ADJ_N; i++)
                    if (in_rect(g_adj_r[i], ev.xbutton.x, ev.xbutton.y))
                        adj_step(i, ev.xbutton.button == Button4 ? 1 : -1);
                if (ev.xbutton.x >= g_list_r.x && ev.xbutton.x < g_list_r.x + g_list_r.w
                    && ev.xbutton.y >= g_list_r.y && ev.xbutton.y < g_list_r.y + g_list_r.h)
                    scroll_by(out_scroll(), ev.xbutton.button == Button4 ? -1 : 1);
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
            scroll_by(out_scroll(), 0);
            /* wlasne zmiany Backlight w trakcie przeciagania tez tu wracaja */
            for (i = 0; i < g_nadj && !g_drag && !g_adj_confirm_ms; i++) {
                adj_sync(&g_adj[i]);
                g_adj[i].kept_bright = g_adj[i].bright;
            }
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
        if (g_tab == TAB_COLOR && !g_drag && !g_adj_confirm_ms
            && now_ms() >= next_poll) {
            if (adj_poll())
                redraw = 1;
            next_poll = now_ms() + POLL_MS;
        }
        if (g_adj_confirm_ms && !g_drag) {
            if (secs_left(g_adj_confirm_ms) == 0)
                adj_revert("no answer - reverted");
            if (secs_left(g_adj_confirm_ms) != shown_adj_left) {
                shown_adj_left = secs_left(g_adj_confirm_ms);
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
            if (select(xfd + 1, &rfds, NULL, NULL, g_confirm_ms || g_adj_confirm_ms || g_tab == TAB_COLOR
                       ? &tick : NULL) < 0
                && errno != EINTR)
                break;
        }
    }

    /* zamkniecie okna bez Keep = jak brak odpowiedzi */
    if (g_confirm_ms)
        revert_layout("Reverted");
    if (g_adj_confirm_ms)
        adj_revert("reverted");
    XFlush(dpy);
    if (g_icon != None)
        XFreePixmap(dpy, g_icon);
    vicon_free(dpy, &g_vicon);
    ui_destroy(ctx);
    XFreeGC(dpy, gc);
    XCloseDisplay(dpy);
    return 0;
}
