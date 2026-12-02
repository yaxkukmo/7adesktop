/*
 * 7afilm.c - minutnik do wywolywania filmu czarno-bialego: trzy kolejne
 * kapiele (Development / Stop bath / Fix) z czasami z receptury
 * zapisanej w 7afilm-tui.
 *
 * Okrojony port terminalowej apki 7afilm-tui.c (osobne repo tui/film) na
 * ui.c/ui.h - zostal tylko minutnik i wybor receptury; tworzenie i
 * edycja receptur, opcje (film/developer/iso/dilution), kalkulatory i
 * domyslne czasy zostaja wylacznie w TUI. Jeden box tresci z paskiem
 * ui_tabs na jego gornej krawedzi:
 *
 *   Timer   - przebieg "workflow" (g_workflow_phase, 0..6 jak w TUI):
 *             jeden przycisk prowadzi Development -> Stop bath -> Fix ->
 *             Reset; czas, pasek postepu ze znacznikami alarmu "Every",
 *             Stop przerywa calosc.
 *   Presets - lista receptur (klik = wczytaj do minutnikow i zaznacz;
 *             kolko myszy i scrollbar ze strzalkami + kropkami po
 *             prawej, wzorem 7arss.c, przewijaja).
 *   Help    - skroty i informacja, ze receptury ustawia sie w TUI.
 *   F1/F2/F11 przelaczaja zakladki (przechwycone w main() przed
 *   ui_feed_event, jak w TUI). Wyjscie tylko przez zamkniecie okna
 *   (zablokowane gdy minutnik dziala, TryQuit).
 *
 * Baza ~/.7a/film.db nalezy do TUI: apka jej nie tworzy, nie migruje i
 * nic do niej nie zapisuje - tylko czyta presety (czasy to INTEGER w
 * sekundach). Schemat zmienia wylacznie 7afilm-tui; brak bazy albo
 * stary, niezmigrowany uklad = pusta lista.
 *
 * Komunikaty ida do wiersza statusu na dole okna (jak w TUI), a blokady
 * "stop timers first" dodatkowo do okna 7amessage (ShowMessage).
 * Alarm: 7aFilm.alarmPlayer/alarmSound (zasoby X) albo XBell.
 */

#define _DEFAULT_SOURCE  /* execvp/fork sa POSIX - patrz ta sama uwaga w utils/7aweather.c */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/select.h>
#include <sys/time.h>
#include <unistd.h>

#include <sqlite3.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include "../ui.h"
#include "icons/camera_roll_48.xbm"

#define ROW_H 20
#define ROW_GAP 6
#define TICK_MS 1000
#define ALARM_PULSE_MS 500
#define MAX_ALARM_TOKENS 16
#define TAB_H 22
#define TAB_INDENT 8
#define BOX_MARGIN 6
#define BOX_PAD_V 4
#define BTN_H (ROW_H + 4)  /* pasek przyciskow nad statusem */
#define TIMER_ROWS 5       /* podpowiedz + preset + 3 kapiele */
#define HELP_ROWS 9        /* wiersze lines[] w DrawHelpTab */
#define PRESET_NAME_LEN 64
#define MIN_VISIBLE_PRESETS 4
#define SCROLLBAR_W ROW_H    /* przyciski strzalek ROW_H x ROW_H, jak w 7arss */
#define SCROLL_DOT_PITCH 14  /* wysokosc komorki jednej kropki na torze scrollbara */
#define SCROLL_DOT_R 4
#define COL_GAP 6            /* odstep lista | scrollbar */
#define MAX_SECS (999 * 3600 + 59 * 60 + 59)
#define MAX_ALARM_SECS 9999

#define TAB_TIMER    0
#define TAB_PRESETS  1
#define TAB_HELP     2
#define TAB_COUNT    3

static Display *g_dpy;
static char g_status[128];
static int g_tab = TAB_TIMER;
static int g_label_w;  /* szerokosc kolumny etykiet, liczona raz (LabelColWidth) */

/* -------------------------------------------------------------------- */
/* Minutniki - jak timer.c w TUI                                         */
/* -------------------------------------------------------------------- */

typedef struct {
    const char *label;
    int has_alarm;
    int set;          /* czas z receptury (s) */
    int alarm_every;  /* "Every" - odstep przypomnien (s), 0 = brak */
    int alarm_for;    /* "For" - dlugosc koncowego alarmu (s) */
    int remaining, total, running;
    long next_tick_ms;
    int alarm_pulses_left;
    long next_alarm_pulse_ms;
} CountdownTimer;

#define TIMER_COUNT 3
static CountdownTimer g_timers[TIMER_COUNT];

/* 0=gotowy(dev) 1=dev 2=gotowy(stop) 3=stop 4=gotowy(fix) 5=fix 6=koniec */
static int g_workflow_phase = 0;

/* czasy wbudowane - dopoki nie wczytano zadnej receptury */
static void
InitTimers(void)
{
    static const char *labels[TIMER_COUNT] = { "Development", "Stop bath", "Fix" };
    static const int has_alarm[TIMER_COUNT] = { 1, 0, 1 };
    static const int secs[TIMER_COUNT] = { 9 * 60 + 30, 60, 5 * 60 };
    int i;

    for (i = 0; i < TIMER_COUNT; i++) {
        CountdownTimer *t = &g_timers[i];

        memset(t, 0, sizeof(*t));
        t->label = labels[i];
        t->has_alarm = has_alarm[i];
        t->set = secs[i];
        t->alarm_for = 10;
    }
}

typedef struct {
    char alarm_player[128];  /* np. "aplay" - pusty = XBell */
    char alarm_sound[256];
} AppData;

static AppData app_data;

static long
now_ms(void)
{
    struct timeval tv;

    gettimeofday(&tv, NULL);
    return (long) tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static int
AnyTimerRunning(void)
{
    int i;

    for (i = 0; i < TIMER_COUNT; i++)
        if (g_timers[i].running)
            return 1;
    return 0;
}

static char *self_path;  /* argv[0], do znalezienia binarki 7amessage */

/* 7amessage obok wlasnej binarki, inaczej z $PATH (jak 7acal -> 7atodo) */
static void
ResolveMessageCommand(char *out, size_t outsz)
{
    char candidate[1200];
    const char *slash = self_path ? strrchr(self_path, '/') : NULL;

    if (slash) {
        snprintf(candidate, sizeof(candidate), "%.*s/7amessage",
                 (int) (slash - self_path), self_path);
        if (access(candidate, X_OK) == 0) {
            snprintf(out, outsz, "%s", candidate);
            return;
        }
    }
    snprintf(out, outsz, "7amessage");
}

/* komunikat w status + okno 7amessage (fork+execlp, fire-and-forget) */
static void
ShowMessage(const char *text)
{
    char cmd[1200];

    snprintf(g_status, sizeof(g_status), "%s", text);
    ResolveMessageCommand(cmd, sizeof(cmd));
    if (fork() == 0) {
        execlp(cmd, cmd, "-name", "7aFilmMessage", "-title", "7afilm", text, (char *) NULL);
        fprintf(stderr, "7afilm: could not run '%s': %s\n", cmd, strerror(errno));
        _exit(127);
    }
}

/* fork+execvp alarmPlayer z alarmSound, bez czekania (SIGCHLD=SIG_IGN) */
static void
RunAlarmCommand(void)
{
    char player_buf[256];
    char *argv[MAX_ALARM_TOKENS];
    int argc = 0;
    char *tok;

    snprintf(player_buf, sizeof(player_buf), "%s", app_data.alarm_player);
    tok = strtok(player_buf, " \t");
    while (tok && argc < MAX_ALARM_TOKENS - 2) {
        argv[argc++] = tok;
        tok = strtok(NULL, " \t");
    }
    if (argc == 0)
        return;
    argv[argc++] = app_data.alarm_sound;
    argv[argc] = NULL;

    if (fork() == 0) {
        execvp(argv[0], argv);
        _exit(127);
    }
}

static void
FireAlarmPulse(CountdownTimer *t)
{
    if (app_data.alarm_player[0] != '\0' && app_data.alarm_sound[0] != '\0')
        RunAlarmCommand();
    else
        XBell(g_dpy, 50);
    t->alarm_pulses_left--;
}

static void
StartAlarm(CountdownTimer *t)
{
    int pulses = t->alarm_for * 1000 / ALARM_PULSE_MS;

    if (!t->has_alarm)
        return;
    t->alarm_pulses_left = pulses < 1 ? 1 : pulses;
    t->next_alarm_pulse_ms = now_ms() + ALARM_PULSE_MS;
    FireAlarmPulse(t);
}

static void
CountdownDoStart(CountdownTimer *t)
{
    if (t->running)
        return;
    if (t->set <= 0) {
        snprintf(g_status, sizeof(g_status), "%s: time is 0 in this preset.", t->label);
        return;
    }
    t->remaining = t->total = t->set;
    t->running = 1;
    t->next_tick_ms = now_ms() + TICK_MS;
    snprintf(g_status, sizeof(g_status), "%s: started.", t->label);
}

static void
CountdownDoReset(CountdownTimer *t)
{
    t->running = 0;
    t->alarm_pulses_left = 0;
    t->remaining = 0;
    t->total = 0;
}

/* co TICK_MS dopoki t->running; przy zerze przesuwa workflow dalej */
static void
CountdownTick(CountdownTimer *t)
{
    t->remaining--;
    if (t->remaining <= 0) {
        t->running = 0;
        StartAlarm(t);
        snprintf(g_status, sizeof(g_status), "*** %s: DONE! ***", t->label);
        if (t == &g_timers[0] && g_workflow_phase == 1) g_workflow_phase = 2;
        else if (t == &g_timers[1] && g_workflow_phase == 3) g_workflow_phase = 4;
        else if (t == &g_timers[2] && g_workflow_phase == 5) g_workflow_phase = 6;
        return;
    }
    if (t->has_alarm && t->alarm_every > 0 && t->remaining % t->alarm_every == 0)
        StartAlarm(t);
}

/* -------------------------------------------------------------------- */
/* Baza ~/.7a/film.db (wlasnosc 7afilm-tui) - tylko odczyt presetow      */
/* -------------------------------------------------------------------- */

static sqlite3 *g_db;

typedef struct {
    sqlite3_int64 id;
    char name[PRESET_NAME_LEN];
} PresetRow;

static PresetRow *g_presets = NULL;
static int g_preset_count = 0;
static int g_preset_cap = 0;
static int g_preset_scroll = 0;
static int g_visible_presets = MIN_VISIBLE_PRESETS; /* wierszy listy - z wysokosci boxa */
static UiRect g_preset_list_r;  /* lista z ostatniej klatki, dla kolka myszy */
static sqlite3_int64 g_preset_loaded_id = -1;

static int
MaxPresetScroll(void)
{
    int m = g_preset_count - g_visible_presets;

    return m < 0 ? 0 : m;
}

static void
ClampPresetScroll(void)
{
    int m = MaxPresetScroll();

    if (g_preset_scroll > m) g_preset_scroll = m;
    if (g_preset_scroll < 0) g_preset_scroll = 0;
}

static const char *
db_col_str(sqlite3_stmt *s, int c)
{
    const unsigned char *v = sqlite3_column_text(s, c);

    return v ? (const char *) v : "";
}

/* bez SQLITE_OPEN_CREATE - baze zaklada TUI; READWRITE zamiast READONLY,
 * bo czytanie bazy w trybie WAL moze wymagac utworzenia pliku -shm */
static int
OpenDatabase(void)
{
    const char *home = getenv("HOME");
    char db_path[1040];

    snprintf(db_path, sizeof(db_path), "%s/.7a/film.db", home ? home : ".");
    if (sqlite3_open_v2(db_path, &g_db, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) {
        sqlite3_close(g_db);  /* uchwyt zwracany takze przy bledzie */
        g_db = NULL;
        return 0;
    }
    /* bez lookaside (~120 kB) - przy tak malej bazie nic nie daje */
    sqlite3_db_config(g_db, SQLITE_DBCONFIG_LOOKASIDE, NULL, 0, 0);
    sqlite3_exec(g_db, "PRAGMA busy_timeout=5000;", NULL, NULL, NULL);
    return 1;
}

/* cala lista w pamieci - tylko na starcie, nigdy per klatke */
static void
LoadPresetList(void)
{
    sqlite3_stmt *stmt;

    g_preset_count = 0;
    if (!g_db || sqlite3_prepare_v2(g_db, "SELECT id, name FROM presets ORDER BY name COLLATE NOCASE;",
                                    -1, &stmt, NULL) != SQLITE_OK)
        return;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (g_preset_count >= g_preset_cap) {
            int nc = g_preset_cap ? g_preset_cap * 2 : 16;
            PresetRow *tmp = realloc(g_presets, (size_t) nc * sizeof(PresetRow));

            if (!tmp)
                break;
            g_presets = tmp;
            g_preset_cap = nc;
        }
        g_presets[g_preset_count].id = sqlite3_column_int64(stmt, 0);
        snprintf(g_presets[g_preset_count].name, PRESET_NAME_LEN, "%s", db_col_str(stmt, 1));
        g_preset_count++;
    }
    sqlite3_finalize(stmt);
    ClampPresetScroll();
}

/* wartosci z bazy pisanej przez inny program - przyciete do zakresu */
static int
ColumnClamped(sqlite3_stmt *stmt, int col, int max)
{
    int v = sqlite3_column_int(stmt, col);

    return v < 0 ? 0 : v > max ? max : v;
}

static int
LoadPresetIntoTimers(sqlite3_int64 id)
{
    sqlite3_stmt *stmt;
    CountdownTimer *dev = &g_timers[0], *stop = &g_timers[1], *fix = &g_timers[2];
    int ok = 0;

    if (sqlite3_prepare_v2(g_db,
            "SELECT dev_time, dev_every, dev_for, stop_time, fix_time, fix_every, fix_for"
            " FROM presets WHERE id=?1;", -1, &stmt, NULL) != SQLITE_OK)
        return 0;
    sqlite3_bind_int64(stmt, 1, id);
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        dev->set = ColumnClamped(stmt, 0, MAX_SECS);
        dev->alarm_every = ColumnClamped(stmt, 1, MAX_ALARM_SECS);
        dev->alarm_for = ColumnClamped(stmt, 2, MAX_ALARM_SECS);
        stop->set = ColumnClamped(stmt, 3, MAX_SECS);
        fix->set = ColumnClamped(stmt, 4, MAX_SECS);
        fix->alarm_every = ColumnClamped(stmt, 5, MAX_ALARM_SECS);
        fix->alarm_for = ColumnClamped(stmt, 6, MAX_ALARM_SECS);
        ok = 1;
    }
    sqlite3_finalize(stmt);
    return ok;
}

/* -------------------------------------------------------------------- */
/* Workflow (Timer)                                                      */
/* -------------------------------------------------------------------- */

static void
ResetWorkflow(void)
{
    int i;

    for (i = 0; i < TIMER_COUNT; i++)
        CountdownDoReset(&g_timers[i]);
    g_workflow_phase = 0;
}

static void
WorkflowAdvance(void)
{
    CountdownTimer *t;

    if (g_workflow_phase == 6) {
        ResetWorkflow();
        snprintf(g_status, sizeof(g_status), "Ready.");
        return;
    }
    if (g_workflow_phase % 2 != 0)
        return;
    t = &g_timers[g_workflow_phase / 2];
    CountdownDoStart(t);
    if (t->running)
        g_workflow_phase++;
}

/* ms do najblizszego tyku/impulsu alarmu, -1 = nic nie czeka */
static long
NextDeadline(void)
{
    long now = now_ms(), best = -1;
    int i;

    for (i = 0; i < TIMER_COUNT; i++) {
        const CountdownTimer *t = &g_timers[i];

        if (t->running && (best < 0 || t->next_tick_ms < best))
            best = t->next_tick_ms;
        if (t->alarm_pulses_left > 0 && (best < 0 || t->next_alarm_pulse_ms < best))
            best = t->next_alarm_pulse_ms;
    }
    if (best < 0)
        return -1;
    return best > now ? best - now : 0;
}

/* 1 gdy cokolwiek sie zmienilo (trzeba przerysowac) */
static int
ProcessTimers(void)
{
    long now = now_ms();
    int i, changed = 0;

    for (i = 0; i < TIMER_COUNT; i++) {
        CountdownTimer *t = &g_timers[i];

        while (t->running && now >= t->next_tick_ms) {
            t->next_tick_ms += TICK_MS;
            CountdownTick(t);
            changed = 1;
        }
        while (t->alarm_pulses_left > 0 && now >= t->next_alarm_pulse_ms) {
            t->next_alarm_pulse_ms += ALARM_PULSE_MS;
            FireAlarmPulse(t);
        }
    }
    return changed;
}

/* -------------------------------------------------------------------- */
/* Zakladki                                                              */
/* -------------------------------------------------------------------- */

static UiBoxStyle g_style;
static UiBoxStyle g_open_style;  /* box "main" pod zakladkami: bez ramki */

static void
LabelColWidth(UiCtx *ctx)
{
    static const char *labels[] = { "Development", "Stop bath", "Fix", "Preset", NULL };
    int i, w;

    g_label_w = 0;
    for (i = 0; labels[i]; i++) {
        w = ui_text_width(ctx, labels[i]);
        if (w > g_label_w)
            g_label_w = w;
    }
    g_label_w += 10;
}

/* wiersz z etykieta w lewej kolumnie, zwraca reszte wiersza */
static UiRect
RowLabel(UiCtx *ctx, UiBox *box, const char *label)
{
    UiRect row = ui_box_next_rect(box, ROW_H);
    UiRect l = { row.x, row.y, g_label_w, row.h };
    UiRect rest = { row.x + g_label_w, row.y, row.w - g_label_w, row.h };

    ui_label(ctx, l, label);
    return rest;
}

static void
DrawAlarmMarks(UiCtx *ctx, UiRect r, const CountdownTimer *t, int total)
{
    int interval = t->alarm_every;
    int m;

    if (!t->has_alarm || interval <= 0 || total <= 0 || total / interval > r.w / 3)
        return;
    for (m = interval; m < total; m += interval) {
        int x = r.x + (int) ((long) r.w * (total - m) / total);

        ui_draw_line(ctx, x, r.y, x, r.y + 3, 1, ui_theme_line_fg(ctx));
        ui_draw_line(ctx, x, r.y + r.h - 4, x, r.y + r.h - 1, 1, ui_theme_line_fg(ctx));
    }
}

/* nazwa wczytanego presetu z listy, "(none)" gdy nic nie wczytano */
static const char *
LoadedPresetName(void)
{
    int i;

    for (i = 0; i < g_preset_count; i++)
        if (g_presets[i].id == g_preset_loaded_id)
            return g_presets[i].name;
    return "(none)";
}

static void
DrawTimerTab(UiCtx *ctx, UiBox *box, UiRect bar)
{
    static const char *wf_labels[] = {
        "Start development", "Developing...", "Start stop bath", "Stop bath...",
        "Start fix", "Fixing...", "Reset"
    };
    char txt[32];
    UiRect r, left, mid, right;
    int i;

    /* szerokosc z etykiety (staly padding UI_BTN_PAD), Stop przy prawej
     * krawedzi - nie skacze, gdy etykieta Start zmienia sie z faza;
     * przyciski PRZED wierszami, zeby faza/czasy z kliku byly juz w
     * tej klatce */
    ui_rect_split3(bar, ui_button_width(ctx, wf_labels[g_workflow_phase]),
                   ui_button_width(ctx, "Stop"), 8, &left, &mid, &right);
    if (ui_button(ctx, left, wf_labels[g_workflow_phase]))
        WorkflowAdvance();
    if (ui_button(ctx, right, "Stop")) {
        ResetWorkflow();
        snprintf(g_status, sizeof(g_status), "Stopped.");
    }

    r = ui_box_next_rect(box, ROW_H);
    ui_label_ellipsis(ctx, r, "Select a preset in the Presets tab.");
    r = RowLabel(ctx, box, "Preset");
    ui_label_ellipsis(ctx, r, LoadedPresetName());

    for (i = 0; i < TIMER_COUNT; i++) {
        CountdownTimer *t = &g_timers[i];
        int started = t->running || t->total > 0;
        int secs = started ? t->remaining : t->set;
        int total = started ? t->total : secs;
        double frac = total > 0 ? (double) (total - secs) / total : 0.0;

        r = RowLabel(ctx, box, t->label);
        snprintf(txt, sizeof(txt), "%02d:%02d:%02d", secs / 3600, (secs % 3600) / 60, secs % 60);
        ui_meter(ctx, r, frac, txt);
        DrawAlarmMarks(ctx, r, t, total);
    }
}

/* Kropki stron na torze scrollbara listy presetow - przeniesione z
 * DrawScrollDots w utils/7arss.c. Strona = g_visible_presets wierszy (tyle, ile miesci box);
 * ostatnia kropka = koniec listy. */
static int
PresetDotsCurrent(int pages)
{
    if (g_preset_scroll >= MaxPresetScroll()) return pages - 1;
    return (g_preset_scroll + g_visible_presets / 2) / g_visible_presets;
}

static int
PresetDotsStart(int visible, int pages, int current)
{
    int start = current - visible / 2;

    if (start > pages - visible) start = pages - visible;
    if (start < 0) start = 0;
    return start;
}

static void
DrawPresetDots(UiCtx *ctx, UiRect track)
{
    int pages = 1 + (MaxPresetScroll() + g_visible_presets - 1) / g_visible_presets;
    int visible = track.h / SCROLL_DOT_PITCH;
    int current, start, y0, i;

    if (visible < 1) return;
    if (visible > pages) visible = pages;
    y0 = track.y + (track.h - visible * SCROLL_DOT_PITCH) / 2;

    start = PresetDotsStart(visible, pages, PresetDotsCurrent(pages));
    for (i = 0; i < visible; i++) {
        UiRect cell = { track.x, y0 + i * SCROLL_DOT_PITCH, track.w, SCROLL_DOT_PITCH };

        if (ui_hit_test(ctx, cell)) {
            g_preset_scroll = (start + i) * g_visible_presets;
            ClampPresetScroll();
            break;
        }
    }

    current = PresetDotsCurrent(pages);
    start = PresetDotsStart(visible, pages, current);
    for (i = 0; i < visible; i++) {
        int cx = track.x + track.w / 2;
        int cy = y0 + i * SCROLL_DOT_PITCH + SCROLL_DOT_PITCH / 2;
        int more = (i == 0 && start > 0) ||
                   (i == visible - 1 && start + visible < pages);
        int r = more ? SCROLL_DOT_R / 2 : SCROLL_DOT_R;

        if (start + i == current)
            ui_fill_circle(ctx, cx, cy, r, ui_theme_fg(ctx));
        else
            ui_draw_circle(ctx, cx, cy, r, 1, ui_theme_fg(ctx));
    }
}

/* Scrollbar obok listy presetow: strzalka w gore / kropki / strzalka w
 * dol, jak DrawScrollbar w utils/7arss.c. Strzalki: ui_arrow_button, a scroll zmieniany
 * PRZED rysowaniem wierszy. */
static void
DrawPresetScrollbar(UiCtx *ctx, UiRect sb)
{
    UiRect up_r = { sb.x, sb.y, sb.w, ROW_H };
    UiRect down_r = { sb.x, sb.y + sb.h - ROW_H, sb.w, ROW_H };
    UiRect track_r = { sb.x, sb.y + ROW_H, sb.w, sb.h - 2 * ROW_H };
    int up_clicked = ui_arrow_button(ctx, up_r, UI_ARROW_UP);
    int down_clicked = ui_arrow_button(ctx, down_r, UI_ARROW_DOWN);

    if (up_clicked) g_preset_scroll--;
    if (down_clicked) g_preset_scroll++;
    ClampPresetScroll();

    if (track_r.h > 0)
        DrawPresetDots(ctx, track_r);
}

/* Klik w wiersz wczytuje i zaznacza preset - PRZED rysowaniem wierszy
 * (wzorzec "najpierw stan", jak UpdateSelection w utils/7arss.c).
 * Geometria z g_preset_list_r poprzedniej klatki, bez kolumny
 * scrollbara - klik strzalki nie wczytuje wiersza obok. */
static void
UpdatePresetSelection(UiCtx *ctx)
{
    sqlite3_int64 load_id = -1;
    int i;

    for (i = 0; i < g_visible_presets && g_preset_scroll + i < g_preset_count; i++) {
        UiRect r = { g_preset_list_r.x, g_preset_list_r.y + i * (ROW_H + ROW_GAP),
                     g_preset_list_r.w - SCROLLBAR_W - COL_GAP, ROW_H };

        if (ui_hit_test(ctx, r))
            load_id = g_presets[g_preset_scroll + i].id;
    }
    if (load_id < 0 || load_id == g_preset_loaded_id)
        return;
    if (AnyTimerRunning()) {
        ShowMessage("Stop all timers before loading a preset.");
        return;
    }
    ResetWorkflow();
    if (LoadPresetIntoTimers(load_id)) {
        g_preset_loaded_id = load_id;
        snprintf(g_status, sizeof(g_status), "Loaded preset.");
    } else {
        snprintf(g_status, sizeof(g_status), "Could not load preset.");
    }
}

/* Lista presetow w zwyklym boxie z ramka (jak lista w 7arss/7atube)
 * wewnatrz "main", na cale jego wnetrze do bottom (dol tresci "main").
 * Box ma tyle wierszy, ile sie zmiesci (co najmniej MIN_VISIBLE_PRESETS),
 * scrollbar po prawej na cala wysokosc tresci. Zaznaczony (wczytany) i
 * pod myszka wiersz = wypelnienie accent, jak w 7arss. */
static void
DrawPresetList(UiCtx *ctx, UiBox *box, int bottom)
{
    UiBoxStyle ls = g_style;
    UiBox *lb;
    UiRect r;
    int top = TAB_H + g_open_style.margin_t + g_open_style.padding_t;
    int content_bottom, content_h, fit, list_h, i, mx, my;

    UpdatePresetSelection(ctx);
    ui_mouse_state(ctx, &mx, &my, NULL);
    ls.transparent = 0;  /* zwykly box z tlem boxBackground, nie przezroczysty jak g_style */
    ls.margin_l = ls.margin_r = ls.margin_t = ls.margin_b = 0;

    r = ui_box_next_rect(box, bottom > top ? bottom - top : 0);
    content_bottom = r.y + r.h - ls.border_w - ls.padding_b;
    lb = ui_box_begin(ctx, "presets", r.x, r.y, r.w, &ls);
    for (i = 0; i < g_visible_presets; i++) {
        UiRect row = ui_box_next_rect(lb, ROW_H);
        int idx;

        if (i == 0) {
            content_h = content_bottom - row.y;
            fit = (content_h + ROW_GAP) / (ROW_H + ROW_GAP);
            g_visible_presets = fit > MIN_VISIBLE_PRESETS ? fit : MIN_VISIBLE_PRESETS;
            ClampPresetScroll();
            list_h = g_visible_presets * ROW_H + (g_visible_presets - 1) * ROW_GAP;
            DrawPresetScrollbar(ctx, (UiRect){ row.x + row.w - SCROLLBAR_W, row.y, SCROLLBAR_W,
                                               content_h > list_h ? content_h : list_h });
            g_preset_list_r = (UiRect){ row.x, row.y, row.w, list_h };
        }
        idx = g_preset_scroll + i;
        row.w -= SCROLLBAR_W + COL_GAP;
        if (idx >= g_preset_count) {
            if (g_preset_count == 0 && i == 0)
                ui_label(ctx, row, "(no presets - create them in 7afilm-tui)");
            continue;
        }
        if (g_presets[idx].id == g_preset_loaded_id ||
            (mx >= row.x && mx < row.x + row.w && my >= row.y && my < row.y + row.h))
            ui_fill_round_rect(ctx, row, ui_theme_accent(ctx));
        ui_label_ellipsis(ctx, (UiRect){ row.x + UI_CELL_PAD, row.y,
                                         row.w - 2 * UI_CELL_PAD, row.h },
                          g_presets[idx].name);
    }
    /* dopelnienie do dolu "main", jak box w Draw */
    r = ui_box_next_rect(lb, 0);
    if (content_bottom - r.y - ls.gap > 0)
        ui_box_next_rect(lb, content_bottom - r.y - ls.gap);
    ui_box_end(lb);
}

/* cala tresc w boxie informacyjnym (tlo boxInfoBackground) wewnatrz
 * "main" - zajmuje cale jego wnetrze, do bottom (dol tresci "main") */
static void
DrawHelpTab(UiCtx *ctx, UiBox *box, int bottom)
{
    UiBoxStyle info = g_style;
    UiBox *hb;
    UiRect r;
    int top = TAB_H + g_open_style.margin_t + g_open_style.padding_t;
    int content_bottom;
    static const char *lines[HELP_ROWS + 1] = {
        "F1 Timer   F2 Presets   F11 Help",
        "",
        "Presets are created and edited in 7afilm-tui;",
        "this app only reads them from ~/.7a/film.db.",
        "",
        "Presets: click a preset to load its times,",
        "mouse wheel or the scrollbar scrolls the list.",
        "Timer: one button runs Development -> Stop bath",
        "-> Fix, Stop aborts the run.",
        NULL
    };
    int i;

    info.transparent = 0;
    info.bg_color = *ui_theme_box_info_bg(ctx);
    info.margin_l = info.margin_r = info.margin_t = info.margin_b = 0;

    r = ui_box_next_rect(box, bottom > top ? bottom - top : 0);
    hb = ui_box_begin(ctx, "help", r.x, r.y, r.w, &info);
    for (i = 0; lines[i]; i++)
        ui_label(ctx, ui_box_next_rect(hb, ROW_H), lines[i]);
    /* dopelnienie do dolu "main", jak box w Draw */
    content_bottom = r.y + r.h - info.border_w - info.padding_b;
    r = ui_box_next_rect(hb, 0);
    if (content_bottom - r.y - info.gap > 0)
        ui_box_next_rect(hb, content_bottom - r.y - info.gap);
    ui_box_end(hb);
}

/* 1 = wyjscie */
static int
TryQuit(void)
{
    if (AnyTimerRunning()) {
        ShowMessage("Stop all timers before quitting.");
        return 0;
    }
    return 1;
}

/* Sama GORNA krawedz rowka przezroczystego boxa (bez bokow i dolu), wzorem
 * DrawTabLine w utils/7acenter.c: ramki rysowane na prostokacie wyzszym i
 * szerszym od paska linii, przyciete do niego - rogi i dol wypadaja poza
 * clip. y = gorna krawedz boxa. Pod zakladkami rysowac PRZED nimi
 * (aktywna wymazuje linie pod soba). */
static void
DrawTopLine(UiCtx *ctx, const UiBoxStyle *style, int win_w, int y)
{
    int bw = style->border_w;
    int x0 = style->margin_l, w = win_w - style->margin_l - style->margin_r;
    UiRect outer = { x0 - 4 * ROW_H, y, w + 8 * ROW_H, 4 * ROW_H };

    if (bw <= 0) return;
    ui_set_clip(ctx, (UiRect){ x0, y, w, 2 * bw + 1 });
    ui_draw_groove(ctx, outer, bw, &style->border_color, ui_theme_bg(ctx));
    ui_clear_clip(ctx);
}

static void
Draw(UiCtx *ctx, int win_w, int win_h)
{
    static const char *tabs[TAB_COUNT] = { "Timer", "Presets", "Help" };
    UiBox *box;
    UiRect rt = { g_style.margin_l + TAB_INDENT, g_style.margin_t,
                  win_w - g_style.margin_l - g_style.margin_r - 2 * TAB_INDENT, TAB_H };
    UiRect st = { g_style.margin_l, win_h - ROW_H - BOX_MARGIN,
                  win_w - g_style.margin_l - g_style.margin_r, ROW_H };
    UiRect bar = { st.x, st.y - BOX_MARGIN - BTN_H, st.w, BTN_H };
    int bottom;
    UiRect r;

    box = ui_box_begin(ctx, "main", 0, TAB_H, win_w, &g_open_style);
    DrawTopLine(ctx, &g_style, win_w, TAB_H + g_style.margin_t);
    ui_tabs(ctx, rt, tabs, TAB_COUNT, &g_tab, &g_style);
    /* box do samego paska przyciskow (Timer) albo linii statusu */
    bottom = (g_tab == TAB_TIMER ? bar.y : st.y) - BOX_MARGIN
           - g_style.padding_b - g_style.border_w;
    switch (g_tab) {
    case TAB_TIMER:   DrawTimerTab(ctx, box, bar); break;
    case TAB_PRESETS: DrawPresetList(ctx, box, bottom); break;
    default:          DrawHelpTab(ctx, box, bottom); break;
    }
    r = ui_box_next_rect(box, 0);
    if (bottom - r.y - ROW_GAP > 0)
        ui_box_next_rect(box, bottom - r.y - ROW_GAP);
    ui_box_end(box);
    ui_label_ellipsis(ctx, st, g_status);
}

/* -------------------------------------------------------------------- */
/* main                                                                  */
/* -------------------------------------------------------------------- */

/* jak w utils/demo.c: druga klatka gdy zmienila sie wysokosc boxa albo
 * byl klik (clicked=1) - klik zmienia stan w trakcie klatki, po narysowaniu
 * czesci widgetow (zakladka, preset), wiec bez drugiej klatki zmiana
 * bylaby widoczna dopiero po ruchu mysza; klik zyje jedna klatke
 * (ui_end_frame), wiec druga klatka niczego nie kliknie */
static void
Render(UiCtx *ctx, int win_w, int win_h, int clicked)
{
    int pass, again = 1;

    for (pass = 0; again && pass < 2; pass++) {
        int h_before = ui_box_height(ctx, "main");

        ui_begin_frame(ctx);
        Draw(ctx, win_w, win_h);
        ui_end_frame(ctx);
        again = (ui_box_height(ctx, "main") != h_before) || clicked;
    }
}

static void
InitStyle(UiCtx *ctx)
{
    int pad = ui_box_padding(ctx);

    memset(&g_style, 0, sizeof(g_style));
    g_style.margin_l = g_style.margin_r = ui_window_margin(ctx);
    g_style.margin_t = g_style.margin_b = BOX_MARGIN;
    g_style.padding_l = g_style.padding_r = pad;
    g_style.padding_t = g_style.padding_b = pad + BOX_PAD_V;
    g_style.border_w = 1;
    g_style.border_color = *ui_theme_line_fg(ctx);
    g_style.bg_color = *ui_theme_box_bg(ctx);
    g_style.transparent = 1;
    g_style.gap = ROW_GAP;
    /* bez ramki - zamiast niej padding, zeby tresc i wysokosc boxa sie
     * nie zmienily; z ramki zostaje gorna krawedz (DrawTopLine) */
    g_open_style = g_style;
    g_open_style.border_w = 0;
    g_open_style.padding_l += g_style.border_w;
    g_open_style.padding_r += g_style.border_w;
    g_open_style.padding_t += g_style.border_w;
    g_open_style.padding_b += g_style.border_w;
}

/* zakladki + boxes boxow (kazdy: odstep nad nim, ramka, padding) z rows
 * wierszami lacznie + btn_rows paskow przyciskow (kazdy z odstepem nad
 * nim) + linia statusu z odstepem pod nia */
static int
TabHeight(int rows, int boxes, int btn_rows)
{
    return TAB_H + BOX_MARGIN
         + boxes * (BOX_MARGIN + g_style.padding_t + g_style.padding_b + 2 * g_style.border_w)
         + rows * (ROW_H + ROW_GAP) + btn_rows * (BTN_H + BOX_MARGIN)
         + ROW_H + BOX_MARGIN;
}

/* najwyzsza zakladka: Timer (box + pasek) albo Help (box w boxie);
 * Presets dopasowuje liczbe wierszy listy do okna */
static int
WindowHeight(void)
{
    int timer = TabHeight(TIMER_ROWS, 1, 1);
    int help = TabHeight(HELP_ROWS, 2, 0);

    return timer > help ? timer : help;
}

static void
LoadAppData(void)
{
    ui_resource_string(g_dpy, "7aFilm.alarmPlayer", "7aFilm.AlarmPlayer",
                       app_data.alarm_player, sizeof(app_data.alarm_player), "");
    ui_resource_string(g_dpy, "7aFilm.alarmSound", "7aFilm.AlarmSound",
                       app_data.alarm_sound, sizeof(app_data.alarm_sound), "");
}

static void
InitData(void)
{
    InitTimers();
    if (!OpenDatabase()) {
        snprintf(g_status, sizeof(g_status), "No ~/.7a/film.db - create presets in 7afilm-tui.");
        return;
    }
    LoadPresetList();
    /* pierwszy preset listy wczytany i zaznaczony od startu */
    if (g_preset_count > 0 && LoadPresetIntoTimers(g_presets[0].id))
        g_preset_loaded_id = g_presets[0].id;
    snprintf(g_status, sizeof(g_status), "Ready.");
}

/* skroty zakladek (przed ui_feed_event); 1 = obsluzony */
static int
HandleTabKey(XKeyEvent *kev)
{
    switch (XLookupKeysym(kev, 0)) {
    case XK_F1:  g_tab = TAB_TIMER; return 1;
    case XK_F2:  g_tab = TAB_PRESETS; return 1;
    case XK_F11: g_tab = TAB_HELP; return 1;
    }
    return 0;
}

/* kolko myszy nad lista presetow; 1 = obsluzony (nie idzie do ui) */
static int
HandleWheel(XButtonEvent *bev)
{
    UiRect r = g_preset_list_r;

    if (bev->button != Button4 && bev->button != Button5)
        return 0;
    if (bev->type == ButtonPress && g_tab == TAB_PRESETS &&
        bev->x >= r.x && bev->x < r.x + r.w && bev->y >= r.y && bev->y < r.y + r.h) {
        g_preset_scroll += (bev->button == Button4) ? -1 : 1;
        ClampPresetScroll();
    }
    return 1;
}

int
main(int argc, char **argv)
{
    Window win;
    GC gc;
    UiCtx *ctx;
    XEvent ev;
    XClassHint class_hint;
    Atom wm_delete;
    int screen, xfd, win_w = 480, win_h = 400, running = 1;

    (void) argc;
    self_path = argv[0];
    signal(SIGCHLD, SIG_IGN);
    g_dpy = XOpenDisplay(NULL);
    if (!g_dpy) {
        fprintf(stderr, "7afilm: cannot open display\n");
        return 1;
    }
    LoadAppData();
    InitData();

    screen = DefaultScreen(g_dpy);
    win = XCreateSimpleWindow(g_dpy, RootWindow(g_dpy, screen), 100, 100, win_w, win_h, 0,
                              BlackPixel(g_dpy, screen), WhitePixel(g_dpy, screen));
    XSelectInput(g_dpy, win, ExposureMask | ButtonPressMask | ButtonReleaseMask |
                             PointerMotionMask | StructureNotifyMask | KeyPressMask);
    XStoreName(g_dpy, win, "7afilm");
    class_hint.res_name = "7afilm";
    class_hint.res_class = "7aFilm";
    XSetClassHint(g_dpy, win, &class_hint);
    wm_delete = XInternAtom(g_dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(g_dpy, win, &wm_delete, 1);

    gc = XCreateGC(g_dpy, win, 0, NULL);  /* zwalniane XFreeGC na koncu main */
    ctx = ui_init(g_dpy, win, gc, "-misc-fixed-medium-r-normal--14-*-*-*-*-*-iso10646-1",
                  win_w, win_h);
    if (!ctx) {
        fprintf(stderr, "7afilm: ui_init failed (font?)\n");
        XFreeGC(g_dpy, gc);
        XCloseDisplay(g_dpy);
        return 1;
    }
    ui_set_window_icon(ctx, camera_roll_48_width, camera_roll_48_height, camera_roll_48_bits);
    InitStyle(ctx);
    LabelColWidth(ctx);
    win_h = WindowHeight();
    XResizeWindow(g_dpy, win, (unsigned) win_w, (unsigned) win_h);
    {
        /* minimalny rozmiar: przy nizszym oknie box nachodzi na status
         * (hints na stosie, nic do XFree) */
        XSizeHints hints;

        memset(&hints, 0, sizeof hints);
        hints.flags = PMinSize;
        hints.min_width = win_w;
        hints.min_height = win_h;
        XSetWMNormalHints(g_dpy, win, &hints);
    }
    ui_resize(ctx, win_w, win_h);
    XMapWindow(g_dpy, win);
    Render(ctx, win_w, win_h, 0);

    xfd = ConnectionNumber(g_dpy);
    while (running) {
        int redraw = 0;

        if (!XPending(g_dpy)) {
            long wait = NextDeadline();
            struct timeval tv;
            fd_set fds;

            FD_ZERO(&fds);
            FD_SET(xfd, &fds);
            tv.tv_sec = wait / 1000;
            tv.tv_usec = (wait % 1000) * 1000;
            if (select(xfd + 1, &fds, NULL, NULL, wait >= 0 ? &tv : NULL) < 0 && errno != EINTR)
                break;
        }
        if (ProcessTimers())
            redraw = 1;

        while (running && XPending(g_dpy)) {
            int ev_redraw = 0;

            XNextEvent(g_dpy, &ev);
            if (ev.type == KeyPress && HandleTabKey(&ev.xkey)) {
                redraw = 1;
                continue;
            }
            if ((ev.type == ButtonPress || ev.type == ButtonRelease) && HandleWheel(&ev.xbutton)) {
                redraw = 1;
                continue;
            }
            ui_feed_event(ctx, &ev);
            switch (ev.type) {
            case Expose:
            case MotionNotify:
                /* hover/odslona: jedna klatka po oproznieniu kolejki */
                redraw = 1;
                break;
            case ButtonPress:
            case ButtonRelease:
            case KeyPress:
                ev_redraw = 1;
                break;
            case MapNotify:
                XSetInputFocus(g_dpy, win, RevertToParent, CurrentTime);
                break;
            case ConfigureNotify:
                if (ev.xconfigure.width != win_w || ev.xconfigure.height != win_h) {
                    win_w = ev.xconfigure.width;
                    win_h = ev.xconfigure.height;
                    ui_resize(ctx, win_w, win_h);
                }
                redraw = 1;
                break;
            case ClientMessage:
                if (ev.xclient.format == 32 &&
                    (Atom) ev.xclient.data.l[0] == wm_delete && TryQuit())
                    running = 0;
                redraw = 1;
                break;
            }
            /* klik zyje jedna klatke - rysowac od razu, nie zbiorczo */
            if (ev_redraw)
                Render(ctx, win_w, win_h, ev.type == ButtonRelease);
        }
        if (running && redraw)
            Render(ctx, win_w, win_h, 0);
    }

    ui_destroy(ctx);
    XFreeGC(g_dpy, gc);
    XCloseDisplay(g_dpy);
    sqlite3_close(g_db);
    free(g_presets);
    return 0;
}
