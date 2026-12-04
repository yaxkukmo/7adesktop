#include "ui.h"
#include <X11/Xresource.h>
#include <X11/Xproto.h>
#include <X11/keysym.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/cursorfont.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <locale.h>

#define UI_MAX_BOX_DEPTH 8
#define UI_MAX_BOX_CACHE 32
#define UI_BTN_PAD 12  /* padding lewy/prawy tekstu w ui_button - patrz ui_button_width */
#define UI_MAX_CORNER_RADIUS 32  /* gorny limit zasobu cornerRadius */
#define UI_MAX_BOX_PADDING 32    /* gorny limit zasobu boxPadding */

typedef struct {
    char id[32];
    int height;
} UiBoxCacheEntry;

/* kolor w pol drogi miedzy dwoma kolorami (pikselami a, b) - patrz
 * mixed_color. 4 pary dla przyciskow (line_fg/line_hl x button_bg/
 * accent) + 2-4 na kazde tlo boxa, 4 na pole tekstowe (line_fg/accent
 * x input_bg), 4 na paski postepu (bar_inactive_bg/bar_active_bg), z
 * zapasem na wlasne kolory apki. */
#define UI_MAX_MIX_CACHE 32

typedef struct {
    unsigned long a, b;
    XColor out;
} UiMixEntry;

struct UiBox {
    UiCtx *ctx;
    char id[32];
    UiBoxStyle style;
    int outer_x, outer_y, outer_w;
    int content_x, content_w;
    int cursor_y;
    int content_h_accum;
    int child_count;
};

struct UiCtx {
    Display *dpy;
    Window win;
    GC gc;
    int screen;
    Pixmap backbuf;   /* cel rysowania - blitowany na win dopiero w ui_end_frame */
    Pixmap icon_bm;   /* WM_HINTS icon_pixmap/icon_mask z ui_set_window_icon, zwalniana w ui_destroy */
    int buf_w, buf_h;
    XFontStruct *font; /* biezacy: font_regular albo font_bold (ui_set_bold) */
    XFontStruct *font_regular; /* iso10646-1; rysowanie: XDrawString16 z wlasnym UTF-8->UCS-2 */
    XFontStruct *font_bold;    /* uiBoldFont / wariant bold XLFD; == font_regular, gdy brak */
    int ascent;        /* max ascent obu fontow - ten sam wiersz dla bold i regular */
    int descent;       /* max descent obu fontow */
    XColor fg, bg, accent;
    /* wezsze kategorie kolorow, kazda z osobnym zasobem X, domyslnie
     * dziedziczaca po bg/fg powyzej - patrz init_theme_colors */
    XColor box_bg, button_bg, icon_fg, line_fg;
    /* druga (jasna) czesc obrysu 3D - zasob lineHighlight, domyslnie =
     * lineForeground; uzywana tylko przy bevel (borderStyle: 3d) */
    XColor line_hl;
    /* tlo komorek ui_header_cell - zasob headerBackground, domyslnie
     * #f6cccc = domyslne 7aTodo.priorityHighBackground (wiersz "High") */
    XColor header_bg;
    /* kolory pasow/kwadracikow ui_meter/ui_segment_meter */
    XColor bar_active_bg, bar_inactive_bg;
    /* tlo pol tekstowych (ui_textbox/ui_textbox_digits) - zasob inputBg,
     * domyslnie = background */
    XColor input_bg;
    /* tlo boxow informacyjnych (log/status) - zasob boxInfoBackground,
     * domyslnie = boxBackground */
    XColor box_info_bg;
    /* kropka ui_selection_mark i kwadracik zaznaczonego ui_checkbox -
     * zasob markForeground, domyslnie czerwona
     * (accent bywa zblizony do tla i kropka znikala) */
    XColor mark_fg;

    int window_margin; /* patrz ui_window_margin/"windowMargin" w ui.h */
    int box_padding;   /* patrz ui_box_padding/"boxPadding" w ui.h */
    int corner_radius; /* patrz ui_fill_round_rect/"cornerRadius" w ui.h, 0 = proste rogi */
    int bevel;         /* "borderStyle: 3d" - obrys z dwoch kolorow (line_fg/line_hl) */
    int no_window_frame; /* patrz ui_set_window_frame w ui.h, 0 = ramka rysowana */

    XIM xim;   /* NULL jesli lokalna metoda wejscia niedostepna */
    XIC xic;
    int xim_tried;

    int mx, my;
    int mouse_down;
    int mouse_clicked;
    int mouse_blocked; /* patrz ui_set_mouse_blocked */

    void *focused;     /* wskaznik buf aktywnego ui_textbox, NULL = brak fokusu */
    Cursor text_cursor;  /* I-beam nad ui_textbox; XFreeCursor w ui_destroy */
    Cursor busy_cursor;  /* zegarek przy ui_set_busy; XFreeCursor w ui_destroy */
    int want_text_cursor; /* ustawiane w klatce przez textbox_impl */
    int busy;             /* patrz ui_set_busy */
    Cursor cursor_shown;  /* co jest teraz zdefiniowane na oknie (None = rodzica) */
    KeySym key_sym;
    char key_utf8[16];
    int key_utf8_len;
    int key_pending;

    UiBox box_stack[UI_MAX_BOX_DEPTH];
    int box_stack_top;

    UiBoxCacheEntry box_cache[UI_MAX_BOX_CACHE];
    int box_cache_count;

    UiRect clip_rect;
    int clip_active;

    /* kolory wewnetrznego obrysu 3D, patrz mixed_color */
    UiMixEntry mix_cache[UI_MAX_MIX_CACHE];
    int mix_count;
};

static int point_in_rect(UiCtx *ctx, UiRect r) {
    return !ctx->mouse_blocked &&
           ctx->mx >= r.x && ctx->mx < r.x + r.w &&
           ctx->my >= r.y && ctx->my < r.y + r.h;
}

static int box_cache_get(UiCtx *ctx, const char *id) {
    for (int i = 0; i < ctx->box_cache_count; i++)
        if (strcmp(ctx->box_cache[i].id, id) == 0)
            return ctx->box_cache[i].height;
    return 0;
}

static void box_cache_set(UiCtx *ctx, const char *id, int height) {
    for (int i = 0; i < ctx->box_cache_count; i++) {
        if (strcmp(ctx->box_cache[i].id, id) == 0) {
            ctx->box_cache[i].height = height;
            return;
        }
    }
    if (ctx->box_cache_count < UI_MAX_BOX_CACHE) {
        UiBoxCacheEntry *e = &ctx->box_cache[ctx->box_cache_count++];
        snprintf(e->id, sizeof(e->id), "%s", id);
        e->height = height;
    }
}

/* Laduje font iso10646-1 przez XLoadQueryFont (XLFD lub alias, np.
 * "-misc-fixed-medium-r-normal--13-*-*-*-*-*-iso10646-1").
 * Bez locale, bez XFontSet - rysowanie przez XDrawString16 z wlasnym
 * konwerterem UTF-8->UCS-2, niezaleznym od setlocale/mbstowcs. */
static XFontStruct *ui_open_font(UiCtx *ctx, const char *name) {
    return XLoadQueryFont(ctx->dpy, name);
}

/* Kopiuje wartosc zasobu do buf bez koncowych bialych znakow - Xrm ich
 * nie obcina, a "*uiFont: xlfd " ze spacja na koncu to dla serwera X inna
 * (nieistniejaca) nazwa fontu i cichy powrot do fallbacku. */
static const char *copy_trimmed(char *buf, size_t size, const char *s) {
    size_t n;

    snprintf(buf, size, "%s", s);
    n = strlen(buf);
    while (n > 0 && (buf[n - 1] == ' ' || buf[n - 1] == '\t'))
        buf[--n] = '\0';
    return buf;
}

void ui_resource_string(Display *dpy, const char *name, const char *class_,
                        char *out, size_t outsz, const char *dflt) {
    char *rms;
    XrmDatabase db;

    snprintf(out, outsz, "%s", dflt);

    /* idempotentne; bez tego XrmGetResource potrafi zwrocic trafienie z
     * type == NULL (OpenBSD) - patrz CLAUDE.md */
    XrmInitialize();
    rms = XResourceManagerString(dpy);
    db = rms ? XrmGetStringDatabase(rms) : NULL;
    if (db) {
        char *type;
        XrmValue value;

        if (XrmGetResource(db, name, class_, &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr)
            copy_trimmed(out, outsz, value.addr);
        XrmDestroyDatabase(db);
    }
}

static void compute_font_metrics(UiCtx *ctx) {
    XFontStruct *r = ctx->font_regular, *b = ctx->font_bold;

    ctx->ascent  = r->ascent  > b->ascent  ? r->ascent  : b->ascent;
    ctx->descent = r->descent > b->descent ? r->descent : b->descent;
}

/* Wariant bold nazwy XLFD: pole wagi (trzecie, po trzecim '-') zamienione
 * na "bold", np. -misc-fixed-medium-r-... -> -misc-fixed-bold-r-...
 * Zwraca 0, gdy name to nie XLFD (alias typu "fixed") albo bufor za maly. */
static int bold_xlfd(const char *name, char *out, size_t size) {
    const char *w = name, *end;
    int i;

    if (name[0] != '-') return 0;
    for (i = 0; i < 3; i++) {
        w = strchr(w, '-');
        if (!w) return 0;
        w++;
    }
    end = strchr(w, '-');
    if (!end) return 0;
    return snprintf(out, size, "%.*sbold%s", (int)(w - name), name, end) < (int)size;
}

/* Bold: zasob uiBoldFont, potem wariant bold fontu zwyklego, na koncu sam
 * font zwykly (bez bledu - pogrubienie jest tylko ozdoba). */
static void open_bold_font(UiCtx *ctx, const char *bold_res, const char *regular_name) {
    char buf[256];

    ctx->font_bold = NULL;
    /* XLoadQueryFont nie wspoldzieli XFontStruct - ta sama nazwa drugi raz
     * to druga kopia metryk per_char w pamieci procesu */
    if (bold_res && strcmp(bold_res, regular_name) == 0) {
        ctx->font_bold = ctx->font_regular;
        return;
    }
    if (bold_res)
        ctx->font_bold = ui_open_font(ctx, bold_res);
    if (!ctx->font_bold && bold_xlfd(regular_name, buf, sizeof(buf)))
        ctx->font_bold = ui_open_font(ctx, buf);
    if (!ctx->font_bold)
        ctx->font_bold = ctx->font_regular;
}

/* Konwertuje UTF-8 (str, len bajtow) na tablice XChar2b (UCS-2 big-endian).
 * Zwraca liczbe wypelnionych elementow (<=out_max). Znaki >U+FFFF (poza BMP)
 * zastepowane '?'. Niepoprawne sekwencje UTF-8 - bajt traktowany jako U+FFFD. */
static int utf8_to_ucs2(const char *str, int len, XChar2b *out, int out_max) {
    int n = 0, i = 0;
    while (i < len && n < out_max) {
        unsigned char c = (unsigned char)str[i];
        unsigned long u;
        if (c < 0x80) {
            u = c; i++;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < len &&
                   ((unsigned char)str[i+1] & 0xC0) == 0x80) {
            u = ((unsigned long)(c & 0x1F) << 6) |
                ((unsigned char)str[i+1] & 0x3F);
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < len &&
                   ((unsigned char)str[i+1] & 0xC0) == 0x80 &&
                   ((unsigned char)str[i+2] & 0xC0) == 0x80) {
            u = ((unsigned long)(c & 0x0F) << 12) |
                ((unsigned long)((unsigned char)str[i+1] & 0x3F) << 6) |
                ((unsigned char)str[i+2] & 0x3F);
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < len &&
                   ((unsigned char)str[i+1] & 0xC0) == 0x80 &&
                   ((unsigned char)str[i+2] & 0xC0) == 0x80 &&
                   ((unsigned char)str[i+3] & 0xC0) == 0x80) {
            u = ((unsigned long)(c & 0x07) << 18) |
                ((unsigned long)((unsigned char)str[i+1] & 0x3F) << 12) |
                ((unsigned long)((unsigned char)str[i+2] & 0x3F) << 6) |
                ((unsigned char)str[i+3] & 0x3F);
            i += 4;
        } else {
            u = 0xFFFD; i++;
        }
        if (u > 0xFFFF) u = '?';
        out[n].byte1 = (unsigned char)((u >> 8) & 0xFF);
        out[n].byte2 = (unsigned char)(u & 0xFF);
        n++;
    }
    return n;
}

/* Pomocnicze: szerokosc tekstu UTF-8 w pikselach (przez UCS-2). */
static int text_width_utf8(UiCtx *ctx, const char *text, int len) {
    XChar2b buf[1024];
    int nc = utf8_to_ucs2(text, len, buf, 1024);
    return XTextWidth16(ctx->font, buf, nc);
}

/* Pomocnicze: rysuje tekst UTF-8 na backbufferze w punkcie (x, baseline). */
static void draw_string_utf8(UiCtx *ctx, int x, int y,
                              const char *text, int len) {
    XChar2b buf[1024];
    int nc = utf8_to_ucs2(text, len, buf, 1024);
    XSetFont(ctx->dpy, ctx->gc, ctx->font->fid);
    XDrawString16(ctx->dpy, ctx->backbuf, ctx->gc, x, y, buf, nc);
}

/* out = kolor w polowie drogi miedzy a i b (srednia RGB), zaalokowany w
 * domyslnej colormapie - zwalniany razem z reszta w free_theme_colors */
static void mix_color(UiCtx *ctx, const XColor *a, const XColor *b, XColor *out) {
    Colormap cmap = DefaultColormap(ctx->dpy, ctx->screen);

    out->red = (unsigned short)(((unsigned)a->red + b->red) / 2);
    out->green = (unsigned short)(((unsigned)a->green + b->green) / 2);
    out->blue = (unsigned short)(((unsigned)a->blue + b->blue) / 2);
    out->flags = DoRed | DoGreen | DoBlue;
    if (XAllocColor(ctx->dpy, cmap, out)) return;
    /* pelna colormapa: kopia b z WLASNA referencja (ten sam, juz
     * zaalokowany kolor), zeby XFreeColors w free_theme_colors nie
     * zwolnil b dwa razy */
    *out = *b;
    XAllocColor(ctx->dpy, cmap, out);
}

/* Czyta background/foreground/activeBackground/uiFont/windowMargin/boxPadding/cornerRadius
 * oraz wezsze kategorie kolorow z bazy zasobow X (patrz komentarz
 * w oryginale - te same zasoby, ta sama logika fallbackow).
 * Roznica vs galaz master: uiFont to XLFD lub alias bitmapowy
 * (np. "-misc-fixed-medium-r-normal--13-*-*-*-*-*-iso10646-1"),
 * NIE wzorzec fontconfig - ladowany przez XLoadQueryFont, nie Xft. */
static void init_theme(UiCtx *ctx, const char *fallback_fontname) {
    const char *bg_hex = "#ffffff";
    const char *fg_hex = "#000000";
    const char *accent_hex = "#3366cc";
    const char *box_bg_hex;
    const char *button_bg_hex;
    const char *icon_fg_hex;
    const char *line_fg_hex;
    const char *bar_active_bg_hex;
    const char *bar_inactive_bg_hex;
    const char *font_name = fallback_fontname;
    char font_buf[256];
    const char *bold_name = NULL;
    char bold_buf[256];
    int window_margin = 8;
    int box_padding = 6;
    int corner_radius = 0;
    int bevel = 0;
    const char *line_hl_hex;

    XrmInitialize();
    char *rms = XResourceManagerString(ctx->dpy);
    XrmDatabase db = rms ? XrmGetStringDatabase(rms) : NULL;

    if (db) {
        char *type;
        XrmValue value;

        if (XrmGetResource(db, "background", "Background", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr)
            bg_hex = value.addr;

        if (XrmGetResource(db, "foreground", "Foreground", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr)
            fg_hex = value.addr;

        if (XrmGetResource(db, "activeBackground", "ActiveBackground", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr)
            accent_hex = value.addr;

        if (XrmGetResource(db, "uiFont", "UiFont", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr)
            font_name = copy_trimmed(font_buf, sizeof(font_buf), value.addr);

        if (XrmGetResource(db, "uiBoldFont", "UiBoldFont", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr)
            bold_name = copy_trimmed(bold_buf, sizeof(bold_buf), value.addr);

        if (XrmGetResource(db, "windowMargin", "WindowMargin", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr) {
            int v = atoi(value.addr);
            if (v >= 0) window_margin = v;
        }

        if (XrmGetResource(db, "boxPadding", "BoxPadding", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr) {
            int v = atoi(value.addr);
            if (v > UI_MAX_BOX_PADDING) v = UI_MAX_BOX_PADDING;
            if (v >= 0) box_padding = v;
        }

        if (XrmGetResource(db, "cornerRadius", "CornerRadius", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr) {
            int v = atoi(value.addr);
            if (v > UI_MAX_CORNER_RADIUS) v = UI_MAX_CORNER_RADIUS;
            if (v > 0) corner_radius = v;
        }

        if (XrmGetResource(db, "borderStyle", "BorderStyle", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr) {
            char style[8];
            bevel = strcmp(copy_trimmed(style, sizeof(style), value.addr), "3d") == 0;
        }
    }
    ctx->window_margin = window_margin;
    ctx->box_padding = box_padding;
    ctx->corner_radius = corner_radius;
    ctx->bevel = bevel;

    box_bg_hex = bg_hex;
    button_bg_hex = bg_hex;
    icon_fg_hex = fg_hex;
    line_fg_hex = fg_hex;

    if (db) {
        char *type;
        XrmValue value;

        if (XrmGetResource(db, "boxBackground", "BoxBackground", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr)
            box_bg_hex = value.addr;

        if (XrmGetResource(db, "buttonBackground", "ButtonBackground", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr)
            button_bg_hex = value.addr;

        if (XrmGetResource(db, "iconForeground", "IconForeground", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr)
            icon_fg_hex = value.addr;

        if (XrmGetResource(db, "lineForeground", "LineForeground", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr)
            line_fg_hex = value.addr;
    }

    line_hl_hex = line_fg_hex;
    if (db) {
        char *type;
        XrmValue value;

        if (XrmGetResource(db, "lineHighlight", "LineHighlight", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr)
            line_hl_hex = value.addr;
    }

    bar_active_bg_hex = accent_hex;
    bar_inactive_bg_hex = box_bg_hex;

    const char *input_bg_hex = bg_hex;
    const char *header_bg_hex = "#f6cccc";
    const char *box_info_bg_hex = box_bg_hex;
    const char *mark_fg_hex = "#cc0000";

    if (db) {
        char *type;
        XrmValue value;

        if (XrmGetResource(db, "activeBarBg", "ActiveBarBg", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr)
            bar_active_bg_hex = value.addr;

        if (XrmGetResource(db, "inactiveBarBg", "InactiveBarBg", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr)
            bar_inactive_bg_hex = value.addr;

        if (XrmGetResource(db, "inputBg", "InputBg", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr)
            input_bg_hex = value.addr;

        if (XrmGetResource(db, "boxInfoBackground", "BoxInfoBackground", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr)
            box_info_bg_hex = value.addr;

        if (XrmGetResource(db, "headerBackground", "HeaderBackground", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr)
            header_bg_hex = value.addr;

        if (XrmGetResource(db, "markForeground", "MarkForeground", &type, &value) &&
            type && strcmp(type, "String") == 0 && value.addr)
            mark_fg_hex = value.addr;
    }

    ui_color(ctx, bg_hex, &ctx->bg);
    ui_color(ctx, fg_hex, &ctx->fg);
    ui_color(ctx, accent_hex, &ctx->accent);
    ui_color(ctx, box_bg_hex, &ctx->box_bg);
    ui_color(ctx, button_bg_hex, &ctx->button_bg);
    ui_color(ctx, icon_fg_hex, &ctx->icon_fg);
    ui_color(ctx, line_fg_hex, &ctx->line_fg);
    ui_color(ctx, line_hl_hex, &ctx->line_hl);
    ui_color(ctx, bar_active_bg_hex, &ctx->bar_active_bg);
    ui_color(ctx, bar_inactive_bg_hex, &ctx->bar_inactive_bg);
    ui_color(ctx, input_bg_hex, &ctx->input_bg);
    ui_color(ctx, header_bg_hex, &ctx->header_bg);
    ui_color(ctx, box_info_bg_hex, &ctx->box_info_bg);
    ui_color(ctx, mark_fg_hex, &ctx->mark_fg);

    ctx->font_regular = ui_open_font(ctx, font_name);
    if (!ctx->font_regular && font_name != fallback_fontname) {
        font_name = fallback_fontname;
        ctx->font_regular = ui_open_font(ctx, font_name);
    }

    if (ctx->font_regular) {
        open_bold_font(ctx, bold_name, font_name);
        ctx->font = ctx->font_regular;
        compute_font_metrics(ctx);
    }

    if (db) XrmDestroyDatabase(db);
}

static int (*ui_prev_xerror_handler)(Display *, XErrorEvent *) = NULL;

static int ui_xerror(Display *dpy, XErrorEvent *ee) {
    if (ee->request_code == X_SetInputFocus && ee->error_code == BadMatch)
        return 0;
    if (ui_prev_xerror_handler) return ui_prev_xerror_handler(dpy, ee);
    return 0;
}

static void free_theme_colors(UiCtx *ctx) {
    Colormap cmap = DefaultColormap(ctx->dpy, ctx->screen);
    unsigned long pixels[14 + UI_MAX_MIX_CACHE];
    pixels[0] = ctx->fg.pixel;
    pixels[1] = ctx->bg.pixel;
    pixels[2] = ctx->accent.pixel;
    pixels[3] = ctx->box_bg.pixel;
    pixels[4] = ctx->button_bg.pixel;
    pixels[5] = ctx->icon_fg.pixel;
    pixels[6] = ctx->line_fg.pixel;
    pixels[7] = ctx->bar_active_bg.pixel;
    pixels[8] = ctx->bar_inactive_bg.pixel;
    pixels[9] = ctx->input_bg.pixel;
    pixels[10] = ctx->line_hl.pixel;
    pixels[11] = ctx->header_bg.pixel;
    pixels[12] = ctx->box_info_bg.pixel;
    pixels[13] = ctx->mark_fg.pixel;
    for (int i = 0; i < ctx->mix_count; i++)
        pixels[14 + i] = ctx->mix_cache[i].out.pixel;
    XFreeColors(ctx->dpy, cmap, pixels, 14 + ctx->mix_count, 0);
    ctx->mix_count = 0;
}

UiCtx *ui_init(Display *dpy, Window win, GC gc, const char *fontname, int w, int h) {
    UiCtx *ctx = calloc(1, sizeof(UiCtx));
    if (!ctx) return NULL;

    if (!ui_prev_xerror_handler)
        ui_prev_xerror_handler = XSetErrorHandler(ui_xerror);

    ctx->dpy = dpy;
    ctx->win = win;
    ctx->gc = gc;
    ctx->screen = DefaultScreen(dpy);

    init_theme(ctx, fontname);
    if (!ctx->font) {
        /* init_theme() alokuje 9 kolorow z palety serwera X (XAllocColor)
         * PRZED probą otwarcia fontu - bez tego zwolnienia kazdy nieudany
         * ui_init (np. zly fontname bez dzialajacego fallbacku) wyciekalby
         * je na stale w colormapie. */
        free_theme_colors(ctx);
        free(ctx);
        return NULL;
    }

    ui_resize(ctx, w, h);
    ctx->text_cursor = XCreateFontCursor(dpy, XC_xterm);
    ctx->busy_cursor = XCreateFontCursor(dpy, XC_watch);

    return ctx;
}

void ui_destroy(UiCtx *ctx) {
    if (!ctx) return;
    free_theme_colors(ctx);
    if (ctx->font_bold && ctx->font_bold != ctx->font_regular)
        XFreeFont(ctx->dpy, ctx->font_bold);
    if (ctx->font_regular) XFreeFont(ctx->dpy, ctx->font_regular);
    if (ctx->backbuf) XFreePixmap(ctx->dpy, ctx->backbuf);
    if (ctx->icon_bm) XFreePixmap(ctx->dpy, ctx->icon_bm);
    if (ctx->text_cursor) XFreeCursor(ctx->dpy, ctx->text_cursor);
    if (ctx->busy_cursor) XFreeCursor(ctx->dpy, ctx->busy_cursor);
    if (ctx->xic) XDestroyIC(ctx->xic);
    if (ctx->xim) XCloseIM(ctx->xim);
    free(ctx);
}

void ui_resize(UiCtx *ctx, int w, int h) {
    if (ctx->backbuf && w == ctx->buf_w && h == ctx->buf_h) return;
    if (w <= 0 || h <= 0) return;
    if (ctx->backbuf) XFreePixmap(ctx->dpy, ctx->backbuf);
    ctx->backbuf = XCreatePixmap(ctx->dpy, ctx->win, w, h, DefaultDepth(ctx->dpy, ctx->screen));
    ctx->buf_w = w;
    ctx->buf_h = h;
}

int ui_color(UiCtx *ctx, const char *name, XColor *out) {
    Colormap cmap = DefaultColormap(ctx->dpy, ctx->screen);
    if (!XParseColor(ctx->dpy, cmap, name, out)) return 0;
    return XAllocColor(ctx->dpy, cmap, out);
}

const XColor *ui_theme_fg(UiCtx *ctx) { return &ctx->fg; }
const XColor *ui_theme_bg(UiCtx *ctx) { return &ctx->bg; }
const XColor *ui_theme_accent(UiCtx *ctx) { return &ctx->accent; }
const XColor *ui_theme_box_bg(UiCtx *ctx) { return &ctx->box_bg; }
const XColor *ui_theme_button_bg(UiCtx *ctx) { return &ctx->button_bg; }
const XColor *ui_theme_icon_fg(UiCtx *ctx) { return &ctx->icon_fg; }
const XColor *ui_theme_line_fg(UiCtx *ctx) { return &ctx->line_fg; }
const XColor *ui_theme_bar_active_bg(UiCtx *ctx) { return &ctx->bar_active_bg; }
const XColor *ui_theme_bar_inactive_bg(UiCtx *ctx) { return &ctx->bar_inactive_bg; }
const XColor *ui_theme_input_bg(UiCtx *ctx) { return &ctx->input_bg; }
const XColor *ui_theme_box_info_bg(UiCtx *ctx) { return &ctx->box_info_bg; }

int ui_window_margin(UiCtx *ctx) { return ctx->window_margin; }
int ui_box_padding(UiCtx *ctx) { return ctx->box_padding; }

void ui_feed_event(UiCtx *ctx, XEvent *ev) {
    /* XIM dopiero przy pierwszym klawiszu do aktywnego ui_textbox: lokalna
     * metoda wejscia wczytuje tablice Compose locale (~1-1.5 MB sterty na
     * cale zycie procesu), a bez pola tekstowego wystarcza XLookupString */
    if (ev->type == KeyPress && ctx->focused && !ctx->xim_tried) {
        ctx->xim_tried = 1;
        if (!setlocale(LC_CTYPE, ""))
            setlocale(LC_CTYPE, "UTF-8");
        XSetLocaleModifiers("");
        ctx->xim = XOpenIM(ctx->dpy, NULL, NULL, NULL);
        if (ctx->xim) {
            ctx->xic = XCreateIC(ctx->xim,
                                  XNInputStyle, XIMPreeditNothing | XIMStatusNothing,
                                  XNClientWindow, ctx->win,
                                  XNFocusWindow, ctx->win,
                                  NULL);
        }
    }

    if (ctx->xic && XFilterEvent(ev, None))
        return;

    switch (ev->type) {
    case MotionNotify:
        ctx->mx = ev->xmotion.x;
        ctx->my = ev->xmotion.y;
        break;
    case ButtonPress:
        ctx->mx = ev->xbutton.x;
        ctx->my = ev->xbutton.y;
        ctx->mouse_down = 1;
        break;
    case ButtonRelease:
        ctx->mx = ev->xbutton.x;
        ctx->my = ev->xbutton.y;
        if (ctx->mouse_down) ctx->mouse_clicked = 1;
        ctx->mouse_down = 0;
        break;
    case KeyPress: {
        char text[16];
        KeySym sym = NoSymbol;
        int n;
        if (ctx->xic) {
            Status status = 0;
            n = Xutf8LookupString(ctx->xic, &ev->xkey, text, (int)sizeof(text) - 1, &sym, &status);
            if (status == XBufferOverflow) n = 0;
        } else {
            n = XLookupString(&ev->xkey, text, (int)sizeof(text) - 1, &sym, NULL);
        }
        if (n < 0) n = 0;
        text[n] = 0;
        ctx->key_sym = sym;
        memcpy(ctx->key_utf8, text, n + 1);
        ctx->key_utf8_len = n;
        ctx->key_pending = 1;
        break;
    }
    default:
        break;
    }
}

void ui_begin_frame(UiCtx *ctx) {
    ctx->font = ctx->font_regular; /* zapomniany ui_set_bold nie przechodzi na kolejna klatke */
    ctx->want_text_cursor = 0;
    XSetForeground(ctx->dpy, ctx->gc, ctx->bg.pixel);
    XFillRectangle(ctx->dpy, ctx->backbuf, ctx->gc, 0, 0, ctx->buf_w, ctx->buf_h);
}

static void draw_window_frame(UiCtx *ctx);

void ui_set_window_frame(UiCtx *ctx, int on) {
    ctx->no_window_frame = !on;
}

/* XDefineCursor tylko przy zmianie; None = kursor dziedziczony po rodzicu */
static void apply_cursor(UiCtx *ctx) {
    Cursor c = ctx->busy ? ctx->busy_cursor
             : ctx->want_text_cursor ? ctx->text_cursor : None;

    if (c != ctx->cursor_shown) {
        XDefineCursor(ctx->dpy, ctx->win, c);
        ctx->cursor_shown = c;
    }
}

void ui_set_busy(UiCtx *ctx, int on) {
    ctx->busy = on != 0;
    apply_cursor(ctx);
    XFlush(ctx->dpy); /* widoczne od razu, takze przed blokujaca praca */
}

void ui_end_frame(UiCtx *ctx) {
    draw_window_frame(ctx);
    apply_cursor(ctx);
    XCopyArea(ctx->dpy, ctx->backbuf, ctx->win, ctx->gc, 0, 0, ctx->buf_w, ctx->buf_h, 0, 0);
    XFlush(ctx->dpy);
    ctx->mouse_clicked = 0;
    ctx->key_pending = 0;
}

void ui_fill_rect(UiCtx *ctx, UiRect r, const XColor *c) {
    XSetForeground(ctx->dpy, ctx->gc, c->pixel);
    XFillRectangle(ctx->dpy, ctx->backbuf, ctx->gc, r.x, r.y, r.w, r.h);
}

static void fill_row(UiCtx *ctx, int x, int y, int w) {
    if (w > 0) XFillRectangle(ctx->dpy, ctx->backbuf, ctx->gc, x, y, w, 1);
}

/* prosty obrys: gora+lewo kolorem tl, dol+prawo kolorem br; kazdy
 * piksel-pas i jest skracany o i, wiec rogi prawy-gorny/lewy-dolny dziela
 * sie po przekatnej (jak bevel w Motif/Xaw) */
static void draw_frame_rect(UiCtx *ctx, UiRect r, int t,
                            const XColor *tl, const XColor *br) {
    if (t <= 0 || r.w <= 0 || r.h <= 0) return;
    if (2 * t > r.w) t = r.w / 2;
    if (2 * t > r.h) t = r.h / 2;
    if (t <= 0) {
        ui_fill_rect(ctx, r, tl);
        return;
    }
    XSetForeground(ctx->dpy, ctx->gc, br->pixel);
    for (int i = 0; i < t; i++) {
        fill_row(ctx, r.x + i, r.y + r.h - 1 - i, r.w - i);
        XFillRectangle(ctx->dpy, ctx->backbuf, ctx->gc, r.x + r.w - 1 - i, r.y + i, 1, r.h - i);
    }
    XSetForeground(ctx->dpy, ctx->gc, tl->pixel);
    for (int i = 0; i < t; i++) {
        fill_row(ctx, r.x, r.y + i, r.w - 1 - i);
        XFillRectangle(ctx->dpy, ctx->backbuf, ctx->gc, r.x + i, r.y, 1, r.h - 1 - i);
    }
}

void ui_draw_border(UiCtx *ctx, UiRect r, int t, const XColor *c) {
    draw_frame_rect(ctx, r, t, c, c);
}

/* Zaokraglone rogi: liczone recznie wiersz po wierszu (kazdy wiersz
 * rogu = jeden XFillRectangle, lustrzany gora/dol i lewo/prawo) zamiast
 * XFillArc, ktory male luki rasteryzuje niesymetrycznie (przesuniecie o
 * pol piksela w prawo/dol - prawy dolny rog wychodzil prawie kwadratowy).
 * Bez nowych buforow/zasobow X - tylko kilka zadan wiecej na prostokat. */

/* wciecie (px) wiersza dy (0 = skrajny) rogu o promieniu rad: najmniejsze
 * i, dla ktorego srodek piksela (i, dy) lezy w okregu - w polpikselach
 * (x2), zeby obejsc sie bez sqrt/-lm */
static int corner_inset(int rad, int dy) {
    int ry = 2 * (rad - dy) - 1;
    int i;

    for (i = 0; i < rad; i++) {
        int rx = 2 * (rad - i) - 1;
        if (rx * rx + ry * ry <= 4 * rad * rad)
            break;
    }
    return i;
}

/* promien z motywu przyciety do 1/3 krotszego boku - male elementy
 * (checkbox, kwadraciki ui_segment_meter) maja lekko zaokraglone rogi
 * zamiast zamieniac sie w kolka */
static int effective_radius(UiCtx *ctx, UiRect r) {
    int side = r.w < r.h ? r.w : r.h;
    int rad = ctx->corner_radius;

    if (rad > side / 3) rad = side / 3;
    return rad;
}

/* wiersz y wewnatrz r od x0 (wzgledem r.x) o szerokosci w, wraz z
 * lustrzanym wierszem od dolu */
static void fill_mirrored_rows(UiCtx *ctx, UiRect r, int dy, int x0, int w) {
    if (w <= 0) return;
    XFillRectangle(ctx->dpy, ctx->backbuf, ctx->gc, r.x + x0, r.y + dy, w, 1);
    XFillRectangle(ctx->dpy, ctx->backbuf, ctx->gc, r.x + x0, r.y + r.h - 1 - dy, w, 1);
}

/* lewe w px zaokraglonego prostokata r (promien liczony z CALEGO r) -
 * wypelnienie ui_meter_color: waski pasek (np. 2% RAM) dostaje rogi
 * samego paska, zamiast wlasnego, przycietego do ~0 promienia i
 * wystawania poza zaokraglony rog obrysu */
static void fill_round_rect_left(UiCtx *ctx, UiRect r, int w, const XColor *c) {
    int rad, dy;

    if (w > r.w) w = r.w;
    if (w <= 0 || r.h <= 0) return;
    rad = effective_radius(ctx, r);
    if (rad < 1) {
        ui_fill_rect(ctx, (UiRect){ r.x, r.y, w, r.h }, c);
        return;
    }
    XSetForeground(ctx->dpy, ctx->gc, c->pixel);
    XFillRectangle(ctx->dpy, ctx->backbuf, ctx->gc, r.x, r.y + rad, w, r.h - 2 * rad);
    for (dy = 0; dy < rad; dy++) {
        int in = corner_inset(rad, dy);
        int end = r.w - in < w ? r.w - in : w;
        fill_mirrored_rows(ctx, r, dy, in, end - in);
    }
}

void ui_fill_round_rect(UiCtx *ctx, UiRect r, const XColor *c) {
    fill_round_rect_left(ctx, r, r.w, c);
}

/* pierscien miedzy zewnetrznym zaokraglonym prostokatem (promien rad) a
 * wewnetrznym, wsunietym o t (promien rad - t, ten sam srodek luku).
 * Gorne rogi + lewy bok kolorem tl, dolne rogi + prawy bok kolorem br
 * (dwa przebiegi = dwa XSetForeground, nie jeden na wiersz). */
static void draw_round_frame(UiCtx *ctx, UiRect r, int t,
                             const XColor *tl, const XColor *br) {
    int rad, top;

    if (t <= 0 || r.w <= 0 || r.h <= 0) return;
    rad = effective_radius(ctx, r);
    if (rad < 1) {
        draw_frame_rect(ctx, r, t, tl, br);
        return;
    }
    if (2 * t >= r.w || 2 * t >= r.h) {
        ui_fill_round_rect(ctx, r, tl);
        return;
    }
    top = rad > t ? rad : t;
    for (int pass = 0; pass < 2; pass++) {
        XSetForeground(ctx->dpy, ctx->gc, pass ? br->pixel : tl->pixel);
        for (int dy = 0; dy < top; dy++) {
            int y = pass ? r.y + r.h - 1 - dy : r.y + dy;
            int oi = dy < rad ? corner_inset(rad, dy) : 0;
            int ii, ir, idy;

            if (dy < t) {
                fill_row(ctx, r.x + oi, y, r.w - 2 * oi);
                continue;
            }
            ir = rad - t;
            idy = dy - t;
            ii = t + ((ir > 0 && idy < ir) ? corner_inset(ir, idy) : 0);
            fill_row(ctx, r.x + oi, y, ii - oi);
            fill_row(ctx, r.x + r.w - ii, y, ii - oi);
        }
        if (r.h - 2 * top > 0)
            XFillRectangle(ctx->dpy, ctx->backbuf, ctx->gc,
                           pass ? r.x + r.w - t : r.x, r.y + top, t, r.h - 2 * top);
    }
}

void ui_draw_round_border(UiCtx *ctx, UiRect r, int t, const XColor *c) {
    draw_round_frame(ctx, r, t, c, c);
}

/* kolory obrysu: plasko (borderStyle != 3d) oba = line; w 3D line to
 * ciemna czesc, line_hl jasna - wklesly (sunken) ma ciemna gore/lewo,
 * wypukly odwrotnie */
static void bevel_colors(UiCtx *ctx, const XColor *line, int sunken,
                         const XColor **tl, const XColor **br) {
    *tl = line;
    *br = line;
    if (!ctx->bevel) return;
    if (sunken) *br = &ctx->line_hl;
    else *tl = &ctx->line_hl;
}

void ui_draw_bevel(UiCtx *ctx, UiRect r, int t, const XColor *line, int sunken) {
    const XColor *tl, *br;

    bevel_colors(ctx, line, sunken, &tl, &br);
    draw_round_frame(ctx, r, t, tl, br);
}

/* kolor w pol drogi miedzy a i b: alokowany (XAllocColor = round-trip do
 * serwera) tylko przy pierwszym uzyciu danej pary, potem z mix_cache -
 * stala tablica w UiCtx, zwalniana w free_theme_colors. NULL = cache
 * pelny (wewnetrzny obrys wtedy po prostu sie nie rysuje). */
static const XColor *mixed_color(UiCtx *ctx, const XColor *a, const XColor *b) {
    UiMixEntry *e;

    for (int i = 0; i < ctx->mix_count; i++) {
        e = &ctx->mix_cache[i];
        if (e->a == a->pixel && e->b == b->pixel) return &e->out;
    }
    if (ctx->mix_count >= UI_MAX_MIX_CACHE) return NULL;
    e = &ctx->mix_cache[ctx->mix_count++];
    e->a = a->pixel;
    e->b = b->pixel;
    mix_color(ctx, a, b, &e->out);
    return &e->out;
}

/* drugi, wewnetrzny obrys 3D (tylko borderStyle: 3d): 1 px tuz pod
 * obrysem grubosci t prostokata r, kolory w pol drogi miedzy kolorami
 * zewnetrznego obrysu (bevel_colors) a tlem fill - lagodniejsze
 * przejscie. Promien zmniejszony o t, zeby luk przylegal do wewnetrznej
 * krawedzi zewnetrznego pierscienia. */
void ui_draw_inner_bevel(UiCtx *ctx, UiRect r, int t, const XColor *line,
                         const XColor *fill, int sunken) {
    UiRect in = { r.x + t, r.y + t, r.w - 2 * t, r.h - 2 * t };
    const XColor *tl, *br, *mtl, *mbr;
    int saved = ctx->corner_radius;
    int rad = effective_radius(ctx, r) - t;

    if (!ctx->bevel || in.w < 4 || in.h < 4) return;
    bevel_colors(ctx, line, sunken, &tl, &br);
    mtl = mixed_color(ctx, tl, fill);
    mbr = mixed_color(ctx, br, fill);
    if (!mtl || !mbr) return;
    ctx->corner_radius = rad > 0 ? rad : 0;
    draw_round_frame(ctx, in, 1, mtl, mbr);
    ctx->corner_radius = saved;
}

void ui_draw_groove(UiCtx *ctx, UiRect r, int t, const XColor *line, const XColor *fill) {
    UiRect in = { r.x + t, r.y + t, r.w - 2 * t, r.h - 2 * t };

    ui_draw_bevel(ctx, r, t, line, 1);
    /* plasko druga ramka podwoilaby grubosc obrysu - rowek tylko w 3D */
    if (!ctx->bevel || t <= 0) return;
    ui_draw_bevel(ctx, in, t, line, 0);
    ui_draw_inner_bevel(ctx, in, t, line, fill, 0);
}

/* tylko "borderStyle: 3d": wypukly (raised) obrys calego okna, prostokatny (bez cornerRadius - rogi
 * okna sa proste), na krawedzi backbuffera - kolory jak ui_draw_bevel.
 * Wolany z ui_end_frame tuz przed XCopyArea, wiec nic go nie zamaluje. */
static void draw_window_frame(UiCtx *ctx) {
    UiRect r = { 0, 0, ctx->buf_w, ctx->buf_h };
    const XColor *tl, *br;

    if (ctx->no_window_frame || !ctx->bevel) return;
    bevel_colors(ctx, &ctx->line_fg, 0, &tl, &br);
    draw_frame_rect(ctx, r, UI_WINDOW_FRAME_W, tl, br);
}

void ui_draw_line(UiCtx *ctx, int x1, int y1, int x2, int y2, int thickness, const XColor *c) {
    if (thickness < 1) thickness = 1;
    XSetForeground(ctx->dpy, ctx->gc, c->pixel);
    XSetLineAttributes(ctx->dpy, ctx->gc, thickness, LineSolid, CapButt, JoinMiter);
    XDrawLine(ctx->dpy, ctx->backbuf, ctx->gc, x1, y1, x2, y2);
    XSetLineAttributes(ctx->dpy, ctx->gc, 0, LineSolid, CapButt, JoinMiter);
}

void ui_fill_circle(UiCtx *ctx, int cx, int cy, int radius, const XColor *c) {
    if (radius < 1) return;
    XSetForeground(ctx->dpy, ctx->gc, c->pixel);
    XFillArc(ctx->dpy, ctx->backbuf, ctx->gc, cx - radius, cy - radius,
             2 * radius, 2 * radius, 0, 360 * 64);
}

void ui_draw_circle(UiCtx *ctx, int cx, int cy, int radius, int thickness, const XColor *c) {
    if (radius < 1) return;
    if (thickness < 1) thickness = 1;
    XSetForeground(ctx->dpy, ctx->gc, c->pixel);
    XSetLineAttributes(ctx->dpy, ctx->gc, thickness, LineSolid, CapButt, JoinMiter);
    XDrawArc(ctx->dpy, ctx->backbuf, ctx->gc, cx - radius, cy - radius,
             2 * radius, 2 * radius, 0, 360 * 64);
    XSetLineAttributes(ctx->dpy, ctx->gc, 0, LineSolid, CapButt, JoinMiter);
}

void ui_fill_triangle(UiCtx *ctx, int x0, int y0, int x1, int y1, int x2, int y2, const XColor *c) {
    XPoint pts[3];

    pts[0].x = (short) x0; pts[0].y = (short) y0;
    pts[1].x = (short) x1; pts[1].y = (short) y1;
    pts[2].x = (short) x2; pts[2].y = (short) y2;
    XSetForeground(ctx->dpy, ctx->gc, c->pixel);
    XFillPolygon(ctx->dpy, ctx->backbuf, ctx->gc, pts, 3, Convex, CoordModeOrigin);
}

void ui_fill_polygon(UiCtx *ctx, const XPoint *pts, int n, const XColor *c) {
    if (n < 3) return;
    XSetForeground(ctx->dpy, ctx->gc, c->pixel);
    /* Xlib nie modyfikuje punktow, ale prototyp nie ma const */
    XFillPolygon(ctx->dpy, ctx->backbuf, ctx->gc, (XPoint *) pts, n,
                 Complex, CoordModeOrigin);
}

void ui_draw_polyline(UiCtx *ctx, const XPoint *pts, int n, int closed, const XColor *c) {
    if (n < 2) return;
    XSetForeground(ctx->dpy, ctx->gc, c->pixel);
    XDrawLines(ctx->dpy, ctx->backbuf, ctx->gc, (XPoint *) pts, n, CoordModeOrigin);
    if (closed && n > 2)
        XDrawLine(ctx->dpy, ctx->backbuf, ctx->gc, pts[n - 1].x, pts[n - 1].y,
                  pts[0].x, pts[0].y);
}

/* plaski, ostry trojkat fg wysrodkowany w r (m = krotszy bok): dlugosc
 * od podstawy do czubka 3/5 m, podstawa 1/2 m - wyzszy niz szeroki,
 * zeby wygladal jak grot strzalki, nie trojkat rownoboczny; h = polowa
 * dlugosci (odleglosc podstawy/czubka od srodka), b = polowa podstawy */
void ui_draw_arrow(UiCtx *ctx, UiRect r, int dir) {
    int m = (r.w < r.h) ? r.w : r.h;
    int cx = r.x + r.w / 2;
    int cy = r.y + r.h / 2;
    int h = (m * 3) / 10;
    int b = m / 4;

    if (h < 1 || b < 1) return;
    switch (dir) {
    case UI_ARROW_UP:
        ui_fill_triangle(ctx, cx - b, cy + h, cx + b, cy + h, cx, cy - h, &ctx->fg);
        break;
    case UI_ARROW_DOWN:
        ui_fill_triangle(ctx, cx - b, cy - h, cx + b, cy - h, cx, cy + h, &ctx->fg);
        break;
    case UI_ARROW_LEFT:
        ui_fill_triangle(ctx, cx + h, cy - b, cx + h, cy + b, cx - h, cy, &ctx->fg);
        break;
    case UI_ARROW_RIGHT:
        ui_fill_triangle(ctx, cx - h, cy - b, cx - h, cy + b, cx + h, cy, &ctx->fg);
        break;
    }
}

/* plaski, szeroki trojkat fg wysrodkowany w r (s = 1/3 krotszego boku):
 * podstawa 2s, wysokosc s; h = odleglosc podstawy/czubka od srodka */
void ui_draw_dropdown_arrow(UiCtx *ctx, UiRect r, int dir) {
    int s = ((r.w < r.h) ? r.w : r.h) / 3;
    int cx = r.x + r.w / 2;
    int cy = r.y + r.h / 2;
    int h = s / 2;

    if (s < 1) return;
    if (dir == UI_ARROW_UP)
        ui_fill_triangle(ctx, cx - s, cy + h, cx + s, cy + h, cx, cy - h, &ctx->fg);
    else
        ui_fill_triangle(ctx, cx - s, cy - h, cx + s, cy - h, cx, cy + h, &ctx->fg);
}

void ui_draw_pixmap(UiCtx *ctx, UiRect r, Pixmap p) {
    if (r.w <= 0 || r.h <= 0) return;
    XCopyArea(ctx->dpy, p, ctx->backbuf, ctx->gc, 0, 0, (unsigned) r.w, (unsigned) r.h, r.x, r.y);
}

void ui_draw_bitmap(UiCtx *ctx, int x, int y, int w, int h, const unsigned char *bits, const XColor *c) {
    int stride = (w + 7) / 8;
    int row, col, run;

    for (row = 0; row < h; row++) {
        const unsigned char *line = bits + row * stride;

        for (col = 0; col < w; col = run) {
            if (!(line[col / 8] & (1 << (col % 8)))) {
                run = col + 1;
                continue;
            }
            for (run = col; run < w && (line[run / 8] & (1 << (run % 8))); run++)
                ;
            ui_fill_rect(ctx, (UiRect) { x + col, y + row, run - col, 1 }, c);
        }
    }
}

/* Dwie drogi naraz, bo menedzery okien czytaja rozne: _NET_WM_ICON (EWMH,
 * ARGB - ikona w kolorze icon_fg na przezroczystym tle) i WM_HINTS
 * icon_pixmap+icon_mask (ICCCM, 1-bit - ta sama bitmapa jako obraz i
 * maska). Bufor ARGB statyczny (bez malloc) - funkcja nie jest
 * reentrant, ale wolana tylko z watku glownego apki. Format 32 w Xlib to tablica long, niezaleznie od architektury. */
int ui_set_window_icon(UiCtx *ctx, int w, int h, const unsigned char *bits) {
    static long argb[2 + UI_ICON_MAX * UI_ICON_MAX];
    unsigned long rgb = ((unsigned long) (ctx->icon_fg.red >> 8) << 16) |
                        ((unsigned long) (ctx->icon_fg.green >> 8) << 8) |
                        (unsigned long) (ctx->icon_fg.blue >> 8);
    int stride = (w + 7) / 8, x, y;
    XWMHints *hints;
    Pixmap bm;

    if (w <= 0 || h <= 0 || w > UI_ICON_MAX || h > UI_ICON_MAX) return -1;
    argb[0] = w;
    argb[1] = h;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            argb[2 + y * w + x] = (bits[y * stride + x / 8] & (1 << (x % 8)))
                                  ? (long) (0xff000000UL | rgb) : 0;
    XChangeProperty(ctx->dpy, ctx->win, XInternAtom(ctx->dpy, "_NET_WM_ICON", False),
                    XA_CARDINAL, 32, PropModeReplace, (unsigned char *) argb, 2 + w * h);

    /* stara bitmapa zwalniana dopiero PO podaniu WM nowej - przy
     * ponownym wolaniu (zmiana ikony w trakcie dzialania) WM nigdy nie
     * widzi zwolnionego Pixmap */
    bm = XCreateBitmapFromData(ctx->dpy, ctx->win, (const char *) bits,
                               (unsigned) w, (unsigned) h);
    if (!bm) return -1;
    hints = XGetWMHints(ctx->dpy, ctx->win);
    if (!hints && !(hints = XAllocWMHints())) {
        XFreePixmap(ctx->dpy, bm);
        return -1;
    }
    hints->flags |= IconPixmapHint | IconMaskHint;
    hints->icon_pixmap = bm;
    hints->icon_mask = bm;
    XSetWMHints(ctx->dpy, ctx->win, hints);
    XFree(hints);
    if (ctx->icon_bm) XFreePixmap(ctx->dpy, ctx->icon_bm);
    ctx->icon_bm = bm;
    return 0;
}

/* Bez Xft - clip na GC dotyczy rowniez XDrawString16, wiec jeden
 * mechanizm wystarczy dla tekstu i grafiki. */
void ui_set_clip(UiCtx *ctx, UiRect r) {
    XRectangle rect;

    rect.x = (short) r.x; rect.y = (short) r.y;
    rect.width = (unsigned short) (r.w > 0 ? r.w : 0);
    rect.height = (unsigned short) (r.h > 0 ? r.h : 0);
    XSetClipRectangles(ctx->dpy, ctx->gc, 0, 0, &rect, 1, Unsorted);
    ctx->clip_rect = r;
    ctx->clip_active = 1;
}

void ui_clear_clip(UiCtx *ctx) {
    XSetClipMask(ctx->dpy, ctx->gc, None);
    ctx->clip_active = 0;
}

static UiRect rect_intersect(UiRect a, UiRect b) {
    int x0 = a.x > b.x ? a.x : b.x;
    int y0 = a.y > b.y ? a.y : b.y;
    int x1 = (a.x + a.w) < (b.x + b.w) ? (a.x + a.w) : (b.x + b.w);
    int y1 = (a.y + a.h) < (b.y + b.h) ? (a.y + a.h) : (b.y + b.h);
    UiRect r = { x0, y0, x1 - x0, y1 - y0 };
    return r;
}

static void label_clip_push(UiCtx *ctx, UiRect r, UiRect *prev_rect, int *prev_active) {
    *prev_rect = ctx->clip_rect;
    *prev_active = ctx->clip_active;
    ui_set_clip(ctx, *prev_active ? rect_intersect(r, *prev_rect) : r);
}

static void label_clip_pop(UiCtx *ctx, UiRect prev_rect, int prev_active) {
    if (prev_active)
        ui_set_clip(ctx, prev_rect);
    else
        ui_clear_clip(ctx);
}

static void draw_text_hcentered_fg(UiCtx *ctx, UiRect r, const char *text, const XColor *color) {
    int len = (int)strlen(text);
    int tw = text_width_utf8(ctx, text, len);
    int tx = r.x + (r.w - tw) / 2;
    int ty = r.y + (r.h + ctx->ascent - ctx->descent) / 2;
    UiRect prev_rect;
    int prev_active;
    label_clip_push(ctx, r, &prev_rect, &prev_active);
    XSetForeground(ctx->dpy, ctx->gc, color->pixel);
    draw_string_utf8(ctx, tx, ty, text, len);
    label_clip_pop(ctx, prev_rect, prev_active);
}

static void draw_text_hcentered(UiCtx *ctx, UiRect r, const char *text) {
    draw_text_hcentered_fg(ctx, r, text, &ctx->fg);
}

void ui_label_fg(UiCtx *ctx, UiRect r, const char *text, const XColor *color) {
    int ty = r.y + (r.h + ctx->ascent - ctx->descent) / 2;
    int len = (int)strlen(text);
    UiRect prev_rect;
    int prev_active;
    label_clip_push(ctx, r, &prev_rect, &prev_active);
    XSetForeground(ctx->dpy, ctx->gc, color->pixel);
    draw_string_utf8(ctx, r.x, ty, text, len);
    label_clip_pop(ctx, prev_rect, prev_active);
}

void ui_label_centered_fg(UiCtx *ctx, UiRect r, const char *text, const XColor *color) {
    draw_text_hcentered_fg(ctx, r, text, color);
}

void ui_label(UiCtx *ctx, UiRect r, const char *text) {
    ui_label_fg(ctx, r, text, &ctx->fg);
}

void ui_label_centered(UiCtx *ctx, UiRect r, const char *text) {
    draw_text_hcentered(ctx, r, text);
}

void ui_label_ellipsis(UiCtx *ctx, UiRect r, const char *text) {
    static const char ellipsis[] = "...";
    int len = (int)strlen(text);
    int ell_w;
    int lo, hi, mid, n;
    char buf[1024];

    /* fast path: tekst miesci sie bez obcinania */
    if (text_width_utf8(ctx, text, len) <= r.w) {
        ui_label_fg(ctx, r, text, &ctx->fg);
        return;
    }

    ell_w = text_width_utf8(ctx, ellipsis, 3);

    lo = 0;
    hi = len;
    n  = 0;
    while (lo <= hi) {
        int snap, tw;

        mid  = lo + (hi - lo) / 2;
        snap = mid;
        while (snap > 0 && ((unsigned char)text[snap] & 0xC0) == 0x80)
            snap--;
        tw = text_width_utf8(ctx, text, snap);
        if (tw + ell_w <= r.w) {
            n  = snap;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }

    if (n + 3 < (int)sizeof(buf)) {
        memcpy(buf, text, n);
        memcpy(buf + n, ellipsis, 4); /* 4 = len("...") + NUL */
        ui_label_fg(ctx, r, buf, &ctx->fg);
    } else {
        ui_label_fg(ctx, r, ellipsis, &ctx->fg);
    }
}

/* Ustawia biezacy font i zwraca poprzedni stan (1 = bold) - widgety
 * pogrubiajace wlasny tekst przywracaja nim stan ustawiony przez apke. */
int ui_set_bold(UiCtx *ctx, int on) {
    int was = ctx->font == ctx->font_bold && ctx->font_bold != ctx->font_regular;

    ctx->font = on ? ctx->font_bold : ctx->font_regular;
    return was;
}

void ui_label_kv(UiCtx *ctx, UiRect r, const char *text) {
    const char *colon = strchr(text, ':');
    int ty = r.y + (r.h + ctx->ascent - ctx->descent) / 2;
    int klen, kw, was;
    UiRect prev_rect;
    int prev_active;

    if (!colon) {
        ui_label(ctx, r, text);
        return;
    }
    klen = (int)(colon - text) + 1;
    label_clip_push(ctx, r, &prev_rect, &prev_active);
    XSetForeground(ctx->dpy, ctx->gc, ctx->fg.pixel);
    was = ui_set_bold(ctx, 1);
    kw = text_width_utf8(ctx, text, klen);
    draw_string_utf8(ctx, r.x, ty, text, klen);
    ui_set_bold(ctx, 0);
    draw_string_utf8(ctx, r.x + kw, ty, colon + 1, (int)strlen(colon + 1));
    ui_set_bold(ctx, was);
    label_clip_pop(ctx, prev_rect, prev_active);
}

int ui_text_width(UiCtx *ctx, const char *text) {
    return text_width_utf8(ctx, text, (int)strlen(text));
}

int ui_bold_text_width(UiCtx *ctx, const char *text) {
    int was = ui_set_bold(ctx, 1);
    int w = ui_text_width(ctx, text);

    ui_set_bold(ctx, was);
    return w;
}

int ui_button_width(UiCtx *ctx, const char *label) {
    return ui_bold_text_width(ctx, label) + 2 * UI_BTN_PAD;
}

int ui_line_height(UiCtx *ctx) {
    return ctx->ascent + ctx->descent;
}

int ui_button(UiCtx *ctx, UiRect r, const char *label) {
    int hover = point_in_rect(ctx, r);
    int sunken = hover && ctx->mouse_down;
    const XColor *fill = hover ? &ctx->accent : &ctx->button_bg;
    int was;

    ui_fill_round_rect(ctx, r, fill);
    ui_draw_bevel(ctx, r, 1, &ctx->line_fg, sunken);
    ui_draw_inner_bevel(ctx, r, 1, &ctx->line_fg, fill, sunken);
    was = ui_set_bold(ctx, 1);
    draw_text_hcentered(ctx, r, label);
    ui_set_bold(ctx, was);

    return hover && ctx->mouse_clicked;
}

int ui_arrow_button(UiCtx *ctx, UiRect r, int dir) {
    int hover = point_in_rect(ctx, r);
    int sunken = hover && ctx->mouse_down;

    ui_fill_round_rect(ctx, r, hover ? &ctx->accent : &ctx->button_bg);
    ui_draw_bevel(ctx, r, 1, &ctx->line_fg, sunken);
    ui_draw_arrow(ctx, r, dir);

    return hover && ctx->mouse_clicked;
}

void ui_header_cell(UiCtx *ctx, UiRect cell, int text_x, const char *label) {
    UiRect text_r = { text_x, cell.y, cell.x + cell.w - UI_CELL_PAD - text_x, cell.h };

    if (cell.w < 2 || cell.h < 2) return;
    ui_fill_rect(ctx, cell, &ctx->header_bg);
    if (ctx->bevel) {
        /* wypukla jak przycisk w spoczynku; jasna lewa krawedz nastepnej
         * komorki przykrywa ciemna prawa poprzedniej (zachodza o 1px),
         * a wewnetrzny obrys poprzedniej zostaje - razem rowek separatora */
        ui_draw_bevel(ctx, cell, 1, &ctx->line_fg, 0);
        ui_draw_inner_bevel(ctx, cell, 1, &ctx->line_fg, &ctx->header_bg, 0);
    } else {
        XSetForeground(ctx->dpy, ctx->gc, ctx->line_fg.pixel);
        XDrawRectangle(ctx->dpy, ctx->backbuf, ctx->gc, cell.x, cell.y,
                       (unsigned) (cell.w - 1), (unsigned) (cell.h - 1));
    }
    if (text_r.w > 0) {
        int was = ui_set_bold(ctx, 1);
        ui_label_ellipsis(ctx, text_r, label);
        ui_set_bold(ctx, was);
    }
}

void ui_meter(UiCtx *ctx, UiRect r, double frac, const char *label) {
    ui_meter_color(ctx, r, frac, label, &ctx->bar_active_bg);
}

void ui_meter_color(UiCtx *ctx, UiRect r, double frac, const char *label,
                    const XColor *fill) {
    ui_meter_split(ctx, r, frac, 1.0, label, fill);
}

/* fill wymieszany pol na pol z bialym (mixed_color - alokacja tylko raz na
 * dany fill); NULL przy pelnym mix_cache */
static const XColor *lighter_color(UiCtx *ctx, const XColor *fill) {
    XColor white;

    white.pixel = WhitePixel(ctx->dpy, ctx->screen);
    white.red = white.green = white.blue = 0xffff;
    white.flags = DoRed | DoGreen | DoBlue;
    return mixed_color(ctx, fill, &white);
}

void ui_meter_split(UiCtx *ctx, UiRect r, double frac, double split,
                    const char *label, const XColor *fill) {
    const XColor *light;

    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;

    ui_fill_round_rect(ctx, r, &ctx->bar_inactive_bg);

    /* najpierw caly pasek jasniejszym, potem bazowy do split na wierzchu -
     * kazdy z nich dostaje lewe rogi z fill_round_rect_left */
    if (frac > split && (light = lighter_color(ctx, fill)) != NULL) {
        fill_round_rect_left(ctx, r, (int) (r.w * frac), light);
        fill_round_rect_left(ctx, r, (int) (r.w * split), fill);
    } else {
        fill_round_rect_left(ctx, r, (int) (r.w * frac), fill);
    }

    ui_draw_bevel(ctx, r, 1, &ctx->line_fg, 1);
    /* wewnetrzny obrys liczony z tlem rynny (nie z wypelnieniem), wiec
     * nad zapelniona czescia wyglada jak brzeg rynny nad paskiem */
    ui_draw_inner_bevel(ctx, r, 1, &ctx->line_fg, &ctx->bar_inactive_bg, 1);

    if (label && label[0])
        draw_text_hcentered(ctx, r, label);
}

void ui_segment_meter(UiCtx *ctx, UiRect r, int active, int total, int gap) {
    if (total <= 0) return;
    if (active < 0) active = 0;
    if (active > total) active = total;

    for (int i = 0; i < total; i++) {
        UiRect col = ui_rect_col(r, i, total, gap);
        int side = col.w < r.h ? col.w : r.h;
        UiRect sq = { col.x + (col.w - side) / 2, r.y + (r.h - side) / 2, side, side };

        const XColor *fill = i < active ? &ctx->bar_active_bg : &ctx->bar_inactive_bg;

        ui_fill_round_rect(ctx, sq, fill);
        ui_draw_bevel(ctx, sq, 1, &ctx->line_fg, 1);
        ui_draw_inner_bevel(ctx, sq, 1, &ctx->line_fg, fill, 1);
    }
}

int ui_checkbox(UiCtx *ctx, UiRect r, const char *label, int *state) {
    int hover = point_in_rect(ctx, r);
    int toggled = hover && ctx->mouse_clicked;
    if (toggled) *state = !*state;

    int box_size = r.h - 4;
    if (box_size < 4) box_size = r.h;
    UiRect box = { r.x, r.y + (r.h - box_size) / 2, box_size, box_size };

    /* tlo kwadratu zawsze bg, jak ui_selection_mark - zaznaczenie widac
     * tylko po kwadraciku mark_fg */
    ui_fill_round_rect(ctx, box, &ctx->bg);
    ui_draw_bevel(ctx, box, 1, &ctx->line_fg, 1);
    ui_draw_inner_bevel(ctx, box, 1, &ctx->line_fg, &ctx->bg, 1);

    if (*state) {
        int inset = box_size / 4;
        if (inset < 1) inset = 1;
        UiRect mark = { box.x + inset, box.y + inset, box.w - 2 * inset, box.h - 2 * inset };
        ui_fill_round_rect(ctx, mark, &ctx->mark_fg);
    }

    int label_x = box.x + box.w + 6;
    UiRect label_r = { label_x, r.y, r.x + r.w - label_x, r.h };
    ui_label(ctx, label_r, label);

    return toggled;
}

void ui_selection_mark(UiCtx *ctx, UiRect r, int checked) {
    int box_size = r.h - 4;
    UiRect box;

    if (box_size < 4) box_size = r.h;
    box = (UiRect){ r.x + (r.w - box_size) / 2, r.y + (r.h - box_size) / 2, box_size, box_size };

    ui_draw_bevel(ctx, box, 1, &ctx->line_fg, 1);
    ui_draw_inner_bevel(ctx, box, 1, &ctx->line_fg, &ctx->bg, 1);
    if (checked) {
        int radius = box_size / 3;

        if (radius < 2) radius = 2;
        ui_fill_circle(ctx, box.x + box.w / 2, box.y + box.h / 2, radius, &ctx->mark_fg);
    }
}

int ui_list(UiCtx *ctx, UiRect r, const char **items, int n, int *selected) {
    if (n <= 0) return 0;
    int row_h = r.h / n;
    if (row_h < 1) row_h = 1;
    int changed = 0;

    for (int i = 0; i < n; i++) {
        UiRect row = { r.x, r.y + i * row_h, r.w, row_h };
        if (point_in_rect(ctx, row) && ctx->mouse_clicked) {
            *selected = i;
            changed = 1;
            break;
        }
    }

    for (int i = 0; i < n; i++) {
        UiRect row = { r.x, r.y + i * row_h, r.w, row_h };
        int hover = point_in_rect(ctx, row);
        int is_selected = (i == *selected);

        ui_fill_round_rect(ctx, row, is_selected ? &ctx->accent : &ctx->bg);
        if (hover && !is_selected) ui_draw_round_border(ctx, row, 1, &ctx->accent);

        UiRect label_r = { row.x + 4, row.y, row.w - 8, row.h };
        ui_label(ctx, label_r, items[i]);
    }

    return changed;
}

/* Zakladki w stylu Motif/IRIX (SGI): lewa krawedz ukosna, prawa prosta,
 * gorne rogi zaokraglone jak reszta widgetow. Ukos ma to samo nachylenie
 * (slant px na den wierszy) dla wszystkich zakladek, kolejna zachodzi na
 * poprzednia o polowe ukosu, aktywna (tej samej wysokosci) jest rysowana
 * na wierzchu. */

/* wciecie lewej krawedzi wiersza dy ksztaltu zakladki t (bez zaokraglenia) */
static int tab_left(UiRect t, int slant, int den, int dy) {
    return den > 0 ? slant * (t.h - 1 - dy) / den : 0;
}

/* wypelnia ksztalt zakladki t wierszami (jak fill_round_rect_left);
 * przy br != NULL ostatnie bw pikseli wierszy ponizej gornej krawedzi
 * (prawy bok obrysu 3D) idzie kolorem br, reszta kolorem c */
static void fill_tab_shape(UiCtx *ctx, UiRect t, int slant, int den, int rad,
                           const XColor *c, const XColor *br, int bw) {
    XSetForeground(ctx->dpy, ctx->gc, c->pixel);
    for (int dy = 0; dy < t.h; dy++) {
        int l = tab_left(t, slant, den, dy);
        int rr = 0;
        int w;

        if (dy < rad) {
            int in = corner_inset(rad, dy);
            l += in;
            rr = in;
        }
        w = t.w - l - rr;
        if (br && dy >= bw) w -= bw;
        fill_row(ctx, t.x + l, t.y + dy, w);
    }
    if (!br) return;
    XSetForeground(ctx->dpy, ctx->gc, br->pixel);
    for (int dy = bw; dy < t.h; dy++) {
        int rr = dy < rad ? corner_inset(rad, dy) : 0;
        int l = tab_left(t, slant, den, dy) + rr;
        int x = t.w - rr - bw;

        if (x < l) x = l;
        fill_row(ctx, t.x + x, t.y + dy, t.w - rr - x);
    }
}

/* wewnetrzny obrys 3D zakladki (odpowiednik draw_inner_bevel): 1 px
 * wzdluz ukosu/gory/prawego boku ksztaltu *in, kolory w pol drogi miedzy
 * obrysem (line, sunken) a tlem fill. Po narysowaniu zweza in i rad o
 * ten 1 px (pod wypelnienie), a mtl/mbr to uzyte kolory - do
 * przedluzenia bokow w dol, w box. 0 = nic nie narysowane. */
static int tab_inner_ring(UiCtx *ctx, UiRect *in, int slant, int den, int *rad,
                          const XColor *line, const XColor *fill, int sunken,
                          const XColor **mtl, const XColor **mbr) {
    const XColor *tl, *br;

    if (!ctx->bevel || in->w < 4 || in->h < 2) return 0;
    bevel_colors(ctx, line, sunken, &tl, &br);
    *mtl = mixed_color(ctx, tl, fill);
    *mbr = mixed_color(ctx, br, fill);
    if (!*mtl || !*mbr) return 0;
    fill_tab_shape(ctx, *in, slant, den, *rad, *mtl, *mbr, 1);
    *in = (UiRect){ in->x + 1, in->y + 1, in->w - 2, in->h - 1 };
    if (*rad > 0) (*rad)--;
    return 1;
}

/* i-ta zakladka: szerokosc etykiety jak przycisk + ukos, nachodzi na
 * poprzednia o slant/2; w = 0 gdy nie miesci sie w r */
static UiRect tab_rect(UiCtx *ctx, UiRect r, const char **labels, int i,
                       int slant) {
    UiRect t = { r.x, r.y, 0, r.h };

    for (int k = 0; k < i; k++)
        t.x += ui_button_width(ctx, labels[k]) + slant / 2;
    t.w = ui_button_width(ctx, labels[i]) + slant;
    if (t.x + t.w > r.x + r.w)
        t.w = 0;
    return t;
}

static int point_in_tab(UiCtx *ctx, UiRect t, int slant, int den) {
    return t.w > 0 && point_in_rect(ctx, t) &&
           ctx->mx >= t.x + tab_left(t, slant, den, ctx->my - t.y);
}

/* obrys grubosci box->border_w (dolna krawedz otwarta - zakladka stoi na
 * gornej krawedzi boxa), wnetrze: aktywna = tlo boxa, inne = button_bg */
static void draw_tab(UiCtx *ctx, UiRect t, int slant, int den, const char *label,
                     const UiBoxStyle *box, int is_active, int hover) {
    int bw = box->border_w > 0 ? box->border_w : 1;
    int rad = effective_radius(ctx, t);
    UiRect in = { t.x + bw, t.y + bw, t.w - 2 * bw, t.h - bw };
    const XColor *box_bg = box->transparent ? &ctx->bg : &box->bg_color;
    int groove = is_active && box->transparent && ctx->bevel;
    const XColor *line = hover && !is_active ? &ctx->accent : &box->border_color;
    const XColor *tl, *br, *mtl = NULL, *mbr = NULL;

    /* aktywna wklesla jak box, na ktorym stoi (ciemny ukos+gora, jasny
     * prawy bok), nieaktywne wypukle jak przyciski */
    bevel_colors(ctx, line, is_active, &tl, &br);
    fill_tab_shape(ctx, t, slant, den, rad, tl, br != tl ? br : NULL, bw);
    if (groove) {
        /* rowek jak przezroczysty box: tuz wewnatrz wypukla ramka */
        const XColor *rtl, *rbr;
        UiRect in2 = { in.x + bw, in.y + bw, in.w - 2 * bw, in.h - bw };
        UiRect body = in2;
        int rad2 = rad > 2 * bw ? rad - 2 * bw : 0;
        int ring;

        bevel_colors(ctx, &box->border_color, 0, &rtl, &rbr);
        fill_tab_shape(ctx, in, slant, den, rad > bw ? rad - bw : 0,
                       rtl, rbr != rtl ? rbr : NULL, bw);
        ring = tab_inner_ring(ctx, &body, slant, den, &rad2, &box->border_color,
                              box_bg, 0, &mtl, &mbr);
        fill_tab_shape(ctx, body, slant, den, rad2, box_bg, NULL, 0);
        /* wymazuje pod soba obie ramki rowka boxa (+ jego wewnetrzny
         * obrys 3D), boki wewnetrznych ramek zakladki schodza do
         * odpowiadajacych im ramek boxa */
        if (box->border_w > 0) {
            int y0 = t.y + t.h;

            ui_fill_rect(ctx, (UiRect){ in.x, y0, in.w, 2 * bw + ctx->bevel }, box_bg);
            ui_fill_rect(ctx, (UiRect){ in.x, y0, bw, 2 * bw }, rtl);
            ui_fill_rect(ctx, (UiRect){ in.x + in.w - bw, y0, bw, 2 * bw }, rbr);
            if (ring) {
                ui_fill_rect(ctx, (UiRect){ in2.x, y0, 1, 2 * bw + 1 }, mtl);
                ui_fill_rect(ctx, (UiRect){ in2.x + in2.w - 1, y0, 1, 2 * bw + 1 }, mbr);
            }
        }
    } else {
        const XColor *fill = is_active ? box_bg : &ctx->button_bg;
        UiRect body = in;
        int irad = rad > bw ? rad - bw : 0;
        int ring = tab_inner_ring(ctx, &body, slant, den, &irad, line, fill,
                                  is_active, &mtl, &mbr);

        fill_tab_shape(ctx, body, slant, den, irad, fill, NULL, 0);
        /* aktywna "otwiera" sie w box: wymazuje pod soba jego gorna
         * krawedz (w 3D razem z 1 px wewnetrznego obrysu boxa), boki
         * wewnetrznego obrysu zakladki schodza do obrysu boxa */
        if (is_active && box->border_w > 0) {
            int y0 = t.y + t.h;

            ui_fill_rect(ctx, (UiRect){ in.x, y0, in.w, bw + ctx->bevel }, box_bg);
            if (ring) {
                ui_fill_rect(ctx, (UiRect){ in.x, y0, 1, bw + 1 }, mtl);
                ui_fill_rect(ctx, (UiRect){ in.x + in.w - 1, y0, 1, bw + 1 }, mbr);
            }
        }
    }
    {
        int was = ui_set_bold(ctx, 1);

        draw_text_hcentered(ctx, (UiRect){ t.x + slant / 2, t.y, t.w - slant / 2, t.h },
                            label);
        ui_set_bold(ctx, was);
    }
}

int ui_tabs(UiCtx *ctx, UiRect r, const char **labels, int n, int *active,
            const UiBoxStyle *box) {
    int slant = r.h / 2;
    int den = r.h - 1;
    int hit = -1;

    if (n <= 0) return 0;

    /* hit-test w kolejnosci "od wierzchu": aktywna, potem od ostatniej */
    if (*active >= 0 && *active < n &&
        point_in_tab(ctx, tab_rect(ctx, r, labels, *active, slant), slant, den))
        hit = *active;
    for (int i = n - 1; hit < 0 && i >= 0; i--)
        if (point_in_tab(ctx, tab_rect(ctx, r, labels, i, slant), slant, den))
            hit = i;

    int changed = ctx->mouse_clicked && hit >= 0 && hit != *active;
    if (changed) *active = hit;

    for (int i = 0; i < n; i++) {
        UiRect t = tab_rect(ctx, r, labels, i, slant);
        if (i != *active && t.w > 0)
            draw_tab(ctx, t, slant, den, labels[i], box, 0, i == hit);
    }

    if (*active >= 0 && *active < n) {
        UiRect t = tab_rect(ctx, r, labels, *active, slant);
        if (t.w > 0)
            draw_tab(ctx, t, slant, den, labels[*active], box, 1, 0);
    }

    return changed;
}

static int utf8_seq_len(unsigned char lead) {
    if ((lead & 0x80) == 0x00) return 1;
    if ((lead & 0xE0) == 0xC0) return 2;
    if ((lead & 0xF0) == 0xE0) return 3;
    if ((lead & 0xF8) == 0xF0) return 4;
    return 1;
}

static int utf8_prev_len(const char *buf, int cursor) {
    if (cursor <= 0) return 0;
    int i = cursor - 1;
    while (i > 0 && ((unsigned char)buf[i] & 0xC0) == 0x80) i--;
    return cursor - i;
}

/* Wspolny rdzeń ui_textbox/ui_textbox_digits - jedyna roznica to warunek
 * dopuszczajacy wpisywany znak (digits_only=1 odrzuca wszystko poza ASCII
 * '0'-'9', reszta obslugi - fokus/kursor/Backspace/Delete/strzalki - jest
 * identyczna). Publiczne API zostaje wąskie (dwie osobne funkcje o stalej
 * liczbie parametrow) zamiast dokladania trybu/flagi do ui_textbox, ktora
 * komplikowalaby wszystkich pozostalych wywolujacych. */
static int textbox_impl(UiCtx *ctx, UiRect r, char *buf, int buf_cap, int *cursor, int digits_only) {
    int hover = point_in_rect(ctx, r);

    if (hover && !ctx->mouse_blocked) ctx->want_text_cursor = 1;
    if (ctx->mouse_clicked && !ctx->mouse_blocked) {
        if (hover) ctx->focused = buf;
        else if (ctx->focused == buf) ctx->focused = NULL;
    }

    int focused = (ctx->focused == buf);
    int len = (int)strlen(buf);
    if (*cursor < 0) *cursor = 0;
    if (*cursor > len) *cursor = len;

    int changed = 0;

    if (focused && ctx->key_pending) {
        if (ctx->key_sym == XK_BackSpace) {
            if (*cursor > 0) {
                int del = utf8_prev_len(buf, *cursor);
                memmove(buf + *cursor - del, buf + *cursor, len - *cursor + 1);
                *cursor -= del;
                changed = 1;
            }
        } else if (ctx->key_sym == XK_Delete) {
            if (*cursor < len) {
                int del = utf8_seq_len((unsigned char)buf[*cursor]);
                if (*cursor + del > len) del = len - *cursor;
                memmove(buf + *cursor, buf + *cursor + del, len - *cursor - del + 1);
                changed = 1;
            }
        } else if (ctx->key_sym == XK_Left) {
            if (*cursor > 0) *cursor -= utf8_prev_len(buf, *cursor);
        } else if (ctx->key_sym == XK_Right) {
            if (*cursor < len) {
                int adv = utf8_seq_len((unsigned char)buf[*cursor]);
                if (*cursor + adv > len) adv = len - *cursor;
                *cursor += adv;
            }
        } else if (ctx->key_sym == XK_Home) {
            *cursor = 0;
        } else if (ctx->key_sym == XK_End) {
            *cursor = len;
        } else if (ctx->key_utf8_len > 0 &&
                   (unsigned char)ctx->key_utf8[0] >= 32 &&
                   (unsigned char)ctx->key_utf8[0] != 127 &&
                   (!digits_only ||
                    (ctx->key_utf8_len == 1 &&
                     ctx->key_utf8[0] >= '0' && ctx->key_utf8[0] <= '9'))) {
            int ins_len = ctx->key_utf8_len;
            if (len + ins_len < buf_cap) {
                memmove(buf + *cursor + ins_len, buf + *cursor, len - *cursor + 1);
                memcpy(buf + *cursor, ctx->key_utf8, ins_len);
                *cursor += ins_len;
                changed = 1;
            }
        }
        len = (int)strlen(buf);
    }

    const XColor *line = focused ? &ctx->accent : &ctx->line_fg;

    ui_fill_round_rect(ctx, r, &ctx->input_bg);
    ui_draw_bevel(ctx, r, 1, line, 1);
    ui_draw_inner_bevel(ctx, r, 1, line, &ctx->input_bg, 1);

    UiRect text_r = { r.x + 4, r.y, r.w - 8, r.h };
    ui_label(ctx, text_r, buf);

    if (focused) {
        int cw = text_width_utf8(ctx, buf, *cursor);
        UiRect caret = { text_r.x + cw, r.y + 3, 1, r.h - 6 };
        ui_fill_rect(ctx, caret, &ctx->fg);
    }

    return changed;
}

int ui_textbox(UiCtx *ctx, UiRect r, char *buf, int buf_cap, int *cursor) {
    return textbox_impl(ctx, r, buf, buf_cap, cursor, 0);
}

int ui_textbox_digits(UiCtx *ctx, UiRect r, char *buf, int buf_cap, int *cursor) {
    return textbox_impl(ctx, r, buf, buf_cap, cursor, 1);
}

int ui_textbox_key(UiCtx *ctx, const char *buf, KeySym sym) {
    return ctx->focused == buf && ctx->key_pending && ctx->key_sym == sym;
}

void ui_set_focus(UiCtx *ctx, char *buf) {
    ctx->focused = buf;
}

int ui_has_focus(UiCtx *ctx, const char *buf) {
    return ctx->focused == buf;
}

int ui_hit_test(UiCtx *ctx, UiRect r) {
    return point_in_rect(ctx, r) && ctx->mouse_clicked;
}

void ui_set_mouse_blocked(UiCtx *ctx, int blocked) {
    ctx->mouse_blocked = blocked;
}

void ui_mouse_state(UiCtx *ctx, int *x, int *y, int *down) {
    if (x) *x = ctx->mx;
    if (y) *y = ctx->my;
    if (down) *down = ctx->mouse_down;
}

UiRect ui_rect_col(UiRect row, int col, int n, int gap) {
    if (n <= 0) n = 1;
    if (col < 0) col = 0;
    if (col >= n) col = n - 1;

    int total_gap = gap * (n - 1);
    int col_w = (row.w - total_gap) / n;
    if (col_w < 0) col_w = 0;

    UiRect r = { row.x + col * (col_w + gap), row.y, col_w, row.h };
    return r;
}

void ui_rect_split3(UiRect row, int left_w, int right_w, int gap,
                     UiRect *left, UiRect *mid, UiRect *right) {
    if (left)  *left  = (UiRect){ row.x, row.y, left_w, row.h };
    if (right) *right = (UiRect){ row.x + row.w - right_w, row.y, right_w, row.h };

    if (mid) {
        int mid_x = row.x + left_w + gap;
        int mid_w = row.w - left_w - right_w - 2 * gap;
        if (mid_w < 0) mid_w = 0;
        *mid = (UiRect){ mid_x, row.y, mid_w, row.h };
    }
}

UiBox *ui_box_begin(UiCtx *ctx, const char *id, int x, int y, int width, const UiBoxStyle *style) {
    if (ctx->box_stack_top >= UI_MAX_BOX_DEPTH)
        ctx->box_stack_top = UI_MAX_BOX_DEPTH - 1;

    UiBox *box = &ctx->box_stack[ctx->box_stack_top++];
    box->ctx = ctx;
    snprintf(box->id, sizeof(box->id), "%s", id);
    box->style = *style;

    int outer_x = x + style->margin_l;
    int outer_y = y + style->margin_t;
    int outer_w = width - style->margin_l - style->margin_r;
    int cached_h = box_cache_get(ctx, id);

    if (cached_h > 0) {
        UiRect outer = { outer_x, outer_y, outer_w, cached_h };
        int bw = style->border_w;

        if (style->transparent) {
            ui_draw_groove(ctx, outer, bw, &style->border_color, &ctx->bg);
        } else {
            ui_fill_round_rect(ctx, outer, &style->bg_color);
            ui_draw_bevel(ctx, outer, bw, &style->border_color, 1);
            if (bw > 0)
                ui_draw_inner_bevel(ctx, outer, bw, &style->border_color,
                                    &style->bg_color, 1);
        }
    }

    box->outer_x = outer_x;
    box->outer_y = outer_y;
    box->outer_w = outer_w;
    box->content_x = outer_x + style->border_w + style->padding_l;
    box->content_w = outer_w - 2 * style->border_w - style->padding_l - style->padding_r;
    box->cursor_y = outer_y + style->border_w + style->padding_t;
    box->content_h_accum = 0;
    box->child_count = 0;

    return box;
}

UiRect ui_box_next_rect(UiBox *box, int height) {
    if (box->child_count > 0) {
        box->cursor_y += box->style.gap;
        box->content_h_accum += box->style.gap;
    }

    UiRect r = { box->content_x, box->cursor_y, box->content_w, height };
    box->cursor_y += height;
    box->content_h_accum += height;
    box->child_count++;
    return r;
}

UiRect ui_box_header_strip(UiBox *box, UiRect first_row) {
    int inset = box->style.border_w + 1;
    int top = box->outer_y + inset;
    UiRect r = { box->outer_x + inset, top, box->outer_w - 2 * inset,
                 first_row.y + first_row.h - top };

    return r;
}

void ui_box_end(UiBox *box) {
    int total_h = box->content_h_accum
                + box->style.padding_t + box->style.padding_b
                + 2 * box->style.border_w;
    box_cache_set(box->ctx, box->id, total_h);
    if (box->ctx->box_stack_top > 0) box->ctx->box_stack_top--;
}

int ui_box_height(UiCtx *ctx, const char *id) {
    return box_cache_get(ctx, id);
}
