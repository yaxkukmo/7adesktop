/*
 * 7avol.c - mikser dzwieku (glosnosc, balans, mikrofon, programy),
 * odpowiednik xmixer.
 *
 * Nowa apka (nie port Xt/Xaw). Wiersze bez boxa, w kazdym etykieta
 * (ikonka w malym boxie albo nazwa programu) i poziomy suwak
 * (klik/przeciaganie ustawia wartosc):
 *   - glosnik: glosnosc glowna (klik w ikonke = mute/unmute),
 *   - waga: balans L/P (srodek = rowno; klik w ikonke = wysrodkowanie),
 *   - mikrofon: czulosc wejscia (klik w ikonke = mute/unmute wejscia),
 *   - nazwa programu: glosnosc programu (sndiod, "app/NAZWA.level") -
 *     tyle wierszy, ile programow sndiod aktualnie zna (max MAX_APPS),
 *     okno zmienia wysokosc, gdy ta liczba sie zmienia.
 * Kolko myszy nad wierszem zmienia jego suwak o STEP_PCT (poza
 * wierszami - glosnosc glowna), klawisze Up/Down/Left/Right/+/- glosnosc
 * glowna, "m" przelacza mute, Escape/q zamyka. Suwaki (tor + galka -
 * trojkat ostrzem w dol w kolorze tla z obwodka w kolorze tekstu)
 * narysowane w samej apce prymitywami ui_fill_round_rect/ui_fill_triangle/
 * ui_draw_polyline + ui_mouse_state (wzorem kciuka scrollbara w
 * 7acenter.c) - bez nowego widgetu w ui.h.
 *
 * Ikony to Material Symbols Google (Outlined, wght 400, licencja Apache
 * 2.0): volume_up/volume_off, balance, mic/mic_off - 1-bitowe XBM w
 * utils/icons/, ten sam przepis konwersji co w naglowku utils/7atube.c
 * (24px SVG -> rsvg-convert, prog alfa 50%, przyciecie do obrysu),
 * rysowane ui_draw_bitmap. Zasoby 7aVol.soundIcon/balanceIcon/micIcon
 * (plik .svg, "~/" dozwolone) zastepuja je ikonami wektorowymi w stylu
 * IRIX (vicon.c, jak w 7aexit.c), skalowanymi tak, by sam rysunek wypelnil
 * box ikony minus ICON_PAD; wyciszenie = ukosna kreska przez ikone .svg;
 * pusty zasob albo blad wczytania = ikonka XBM.
 *
 * Apka sama nie rozmawia z dzwiekiem (bez libsndio/libasound - zero
 * nowych zaleznosci linkowania), tylko woła mikser z systemu bazowego:
 *   OpenBSD: sndioctl(1) - jedno wywolanie bez argumentow czyta wszystko:
 *            "output.level"/"output.mute" (kanaly o roznych wartosciach
 *            jako "output[0].level", "output[1].level" - stad balans),
 *            "input.level"/"input.mute", "app/NAZWA.level"
 *   Linux:   amixer(1)   - tylko kontrolka "Master" ("[54%]" i
 *            "[on]/[off]"), bez balansu/mikrofonu/programow; z
 *            PulseAudio/PipeWire domyslne urzadzenie ALSA to i tak ich
 *            wtyczka, wiec amixer dziala tez tam
 * Nazwa kontrolki wyjscia z zasobu X 7aVol.control (domyslnie "output" na
 * OpenBSD, "Master" na Linuksie). Komendy odpalane fork+execvp BEZ
 * powloki (RunCapture), wiec nazwy kontrolek nie trafiaja do sh -c.
 *
 * Balans nie jest kontrolka sndio - glosnosc glowna to wieksza z wartosci
 * kanalow, balans to ubytek cichszego kanalu w procentach (ujemny =
 * cichszy prawy). Przy balansie 0 ustawiany jest wspolny "output.level"
 * (dziala tez dla wyjscia mono), inaczej oba kanaly osobno.
 *
 * Zmiany z zewnatrz (klawisze multimedialne, inny mikser, nowe programy)
 * - polling co POLL_MS (jeden fork miksera na 2 s, pomijalny koszt),
 * wzorem timera przez select() na fd polaczenia X z 7aweather.c. W
 * trakcie przeciagania suwaka polling wstrzymany, a ustawianie wartosci
 * ograniczone do raz na DRAG_APPLY_MS (plus ostatnia wartosc przy
 * puszczeniu przycisku) - inaczej kazdy MotionNotify to osobny fork.
 *
 * Uzycie:
 *   7avol [-geometry GEOM] [-name NAME] [-title TEXT]
 */

#define _DEFAULT_SOURCE

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include "../ui.h"
#include "../vicon.h"
#include "icons/volume_up_48.xbm"
#include "icons/volume_up.xbm"
#include "icons/volume_off.xbm"
#include "icons/balance.xbm"
#include "icons/mic.xbm"
#include "icons/mic_off.xbm"

#define STEP_PCT        5
#define POLL_MS         2000
#define DRAG_APPLY_MS   80
#define ICON_PAD        3      /* ikona 24 px (Material Symbols) + ramka boxa */
#define ROW_H           (24 + 2 * ICON_PAD)
#define TRACK_H         20     /* = wysokosc paskow ui_meter w 7asensors.c */
#define KNOB_R          7
#define V_MARGIN        6
#define ROW_GAP         6
#define WIN_W           220
#define LABEL_MAX_W     72     /* kolumna etykiet: nazwy programow przycinane */
#define MAX_APPS        12
#define APP_NAME_LEN    32

#ifdef __OpenBSD__
# define DEFAULT_CONTROL "output"
#else
# define DEFAULT_CONTROL "Master"
#endif

/* Identyfikatory suwakow = kolejnosc wierszy; programy od S_APP0. */
enum { S_OUT, S_BAL, S_IN, S_APP0 };
#define MAX_SLIDERS     (S_APP0 + MAX_APPS)

/* ------------------------------------------------------------------ */
/* Stan                                                                */
/* ------------------------------------------------------------------ */

/* Jeden odczyt miksera. Zerowany memset przed wypelnieniem, zeby
 * Refresh mogl porownac go memcmp z poprzednim. */
typedef struct {
    int  ok;                  /* 0 = ostatni odczyt sie nie udal */
    int  out, out_mute;       /* glosnosc glowna 0..100 */
    int  has_bal, bal;        /* balans -100..100 */
    int  has_in, in, in_mute; /* wejscie 0..100 */
    int  napps;
    char app[MAX_APPS][APP_NAME_LEN];
    int  app_lvl[MAX_APPS];   /* 0..100 */
} Mixer;

static char  g_control[64];
static Mixer g_mx;
static int   g_applied[MAX_SLIDERS]; /* ostatnia wartosc wyslana do miksera */
/* /dev/null na stderr dzieci RunCapture - otwarte w main() PRZED pledge,
 * bo open(O_WRONLY) po pledge bez wpath zabija proces (OpenBSD). Zostaje
 * otwarte do konca programu; FD_CLOEXEC, dup2 w dziecku to zdejmuje. */
static int  g_devnull = -1;
static long g_last_apply_ms;

/* Sesja przeciagania - g_drag = id suwaka + 1 (0 = brak); zaczyna ja
 * ButtonPress (Button1) nad g_slider_r[id] w main(), konczy draw(), gdy
 * LPM juz nie jest wcisniety. Prostokaty z OSTATNIEJ narysowanej klatki
 * (jak g_*_list_r w 7askm.c); w = 0 dla ukrytych wierszy. g_row_r to
 * caly wiersz (etykieta + suwak). */
static int    g_drag;
static UiRect g_row_r[MAX_SLIDERS];
static UiRect g_slider_r[MAX_SLIDERS];

/* Kolor paska przy wyciszeniu; wlascicielem jest colormap displaya -
 * zwolnienie przez XCloseDisplay(), jak kolory statusu w 7aping.c. */
static XColor g_col_muted;

/* Ikony .svg (wiersze S_OUT/S_BAL/S_IN) z zasobow, wczytywane po ui_init
 * w LoadVicons; wlasciciel: main (vicon_free przed ui_destroy). g_dpy
 * tylko dla LoadVicons. */
#define N_VICONS        3
#define VEC_PAD         ICON_PAD /* swiatlo jak wokol ikon XBM */
static Display *g_dpy;
static Vicon    g_vicons[N_VICONS];
static int      g_has_vicon[N_VICONS];
static int      g_vbox[N_VICONS][4]; /* obrys rysunku x0,y0,x1,y1 (VICON_UNIT) */

/* ------------------------------------------------------------------ */
/* Pomocnicze                                                          */
/* ------------------------------------------------------------------ */

static long
now_ms(void)
{
    struct timeval tv;

    gettimeofday(&tv, NULL);
    return (long)tv.tv_sec * 1000 + (long)tv.tv_usec / 1000;
}

static int
clamp(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static int
pct(double frac)
{
    return clamp((int)(frac * 100.0 + 0.5), 0, 100);
}

static int
in_rect(UiRect r, int x, int y)
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

/* fork+execvp argv bez powloki; stdout dziecka do out (pojemnosc outsz z
 * NUL, nadmiar czytany i odrzucany, zeby dziecko nie zawislo na pelnym
 * potoku), stderr do /dev/null. out moze byc NULL (tylko kod wyjscia).
 * Zwraca 0 przy kodzie wyjscia 0, -1 w kazdym innym przypadku (w tym
 * brak programu w PATH - dziecko konczy sie wtedy 127). */
static int
RunCapture(char *const argv[], char *out, size_t outsz)
{
    int fds[2], status;
    size_t len = 0;
    ssize_t n;
    pid_t pid;
    char drain[256];

    if (out && outsz > 0)
        out[0] = '\0';
    if (pipe(fds) == -1)
        return -1;
    pid = fork();
    if (pid == -1) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (pid == 0) {
        if (g_devnull != -1)
            dup2(g_devnull, STDERR_FILENO);
        dup2(fds[1], STDOUT_FILENO);
        close(fds[0]);
        close(fds[1]);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(fds[1]);
    for (;;) {
        char *dst = drain;
        size_t room = sizeof(drain);

        if (out && len + 1 < outsz) {
            dst = out + len;
            room = outsz - 1 - len;
        }
        n = read(fds[0], dst, room);
        if (n <= 0)
            break;
        if (dst != drain)
            len += (size_t)n;
    }
    if (out && outsz > 0)
        out[len] = '\0';
    close(fds[0]);
    if (waitpid(pid, &status, 0) == -1)
        return -1;
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* Suwaki - wartosci w g_mx (bez ui_*)                                 */
/* ------------------------------------------------------------------ */

static int *
SliderVal(int id)
{
    switch (id) {
    case S_OUT: return &g_mx.out;
    case S_BAL: return &g_mx.bal;
    case S_IN:  return &g_mx.in;
    default:    return &g_mx.app_lvl[id - S_APP0];
    }
}

static int
SliderMin(int id)
{
    return id == S_BAL ? -100 : 0;
}

static int
SliderShown(int id)
{
    switch (id) {
    case S_OUT: return 1;
    case S_BAL: return g_mx.has_bal;
    case S_IN:  return g_mx.has_in;
    default:    return id - S_APP0 < g_mx.napps;
    }
}

static int
NumRows(void)
{
    int id, n = 0;

    for (id = 0; id < S_APP0 + g_mx.napps; id++)
        n += SliderShown(id);
    return n;
}

/* ------------------------------------------------------------------ */
/* Mikser (bez ui_*)                                                   */
/* ------------------------------------------------------------------ */

#ifdef __OpenBSD__

/* key == "GRP.FN" albo "GRP[N].FN"; *ch = N albo -1 bez indeksu. */
static int
CtlMatch(const char *key, const char *grp, const char *fn, int *ch)
{
    size_t n = strlen(grp);
    char *end;

    if (strncmp(key, grp, n) != 0)
        return 0;
    key += n;
    *ch = -1;
    if (*key == '[') {
        long v = strtol(key + 1, &end, 10);

        if (end == key + 1 || *end != ']' || v < 0 || v > 255)
            return 0;
        *ch = (int)v;
        key = end + 1;
    }
    return *key == '.' && strcmp(key + 1, fn) == 0;
}

/* "app/NAZWA.level" (sterowanie mono, bez indeksu kanalu) */
static void
AddApp(Mixer *m, const char *key, double v)
{
    const char *name = key + 4, *dot = strrchr(name, '.');
    size_t n;

    if (strncmp(key, "app/", 4) != 0 || !dot || strcmp(dot, ".level") != 0)
        return;
    n = (size_t)(dot - name);
    if (n == 0 || n >= APP_NAME_LEN || memchr(name, '[', n) || m->napps >= MAX_APPS)
        return;
    memcpy(m->app[m->napps], name, n);
    m->app[m->napps][n] = '\0';
    m->app_lvl[m->napps++] = pct(v);
}

/* Glosnosc glowna = glosniejszy kanal, balans = ubytek cichszego.
 * Przy zerowej glosnosci balans nieokreslony - zostaje poprzedni. */
static void
SetOutFromChannels(Mixer *m, double l, double r)
{
    double hi = l > r ? l : r;

    m->out = pct(hi);
    if (hi <= 0.0005)
        return;
    if (r < l)
        m->bal = -pct(1.0 - r / l);
    else if (l < r)
        m->bal = pct(1.0 - l / r);
    else
        m->bal = 0;
}

/* "sndioctl" bez argumentow wypisuje wszystkie kontrolki, po jednej
 * na linie "klucz=wartosc" - jeden fork na caly odczyt. Wartosci
 * poziomow 0..1. */
static int
ReadMixer(Mixer *m)
{
    char buf[4096], *p;
    char *argv[] = { "sndioctl", NULL };
    double l = -1, r = -1;
    int ch;

    if (RunCapture(argv, buf, sizeof(buf)) == -1)
        return -1;
    for (p = strtok(buf, "\n"); p; p = strtok(NULL, "\n")) {
        char *eq = strchr(p, '=');
        double v;

        if (!eq)
            continue;
        *eq = '\0';
        v = strtod(eq + 1, NULL);
        if (CtlMatch(p, g_control, "level", &ch)) {
            if (ch == -1 || ch == 0)
                l = v;
            if (ch == -1 || ch == 1)
                r = v;
        } else if (CtlMatch(p, g_control, "mute", &ch)) {
            m->out_mute |= v != 0;
        } else if (CtlMatch(p, "input", "level", &ch)) {
            if (!m->has_in || pct(v) > m->in)
                m->in = pct(v);
            m->has_in = 1;
        } else if (CtlMatch(p, "input", "mute", &ch)) {
            m->in_mute |= v != 0;
        } else {
            AddApp(m, p, v);
        }
    }
    if (l < 0 && r < 0)
        return -1;
    SetOutFromChannels(m, l < 0 ? r : l, r < 0 ? l : r);
    m->has_bal = 1;
    return 0;
}

static int
SetSlider(int id)
{
    char a0[128], a1[128];
    char *argv[] = { "sndioctl", "-q", a0, NULL, NULL };
    double out = g_mx.out / 100.0;
    int bal = g_mx.bal;

    switch (id) {
    case S_OUT:
    case S_BAL:
        if (bal == 0) {
            snprintf(a0, sizeof(a0), "%s.level=%.3f", g_control, out);
        } else {
            snprintf(a0, sizeof(a0), "%s[0].level=%.3f", g_control,
                     out * (bal > 0 ? 100 - bal : 100) / 100.0);
            snprintf(a1, sizeof(a1), "%s[1].level=%.3f", g_control,
                     out * (bal < 0 ? 100 + bal : 100) / 100.0);
            argv[3] = a1;
        }
        break;
    case S_IN:
        snprintf(a0, sizeof(a0), "input.level=%.3f", g_mx.in / 100.0);
        break;
    default:
        snprintf(a0, sizeof(a0), "app/%s.level=%.3f",
                 g_mx.app[id - S_APP0], g_mx.app_lvl[id - S_APP0] / 100.0);
        break;
    }
    return RunCapture(argv, NULL, 0);
}

static int
ToggleMute(int id)
{
    char arg[96];
    char *argv[] = { "sndioctl", "-q", arg, NULL };

    snprintf(arg, sizeof(arg), "%s.mute=!", id == S_IN ? "input" : g_control);
    return RunCapture(argv, NULL, 0);
}

#else

/* "amixer get Master" - pierwszy "[NN%]" w wyjsciu to poziom (kanaly
 * stereo i tak sa zwykle rowne), "[off]" gdziekolwiek = wyciszone.
 * Kontrolka bez przelacznika (brak [on]/[off]) jest traktowana jako
 * niewyciszona. */
static int
ReadMixer(Mixer *m)
{
    char buf[2048], *p;
    char *argv[] = { "amixer", "get", g_control, NULL };

    if (RunCapture(argv, buf, sizeof(buf)) == -1)
        return -1;
    for (p = strchr(buf, '['); p; p = strchr(p + 1, '[')) {
        char *end;
        long v = strtol(p + 1, &end, 10);

        if (end != p + 1 && end[0] == '%' && end[1] == ']') {
            m->out = clamp((int)v, 0, 100);
            m->out_mute = strstr(buf, "[off]") != NULL;
            return 0;
        }
    }
    return -1;
}

static int
SetSlider(int id)
{
    char arg[16];
    char *argv[] = { "amixer", "-q", "set", g_control, arg, NULL };

    if (id != S_OUT)
        return -1;
    snprintf(arg, sizeof(arg), "%d%%", g_mx.out);
    return RunCapture(argv, NULL, 0);
}

static int
ToggleMute(int id)
{
    char *argv[] = { "amixer", "-q", "set", g_control, "toggle", NULL };

    if (id != S_OUT)
        return -1;
    return RunCapture(argv, NULL, 0);
}

#endif

/* Odczyt do g_mx; zwraca 1, jesli cokolwiek sie zmienilo (wtedy trzeba
 * przerysowac). Nieudany odczyt zostawia poprzednie wiersze, tylko
 * wylacza galki. */
static int
Refresh(void)
{
    Mixer m;
    int changed, id;

    memset(&m, 0, sizeof(m));
    m.bal = g_mx.bal;
    if (ReadMixer(&m) != 0) {
        changed = g_mx.ok;
        g_mx.ok = 0;
        return changed;
    }
    m.ok = 1;
    changed = memcmp(&m, &g_mx, sizeof(m)) != 0;
    g_mx = m;
    for (id = 0; id < S_APP0 + g_mx.napps; id++)
        g_applied[id] = *SliderVal(id);
    return changed;
}

static void
Apply(int id, int v)
{
    int *val = SliderVal(id);

    *val = clamp(v, SliderMin(id), 100);
    if (*val == g_applied[id])
        return;
    if (SetSlider(id) == 0)
        g_applied[id] = *val;
    g_last_apply_ms = now_ms();
}

/* ------------------------------------------------------------------ */
/* Rysowanie                                                           */
/* ------------------------------------------------------------------ */

/* Galka przesuwa sie miedzy x+KNOB_R a x+w-KNOB_R, zeby na koncach
 * nie wystawala poza suwak; wartosc liczona wzgledem tego zakresu. */
static int
ValueAt(int id, int mx)
{
    UiRect r = g_slider_r[id];
    int span = r.w - 2 * KNOB_R, lo = SliderMin(id);

    if (span <= 0)
        return *SliderVal(id);
    return clamp(lo + (mx - r.x - KNOB_R) * (100 - lo) / span, lo, 100);
}

static int
RowAt(int x, int y)
{
    int id;

    for (id = 0; id < MAX_SLIDERS; id++)
        if (g_row_r[id].w > 0 && in_rect(g_row_r[id], x, y))
            return id;
    return -1;
}

/* Tor suwaka (TRACK_H, wysrodkowany w pionie) wygladajacy jak pasek
 * ui_meter (7asensors.c): odcinek od pozycji from (0..1; 0 = sam
 * poczatek toru) do galki kolorem col, reszta kolorem nieaktywnym,
 * obrys jak ui_meter (ui_draw_bevel + ui_draw_inner_bevel); galka = trojkat ostrzem w dol w kolorze tla z obwodka
 * 1 px w kolorze tekstu. Bez miksera - sam pusty tor, bez galki. */
static void
DrawSlider(UiCtx *ctx, UiRect r, double frac, double from, const XColor *col)
{
    int span = r.w - 2 * KNOB_R;
    int kx = r.x + KNOB_R + (span > 0 ? (int)(span * frac + 0.5) : 0);
    int fx = from > 0 ? r.x + KNOB_R + (span > 0 ? (int)(span * from + 0.5) : 0) : r.x;
    int cy = r.y + r.h / 2;
    UiRect track = { r.x, cy - TRACK_H / 2, r.w, TRACK_H };
    UiRect fill = track;
    XPoint knob[3];

    ui_fill_round_rect(ctx, track, ui_theme_bar_inactive_bg(ctx));
    if (g_mx.ok) {
        fill.x = kx < fx ? kx : fx;
        fill.w = kx < fx ? fx - kx : kx - fx;
        if (fill.w > 0)
            ui_fill_round_rect(ctx, fill, col);
    }
    ui_draw_bevel(ctx, track, 1, ui_theme_line_fg(ctx), 1);
    ui_draw_inner_bevel(ctx, track, 1, ui_theme_line_fg(ctx),
                        ui_theme_bar_inactive_bg(ctx), 1);
    if (!g_mx.ok)
        return;
    knob[0] = (XPoint){ (short)(kx - KNOB_R), (short)(cy - KNOB_R) };
    knob[1] = (XPoint){ (short)(kx + KNOB_R), (short)(cy - KNOB_R) };
    knob[2] = (XPoint){ (short)kx, (short)(cy + KNOB_R) };
    ui_fill_triangle(ctx, knob[0].x, knob[0].y, knob[1].x, knob[1].y,
                     knob[2].x, knob[2].y, ui_theme_bg(ctx));
    ui_draw_polyline(ctx, knob, 3, 1, ui_theme_fg(ctx));
}

/* Obrys wszystkich punktow ikony .svg - viewBox ikon IRIX bywa duzo
 * szerszy niz sam rysunek, a skalujemy do rysunku (jak w 7aexit.c). */
static void
ViconBbox(const Vicon *v, int bb[4])
{
    int i;

    bb[0] = bb[1] = VICON_UNIT;
    bb[2] = bb[3] = 0;
    for (i = 0; i < v->npts; i++) {
        int x = v->pts[2 * i], y = v->pts[2 * i + 1];

        if (x < bb[0]) bb[0] = x;
        if (y < bb[1]) bb[1] = y;
        if (x > bb[2]) bb[2] = x;
        if (y > bb[3]) bb[3] = y;
    }
    if (bb[2] <= bb[0] || bb[3] <= bb[1]) { /* pusta/zdegenerowana */
        bb[0] = bb[1] = 0;
        bb[2] = bb[3] = VICON_UNIT;
    }
}

/* "~/x" -> "$HOME/x" - tylko prefiks "~/" (jak ExpandHome w 7agroff.c) */
static void
ExpandHome(const char *in, char *out, size_t outsz)
{
    const char *home = getenv("HOME");

    if (in[0] == '~' && in[1] == '/' && home)
        snprintf(out, outsz, "%s%s", home, in + 1);
    else
        snprintf(out, outsz, "%s", in);
}

/* Ikony .svg z zasobow 7aVol.soundIcon/balanceIcon/micIcon; polprzezroczyste
 * wypelnienia mieszane z tlem boxa ikony (boxBackground). */
static void
LoadVicons(UiCtx *ctx)
{
    static const char *res[N_VICONS][2] = {
        { "7aVol.soundIcon",   "7aVol.SoundIcon" },
        { "7aVol.balanceIcon", "7aVol.BalanceIcon" },
        { "7aVol.micIcon",     "7aVol.MicIcon" }
    };
    char raw[1024], path[1024];
    int i;

    for (i = 0; i < N_VICONS; i++) {
        ui_resource_string(g_dpy, res[i][0], res[i][1], raw, sizeof(raw), "");
        if (!raw[0])
            continue;
        ExpandHome(raw, path, sizeof(path));
        g_has_vicon[i] = vicon_load(g_dpy, path, ui_theme_box_bg(ctx), &g_vicons[i]);
        if (g_has_vicon[i])
            ViconBbox(&g_vicons[i], g_vbox[i]);
        else
            fprintf(stderr, "7avol: nie mozna wczytac ikony %s\n", path);
    }
}

/* Rysunek .svg wpisany w r minus VEC_PAD (z zachowaniem proporcji,
 * wysrodkowany): vicon_draw mapuje caly viewBox na kwadrat side x side,
 * wiec kwadrat jest wiekszy niz r i przesuniety tak, by obrys rysunku
 * trafil na srodek. Przy off - ukosna kreska przez ikone (ikony .svg nie
 * maja wariantu "wyciszone"). */
static void
DrawVicon(UiCtx *ctx, UiRect r, int i, int off)
{
    const int *bb = g_vbox[i];
    int aw = r.w - 2 * VEC_PAD, ah = r.h - 2 * VEC_PAD;
    long bw = bb[2] - bb[0], bh = bb[3] - bb[1];
    long side;
    int cx, cy;

    if (aw <= 0 || ah <= 0)
        return;
    side = (long)aw * VICON_UNIT / bw;
    if ((long)ah * VICON_UNIT / bh < side)
        side = (long)ah * VICON_UNIT / bh;
    cx = r.x + r.w / 2 - (int)(side * (bb[0] + bb[2]) / 2 / VICON_UNIT);
    cy = r.y + r.h / 2 - (int)(side * (bb[1] + bb[3]) / 2 / VICON_UNIT);
    vicon_draw(ctx, &g_vicons[i], (UiRect){ cx, cy, (int)side, (int)side });
    if (off) {
        XPoint slash[2] = {
            { (short)(r.x + VEC_PAD), (short)(r.y + VEC_PAD) },
            { (short)(r.x + r.w - 1 - VEC_PAD), (short)(r.y + r.h - 1 - VEC_PAD) }
        };

        ui_draw_polyline(ctx, slash, 2, 0, ui_theme_fg(ctx));
    }
}

/* Ikonka w kwadratowym boxie ROW_H (tlo boxBackground, obrys jak boxy
 * - ui_draw_bevel) - jedyne boxy w oknie. Ikona .svg z zasobu (i =
 * S_OUT/S_BAL/S_IN), a bez niej bitmapa XBM bits. */
static void
DrawIcon(UiCtx *ctx, UiRect r, int i, int off,
         int w, int h, const unsigned char *bits)
{
    ui_fill_round_rect(ctx, r, ui_theme_box_bg(ctx));
    ui_draw_bevel(ctx, r, 1, ui_theme_line_fg(ctx), 1);
    if (g_has_vicon[i]) {
        DrawVicon(ctx, r, i, off);
        return;
    }
    ui_draw_bitmap(ctx, r.x + (r.w - w) / 2, r.y + (r.h - h) / 2, w, h,
                   bits, ui_theme_icon_fg(ctx));
}

/* Etykieta wiersza: ikonka (kwadrat ROW_H przy lewej krawedzi) albo
 * nazwa programu (bez boxa) przycieta do kolumny. */
static void
DrawLabel(UiCtx *ctx, UiRect r, int id)
{
    UiRect ir = { r.x, r.y, ROW_H, ROW_H };
    int off;

    switch (id) {
    case S_OUT:
        off = g_mx.out_mute || !g_mx.ok;
        if (off)
            DrawIcon(ctx, ir, id, off, volume_off_width, volume_off_height, volume_off_bits);
        else
            DrawIcon(ctx, ir, id, off, volume_up_width, volume_up_height, volume_up_bits);
        break;
    case S_BAL:
        DrawIcon(ctx, ir, id, 0, balance_width, balance_height, balance_bits);
        break;
    case S_IN:
        off = g_mx.in_mute || !g_mx.ok;
        if (off)
            DrawIcon(ctx, ir, id, off, mic_off_width, mic_off_height, mic_off_bits);
        else
            DrawIcon(ctx, ir, id, off, mic_width, mic_height, mic_bits);
        break;
    default:
        ui_set_clip(ctx, r);
        ui_label(ctx, r, g_mx.app[id - S_APP0]);
        ui_clear_clip(ctx);
        break;
    }
}

static void
DrawRow(UiCtx *ctx, int id)
{
    const XColor *act = ui_theme_bar_active_bg(ctx);

    switch (id) {
    case S_OUT:
        DrawSlider(ctx, g_slider_r[id], g_mx.out / 100.0, 0,
                   g_mx.out_mute ? &g_col_muted : act);
        break;
    case S_BAL:
        DrawSlider(ctx, g_slider_r[id], (g_mx.bal + 100) / 200.0, 0.5, act);
        break;
    case S_IN:
        DrawSlider(ctx, g_slider_r[id], g_mx.in / 100.0, 0,
                   g_mx.in_mute ? &g_col_muted : act);
        break;
    default:
        DrawSlider(ctx, g_slider_r[id], g_mx.app_lvl[id - S_APP0] / 100.0, 0, act);
        break;
    }
}

/* Szerokosc kolumny etykiet: ikonka albo najdluzsza nazwa programu,
 * max LABEL_MAX_W - suwaki we wszystkich wierszach zaczynaja sie rowno. */
static int
LabelWidth(UiCtx *ctx)
{
    int i, w = ROW_H;

    for (i = 0; i < g_mx.napps; i++) {
        int tw = ui_text_width(ctx, g_mx.app[i]);

        if (tw > w)
            w = tw;
    }
    return w > LABEL_MAX_W ? LABEL_MAX_W : w;
}

/* Stan przeciagania aktualizowany PRZED rysowaniem suwaka (wzorzec "najpierw
 * stan, potem rysowanie"), zeby pasek nadazal za kursorem w tej samej
 * klatce. */
static void
UpdateDrag(UiCtx *ctx)
{
    int id = g_drag - 1, mx, down;

    if (!g_drag || g_slider_r[id].w <= 0)
        return;
    ui_mouse_state(ctx, &mx, NULL, &down);
    *SliderVal(id) = ValueAt(id, mx);
    if (!down) {
        g_drag = 0;
        Apply(id, *SliderVal(id));
    } else if (now_ms() - g_last_apply_ms >= DRAG_APPLY_MS) {
        Apply(id, *SliderVal(id));
    }
}

static void
draw(UiCtx *ctx, int win_w)
{
    int m = ui_window_margin(ctx);
    int id, lw, y = V_MARGIN;

    UpdateDrag(ctx);

    memset(g_row_r, 0, sizeof(g_row_r));
    memset(g_slider_r, 0, sizeof(g_slider_r));
    lw = LabelWidth(ctx);
    /* bez boxa wokol wierszy - w boxach tylko ikonki (DrawLabel) */
    for (id = 0; id < S_APP0 + g_mx.napps; id++) {
        UiRect row;

        if (!SliderShown(id))
            continue;
        row = (UiRect){ m, y, win_w - 2 * m, ROW_H };
        y += ROW_H + ROW_GAP;
        g_row_r[id]    = row;
        g_slider_r[id] = (UiRect){ row.x + lw + ROW_GAP, row.y,
                                   row.w - lw - ROW_GAP, row.h };
        DrawLabel(ctx, (UiRect){ row.x, row.y, lw, row.h }, id);
        DrawRow(ctx, id);
    }
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

/* V_MARGIN + wiersze z odstepami + V_MARGIN; dla jednego wiersza
 * 6+30+6 = 42 */
static int
WinHeight(int rows)
{
    if (rows < 1)
        rows = 1;
    return 2 * V_MARGIN + rows * ROW_H + (rows - 1) * ROW_GAP;
}

/* wysokosc stala (liczba wierszy), szerokosc dowolna - suwaki skaluja
 * sie z win_w */
static void
SetHeightHints(Display *dpy, Window win, int h)
{
    XSizeHints *sh = XAllocSizeHints();

    if (!sh)
        return;
    sh->flags      = PMinSize | PMaxSize;
    sh->min_width  = 120;
    sh->min_height = h;
    sh->max_width  = 32000;
    sh->max_height = h;
    XSetWMNormalHints(dpy, win, sh);
    XFree(sh);
}

/* Klik LPM: nad suwakiem zaczyna przeciaganie, nad etykieta - mute
 * (glosnik/mikrofon) albo wysrodkowanie balansu. */
static void
HandlePress(int x, int y)
{
    int id = RowAt(x, y);

    if (id < 0)
        return;
    if (in_rect(g_slider_r[id], x, y)) {
        g_drag = id + 1;
    } else if (g_mx.ok && (id == S_OUT || id == S_IN)) {
        ToggleMute(id);
        Refresh();
    } else if (g_mx.ok && id == S_BAL) {
        Apply(S_BAL, 0);
    }
}

/* Klawisze apki (bez pol tekstowych, wiec nic nie koliduje z
 * ui_feed_event). Zwraca 0, gdy apka ma sie zamknac. */
static int
HandleKey(XKeyEvent *kev)
{
    char keybuf[16];
    KeySym ks;

    XLookupString(kev, keybuf, sizeof(keybuf), &ks, NULL);
    switch (ks) {
    case XK_Escape:
    case XK_q:
        return 0;
    case XK_Up: case XK_Right: case XK_plus: case XK_KP_Add:
        Apply(S_OUT, g_mx.out + STEP_PCT);
        break;
    case XK_Down: case XK_Left: case XK_minus: case XK_KP_Subtract:
        Apply(S_OUT, g_mx.out - STEP_PCT);
        break;
    case XK_m:
        ToggleMute(S_OUT);
        Refresh();
        break;
    }
    return 1;
}

int
main(int argc, char **argv)
{
    Display *dpy;
    Window win, root;
    GC gc;
    UiCtx *ctx;
    XEvent ev;
    Atom wm_del;
    int win_w = WIN_W;
    int win_h, want_h;
    int win_x = 100, win_y = 100;
    int geom_x = 0, geom_y = 0, geom_mask = 0;
    unsigned int geom_w = 0, geom_h = 0;
    int screen, running, redraw, i;
    long next_poll_ms;
    char app_name[64] = "7aVol";
    char app_title[64] = "";

    for (i = 1; i < argc; i++) {
        if ((strcmp(argv[i], "-geometry") == 0 || strcmp(argv[i], "-geom") == 0)
            && i + 1 < argc) {
            geom_mask = XParseGeometry(argv[++i], &geom_x, &geom_y, &geom_w, &geom_h);
        } else if (strcmp(argv[i], "-name") == 0 && i + 1 < argc) {
            snprintf(app_name, sizeof(app_name), "%s", argv[++i]);
        } else if (strcmp(argv[i], "-title") == 0 && i + 1 < argc) {
            snprintf(app_title, sizeof(app_title), "%s", argv[++i]);
        } else {
            fprintf(stderr, "Uzycie: 7avol [-geometry GEOM] [-name NAME] [-title TEXT]\n");
            return 1;
        }
    }

    g_devnull = open("/dev/null", O_WRONLY | O_CLOEXEC);

#ifdef __OpenBSD__
    /* proc exec - fork+execvp sndioctl; bez wpath/cpath, apka nic nie
     * zapisuje. Bez unveil - dziecko dziedziczyloby ograniczenia (ten
     * sam powod co w 7aweather.c). */
    if (pledge("stdio rpath proc exec unix prot_exec", NULL) == -1) {
        perror("pledge");
        return 1;
    }
#endif

    dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "7avol: brak polaczenia z X11 (sprawdz $DISPLAY)\n");
        return 1;
    }
    screen = DefaultScreen(dpy);
    root = RootWindow(dpy, screen);

    ui_resource_string(dpy, "7aVol.control", "7aVol.Control",
                       g_control, sizeof(g_control), DEFAULT_CONTROL);
    /* bez powloki, ale nazwa zaczynajaca sie od '-' bylaby opcja miksera */
    if (g_control[0] == '\0' || g_control[0] == '-')
        snprintf(g_control, sizeof(g_control), "%s", DEFAULT_CONTROL);

    /* pierwszy odczyt przed utworzeniem okna - od niego zalezy liczba
     * wierszy, a wiec wysokosc okna */
    Refresh();
    win_h = want_h = WinHeight(NumRows());

    if (geom_mask & WidthValue) win_w = (int)geom_w;
    if (geom_mask & XValue)
        win_x = (geom_mask & XNegative) ? DisplayWidth(dpy, screen) - win_w + geom_x : geom_x;
    if (geom_mask & YValue)
        win_y = (geom_mask & YNegative) ? DisplayHeight(dpy, screen) - win_h + geom_y : geom_y;

    win = XCreateSimpleWindow(dpy, root, win_x, win_y, (unsigned)win_w, (unsigned)win_h, 0,
                              BlackPixel(dpy, screen), WhitePixel(dpy, screen));
    XSelectInput(dpy, win, ExposureMask | ButtonPressMask | ButtonReleaseMask |
                           PointerMotionMask | StructureNotifyMask | KeyPressMask);
    XStoreName(dpy, win, app_title[0] ? app_title : app_name);
    XSetIconName(dpy, win, app_title[0] ? app_title : app_name);
    {
        XClassHint *ch = XAllocClassHint();

        ch->res_name  = app_name;
        ch->res_class = "7aVol";
        XSetClassHint(dpy, win, ch);
        XFree(ch);
    }
    SetHeightHints(dpy, win, win_h);
    wm_del = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, win, &wm_del, 1);

    XMapWindow(dpy, win);

    gc = XCreateGC(dpy, win, 0, NULL);
    ctx = ui_init(dpy, win, gc, "-misc-fixed-medium-r-normal--13-*-*-*-*-*-iso10646-1",
                  win_w, win_h);
    if (!ctx) {
        fprintf(stderr, "7avol: ui_init nie powiodlo sie (brak fontu?)\n");
        XFreeGC(dpy, gc);
        XCloseDisplay(dpy);
        return 1;
    }
    ui_set_window_icon(ctx, volume_up_48_width, volume_up_48_height, volume_up_48_bits);
    ui_color(ctx, "#888888", &g_col_muted);
    g_dpy = dpy;
    LoadVicons(ctx);

    /* Dwie klatki przed petla - cache wysokosci boxa, patrz 7aping.c. */
    ui_begin_frame(ctx);
    draw(ctx, win_w);
    ui_end_frame(ctx);
    ui_begin_frame(ctx);
    draw(ctx, win_w);
    ui_end_frame(ctx);

    next_poll_ms = now_ms() + POLL_MS;
    running = 1;
    redraw = 1;

    while (running) {
        while (XPending(dpy)) {
            XNextEvent(dpy, &ev);

            /* Kolko myszy przechwycone PRZED ui_feed_event (ui.c nie
             * rozroznia numeru przycisku, wzorem 7askm.c) - nad wierszem
             * zmienia jego suwak, poza wierszami glosnosc glowna. */
            if ((ev.type == ButtonPress || ev.type == ButtonRelease) &&
                (ev.xbutton.button == Button4 || ev.xbutton.button == Button5)) {
                if (ev.type == ButtonPress && !g_drag) {
                    int id = RowAt(ev.xbutton.x, ev.xbutton.y);

                    if (id < 0)
                        id = S_OUT;
                    Apply(id, *SliderVal(id) +
                              (ev.xbutton.button == Button4 ? STEP_PCT : -STEP_PCT));
                    redraw = 1;
                }
                continue;
            }

            if (ev.type == ButtonPress && ev.xbutton.button == Button1)
                HandlePress(ev.xbutton.x, ev.xbutton.y);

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
            case KeyPress:
                if (!HandleKey(&ev.xkey))
                    running = 0;
                redraw = 1;
                break;
            case ClientMessage:
                if ((Atom)ev.xclient.data.l[0] == wm_del)
                    running = 0;
                break;
            case MapNotify:
                XSetInputFocus(dpy, win, RevertToParent, CurrentTime);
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

        if (!g_drag && now_ms() >= next_poll_ms) {
            if (Refresh())
                redraw = 1;
            next_poll_ms = now_ms() + POLL_MS;
        }

        /* programy pojawiaja sie/znikaja - okno rosnie/maleje o wiersze;
         * ui_resize dopiero w ConfigureNotify */
        if (WinHeight(NumRows()) != want_h) {
            want_h = WinHeight(NumRows());
            SetHeightHints(dpy, win, want_h);
            XResizeWindow(dpy, win, (unsigned)win_w, (unsigned)want_h);
            redraw = 1;
        }

        if (redraw) {
            ui_begin_frame(ctx);
            draw(ctx, win_w);
            ui_end_frame(ctx);
            redraw = 0;
        }

        {
            fd_set rfds;
            int xfd = ConnectionNumber(dpy);
            long remaining = next_poll_ms - now_ms();
            struct timeval tv;

            if (remaining < 0)
                remaining = 0;
            FD_ZERO(&rfds);
            FD_SET(xfd, &rfds);
            tv.tv_sec  = remaining / 1000;
            tv.tv_usec = (remaining % 1000) * 1000;
            /* w trakcie przeciagania polling stoi (patrz wyzej), wiec
             * czekamy tylko na zdarzenia X - inaczej przeterminowany
             * next_poll_ms dawalby zerowy timeout i petle na pusto */
            select(xfd + 1, &rfds, NULL, NULL, g_drag ? NULL : &tv);
        }
    }

    for (i = 0; i < N_VICONS; i++)
        vicon_free(dpy, &g_vicons[i]);
    ui_destroy(ctx);
    XFreeGC(dpy, gc);
    XCloseDisplay(dpy);
    return 0;
}
