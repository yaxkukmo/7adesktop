/*
 * 7awifi.c - wybor sieci Wi-Fi na OpenBSD, na bibliotece ui.c/ui.h z tego
 * katalogu.
 *
 * Nowa apka (nie port Xt/Xaw), TYLKO OpenBSD (ioctl net80211) - na innych
 * systemach kompiluje sie do komunikatu bledu w main().
 *
 * Uklad jak w 7amount.c: po lewej box z lista (naglowek SSID/Signal/
 * Security/Ch), po prawej kolumna: box informacyjny (boxInfoBackground)
 * z ikona, pod nim SSID zaznaczonej sieci (bez boxa) i jej stan
 * (Connected/Saved), przyciski Join i Forget, najnizszy rowno z dolna
 * linia boxa listy; pod boxami wiersz "Password: [pole]" i przycisk Scan
 * po prawej, na dole box informacyjny z komunikatami.
 * Klik w wiersz zaznacza, kolko myszy i scrollbar (strzalki + kropki
 * stron, wzorem 7atube.c) przewijaja liste.
 *
 * Lista (co SCAN_MS, bez forkow, jako zwykly uzytkownik):
 *  - sieci z pamieci wezlow karty: SIOCG80211ALLNODES (to co pokazuje
 *    "ifconfig IF scan"), jeden wiersz na SSID (najsilniejszy AP), ukryte
 *    sieci (pusty SSID) pominiete;
 *  - zapisane sieci z listy auto-join jadra (SIOCG80211JOINALL, to co
 *    dopisuje "ifconfig IF join"), takze niewidoczne teraz (Signal "-");
 *  - biezaca siec: SIOCG80211NWID + SIOCGIFMEDIA (IFM_ACTIVE).
 * Kolejnosc: biezaca, potem widoczne wg sygnalu, na koncu zapisane
 * niewidoczne. Zaznaczenie trzymane po SSID, wiec przezywa odswiezenie.
 *
 * Nowy skan (SIOCS80211SCAN) wymaga roota - przycisk Scan odpala
 * "doas -n ifconfig IF scan" (wyjscie ignorowane, liste i tak czyta
 * ioctl). Join = "doas -n ifconfig IF join 0x<hex SSID> wpakey|nwkey
 * HASLO up" (sieci otwarte: "-wpakey" zamiast klucza); SSID zawsze jako
 * hex, bo ifconfig traktuje tekst zaczynajacy sie od "0x" jako hex i nie
 * wszystkie SSID to drukowalne ASCII. Forget = "ifconfig IF -join 0x...".
 * Join zabezpieczonej sieci wymaga hasla takze dla zapisanej - "join"
 * bez klucza nadpisalby zapisany wpis jako otwarty; zapisane sieci karta
 * i tak wybiera sama (auto-join). Adres IP: zalozone "inet autoconf" w
 * /etc/hostname.IF (dhcpleased), apka go nie konfiguruje.
 *
 * Haslo idzie w argv ifconfig (inaczej sie nie da - doas nie przekaze
 * stdin, a ifconfig czyta klucz tylko z argumentow), wiec przez chwile
 * widac je w ps(1); pole hasla jest czyszczone po udanym Join. Pole NIE
 * jest maskowane (ui_textbox nie ma trybu hasla).
 *
 * doas -n nigdy nie pyta o haslo (apka nie ma tty) - potrzebna regula w
 * /etc/doas.conf, dopisana PO ogolnym "permit persist :wheel":
 *     permit nopass :wheel cmd ifconfig
 * (uwaga: to pozwala wheel zmieniac dowolne ustawienia sieci bez hasla).
 * Brak reguly -> komunikat w linii statusu.
 *
 * Polecenia ida asynchronicznie (fork+execvp z argv, bez powloki,
 * stdout+stderr w potoku O_NONBLOCK czytanym w select() razem z fd X,
 * wzorem 7amount.c). Naraz co najwyzej jedna operacja.
 *
 * Interfejs: argument -i IF albo zasob 7aWifi.interface, domyslnie
 * pierwszy interfejs, ktory odpowiada na SIOCG80211NWID.
 * Ikona w boxie: wifi_48.xbm (ta sama co ikona okna) albo .xpm/.svg z
 * zasobu 7aWifi.boxIcon, jak w 7amount.c.
 *
 * Wszystkie dane w stalych tablicach, bez malloc.
 *
 * Klawiatura: Enter w polu hasla = Join, q/Esc = wyjscie (Esc w polu hasla
 * tylko zdejmuje z niego fokus).
 */

#define _DEFAULT_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef __OpenBSD__
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <net/if.h>
#include <net/if_media.h>
#include <netinet/in.h>
#include <net80211/ieee80211.h>
#include <net80211/ieee80211_ioctl.h>
#endif

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/xpm.h>
#include "../ui.h"
#include "../vicon.h"

#define ROW_H        22
#define BTN_GAP      4
#define COL_GAP       6
#define BOX_GAP       6
#define BOX_MARGIN_TB 6
#define SCAN_MS    3000
#define MAX_NODES   128
#define MAX_JOINS    32
#define MAX_NETS     64
#define LINE_LEN    256
#define PASS_LEN    128
#define VISIBLE_ROWS  8
#define ICON_SIZE    48
#define SCROLLBAR_W  ROW_H
#define SCROLL_DOT_PITCH 14
#define SCROLL_DOT_R  4

#ifdef __OpenBSD__

#include "icons/wifi_48.xbm"

enum { SEC_OPEN, SEC_WEP, SEC_WPA, SEC_8021X };

typedef struct {
    uint8_t ssid[IEEE80211_NWID_LEN];
    int     len;
    char    name[IEEE80211_NWID_LEN + 1];   /* drukowalna wersja ssid */
    int     visible;
    int     signal;          /* do sortowania: procent albo 2*(dBm+100) */
    char    sig_text[16];
    int     sec;
    int     chan;
    int     saved;
    int     current;
} Net;

static struct ieee80211_nodereq g_nodes[MAX_NODES];
static struct ieee80211_join    g_joins[MAX_JOINS];
static Net   g_net[MAX_NETS];
static int   g_nnet;
static int   g_sel = -1;
static uint8_t g_sel_ssid[IEEE80211_NWID_LEN];
static int   g_sel_len = -1;
static int   g_scroll;
static UiRect g_list_r;

static int   g_sock = -1;     /* AF_INET/DGRAM pod ioctl, zamykany w main */
static char  g_ifname[IFNAMSIZ];
static char  g_pass[PASS_LEN];
static int   g_pass_cur;

static pid_t g_job_pid = -1;
static int   g_job_fd  = -1;
static int   g_job_clear_pass;       /* wyczysc haslo po sukcesie */
static char  g_job_ok[LINE_LEN];
static char  g_job_fail[64];
static char  g_job_cur[LINE_LEN];
static char  g_job_last[LINE_LEN];

static char g_status[LINE_LEN] = "Ready";

/* ikona boxu info; wlasciciel: main (XFreePixmap / vicon_free) */
static Pixmap g_icon = None;
static Vicon g_vicon;
static int g_has_vicon = 0;

static UiBoxStyle g_list_style, g_info_style, g_status_style;
static int g_sig_w, g_sec_w, g_chan_w, g_info_w;

static const char *const g_sec_names[] = { "Open", "WEP", "WPA", "802.1X" };

/* ------------------------------------------------------------------ */
/* Pomocnicze                                                            */
/* ------------------------------------------------------------------ */

static long
now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void
printable_ssid(const uint8_t *s, int len, char *out)
{
    int i;

    for (i = 0; i < len; i++)
        out[i] = (s[i] >= 0x20 && s[i] < 0x7f) ? (char)s[i] : '?';
    out[len] = '\0';
}

/* "0x" + hex, jak przyjmuje ifconfig nwid/join */
static void
hex_ssid(const uint8_t *s, int len, char *out, size_t cap)
{
    int i;

    snprintf(out, cap, "0x");
    for (i = 0; i < len && 2 + 2 * (size_t)i + 2 < cap; i++)
        snprintf(out + 2 + 2 * i, cap - 2 - 2 * i, "%02x", s[i]);
}

static int
node_security(const struct ieee80211_nodereq *nr)
{
    if (!(nr->nr_capinfo & IEEE80211_CAPINFO_PRIVACY))
        return SEC_OPEN;
    if (!nr->nr_rsnprotos)
        return SEC_WEP;
    if (nr->nr_rsnakms & (IEEE80211_WPA_AKM_8021X | IEEE80211_WPA_AKM_SHA256_8021X))
        return SEC_8021X;
    return SEC_WPA;
}

static int
join_security(const struct ieee80211_join *j)
{
    if (j->i_flags & IEEE80211_JOIN_8021X)
        return SEC_8021X;
    if (j->i_flags & (IEEE80211_JOIN_WPA | IEEE80211_JOIN_WPAPSK))
        return SEC_WPA;
    if (j->i_flags & IEEE80211_JOIN_NWKEY)
        return SEC_WEP;
    return SEC_OPEN;
}

/* ------------------------------------------------------------------ */
/* Wykrywanie                                                            */
/* ------------------------------------------------------------------ */

static int
get_nwid(const char *ifname, struct ieee80211_nwid *nwid)
{
    struct ifreq ifr;

    memset(&ifr, 0, sizeof(ifr));
    memset(nwid, 0, sizeof(*nwid));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
    ifr.ifr_data = (caddr_t)nwid;
    return ioctl(g_sock, SIOCG80211NWID, &ifr) == 0
        && nwid->i_len <= IEEE80211_NWID_LEN;
}

/* pierwszy interfejs z net80211; 0 = brak */
static int
find_wifi_if(void)
{
    struct if_nameindex *ifs, *p;
    struct ieee80211_nwid nwid;
    int found = 0;

    ifs = if_nameindex();
    if (!ifs)
        return 0;
    for (p = ifs; p->if_index != 0 && !found; p++) {
        if (get_nwid(p->if_name, &nwid)) {
            snprintf(g_ifname, sizeof(g_ifname), "%s", p->if_name);
            found = 1;
        }
    }
    if_freenameindex(ifs);
    return found;
}

static int
link_active(void)
{
    struct ifmediareq ifmr;

    memset(&ifmr, 0, sizeof(ifmr));
    snprintf(ifmr.ifm_name, sizeof(ifmr.ifm_name), "%s", g_ifname);
    return ioctl(g_sock, SIOCGIFMEDIA, &ifmr) == 0
        && (ifmr.ifm_status & IFM_AVALID) && (ifmr.ifm_status & IFM_ACTIVE);
}

static Net *
find_net(const uint8_t *ssid, int len)
{
    int i;

    for (i = 0; i < g_nnet; i++)
        if (g_net[i].len == len && memcmp(g_net[i].ssid, ssid, (size_t)len) == 0)
            return &g_net[i];
    return NULL;
}

static Net *
add_net(const uint8_t *ssid, int len)
{
    Net *n;

    if (len <= 0 || len > IEEE80211_NWID_LEN)
        return NULL;
    n = find_net(ssid, len);
    if (n || g_nnet >= MAX_NETS)
        return n;
    n = &g_net[g_nnet++];
    memset(n, 0, sizeof(*n));
    memcpy(n->ssid, ssid, (size_t)len);
    n->len = len;
    printable_ssid(ssid, len, n->name);
    snprintf(n->sig_text, sizeof(n->sig_text), "-");
    return n;
}

static void
add_node(const struct ieee80211_nodereq *nr)
{
    Net *n;
    int sig;

    if (nr->nr_nwid_len > IEEE80211_NWID_LEN)
        return;
    n = add_net(nr->nr_nwid, nr->nr_nwid_len);
    if (!n)
        return;
    sig = nr->nr_max_rssi ? (int)IEEE80211_NODEREQ_RSSI(nr)
                          : 2 * (nr->nr_rssi + 100);
    if (n->visible && sig <= n->signal)
        return;
    n->visible = 1;
    n->signal  = sig;
    n->sec     = node_security(nr);
    n->chan    = nr->nr_channel;
    if (nr->nr_max_rssi)
        snprintf(n->sig_text, sizeof(n->sig_text), "%d%%", sig);
    else
        snprintf(n->sig_text, sizeof(n->sig_text), "%ddBm", nr->nr_rssi);
}

static void
read_nodes(void)
{
    struct ieee80211_nodereq_all na;
    int i;

    memset(&na, 0, sizeof(na));
    snprintf(na.na_ifname, sizeof(na.na_ifname), "%s", g_ifname);
    na.na_node = g_nodes;
    na.na_size = sizeof(g_nodes);
    if (ioctl(g_sock, SIOCG80211ALLNODES, &na) != 0)
        return;
    for (i = 0; i < na.na_nodes && i < MAX_NODES; i++)
        add_node(&g_nodes[i]);
}

static void
read_joins(void)
{
    struct ieee80211_joinreq_all ja;
    Net *n;
    int i;

    memset(&ja, 0, sizeof(ja));
    snprintf(ja.ja_ifname, sizeof(ja.ja_ifname), "%s", g_ifname);
    ja.ja_node = g_joins;
    ja.ja_size = sizeof(g_joins);
    /* E2BIG przy pelnym buforze - ja_nodes i tak mowi, ile skopiowano */
    if (ioctl(g_sock, SIOCG80211JOINALL, &ja) != 0 && errno != E2BIG)
        return;
    for (i = 0; i < ja.ja_nodes && i < MAX_JOINS; i++) {
        if (g_joins[i].i_len > IEEE80211_NWID_LEN)
            continue;
        n = add_net(g_joins[i].i_nwid, g_joins[i].i_len);
        if (!n)
            continue;
        n->saved = 1;
        if (!n->visible)
            n->sec = join_security(&g_joins[i]);
    }
}

static void
mark_current(void)
{
    struct ieee80211_nwid nwid;
    Net *n;

    if (!link_active() || !get_nwid(g_ifname, &nwid))
        return;
    n = find_net(nwid.i_nwid, nwid.i_len);
    if (n)
        n->current = 1;
}

static int
net_rank(const Net *n)
{
    return n->current ? 1000 : n->visible ? n->signal : -1;
}

/* sortowanie przez wstawianie - najwyzej MAX_NETS pozycji */
static void
sort_nets(void)
{
    Net tmp;
    int i, j;

    for (i = 1; i < g_nnet; i++) {
        tmp = g_net[i];
        for (j = i; j > 0 && net_rank(&g_net[j - 1]) < net_rank(&tmp); j--)
            g_net[j] = g_net[j - 1];
        g_net[j] = tmp;
    }
}

static void
select_net(int idx)
{
    g_sel = idx;
    g_sel_len = g_net[idx].len;
    memcpy(g_sel_ssid, g_net[idx].ssid, (size_t)g_net[idx].len);
}

static void
restore_selection(void)
{
    Net *n = g_sel_len > 0 ? find_net(g_sel_ssid, g_sel_len) : NULL;

    g_sel = n ? (int)(n - g_net) : -1;
    if (g_sel < 0)
        g_sel_len = -1;
}

static void
scan(void)
{
    g_nnet = 0;
    read_nodes();
    read_joins();
    mark_current();
    sort_nets();
    restore_selection();
}

/* ------------------------------------------------------------------ */
/* Procesy - jak w 7amount.c                                             */
/* ------------------------------------------------------------------ */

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

static void
set_fail_status(const char *what)
{
    if (strstr(g_job_last, "Authentication required")
        || strstr(g_job_last, "Authorization") || strstr(g_job_last, "not permitted"))
        snprintf(g_status, sizeof(g_status),
                 "%s: add doas nopass rule (see 7awifi.c header)", what);
    else
        snprintf(g_status, sizeof(g_status), "%s: %s", what,
                 g_job_last[0] ? g_job_last : "failed");
}

static int
exit_ok(int st)
{
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

static void
start_job(char *const argv[], const char *running, const char *ok, const char *fail)
{
    int fd;
    pid_t pid;

    g_job_cur[0] = g_job_last[0] = '\0';
    pid = spawn(argv, &fd);
    if (pid < 0)
        return;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    g_job_pid = pid;
    g_job_fd  = fd;
    snprintf(g_job_ok, sizeof(g_job_ok), "%s", ok);
    snprintf(g_job_fail, sizeof(g_job_fail), "%s", fail);
    snprintf(g_status, sizeof(g_status), "%s", running);
}

static void
finish_job(void)
{
    int st = 0;

    feed_output("\n", 1);
    close(g_job_fd);
    g_job_fd = -1;
    while (waitpid(g_job_pid, &st, 0) < 0 && errno == EINTR)
        ;
    g_job_pid = -1;
    if (exit_ok(st)) {
        snprintf(g_status, sizeof(g_status), "%s", g_job_ok);
        if (g_job_clear_pass) {
            memset(g_pass, 0, sizeof(g_pass));
            g_pass_cur = 0;
        }
    } else {
        set_fail_status(g_job_fail);
    }
    g_job_clear_pass = 0;
}

static int
read_job(void)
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
            return 0;
        finish_job();
        return 1;
    }
}

static int
busy(void)
{
    if (g_job_pid > 0)
        snprintf(g_status, sizeof(g_status), "Busy - wait for the current operation");
    return g_job_pid > 0;
}

/* ------------------------------------------------------------------ */
/* Akcje                                                                 */
/* ------------------------------------------------------------------ */

static void
do_scan(void)
{
    char *argv[] = { "doas", "-n", "ifconfig", g_ifname, "scan", NULL };

    if (!busy())
        start_job(argv, "Scanning...", "Scan done", "Scan");
}

/* klucz zalezny od zabezpieczen; 0 = brak wymaganego hasla (status) */
static int
key_args(const Net *n, char **opt, char **val)
{
    size_t len = strlen(g_pass);

    *val = g_pass;
    switch (n->sec) {
    case SEC_OPEN:
        *opt = "-wpakey";
        *val = NULL;
        return 1;
    case SEC_WEP:
        *opt = "nwkey";
        break;
    case SEC_WPA:
        *opt = "wpakey";
        if (len > 0 && (len < 8 || len > 63)) {
            snprintf(g_status, sizeof(g_status), "WPA password must be 8-63 characters");
            return 0;
        }
        break;
    default:
        snprintf(g_status, sizeof(g_status), "802.1X networks need wpa_supplicant");
        return 0;
    }
    if (len == 0) {
        snprintf(g_status, sizeof(g_status), "Enter the password for %s", n->name);
        return 0;
    }
    return 1;
}

static void
do_join(const Net *n)
{
    char hex[2 + 2 * IEEE80211_NWID_LEN + 1], ok[LINE_LEN], running[64], fail[64];
    char *opt, *val;

    if (busy() || !key_args(n, &opt, &val))
        return;
    hex_ssid(n->ssid, n->len, hex, sizeof(hex));
    snprintf(running, sizeof(running), "Joining %s...", n->name);
    snprintf(ok, sizeof(ok), "Joined %s", n->name);
    snprintf(fail, sizeof(fail), "Join %s", n->name);
    if (val) {
        char *argv[] = { "doas", "-n", "ifconfig", g_ifname, "join", hex,
                         opt, val, "up", NULL };
        start_job(argv, running, ok, fail);
        g_job_clear_pass = g_job_pid > 0;
    } else {
        char *argv[] = { "doas", "-n", "ifconfig", g_ifname, "join", hex,
                         opt, "up", NULL };
        start_job(argv, running, ok, fail);
    }
}

static void
do_forget(const Net *n)
{
    char hex[2 + 2 * IEEE80211_NWID_LEN + 1], ok[LINE_LEN], running[64], fail[64];

    if (busy())
        return;
    hex_ssid(n->ssid, n->len, hex, sizeof(hex));
    snprintf(running, sizeof(running), "Forgetting %s...", n->name);
    snprintf(ok, sizeof(ok), "%s forgotten", n->name);
    snprintf(fail, sizeof(fail), "Forget %s", n->name);
    {
        char *argv[] = { "doas", "-n", "ifconfig", g_ifname, "-join", hex, NULL };
        start_job(argv, running, ok, fail);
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
            fprintf(stderr, "7awifi: cannot load box icon %s\n", path);
        return;
    }
    memset(&attrs, 0, sizeof(attrs));
    if (XpmReadFileToPixmap(dpy, win, path, &src, &mask, &attrs) != XpmSuccess) {
        fprintf(stderr, "7awifi: cannot load box icon %s\n", path);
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
        fprintf(stderr, "7awifi: box icon %s larger than 48x48\n", path);
    }
    XFreePixmap(dpy, src);
    if (mask != None)
        XFreePixmap(dpy, mask);
    XpmFreeAttributes(&attrs);
}

/* ------------------------------------------------------------------ */
/* Rysowanie                                                             */
/* ------------------------------------------------------------------ */

typedef struct {
    UiRect ssid, sig, sec, chan;
} RowLayout;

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

    g_list_style = s;
    g_list_style.margin_l = ui_window_margin(ctx);
    g_list_style.margin_r = BOX_GAP / 2;
    g_list_style.bg_color = *ui_theme_box_bg(ctx);

    g_info_style = s;
    g_info_style.margin_l = BOX_GAP - BOX_GAP / 2;
    g_info_style.margin_r = ui_window_margin(ctx);
    g_info_style.bg_color = *ui_theme_box_info_bg(ctx);

    g_sig_w  = ui_text_width(ctx, "-100dBm") + 2 * UI_CELL_PAD;
    g_sec_w  = ui_text_width(ctx, "Security") + 2 * UI_CELL_PAD;
    if (ui_text_width(ctx, "802.1X") + 2 * UI_CELL_PAD > g_sec_w)
        g_sec_w = ui_text_width(ctx, "802.1X") + 2 * UI_CELL_PAD;
    g_chan_w = ui_text_width(ctx, "165") + 2 * UI_CELL_PAD;
    if (ui_text_width(ctx, "Ch") + 2 * UI_CELL_PAD > g_chan_w)
        g_chan_w = ui_text_width(ctx, "Ch") + 2 * UI_CELL_PAD;

    g_status_style = g_info_style;
    g_status_style.margin_l = ui_window_margin(ctx);

    w = ui_button_width(ctx, "Forget");
    if (ui_button_width(ctx, "Join") > w)
        w = ui_button_width(ctx, "Join");
    if (ui_bold_text_width(ctx, "No selection") > w)
        w = ui_bold_text_width(ctx, "No selection");
    if (ui_text_width(ctx, "Connected") > w)
        w = ui_text_width(ctx, "Connected");
    if (ICON_SIZE + 2 * ui_box_padding(ctx) + 2 > w)
        w = ICON_SIZE + 2 * ui_box_padding(ctx) + 2;
    g_info_w = w + g_info_style.margin_l + g_info_style.margin_r;
}

static RowLayout
layout_row(UiRect row)
{
    RowLayout lo;
    int ssid_w = row.w - g_sig_w - g_sec_w - g_chan_w;

    if (ssid_w < 0)
        ssid_w = 0;
    lo.ssid = (UiRect) { row.x, row.y, ssid_w, row.h };
    lo.sig  = (UiRect) { lo.ssid.x + lo.ssid.w, row.y, g_sig_w, row.h };
    lo.sec  = (UiRect) { lo.sig.x + lo.sig.w, row.y, g_sec_w, row.h };
    lo.chan = (UiRect) { lo.sec.x + lo.sec.w, row.y, g_chan_w, row.h };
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
    ui_header_cell(ctx, (UiRect) { strip.x, strip.y, lo.sig.x - strip.x, strip.h },
                   lo.ssid.x + UI_CELL_PAD, "SSID");
    ui_header_cell(ctx, (UiRect) { lo.sig.x - 1, strip.y, lo.sig.w + 1, strip.h },
                   lo.sig.x + UI_CELL_PAD, "Signal");
    ui_header_cell(ctx, (UiRect) { lo.sec.x - 1, strip.y, lo.sec.w + 1, strip.h },
                   lo.sec.x + UI_CELL_PAD, "Security");
    ui_header_cell(ctx, (UiRect) { lo.chan.x - 1, strip.y, right - lo.chan.x + 1, strip.h },
                   lo.chan.x + UI_CELL_PAD, "Ch");
}

static void
draw_net(UiCtx *ctx, UiRect row, int idx, int mx, int my)
{
    const Net *n = &g_net[idx];
    RowLayout lo = layout_row(row);
    char chan[8];
    int bold;

    if (ui_hit_test(ctx, row))
        select_net(idx);
    if (idx == g_sel ||
        (mx >= row.x && mx < row.x + row.w && my >= row.y && my < row.y + row.h))
        ui_fill_round_rect(ctx, row, ui_theme_accent(ctx));
    snprintf(chan, sizeof(chan), n->visible ? "%d" : "-", n->chan);
    bold = ui_set_bold(ctx, n->current);
    ui_label_ellipsis(ctx, cell_text(lo.ssid), n->name);
    ui_set_bold(ctx, bold);
    ui_label_ellipsis(ctx, cell_text(lo.sig), n->sig_text);
    ui_label_ellipsis(ctx, cell_text(lo.sec), g_sec_names[n->sec]);
    ui_label_ellipsis(ctx, cell_text(lo.chan), chan);
}

static int
max_scroll(void)
{
    return g_nnet > VISIBLE_ROWS ? g_nnet - VISIBLE_ROWS : 0;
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

/* kropki stron - jak w 7amount.c / 7atube.c */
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
        if (g_scroll + i < g_nnet)
            draw_net(ctx, row, g_scroll + i, mx, my);
    }
    ui_box_end(box);
}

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
        ui_draw_bitmap(ctx, r.x + (r.w - wifi_48_width) / 2, r.y + 2,
                       wifi_48_width, wifi_48_height, wifi_48_bits,
                       ui_theme_icon_fg(ctx));
    ui_box_end(box);
}

/* prawa kolumna: box z ikona, SSID + stan, Join i Forget jeden pod
 * drugim, najnizszy dolna krawedzia rowno z dolna linia boxa listy */
static void
draw_info(UiCtx *ctx, int x, int w)
{
    UiRect r;
    const Net *n = g_sel >= 0 ? &g_net[g_sel] : NULL;
    int bold, has_join, has_forget;

    draw_icon_box(ctx, x, w);
    r = (UiRect) { x + g_info_style.margin_l, below_box(ctx, "icon", 0),
                   w - g_info_style.margin_l - g_info_style.margin_r, ROW_H };
    bold = ui_set_bold(ctx, 1);
    ui_label_ellipsis(ctx, r, n ? n->name : "No selection");
    ui_set_bold(ctx, bold);
    if (n && (n->current || n->saved)) {
        r.y += ROW_H;
        ui_label_centered(ctx, r, n->current ? "Connected" : "Saved");
    }

    has_join = n && !n->current && n->visible;
    has_forget = n && n->saved;
    r.y = g_list_style.margin_t + ui_box_height(ctx, "list") - ROW_H
        - has_forget * (ROW_H + BTN_GAP);
    if (has_join && ui_button(ctx, r, "Join"))
        do_join(n);
    r.y += ROW_H + BTN_GAP;
    if (has_forget && ui_button(ctx, r, "Forget"))
        do_forget(n);
}

/* "Password: [pole]" pod boxami + Scan po prawej; zwraca y pod wierszem */
static int
draw_password(UiCtx *ctx, int x, int y, int w)
{
    const char *label = "Password:";
    int bold, lw, tw, bw = ui_button_width(ctx, "Scan");

    bold = ui_set_bold(ctx, 1);
    lw = ui_text_width(ctx, label);
    ui_label(ctx, (UiRect) { x, y, lw, ROW_H }, label);
    ui_set_bold(ctx, bold);
    tw = (w - lw - COL_GAP) / 2;
    if (tw > 0)
        ui_textbox(ctx, (UiRect) { x + lw + COL_GAP, y, tw, ROW_H },
                   g_pass, (int)sizeof(g_pass), &g_pass_cur);
    if (ui_button(ctx, (UiRect) { x + w - bw, y, bw, ROW_H }, "Scan"))
        do_scan();
    return y + ROW_H;
}

static void
draw(UiCtx *ctx, int win_w)
{
    UiBox *box;
    UiRect r;
    int m = ui_window_margin(ctx), list_w = win_w - g_info_w, h;

    draw_list(ctx, list_w);
    draw_info(ctx, list_w, g_info_w);
    h = below_box(ctx, "list", 0);
    h = draw_password(ctx, m, h, win_w - 2 * m);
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
    ui_set_busy(ctx, g_job_pid > 0);
    ui_begin_frame(ctx);
    draw(ctx, win_w);
    ui_end_frame(ctx);
}

/* jak window_height w 7amount.c */
static int
window_height(void)
{
    return BOX_MARGIN_TB + 2 + 4 + (VISIBLE_ROWS + 1) * ROW_H + VISIBLE_ROWS * 2
         + BOX_MARGIN_TB
         + ROW_H
         + BOX_MARGIN_TB + 2 + 4 + ROW_H + BOX_MARGIN_TB;
}

static void
usage(void)
{
    fprintf(stderr, "Usage: 7awifi [-i IF] [-geometry GEOM] [-title TEXT] [-name NAME]\n");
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
    unsigned geom_w = 0, geom_h = 0;
    long     next_scan = 0;
    char     title[128]   = "7awifi";
    char     app_name[64] = "7awifi";
    char     icon_raw[512], icon_path[512], ifres[IFNAMSIZ];

    for (i = 1; i < argc; i++) {
        if ((strcmp(argv[i], "-geometry") == 0 || strcmp(argv[i], "-geom") == 0)
            && i + 1 < argc) {
            geom_mask = XParseGeometry(argv[++i], &geom_x, &geom_y, &geom_w, &geom_h);
        } else if (strcmp(argv[i], "-title") == 0 && i + 1 < argc) {
            snprintf(title, sizeof(title), "%s", argv[++i]);
        } else if (strcmp(argv[i], "-name") == 0 && i + 1 < argc) {
            snprintf(app_name, sizeof(app_name), "%s", argv[++i]);
        } else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc) {
            snprintf(g_ifname, sizeof(g_ifname), "%s", argv[++i]);
        } else {
            usage();
            return 1;
        }
    }

    g_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_sock < 0) {
        fprintf(stderr, "7awifi: socket: %s\n", strerror(errno));
        return 1;
    }

    dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "7awifi: XOpenDisplay failed\n");
        close(g_sock);
        return 1;
    }
    screen = DefaultScreen(dpy);
    root   = RootWindow(dpy, screen);
    ui_resource_string(dpy, "7aWifi.interface", "7aWifi.Interface",
                       ifres, sizeof(ifres), "");
    if (!g_ifname[0] && ifres[0])
        snprintf(g_ifname, sizeof(g_ifname), "%s", ifres);
    if (!g_ifname[0] && !find_wifi_if()) {
        fprintf(stderr, "7awifi: no wireless interface found\n");
        XCloseDisplay(dpy);
        close(g_sock);
        return 1;
    }
    snprintf(g_status, sizeof(g_status), "Interface %s", g_ifname);
    ui_resource_string(dpy, "7aWifi.boxIcon", "7aWifi.BoxIcon",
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
        ch->res_class = "7awifi";
        XSetClassHint(dpy, win, ch);
        XFree(ch);
    }

    gc  = XCreateGC(dpy, win, 0, NULL);  /* zwalniany XFreeGC na koncu main */
    ctx = ui_init(dpy, win, gc, "-misc-fixed-medium-r-normal--13-*-*-*-*-*-iso10646-1",
                  win_w, win_h);
    if (!ctx) {
        fprintf(stderr, "7awifi: ui_init failed\n");
        XFreeGC(dpy, gc);
        XCloseDisplay(dpy);
        close(g_sock);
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
    ui_set_window_icon(ctx, wifi_48_width, wifi_48_height, wifi_48_bits);

    while (running) {
        while (XPending(dpy)) {
            XNextEvent(dpy, &ev);
            if (ev.type == ButtonPress
                && (ev.xbutton.button == Button4 || ev.xbutton.button == Button5)) {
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
                if (ui_has_focus(ctx, g_pass)) {
                    if (sym == XK_Escape)
                        ui_set_focus(ctx, NULL);
                    else if ((sym == XK_Return || sym == XK_KP_Enter) && g_sel >= 0
                             && !g_net[g_sel].current && g_net[g_sel].visible)
                        do_join(&g_net[g_sel]);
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

        if (now_ms() >= next_scan) {
            scan();
            scroll_list(0);
            next_scan = now_ms() + SCAN_MS;
            redraw = 1;
        }
        if (redraw) {
            /* druga klatka pokazuje stan zmieniony klikiem w pierwszej */
            frame(ctx, win_w);
            frame(ctx, win_w);
            redraw = 0;
        }

        {
            fd_set rfds;
            int xfd = ConnectionNumber(dpy), maxfd = xfd;
            long left = next_scan - now_ms();
            struct timeval tv;

            if (left < 0)
                left = 0;
            FD_ZERO(&rfds);
            FD_SET(xfd, &rfds);
            if (g_job_fd >= 0) {
                FD_SET(g_job_fd, &rfds);
                if (g_job_fd > maxfd)
                    maxfd = g_job_fd;
            }
            tv.tv_sec  = left / 1000;
            tv.tv_usec = (left % 1000) * 1000;
            if (select(maxfd + 1, &rfds, NULL, NULL, &tv) > 0
                && g_job_fd >= 0 && FD_ISSET(g_job_fd, &rfds)) {
                if (read_job())
                    next_scan = 0;   /* stan po operacji od razu */
                redraw = 1;
            }
        }
    }

    if (g_job_pid > 0) {
        close(g_job_fd);
        waitpid(g_job_pid, NULL, 0);
    }
    memset(g_pass, 0, sizeof(g_pass));
    if (g_icon != None)
        XFreePixmap(dpy, g_icon);
    vicon_free(dpy, &g_vicon);
    ui_destroy(ctx);
    XFreeGC(dpy, gc);
    XCloseDisplay(dpy);
    close(g_sock);
    return 0;
}

#else /* !__OpenBSD__ */

int
main(void)
{
    fprintf(stderr, "7awifi: OpenBSD only\n");
    return 1;
}

#endif
