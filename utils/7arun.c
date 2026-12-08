/*
 * 7arun.c - launcher z klawiatury, odpowiednik dmenu_run.
 *
 * Nowa apka (nie port Xt/Xaw). Uzupelnienie 7acenter (siatka ikon do
 * klikania): pole tekstowe + filtrowana lista, obslugiwane w calosci
 * klawiatura. Kandydaci:
 *   - pozycje z ~/.7a/center.conf ("Nazwa|komenda|ikona", ten sam plik i
 *     format co 7acenter, trzecie pole ignorowane) - na gorze listy,
 *     dopasowywane po nazwie ORAZ komendzie, w wierszu widac komende;
 *   - pliki wykonywalne z $PATH (jak dmenu_path), posortowane, bez
 *     duplikatow (wygrywa pierwszy katalog w $PATH - nazwa i tak trafia
 *     do sh, ktory szuka tak samo).
 * Dopasowanie: podciag bez wielkosci liter (Utf8LowerFold, kopia z
 * 7ashop.c - polskie znaki w nazwach z center.conf); w $PATH najpierw
 * trafienia od poczatku nazwy, potem reszta.
 *
 * Klawisze (przechwytywane w main() PRZED ui_feed_event, reszta idzie do
 * pola, ktore ma fokus przez caly czas):
 *   Enter          uruchom zaznaczony (gdy nic nie pasuje - wpisany tekst)
 *   Shift/Ctrl-Enter  uruchom wpisany tekst dokladnie tak, jak jest
 *                  (np. "xterm -e top" - z argumentami nic nie pasuje,
 *                  wiec wystarcza tez zwykly Enter)
 *   Tab            wpisz nazwe zaznaczonego do pola (potem argumenty)
 *   Up/Down, Ctrl-p/n, Ctrl-k/j, PgUp/PgDn  zaznaczenie
 *   Ctrl-u         wyczysc pole
 *   Escape         zamknij
 * Klik w wiersz uruchamia go, kolko przewija liste.
 *
 * Tryb sciezki: gdy ostatni wyraz pola zaczyna sie od '/' albo "~/" i ma
 * '/', lista pokazuje zawartosc katalogu do ostatniego '/' (katalogi
 * najpierw, z '/' na koncu), filtrowana po prefiksie czlonu za nim (bez
 * wielkosci liter; ukryte dopiero po wpisaniu '.'). Tab/klik wstawia
 * zaznaczony wpis do pola (katalog -> od razu jego zawartosc), Enter
 * uruchamia pole tak jak jest; gdy cale pole to sciezka do istniejacego
 * wpisu, ktory nie jest wykonywalnym plikiem (dokument, katalog), idzie
 * jako argument do programu z zasobu 7aRun.opener (domyslnie ~/bin/open.sh,
 * np. /usr/local/bin/open; execl, bez sh). Katalog czytany tylko przy zmianie
 * (readdir + stat na wpis), max MAX_FILES wpisow. Nad polem header z
 * kreska nad kazdym '/' sciezki. Nazwy ze spacjami nie sa cytowane.
 *
 * Ikona: box info (boxInfoBackground) na prawo od listy, ikona .svg
 * zalezna od pola wg ~/.7a/run.icons ("klucze|ikona.svg", klucze =
 * rozszerzenia albo @empty/@exec/@dir/@link/@file, patrz
 * run.icons.sample); sciezki wzgledne wzgledem zasobu 7aRun.iconPath.
 * stat tylko przy zmianie celu, .svg ladowany leniwie przy pierwszym
 * uzyciu (max MAX_ICONS linii); bez @dir katalog = _dir.svg, a bez
 * @file plik = _file.svg z iconPath, bez @empty puste pole = .svg z
 * zasobu 7aRun.boxIcon; brak dopasowania = terminal_48.xbm.
 *
 * Uruchomienie: fork + setsid + execl("/bin/sh", "sh", "-c", cmd) i
 * natychmiastowe wyjscie apki (jak dmenu) - powloka, bo wpisany tekst to
 * z definicji komenda uzytkownika (argumenty, ~, zmienne). Komendy z
 * center.conf tez ida przez sh (w 7acenter: execvp po spacjach) - dla
 * formatu bez cudzyslowow wynik ten sam.
 *
 * Pamiec: nazwy w jednej puli (g_pool, offsety zamiast wskaznikow, bo
 * realloc ja przesuwa), tablice wpisow/rang/trafien alokowane raz przy
 * starcie - filtrowanie na kazdy klawisz bez malloc. Kilka tysiecy
 * programow w $PATH to rzad kilkudziesieciu kB.
 *
 * Uzycie:
 *   7arun [-geometry GEOM] [-name NAME] [-title TEXT]
 */

#define _DEFAULT_SOURCE

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include "../ui.h"
#include "../vicon.h"
#include "icons/terminal_48.xbm"

#define QUERY_LEN       256
#define NAME_LEN        256
#define PATH_LEN        1024
#define MAX_FILES       10000  /* wpisow katalogu w trybie sciezki */
#define VISIBLE_ROWS    10
#define ROW_H           20
#define HDR_H           10    /* header nad polem: kreski nad "/" sciezki */
#define INPUT_PAD_V     3     /* swiatlo nad i pod tekstem w polu */
#define INPUT_H         (ROW_H + 2 * INPUT_PAD_V)
#define TEXT_PAD        4     /* odstep tekstu od lewej krawedzi ui_textbox */
#define ROW_GAP         2
#define COL_GAP         6
#define V_MARGIN        6
#define BOX_PAD_V       4
#define WIN_W           420
#define ICON_PAD        3     /* odstep ikony od obrysu boxa */
#define ICON_SIZE       58   /* .svg w boxie ikony; terminal_48 na srodku */
#define MAX_ICONS       64    /* linii w ~/.7a/run.icons */
#define ICON_KEYS       96    /* klucze jednej linii */
#define ICON_PATH       256

/* Offsety w g_pool; dla wpisu z $PATH cmd == name. */
typedef struct {
    int name;
    int cmd;
    unsigned char conf;   /* 1 = z center.conf */
} Entry;

/* ------------------------------------------------------------------ */
/* Stan                                                                */
/* ------------------------------------------------------------------ */

static char  *g_pool;
static size_t g_pool_len, g_pool_cap;
static Entry *g_entries;
static int    g_count, g_cap;
static int    g_conf_count;   /* g_entries[0..g_conf_count) z center.conf */

static unsigned char *g_rank; /* per wpis, wynik Filter(), 0xff = brak */
static int   *g_matches;      /* indeksy w g_entries, w kolejnosci listy */
static int    g_nmatch;

static char g_query[QUERY_LEN] = "";
static int  g_cursor = 0;
static char g_filtered[QUERY_LEN] = "";  /* zapytanie ostatniego Filter() */
static int  g_sel = -1;       /* indeks w g_matches */
static int  g_picked = 0;     /* g_sel wybrany strzalkami od ostatniego Filter() */
static int  g_scroll = 0;
static UiRect g_list_r;       /* wiersze z OSTATNIEJ klatki, jak w 7atube.c */

/* Tryb sciezki: lista = zawartosc katalogu ostatniej sciezki w polu.
 * Nazwy katalogow z '/' na koncu; katalog czytany tylko przy zmianie. */
static char  *g_fpool;
static size_t g_fpool_len, g_fpool_cap;
static int   *g_fname;        /* offsety w g_fpool, posortowane */
static int   *g_fmatches;     /* indeksy w g_fname, w kolejnosci listy */
static int    g_fcount, g_fcap;
static char   g_fdir[PATH_LEN] = "";  /* katalog ostatniego ListDir() */
static int    g_pathmode;
static int    g_name_start;   /* w g_query: poczatek czlonu po ostatnim '/' */
static int    g_word_end;     /* w g_query: koniec sciezki */
static int  g_quit = 0;
static char g_opener[PATH_LEN];  /* zasob 7aRun.opener, "~/" rozwiniete */

/* ~/.7a/run.icons; Vicon ladowany leniwie, wlasciciel: main (vicon_free
 * przed ui_destroy) */
typedef struct {
    char  keys[ICON_KEYS];    /* " pdf ps " - male litery, spacje z obu stron */
    char  path[ICON_PATH];
    Vicon v;
    signed char state;        /* 0 = nie ladowany, 1 = ok, -1 = blad */
} IconMap;

static IconMap  g_icons[MAX_ICONS];
static int      g_nicons;
static Display *g_dpy;

/* ------------------------------------------------------------------ */
/* Male litery + polskie znaki diakrytyczne - kopia z 7ashop.c         */
/* ------------------------------------------------------------------ */

static void
Utf8LowerFold(const char *in, char *out, size_t outsz)
{
    static const struct { unsigned char u0, u1, l0, l1; } tbl[] = {
        { 0xC4, 0x84, 0xC4, 0x85 }, /* Ą ą */
        { 0xC4, 0x86, 0xC4, 0x87 }, /* Ć ć */
        { 0xC4, 0x98, 0xC4, 0x99 }, /* Ę ę */
        { 0xC5, 0x81, 0xC5, 0x82 }, /* Ł ł */
        { 0xC5, 0x83, 0xC5, 0x84 }, /* Ń ń */
        { 0xC3, 0x93, 0xC3, 0xB3 }, /* Ó ó */
        { 0xC5, 0x9A, 0xC5, 0x9B }, /* Ś ś */
        { 0xC5, 0xB9, 0xC5, 0xBA }, /* Ź ź */
        { 0xC5, 0xBB, 0xC5, 0xBC }, /* Ż ż */
    };
    size_t inlen = strlen(in);
    size_t ii = 0, oi = 0;

    while (ii < inlen && oi + 1 < outsz) {
        unsigned char c0 = (unsigned char) in[ii];

        if (c0 < 0x80) {
            out[oi++] = (char) tolower(c0);
            ii++;
        } else if ((c0 & 0xE0) == 0xC0 && ii + 1 < inlen && oi + 2 < outsz) {
            unsigned char c1 = (unsigned char) in[ii + 1];
            size_t t;

            for (t = 0; t < sizeof(tbl) / sizeof(tbl[0]); t++) {
                if (tbl[t].u0 == c0 && tbl[t].u1 == c1) {
                    c0 = tbl[t].l0;
                    c1 = tbl[t].l1;
                    break;
                }
            }
            out[oi++] = (char) c0;
            out[oi++] = (char) c1;
            ii += 2;
        } else {
            out[oi++] = (char) c0;
            ii++;
        }
    }
    out[oi] = '\0';
}

/* ------------------------------------------------------------------ */
/* Kandydaci (bez ui_*)                                                */
/* ------------------------------------------------------------------ */

static const char *
EntryName(int i)
{
    return g_pool + g_entries[i].name;
}

static const char *
EntryCmd(int i)
{
    return g_pool + g_entries[i].cmd;
}

/* Dopisuje s do puli (g_pool albo g_fpool); zwraca offset albo -1 przy OOM. */
static int
PoolAdd(char **pool, size_t *len, size_t *cap, const char *s)
{
    size_t n = strlen(s) + 1;

    if (*len + n > *cap) {
        size_t c = *cap ? *cap * 2 : 16384;
        char *tmp;

        while (c < *len + n)
            c *= 2;
        tmp = realloc(*pool, c);
        if (!tmp)
            return -1;
        *pool = tmp;
        *cap = c;
    }
    memcpy(*pool + *len, s, n);
    *len += n;
    return (int)(*len - n);
}

/* cmd == NULL: komenda = nazwa (wpis z $PATH, bez drugiej kopii). */
static int
AddEntry(const char *name, const char *cmd, int conf)
{
    int noff, coff;

    if (g_count == g_cap) {
        int cap = g_cap ? g_cap * 2 : 1024;
        Entry *tmp = realloc(g_entries, (size_t)cap * sizeof(Entry));

        if (!tmp)
            return -1;
        g_entries = tmp;
        g_cap = cap;
    }
    noff = PoolAdd(&g_pool, &g_pool_len, &g_pool_cap, name);
    if (noff < 0)
        return -1;
    coff = cmd ? PoolAdd(&g_pool, &g_pool_len, &g_pool_cap, cmd) : noff;
    if (coff < 0)
        return -1;
    g_entries[g_count].name = noff;
    g_entries[g_count].cmd = coff;
    g_entries[g_count].conf = (unsigned char)conf;
    g_count++;
    return 0;
}

static char *
TrimInPlace(char *s)
{
    char *end;

    while (*s == ' ' || *s == '\t')
        s++;
    if (*s == '\0')
        return s;
    end = s + strlen(s) - 1;
    while (end > s && (*end == ' ' || *end == '\t' || *end == '\n' || *end == '\r'))
        end--;
    end[1] = '\0';
    return s;
}

/* ~/.7a/center.conf - brak pliku to nie blad (sam $PATH wystarczy). */
static void
LoadConf(void)
{
    const char *home = getenv("HOME");
    char path[1024], line[512];
    FILE *fp;

    snprintf(path, sizeof(path), "%s/.7a/center.conf", home ? home : ".");
    fp = fopen(path, "r");
    if (!fp)
        return;
    while (fgets(line, sizeof(line), fp)) {
        char *t = TrimInPlace(line);
        char *sep1, *sep2, *name, *cmd;

        if (t[0] == '\0' || t[0] == '#')
            continue;
        sep1 = strchr(t, '|');
        if (!sep1)
            continue;
        *sep1 = '\0';
        sep2 = strchr(sep1 + 1, '|');
        if (sep2)
            *sep2 = '\0';
        name = TrimInPlace(t);
        cmd = TrimInPlace(sep1 + 1);
        if (name[0] && cmd[0] && AddEntry(name, cmd, 1) < 0)
            break;
    }
    fclose(fp);
    g_conf_count = g_count;
}

static int
CmpName(const void *a, const void *b)
{
    const Entry *ea = a, *eb = b;
    int c = strcmp(g_pool + ea->name, g_pool + eb->name);

    /* przy rownych nazwach wczesniejszy wpis (wczesniejszy katalog w
     * $PATH) pierwszy - qsort nie jest stabilny, a dedup zostawia
     * pierwszy z grupy */
    return c ? c : (ea->name < eb->name ? -1 : ea->name > eb->name);
}

static void
ScanDir(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *de;
    char path[1024];
    struct stat st;

    if (!d)
        return;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.' || strlen(de->d_name) >= NAME_LEN)
            continue;
        if (snprintf(path, sizeof(path), "%s/%s", dir, de->d_name) >= (int)sizeof(path))
            continue;
        if (stat(path, &st) == -1 || !S_ISREG(st.st_mode) || !(st.st_mode & 0111))
            continue;
        if (AddEntry(de->d_name, NULL, 0) < 0)
            break;
    }
    closedir(d);
}

/* Pliki wykonywalne z $PATH za wpisami z center.conf, posortowane, bez
 * powtorzen nazw. Puste skladniki $PATH ("." w sh) pomijane. */
static void
ScanPath(void)
{
    const char *env = getenv("PATH");
    char buf[4096], *dir, *save = NULL;
    int i, out;

    snprintf(buf, sizeof(buf), "%s", env ? env : "/bin:/usr/bin");
    for (dir = strtok_r(buf, ":", &save); dir; dir = strtok_r(NULL, ":", &save))
        ScanDir(dir);

    qsort(g_entries + g_conf_count, (size_t)(g_count - g_conf_count),
          sizeof(Entry), CmpName);
    out = g_conf_count;
    for (i = g_conf_count; i < g_count; i++) {
        if (out > g_conf_count && strcmp(EntryName(i), EntryName(out - 1)) == 0)
            continue;
        g_entries[out++] = g_entries[i];
    }
    g_count = out;
}

/* Poczatek ostatniego wyrazu zaczynajacego sie od '/' albo '~' (sciezka),
 * -1 gdy w polu nie ma sciezki. */
static int
PathStart(const char *s)
{
    int i, start = -1;

    for (i = 0; s[i]; i++)
        if ((i == 0 || s[i - 1] == ' ') && (s[i] == '/' || s[i] == '~'))
            start = i;
    return start;
}

/* Rozbija ostatnia sciezke w g_query: do dir katalog do ostatniego '/'
 * wlacznie ("~/" rozwiniete do $HOME), *word_end = koniec sciezki.
 * Zwraca indeks czlonu po ostatnim '/', -1 = nie tryb sciezki (brak
 * sciezki, brak '/', "~user", za dluga). */
static int
PathSplit(char *dir, size_t dirsz, int *word_end)
{
    int start = PathStart(g_query), i, slash = -1, n;
    const char *home;

    if (start < 0)
        return -1;
    for (i = start; g_query[i] && g_query[i] != ' '; i++)
        if (g_query[i] == '/')
            slash = i;
    *word_end = i;
    if (slash < 0)
        return -1;
    if (g_query[start] == '~') {
        if (g_query[start + 1] != '/')
            return -1;
        home = getenv("HOME");
        n = snprintf(dir, dirsz, "%s%.*s", home ? home : "",
                     slash - start, g_query + start + 1);
    } else {
        n = snprintf(dir, dirsz, "%.*s", slash - start + 1, g_query + start);
    }
    return n < (int)dirsz ? slash + 1 : -1;
}

/* Katalogi przed plikami, w grupie alfabetycznie bez wielkosci liter. */
static int
CmpFile(const void *a, const void *b)
{
    const char *na = g_fpool + *(const int *)a;
    const char *nb = g_fpool + *(const int *)b;
    int da = na[strlen(na) - 1] == '/', db = nb[strlen(nb) - 1] == '/';

    return da != db ? db - da : strcasecmp(na, nb);
}

static int
GrowFiles(void)
{
    int cap = g_fcap ? g_fcap * 2 : 256;
    int *n = realloc(g_fname, (size_t)cap * sizeof(int));

    if (!n)
        return -1;
    g_fname = n;
    n = realloc(g_fmatches, (size_t)cap * sizeof(int));
    if (!n)
        return -1;
    g_fmatches = n;
    g_fcap = cap;
    return 0;
}

/* Czyta katalog dir (z '/' na koncu) do g_fname; stat() za dowiazaniami,
 * wiec dowiazanie do katalogu tez dostaje '/'. Blad = pusta lista. */
static void
ListDir(const char *dir)
{
    DIR *d;
    struct dirent *de;
    struct stat st;
    char path[PATH_LEN], name[NAME_LEN + 1];
    int off, isdir;

    snprintf(g_fdir, sizeof(g_fdir), "%s", dir);
    g_fcount = 0;
    g_fpool_len = 0;
    d = opendir(dir);
    if (!d)
        return;
    while ((de = readdir(d)) != NULL && g_fcount < MAX_FILES) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0
            || strlen(de->d_name) >= NAME_LEN)
            continue;
        if (snprintf(path, sizeof(path), "%s%s", dir, de->d_name) >= (int)sizeof(path))
            continue;
        isdir = stat(path, &st) == 0 && S_ISDIR(st.st_mode);
        snprintf(name, sizeof(name), "%s%s", de->d_name, isdir ? "/" : "");
        if (g_fcount == g_fcap && GrowFiles() < 0)
            break;
        off = PoolAdd(&g_fpool, &g_fpool_len, &g_fpool_cap, name);
        if (off < 0)
            break;
        g_fname[g_fcount++] = off;
    }
    closedir(d);
    qsort(g_fname, (size_t)g_fcount, sizeof(int), CmpFile);
}

/* Wpisy zaczynajace sie od czlonu po ostatnim '/' (bez wielkosci
 * liter); ukryte tylko, gdy czlon zaczyna sie od '.'. */
static void
FilterFiles(void)
{
    char raw[QUERY_LEN], q[QUERY_LEN], s[NAME_LEN * 2];
    size_t qlen;
    int i;

    snprintf(raw, sizeof(raw), "%.*s", g_word_end - g_name_start, g_query + g_name_start);
    Utf8LowerFold(raw, q, sizeof(q));
    qlen = strlen(q);
    g_nmatch = 0;
    for (i = 0; i < g_fcount; i++) {
        const char *name = g_fpool + g_fname[i];

        if (name[0] == '.' && q[0] != '.')
            continue;
        Utf8LowerFold(name, s, sizeof(s));
        if (strncmp(s, q, qlen) == 0)
            g_fmatches[g_nmatch++] = i;
    }
}

/* Rangi: 0 = center.conf (nazwa albo komenda), 1 = $PATH od poczatku
 * nazwy, 2 = $PATH w srodku nazwy. Lista = rangi po kolei, w kazdej
 * kolejnosc g_entries. */
static void
FilterProgs(void)
{
    char raw[QUERY_LEN], q[QUERY_LEN], s[NAME_LEN * 2];
    int i, r;

    snprintf(raw, sizeof(raw), "%s", g_query);
    Utf8LowerFold(TrimInPlace(raw), q, sizeof(q));
    for (i = 0; i < g_count; i++) {
        const char *hit;

        g_rank[i] = 0xff;
        Utf8LowerFold(EntryName(i), s, sizeof(s));
        hit = strstr(s, q);
        if (g_entries[i].conf) {
            if (!hit) {
                Utf8LowerFold(EntryCmd(i), s, sizeof(s));
                hit = strstr(s, q);
            }
            if (hit)
                g_rank[i] = 0;
        } else if (hit) {
            g_rank[i] = hit == s ? 1 : 2;
        }
    }
    g_nmatch = 0;
    for (r = 0; r <= 2; r++)
        for (i = 0; i < g_count; i++)
            if (g_rank[i] == r)
                g_matches[g_nmatch++] = i;
}

/* Sciezka z '/' w polu = zawartosc katalogu, inaczej programy. Po
 * wyjsciu z trybu sciezki g_fdir czyszczony - powrot czyta katalog
 * od nowa. */
static void
Filter(void)
{
    char dir[PATH_LEN];

    snprintf(g_filtered, sizeof(g_filtered), "%s", g_query);
    g_name_start = PathSplit(dir, sizeof(dir), &g_word_end);
    g_pathmode = g_name_start >= 0;
    if (g_pathmode) {
        if (strcmp(dir, g_fdir) != 0)
            ListDir(dir);
        FilterFiles();
    } else {
        g_fdir[0] = '\0';
        FilterProgs();
    }
    g_sel = g_nmatch ? 0 : -1;
    g_picked = 0;
    g_scroll = 0;
}

/* Wstawia zaznaczony wpis katalogu w miejsce czlonu po ostatnim '/';
 * tekst za sciezka zostaje, kursor za wstawiona nazwa. */
static void
CompleteFile(void)
{
    char out[QUERY_LEN];
    const char *name;
    int n;

    if (strcmp(g_query, g_filtered) != 0)
        Filter();   /* indeksy w g_query musza pasowac do pola */
    if (!g_pathmode || g_sel < 0 || g_sel >= g_nmatch)
        return;
    name = g_fpool + g_fname[g_fmatches[g_sel]];
    n = snprintf(out, sizeof(out), "%.*s%s", g_name_start, g_query, name);
    if (n < 0 || (size_t)n + strlen(g_query + g_word_end) >= sizeof(out))
        return;
    snprintf(out + n, sizeof(out) - (size_t)n, "%s", g_query + g_word_end);
    memcpy(g_query, out, sizeof(g_query));
    g_cursor = n;
}

/* Cala komenda = sciezka ('/' albo "~/") do istniejacego wpisu, ktory nie
 * jest wykonywalnym plikiem zwyklym -> g_opener (zasob 7aRun.opener) z nia
 * jako jedynym argumentem, bez powloki (spacje w nazwie bez cytowania).
 * Zwraca 1, gdy otwarto; 0 = zwykle uruchomienie. */
static int
OpenFile(const char *cmd)
{
    const char *home = getenv("HOME");
    const char *argv0;
    char path[PATH_LEN];
    struct stat st;
    int len = (int)strlen(cmd), n;
    pid_t pid;

    if (!home)
        home = "";
    while (len > 0 && (cmd[len - 1] == ' ' || cmd[len - 1] == '\t'))
        len--;
    if (cmd[0] == '~' && cmd[1] == '/')
        n = snprintf(path, sizeof(path), "%s%.*s", home, len - 1, cmd + 1);
    else if (cmd[0] == '/')
        n = snprintf(path, sizeof(path), "%.*s", len, cmd);
    else
        return 0;
    if (n < 0 || n >= (int)sizeof(path) || stat(path, &st) != 0)
        return 0;
    if (S_ISREG(st.st_mode) && access(path, X_OK) == 0)
        return 0;
    if (g_opener[0] == '\0')
        return 0;
    argv0 = strrchr(g_opener, '/');
    argv0 = argv0 ? argv0 + 1 : g_opener;
    pid = fork();
    if (pid == -1) {
        perror("7arun: fork");
        return 1;
    }
    if (pid == 0) {
        setsid();
        execl(g_opener, argv0, path, (char *)NULL);
        perror(g_opener);
        _exit(127);
    }
    g_quit = 1;
    return 1;
}

/* fork + setsid (zamkniecie terminala/sesji 7arun nie zabija programu,
 * jak w 7acenter.c) + sh -c. Sukces = apka konczy dzialanie. */
static void
Run(const char *cmd)
{
    pid_t pid;

    while (*cmd == ' ' || *cmd == '\t')
        cmd++;
    if (*cmd == '\0' || OpenFile(cmd))
        return;
    pid = fork();
    if (pid == -1) {
        perror("7arun: fork");
        return;
    }
    if (pid == 0) {
        setsid();
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    g_quit = 1;
}

static void
RunSelected(void)
{
    if (g_sel >= 0 && g_sel < g_nmatch)
        Run(EntryCmd(g_matches[g_sel]));
    else
        Run(g_query);
}

static void
ClampScroll(void)
{
    int max = g_nmatch - VISIBLE_ROWS;

    if (max < 0) max = 0;
    if (g_scroll > max) g_scroll = max;
    if (g_scroll < 0) g_scroll = 0;
}

static void
MoveSel(int delta)
{
    if (g_nmatch == 0)
        return;
    g_picked = 1;
    g_sel += delta;
    if (g_sel < 0) g_sel = 0;
    if (g_sel >= g_nmatch) g_sel = g_nmatch - 1;
    if (g_sel < g_scroll) g_scroll = g_sel;
    if (g_sel >= g_scroll + VISIBLE_ROWS) g_scroll = g_sel - VISIBLE_ROWS + 1;
}

/* ------------------------------------------------------------------ */
/* Ikony                                                               */
/* ------------------------------------------------------------------ */

/* Sciezka ikony: "/..." bez zmian, "~/..." od $HOME, reszta wzgledem base.
 * 0 = za dluga. */
static int
IconPath(const char *base, const char *file, char *out, size_t outsz)
{
    const char *home = getenv("HOME");
    int n;

    if (file[0] == '/')
        n = snprintf(out, outsz, "%s", file);
    else if (file[0] == '~' && file[1] == '/')
        n = snprintf(out, outsz, "%s%s", home ? home : "", file + 1);
    else
        n = snprintf(out, outsz, "%s/%s", base, file);
    return n > 0 && (size_t)n < outsz;
}

/* ~/.7a/run.icons: "klucze|ikona.svg", klucze rozdzielone spacjami.
 * Sciezka wzgledna = wzgledem zasobu 7aRun.iconPath. Brak pliku to nie
 * blad (zostaje wbudowana ikona). */
static void
LoadIcons(const char *base)
{
    const char *home = getenv("HOME");
    char path[PATH_LEN], line[ICON_KEYS + PATH_LEN];
    FILE *fp;

    snprintf(path, sizeof(path), "%s/.7a/run.icons", home ? home : ".");
    fp = fopen(path, "r");
    if (!fp)
        return;
    while (g_nicons < MAX_ICONS && fgets(line, sizeof(line), fp)) {
        IconMap *m = &g_icons[g_nicons];
        char *t = TrimInPlace(line), *sep, *keys, *file, *tok;
        size_t len = 1;
        int n;

        if (t[0] == '\0' || t[0] == '#' || !(sep = strchr(t, '|')))
            continue;
        *sep = '\0';
        keys = TrimInPlace(t);
        file = TrimInPlace(sep + 1);
        if (!keys[0] || !file[0])
            continue;
        /* klucze jako " a b c " (male litery) - wyszukiwanie przez strstr */
        m->keys[0] = ' ';
        for (tok = strtok(keys, " \t"); tok; tok = strtok(NULL, " \t")) {
            n = snprintf(m->keys + len, sizeof(m->keys) - len, "%s ", tok);
            if (n < 0 || (size_t)n >= sizeof(m->keys) - len)
                break;
            for (; *tok; tok++, len++)
                m->keys[len] = (char)tolower((unsigned char)*tok);
            len++;
        }
        m->keys[len] = '\0';
        if (len > 1 && IconPath(base, file, m->path, sizeof(m->path)))
            g_nicons++;
    }
    fclose(fp);
}

/* indeks wpisu z kluczem key, -1 = brak */
static int
FindIcon(const char *key)
{
    char k[ICON_KEYS];
    int i;

    if (snprintf(k, sizeof(k), " %s ", key) >= (int)sizeof(k))
        return -1;
    for (i = 0; i < g_nicons; i++)
        if (strstr(g_icons[i].keys, k))
            return i;
    return -1;
}

/* Cel ikony: pusty = "", w trybie sciezki zaznaczony wpis listy, inaczej
 * ostatni wyraz pola: jedyny wyraz bez '/' = program (" "), reszta =
 * sciezka ("~/" od $HOME, wzgledna od katalogu biezacego, jak w sh -c). */
static void
IconTarget(char *out, size_t outsz)
{
    const char *home = getenv("HOME");
    int start, end, first, n;

    for (first = 0; g_query[first] == ' ' || g_query[first] == '\t'; first++)
        ;
    for (end = (int)strlen(g_query); end > first &&
         (g_query[end - 1] == ' ' || g_query[end - 1] == '\t'); end--)
        ;
    if (end == first) {
        out[0] = '\0';
        return;
    }
    for (start = end; start > first && g_query[start - 1] != ' ' &&
         g_query[start - 1] != '\t'; start--)
        ;
    if (g_pathmode && g_sel >= 0 && g_sel < g_nmatch)
        n = snprintf(out, outsz, "%s%s", g_fdir, g_fpool + g_fname[g_fmatches[g_sel]]);
    else if (start == first && !memchr(g_query + start, '/', (size_t)(end - start)))
        n = -1;
    else if (g_query[start] == '~' && g_query[start + 1] == '/')
        n = snprintf(out, outsz, "%s%.*s", home ? home : "",
                     end - start - 1, g_query + start + 1);
    else
        n = snprintf(out, outsz, "%.*s", end - start, g_query + start);
    if (n < 0 || (size_t)n >= outsz)
        snprintf(out, outsz, " ");
}

/* Klucz z run.icons dla celu: @empty, @exec (program), @link, @dir,
 * rozszerzenie (male litery), w ostatecznosci @file. */
static int
IconFor(const char *target)
{
    struct stat st;
    char path[PATH_LEN], ext[ICON_KEYS];
    const char *base, *dot;
    int len, i, j;

    if (target[0] == '\0')
        return FindIcon("@empty");
    if (strcmp(target, " ") == 0)
        return FindIcon("@exec");
    len = (int)strlen(target);
    while (len > 1 && target[len - 1] == '/')
        len--;
    snprintf(path, sizeof(path), "%.*s", len, target);
    if (lstat(path, &st) == 0 && S_ISLNK(st.st_mode) && (i = FindIcon("@link")) >= 0)
        return i;
    if (stat(path, &st) == 0) {
        if (S_ISDIR(st.st_mode))
            return FindIcon("@dir");
        if (S_ISREG(st.st_mode) && access(path, X_OK) == 0)
            return FindIcon("@exec");
    }
    base = strrchr(path, '/');
    base = base ? base + 1 : path;
    dot = strrchr(base, '.');
    if (dot && dot != base && dot[1]) {
        for (j = 0; dot[j + 1] && j < (int)sizeof(ext) - 1; j++)
            ext[j] = (char)tolower((unsigned char)dot[j + 1]);
        ext[j] = '\0';
        if ((i = FindIcon(ext)) >= 0)
            return i;
    }
    return FindIcon("@file");
}

/* Biezaca ikona; stat tylko, gdy cel sie zmienil. Ladowanie .svg leniwie
 * przy pierwszym uzyciu. -1 = wbudowana. */
static int
CurrentIcon(UiCtx *ctx)
{
    static char last[PATH_LEN] = "\001";
    static int icon = -1;
    char target[PATH_LEN];
    IconMap *m;

    IconTarget(target, sizeof(target));
    if (strcmp(target, last) != 0) {
        snprintf(last, sizeof(last), "%s", target);
        icon = IconFor(target);
    }
    if (icon < 0)
        return -1;
    m = &g_icons[icon];
    if (m->state == 0) {
        m->state = vicon_load(g_dpy, m->path, ui_theme_box_info_bg(ctx), &m->v) ? 1 : -1;
        if (m->state < 0)
            fprintf(stderr, "7arun: cannot load icon %s (.svg only)\n", m->path);
    }
    return m->state > 0 ? icon : -1;
}

/* Domyslna ikona dla klucza, ktorego nie ma w run.icons (np. katalogi =
 * _dir.svg, pliki = _file.svg, puste pole = 7aRun.boxIcon; brak pliku =
 * wbudowana ikona). Wolac po LoadIcons. */
static void
AddDefaultIcon(const char *base, const char *key, const char *file)
{
    IconMap *m;

    if (g_nicons >= MAX_ICONS || FindIcon(key) >= 0)
        return;
    m = &g_icons[g_nicons];
    if (!IconPath(base, file, m->path, sizeof(m->path)))
        return;
    snprintf(m->keys, sizeof(m->keys), " %s ", key);
    g_nicons++;
}

/* ------------------------------------------------------------------ */
/* Rysowanie                                                           */
/* ------------------------------------------------------------------ */

static int
BoxHeightForRows(int n)
{
    return n * ROW_H + (n - 1) * ROW_GAP + 2 + 2 * BOX_PAD_V;
}

/* Header nad polem: przezroczysty prostokat (sam obrys) na szerokosc pola,
 * w srodku pionowa kreska nad kazdym '/' sciezki. Pole nie przewija
 * tekstu (stale TEXT_PAD od lewej), wiec x '/' = szerokosc tekstu przed
 * nim; kreski na obrysie i poza nim pomijane. */
static int
SlashX(UiCtx *ctx, UiRect hdr, int i)
{
    static int slash_w = 0;
    char prefix[QUERY_LEN];

    if (slash_w == 0)
        slash_w = ui_text_width(ctx, "/");
    memcpy(prefix, g_query, (size_t)i);
    prefix[i] = '\0';
    /* hdr.x - 1 = lewa krawedz pola (header jest o 1 px wezszy) */
    return hdr.x - 1 + TEXT_PAD + ui_text_width(ctx, prefix) + slash_w / 2;
}

/* Klik w segment headera ucina sciezke do katalogu konczacego sie na
 * '/' na prawo od kliku (segment nad nazwa = ten katalog); segment za
 * ostatnim '/' (wpisywany czlon) nic nie robi. */
static void
HeaderClick(UiCtx *ctx, UiRect hdr)
{
    int i, mx, start = PathStart(g_query);

    if (start < 0 || !ui_hit_test(ctx, hdr))
        return;
    ui_mouse_state(ctx, &mx, NULL, NULL);
    for (i = start; g_query[i] && g_query[i] != ' '; i++) {
        if (g_query[i] == '/' && SlashX(ctx, hdr, i) >= mx) {
            g_query[i + 1] = '\0';
            g_cursor = i + 1;
            return;
        }
    }
}

static void
DrawPathHeader(UiCtx *ctx, UiRect hdr)
{
    int i, x, start = PathStart(g_query);

    ui_draw_border(ctx, hdr, 1, ui_theme_line_fg(ctx));
    if (start < 0)
        return;
    for (i = start; g_query[i] && g_query[i] != ' '; i++) {
        if (g_query[i] != '/')
            continue;
        x = SlashX(ctx, hdr, i);
        if (x >= hdr.x + hdr.w - 1)
            break;
        if (x <= hdr.x)
            continue;
        ui_fill_rect(ctx, (UiRect) { x, hdr.y, 1, hdr.h }, ui_theme_line_fg(ctx));
    }
}

/* Header sciezki + pole na cala szerokosc; Filter() od razu po
 * ui_textbox, wiec lista ponizej w tej samej klatce juz pasuje do pola. */
static int
DrawQueryBox(UiCtx *ctx, const UiBoxStyle *style, int win_w, int y)
{
    UiBox *box;
    UiRect hdr, row, hdr_r;

    box = ui_box_begin(ctx, "query", 0, y, win_w, style);
    hdr = ui_box_next_rect(box, HDR_H);
    row = ui_box_next_rect(box, INPUT_H);
    /* 1 px wezszy z kazdej strony niz pole; + ROW_GAP i 1 px nizej: dolny
     * obrys headera nachodzi na gorny obrys pola */
    hdr_r = (UiRect) { row.x + 1, hdr.y + 1, row.w - 2, hdr.h + ROW_GAP };

    HeaderClick(ctx, hdr_r);
    ui_set_focus(ctx, g_query); /* pole ma fokus zawsze, nawet po kliku obok */
    ui_textbox(ctx, row, g_query, sizeof(g_query), &g_cursor);
    if (strcmp(g_query, g_filtered) != 0)
        Filter();
    DrawPathHeader(ctx, hdr_r);

    ui_box_end(box);
    return y + style->margin_t + ui_box_height(ctx, "query") + style->margin_b;
}

/* Licznik trafien na samym dole okna, bez boxa, do prawej krawedzi
 * zawartosci listy. */
static void
DrawCount(UiCtx *ctx, const UiBoxStyle *style, int win_w, int y)
{
    char count[32];
    int w, right = win_w - style->margin_r - style->padding_r;

    snprintf(count, sizeof(count), "%d/%d", g_nmatch, g_pathmode ? g_fcount : g_count);
    w = ui_text_width(ctx, count);
    ui_label(ctx, (UiRect) { right - w, y, w, ROW_H }, count);
}

static int
DrawListBox(UiCtx *ctx, const UiBoxStyle *style, int win_w, int y)
{
    UiBox *box;
    int i, mx, my;

    ClampScroll();
    /* klik = uruchomienie (w trybie sciezki uzupelnienie pola);
     * geometria z poprzedniej klatki (stala) */
    for (i = 0; i < VISIBLE_ROWS && g_scroll + i < g_nmatch; i++) {
        UiRect r = { g_list_r.x, g_list_r.y + i * (ROW_H + ROW_GAP), g_list_r.w, ROW_H };

        if (ui_hit_test(ctx, r)) {
            g_sel = g_scroll + i;
            if (g_pathmode)
                CompleteFile();
            else
                RunSelected();
            break;
        }
    }
    if (strcmp(g_query, g_filtered) != 0)
        Filter();   /* uzupelnienie z kliku widoczne w tej samej klatce */

    ui_mouse_state(ctx, &mx, &my, NULL);
    box = ui_box_begin(ctx, "list", 0, y, win_w, style);
    for (i = 0; i < VISIBLE_ROWS; i++) {
        UiRect row = ui_box_next_rect(box, ROW_H);
        int idx = g_scroll + i, e;

        if (i == 0)
            g_list_r = (UiRect) { row.x, row.y, row.w,
                                  VISIBLE_ROWS * ROW_H + (VISIBLE_ROWS - 1) * ROW_GAP };
        if (idx >= g_nmatch)
            continue;
        if (idx == g_sel)
            ui_fill_round_rect(ctx, row, ui_theme_accent(ctx));
        else if (mx >= row.x && mx < row.x + row.w && my >= row.y && my < row.y + row.h)
            ui_draw_round_border(ctx, row, 1, ui_theme_accent(ctx));
        row.x += 4;
        row.w -= 8;
        if (g_pathmode) {
            ui_label_ellipsis(ctx, row, g_fpool + g_fname[g_fmatches[idx]]);
            continue;
        }
        e = g_matches[idx];
        if (g_entries[e].conf) {
            UiRect l, r;

            ui_rect_split3(row, row.w / 2, 0, COL_GAP, &l, &r, NULL);
            ui_label_ellipsis(ctx, l, EntryName(e));
            ui_label_ellipsis(ctx, r, EntryCmd(e));
        } else {
            ui_label_ellipsis(ctx, row, EntryName(e));
        }
    }
    ui_box_end(box);
    return y + style->margin_t + ui_box_height(ctx, "list") + style->margin_b;
}

/* Prawa kolumna obok listy: box info z ikona celu pola (run.icons),
 * gorna krawedz rowno z lista. */
static void
DrawIconBox(UiCtx *ctx, const UiBoxStyle *style, int x, int w, int y)
{
    UiBox *box = ui_box_begin(ctx, "icon", x, y, w, style);
    UiRect r = ui_box_next_rect(box, ICON_SIZE);
    UiRect icon = { r.x + (r.w - ICON_SIZE) / 2, r.y, ICON_SIZE, ICON_SIZE };
    int i = CurrentIcon(ctx);

    if (i >= 0)
        vicon_draw(ctx, &g_icons[i].v, icon);
    else
        ui_draw_bitmap(ctx, icon.x + (ICON_SIZE - terminal_48_width) / 2,
                       icon.y + (ICON_SIZE - terminal_48_height) / 2,
                       terminal_48_width, terminal_48_height,
                       terminal_48_bits, ui_theme_icon_fg(ctx));
    ui_box_end(box);
}

static void
draw(UiCtx *ctx, int win_w)
{
    static UiBoxStyle style;
    static UiBoxStyle top_style;
    static UiBoxStyle info_style;
    static int style_ready = 0, info_w;
    int y;

    if (!style_ready) {
        style = (UiBoxStyle){0};
        style.margin_l     = ui_window_margin(ctx);
        style.margin_r     = ui_window_margin(ctx);
        style.margin_t     = V_MARGIN;
        style.margin_b     = V_MARGIN;
        style.padding_l    = ui_box_padding(ctx);
        style.padding_r    = ui_box_padding(ctx);
        style.padding_t    = BOX_PAD_V;
        style.padding_b    = BOX_PAD_V;
        style.gap          = ROW_GAP;
        style.bg_color     = *ui_theme_box_bg(ctx);
        style.border_w     = 1;
        style.border_color = *ui_theme_line_fg(ctx);
        top_style = style;
        top_style.transparent = 1;
        top_style.border_w = 0;     /* pole bez obrysu boxa wokol */
        info_style = style;
        info_style.margin_l = COL_GAP - COL_GAP / 2;
        info_style.bg_color = *ui_theme_box_info_bg(ctx);
        info_style.padding_l = info_style.padding_r = ICON_PAD;
        info_style.padding_t = info_style.padding_b = ICON_PAD;
        style.margin_r = COL_GAP / 2;
        info_w = info_style.margin_l + 2 + info_style.padding_l + ICON_SIZE
               + info_style.padding_r + info_style.margin_r;
        style_ready = 1;
    }
    y = DrawQueryBox(ctx, &top_style, win_w, 0);
    DrawIconBox(ctx, &info_style, win_w - info_w, info_w, y);
    y = DrawListBox(ctx, &style, win_w - info_w, y);
    DrawCount(ctx, &style, win_w - info_w, y);
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

/* Klawisze listy/apki - zwraca 1, jesli obsluzony (nie idzie do pola). */
static int
HandleKey(XKeyEvent *kev)
{
    int ctrl = (kev->state & ControlMask) != 0;
    int shift = (kev->state & ShiftMask) != 0;
    KeySym ks = XLookupKeysym(kev, 0);

    switch (ks) {
    case XK_Escape:
        g_quit = 1;
        return 1;
    case XK_Return: case XK_KP_Enter:
        /* w trybie sciezki zaznaczony wpis najpierw dopisany do pola, ale
         * tylko wybrany strzalkami albo pasujacy do wpisanego czlonu -
         * samo "katalog/" otwiera katalog, nie pierwszy wpis listy */
        if (g_pathmode && !ctrl && !shift && (g_picked || g_word_end > g_name_start))
            CompleteFile();
        if (ctrl || shift || g_pathmode)
            Run(g_query);
        else
            RunSelected();
        return 1;
    case XK_Tab:
        if (g_pathmode)
            CompleteFile();
        else if (g_sel >= 0 && g_sel < g_nmatch) {
            snprintf(g_query, sizeof(g_query), "%s", EntryName(g_matches[g_sel]));
            g_cursor = (int)strlen(g_query);
        }
        return 1;
    case XK_Down: MoveSel(1); return 1;
    case XK_Up:   MoveSel(-1); return 1;
    case XK_Next: MoveSel(VISIBLE_ROWS); return 1;
    case XK_Prior: MoveSel(-VISIBLE_ROWS); return 1;
    }
    if (!ctrl)
        return 0;
    switch (ks) {
    case XK_n: case XK_j: MoveSel(1); return 1;
    case XK_p: case XK_k: MoveSel(-1); return 1;
    case XK_u:
        g_query[0] = '\0';
        g_cursor = 0;
        return 1;
    }
    return 0;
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
    int win_h = 4 * V_MARGIN + BoxHeightForRows(1) + 2 * INPUT_PAD_V + HDR_H + ROW_GAP
                + BoxHeightForRows(VISIBLE_ROWS) + ROW_H + V_MARGIN;
    int win_x, win_y;
    int geom_x = 0, geom_y = 0, geom_mask = 0;
    unsigned int geom_w = 0, geom_h = 0;
    int screen, redraw, i;
    char app_name[64] = "7aRun";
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
            fprintf(stderr, "Uzycie: 7arun [-geometry GEOM] [-name NAME] [-title TEXT]\n");
            return 1;
        }
    }

#ifdef __OpenBSD__
    /* rpath - center.conf i katalogi $PATH; proc exec - uruchomienie
     * wybranego programu. Bez unveil - wybrany program dziedziczylby
     * ograniczenia (jak w 7acenter.c). */
    if (pledge("stdio rpath proc exec unix prot_exec", NULL) == -1) {
        perror("pledge");
        return 1;
    }
#endif

    LoadConf();
    ScanPath();
    g_rank = malloc(g_count > 0 ? (size_t)g_count : 1);
    g_matches = malloc((g_count > 0 ? (size_t)g_count : 1) * sizeof(int));
    if (!g_rank || !g_matches) {
        fprintf(stderr, "7arun: brak pamieci\n");
        return 1;
    }
    Filter();

    dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "7arun: brak polaczenia z X11 (sprawdz $DISPLAY)\n");
        return 1;
    }
    screen = DefaultScreen(dpy);
    root = RootWindow(dpy, screen);
    g_dpy = dpy;
    {
        const char *home = getenv("HOME");
        char raw[ICON_PATH], base[ICON_PATH];

        ui_resource_string(dpy, "7aRun.iconPath", "7aRun.IconPath",
                           raw, sizeof(raw), "~/.7a/icons");
        if (raw[0] == '~' && raw[1] == '/')
            snprintf(base, sizeof(base), "%s%s", home ? home : "", raw + 1);
        else
            snprintf(base, sizeof(base), "%s", raw);
        LoadIcons(base);
        AddDefaultIcon(base, "@dir", "_dir.svg");
        AddDefaultIcon(base, "@file", "_file.svg");
        ui_resource_string(dpy, "7aRun.boxIcon", "7aRun.BoxIcon",
                           raw, sizeof(raw), "");
        if (raw[0])
            AddDefaultIcon(base, "@empty", raw);
        ui_resource_string(dpy, "7aRun.opener", "7aRun.Opener",
                           raw, sizeof(raw), "~/bin/open.sh");
        if (raw[0] == '~' && raw[1] == '/')
            snprintf(g_opener, sizeof(g_opener), "%s%s", home ? home : "", raw + 1);
        else
            snprintf(g_opener, sizeof(g_opener), "%s", raw);
    }

    /* domyslnie na srodku ekranu w poziomie, w gornej czesci w pionie */
    if (geom_mask & WidthValue) win_w = (int)geom_w;
    win_x = (DisplayWidth(dpy, screen) - win_w) / 2;
    win_y = DisplayHeight(dpy, screen) / 5;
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
        ch->res_class = "7aRun";
        XSetClassHint(dpy, win, ch);
        XFree(ch);
    }
    {
        /* stala wysokosc (VISIBLE_ROWS wierszy), szerokosc dowolna;
         * PPosition, zeby WM uszanowal wyliczone polozenie */
        XSizeHints *sh = XAllocSizeHints();

        sh->flags      = PPosition | PMinSize | PMaxSize;
        sh->x          = win_x;
        sh->y          = win_y;
        sh->min_width  = 200;
        sh->min_height = win_h;
        sh->max_width  = 32000;
        sh->max_height = win_h;
        XSetWMNormalHints(dpy, win, sh);
        XFree(sh);
    }
    wm_del = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, win, &wm_del, 1);

    XMapWindow(dpy, win);

    gc = XCreateGC(dpy, win, 0, NULL);
    ctx = ui_init(dpy, win, gc, "-misc-fixed-medium-r-normal--13-*-*-*-*-*-iso10646-1",
                  win_w, win_h);
    if (!ctx) {
        fprintf(stderr, "7arun: ui_init nie powiodlo sie (brak fontu?)\n");
        XFreeGC(dpy, gc);
        XCloseDisplay(dpy);
        return 1;
    }
    ui_set_window_icon(ctx, terminal_48_width, terminal_48_height, terminal_48_bits);

    /* Dwie klatki przed petla - cache wysokosci boxow, patrz 7aping.c. */
    ui_begin_frame(ctx);
    draw(ctx, win_w);
    ui_end_frame(ctx);
    ui_begin_frame(ctx);
    draw(ctx, win_w);
    ui_end_frame(ctx);

    redraw = 1;
    while (!g_quit) {
        XNextEvent(dpy, &ev);

        if ((ev.type == ButtonPress || ev.type == ButtonRelease) &&
            (ev.xbutton.button == Button4 || ev.xbutton.button == Button5)) {
            /* kolko przed ui_feed_event, wzorem 7askm.c */
            if (ev.type == ButtonPress) {
                g_scroll += ev.xbutton.button == Button4 ? -3 : 3;
                ClampScroll();
                redraw = 1;
            }
        } else if (ev.type == KeyPress && HandleKey(&ev.xkey)) {
            redraw = 1;
        } else {
            ui_feed_event(ctx, &ev);
            switch (ev.type) {
            case Expose:
                if (ev.xexpose.count == 0) redraw = 1;
                break;
            case ButtonPress:
            case ButtonRelease:
            case MotionNotify:
            case KeyPress:
                redraw = 1;
                break;
            case ClientMessage:
                if ((Atom)ev.xclient.data.l[0] == wm_del)
                    g_quit = 1;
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

        if (redraw && !g_quit && !XPending(dpy)) {
            ui_begin_frame(ctx);
            draw(ctx, win_w);
            ui_end_frame(ctx);
            redraw = 0;
        }
    }

    for (i = 0; i < g_nicons; i++)
        if (g_icons[i].state > 0)
            vicon_free(dpy, &g_icons[i].v);
    ui_destroy(ctx);
    XFreeGC(dpy, gc);
    XCloseDisplay(dpy);
    free(g_fmatches);
    free(g_fname);
    free(g_fpool);
    free(g_matches);
    free(g_rank);
    free(g_entries);
    free(g_pool);
    return 0;
}
