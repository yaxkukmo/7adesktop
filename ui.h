#ifndef UI_H
#define UI_H

#include <X11/Xlib.h>
#include <stddef.h>

typedef struct UiCtx UiCtx;
typedef struct UiBox UiBox;

typedef struct {
    int x, y, w, h;
} UiRect;

typedef struct {
    int margin_l, margin_t, margin_r, margin_b;
    int padding_l, padding_t, padding_r, padding_b;
    int border_w;
    XColor border_color;
    XColor bg_color;
    int gap; /* odstep pionowy miedzy kolejnymi ui_box_next_rect (nie przed pierwszym) */
    /* 1 = box przezroczysty: bez wypelnienia (bg_color ignorowane, pod
     * spodem tlo okna), ramka jako wklesly rowek - wklesla ramka
     * border_w + tuz wewnatrz wypukla border_w (zajmuje border_w
     * paddingu); aktywna zakladka ui_tabs na takim boxie ma tlo okna
     * (zasob background) */
    int transparent;
} UiBoxStyle;

/* dpy/win/gc dostarcza wywolujacy - juz utworzone i zmapowane okno.
 * w/h to poczatkowy rozmiar okna, uzywany do zaalokowania backbuffera
 * (patrz ui_resize ponizej - rysowanie jest podwojnie buforowane, zeby
 * uniknac migotania przy czestym przerysowywaniu, np. na MotionNotify).
 * Domyslne kolory (fg/bg/accent) sa czytane z bazy zasobow X (background/
 * foreground/activeBackground - to, co laduje xrdb z ~/.Xresources), zeby
 * apka pasowala do reszty srodowiska; jesli baza jest pusta, uzywane sa
 * hardkodowane fallbacki. Apka moze je nadpisac po ui_init przez ui_color.
 * fontname to TYLKO fallback - zasob "uiFont" w tej samej bazie (skladnia
 * XLFD lub alias bitmapowy, np. "-misc-fixed-medium-r-normal--13-*-*-*-*-*-iso10646-1"
 * lub "fixed"; NIE fontconfig - XLoadQueryFont + XDrawString16, bez Xft; nazwa
 * CELOWO nie jest samym "font" - to by kolidowalo z XtNfont, powszechnym
 * zasobem kazdej apki Xt/Xaw/Motif na tym systemie, patrz Xresources.sample_en)
 * ma pierwszenstwo, jesli ustawiony; jesli resource jest zly (literowka,
 * nieznana rodzina), cichy powrot do fontname z tego argumentu. */
UiCtx *ui_init(Display *dpy, Window win, GC gc, const char *fontname, int w, int h);
void   ui_destroy(UiCtx *ctx);

/* name: "#rrggbb" lub nazwa X11 (np. "steelblue") */
int    ui_color(UiCtx *ctx, const char *name, XColor *out);

/* kolory motywu zaladowane w ui_init z bazy zasobow X (patrz tam) lub z
 * hardkodowanych fallbackow, jesli baza jest pusta - do wlasnych
 * elementow apki (np. wlasnych UiBoxStyle), zeby tez respektowaly
 * background/foreground/activeBackground z .Xresources zamiast wlasnych,
 * zaszytych na sztywno kolorow. Zwracany wskaznik jest wlasnoscia ctx -
 * wazny do ui_destroy, nie zwalniac go samodzielnie.
 *
 * box_bg/button_bg/icon_fg/line_fg to wezsze kategorie z wlasnymi
 * zasobami (boxBackground/buttonBackground/iconForeground/lineForeground),
 * kazda domyslnie dziedziczaca po bg/fg, jesli nie ustawiona osobno -
 * patrz init_theme_colors w ui.c. ui_button/ui_checkbox/ui_textbox juz z
 * nich korzystaja wewnetrznie (button_bg/line_fg); box_bg/icon_fg sa do
 * dyspozycji apki przy wlasnych UiBoxStyle/ikonkach, tak jak w
 * utils/7aweather.c.
 *
 * Zasob borderStyle: 3d wlacza obrys 3D wbudowanych widgetow i boxow:
 * line_fg (lub border_color boxa) = ciemna czesc, zasob lineHighlight
 * (domyslnie = lineForeground) = jasna. ui_draw_border/
 * ui_draw_round_border wolane wprost przez apke zostaja jednokolorowe -
 * wlasne obrysy w stylu widgetow przez ui_draw_bevel.
 *
 * bar_active_bg/bar_inactive_bg to kolory ui_meter/ui_segment_meter (patrz
 * nizej), z wlasnymi zasobami activeBarBg/inactiveBarBg - domyslnie
 * dziedzicza po accent/box_bg, ale MAJA WLASNY zasob, wiec da sie
 * przekolorowac paski bez zmiany koloru hover ui_button (ktory tez uzywa
 * accent).
 *
 * input_bg to tlo pol ui_textbox/ui_textbox_digits - zasob inputBg,
 * domyslnie = background.
 *
 * box_info_bg to tlo drugiego typu boxa - informacyjnego (log, status
 * pracy, np. utils/7ascan.c) - zasob boxInfoBackground, domyslnie =
 * boxBackground. */
const XColor *ui_theme_fg(UiCtx *ctx);
const XColor *ui_theme_bg(UiCtx *ctx);
const XColor *ui_theme_accent(UiCtx *ctx);
const XColor *ui_theme_box_bg(UiCtx *ctx);
const XColor *ui_theme_button_bg(UiCtx *ctx);
const XColor *ui_theme_icon_fg(UiCtx *ctx);
const XColor *ui_theme_line_fg(UiCtx *ctx);
const XColor *ui_theme_bar_active_bg(UiCtx *ctx);
const XColor *ui_theme_bar_inactive_bg(UiCtx *ctx);
const XColor *ui_theme_input_bg(UiCtx *ctx);
const XColor *ui_theme_box_info_bg(UiCtx *ctx);

/* odleglosc box-ow od LEWEJ/PRAWEJ krawedzi okna (px) - domyslnie 8,
 * nadpisywalne zasobem X "windowMargin"/"WindowMargin" (patrz
 * Xresources.sample_en), wczytywanym raz w ui_init. Apki uzywaja tej
 * wartosci zamiast wlasnych hardkodowanych stalych przy pozycjonowaniu
 * box-ow wzgledem lewej/prawej krawedzi (np. style.margin_l/margin_r).
 * Odstepy PIONOWE (gora/dol, UiBoxStyle.margin_t/margin_b) to osobna
 * sprawa - czesto pelnia TEZ role odstepu miedzy kolejnymi box-ami, nie
 * tylko odleglosci od krawedzi, wiec zostaja hardkodowane per-apka. */
int ui_window_margin(UiCtx *ctx);

/* wewnetrzny odstep zawartosci boxa od jego LEWEJ/PRAWEJ krawedzi (px) -
 * domyslnie 6, nadpisywalny zasobem X "boxPadding"/"BoxPadding" (patrz
 * Xresources.sample_en, limit 32), wczytywanym raz w ui_init. Apki wpisuja
 * go do UiBoxStyle.padding_l/padding_r. Odpowiednik ui_window_margin, ale
 * WEWNATRZ boxa; padding PIONOWY (padding_t/padding_b) zostaje per-apka,
 * bo wchodzi w dokladnie liczone wysokosci okien. */
int ui_box_padding(UiCtx *ctx);

/* zasob X specyficzny dla apki (np. "7aTodo.editor"/"7aTodo.Editor") z
 * RESOURCE_MANAGER (to co laduje xrdb) do bufora out (pojemnosc outsz z
 * NUL), albo dflt, jesli brak/blad - zawsze snprintf, wiec za dluga
 * wartosc jest przycinana. Koncowe spacje/taby obcinane (jak przy
 * uiFont). Bierze Display, nie UiCtx, bo apki czytaja konfiguracje
 * zwykle PRZED ui_init (np. kolory/rozmiar okna). Sama wola
 * XrmInitialize(). Ogolny motyw (background/foreground/...) czyta
 * ui_init - to tylko do zasobow wlasnych apki. Parsuje baze przy kazdym
 * wywolaniu - do uzytku przy starcie, nie w petli zdarzen. */
void   ui_resource_string(Display *dpy, const char *name, const char *class_,
                          char *out, size_t outsz, const char *dflt);

void   ui_feed_event(UiCtx *ctx, XEvent *ev);

/* wywolac po zmianie rozmiaru okna (np. w obsludze ConfigureNotify) -
 * przealokowuje backbuffer; no-op jesli rozmiar sie nie zmienil */
void   ui_resize(UiCtx *ctx, int w, int h);

/* czysci backbuffer kolorem tla - wywolac przed rysowaniem widgetow */
void   ui_begin_frame(UiCtx *ctx);
/* kopiuje backbuffer na okno (XCopyArea) i czysci jednoklatkowe flagi
 * (np. click) - wywolac po narysowaniu wszystkich widgetow w tej klatce */
void   ui_end_frame(UiCtx *ctx);
/* ui_end_frame rysuje na wierzchu klatki wypukly obrys calego okna
 * (UI_WINDOW_FRAME_W px, proste rogi) w kolorach ui_draw_bevel(sunken=0):
 * tylko przy "borderStyle: 3d" (lineHighlight gora/lewo, lineForeground
 * dol/prawo); plasko obrysu nie ma. Zawartosc apki
 * trzymac >= UI_WINDOW_FRAME_W od krawedzi okna. */
#define UI_WINDOW_FRAME_W 2
/* on=0 wylacza ten obrys (domyslnie wlaczony) - dla apek z jednolitym,
 * plaskim tlem na cale okno (7aclock) */
void   ui_set_window_frame(UiCtx *ctx, int on);

/* kontener - szerokosc na caly przekazany width, wysokosc z zawartosci.
 * tlo/border rysowane sa na podstawie wysokosci z POPRZEDNIEJ klatki
 * (cache po id), wiec pierwsza klatka moze byc bez tla - patrz README. */
UiBox *ui_box_begin(UiCtx *ctx, const char *id, int x, int y, int width, const UiBoxStyle *style);
UiRect ui_box_next_rect(UiBox *box, int height);
/* PIERWSZY wiersz boxa (z ui_box_next_rect) rozciagniety przez padding do
 * 1px od ramki z gory, lewej i prawej (dol bez zmian) - pasek naglowka
 * kolumn listy (ui_header_cell), patrz utils/7atube.c */
UiRect ui_box_header_strip(UiBox *box, UiRect first_row);
void   ui_box_end(UiBox *box);

/* wysokosc boxa o danym id (border+padding+zawartosc, BEZ marginesow)
 * z POPRZEDNIEJ klatki, 0 jesli jeszcze nieznana - do pozycjonowania
 * kolejnego boxa pod poprzednim (dolicz margin_t+margin_b samodzielnie) */
int    ui_box_height(UiCtx *ctx, const char *id);

/* widgety - zwracaja true jesli w tej klatce doszlo do akcji */
void   ui_label(UiCtx *ctx, UiRect r, const char *text);          /* wyrownanie do lewej */
void   ui_label_centered(UiCtx *ctx, UiRect r, const char *text); /* wyrownanie do srodka */

/* jak ui_label/ui_label_centered, ale z wlasnym kolorem tekstu zamiast
 * zawsze ctx->fg - np. inny kolor cyfry dnia dla weekendow/swiat w
 * kalendarzu (patrz utils/7acal.c). */
void   ui_label_fg(UiCtx *ctx, UiRect r, const char *text, const XColor *color);
void   ui_label_centered_fg(UiCtx *ctx, UiRect r, const char *text, const XColor *color);
/* jak ui_label, ale jesli tekst nie miesci sie w r.w, obcina go i dodaje
 * "..." - do list z arbitralnie dlugimi pozycjami (np. historia schowka w
 * utils/7aclip.c). Obciecie zawsze na granicy punktu kodowego UTF-8. */
void   ui_label_ellipsis(UiCtx *ctx, UiRect r, const char *text);
/* jak ui_label, dla par "Etykieta: wartosc" w jednym napisie (np. "RAM:
 * 1G/8G" w utils/7asensors.c): czesc do pierwszego ':' wlacznie fontem
 * bold, reszta zwyklym. Bez ':' - zwykly ui_label. */
void   ui_label_kv(UiCtx *ctx, UiRect r, const char *text);
/* przelacza biezacy font (bold/zwykly) dla WSZYSTKICH kolejnych funkcji
 * tekstowych, w tym ui_text_width; zwraca poprzedni stan, zeby go
 * przywrocic. Font bold: zasob "uiBoldFont", domyslnie wariant bold XLFD
 * fontu zwyklego (pole wagi -> "bold"), a gdy go brak - font zwykly.
 * Kazde ui_begin_frame wraca do zwyklego. Przyciski, zakladki ui_tabs i
 * ui_header_cell pogrubiaja swoj tekst same. Do osobnych etykiet "Nazwa:" przy polach. */
int    ui_set_bold(UiCtx *ctx, int on);
/* przycisk; etykieta zawsze fontem bold (szerokosc: ui_button_width) */
int    ui_button(UiCtx *ctx, UiRect r, const char *label);
/* komorka naglowka kolumny listy: plaskie pole (tlo headerBackground, prostokatna
 * ramka 1px w kolorze lineForeground, bez zaokraglen; przy "borderStyle: 3d" zamiast ramki
 * wypukly obrys jak przycisk w spoczynku), etykieta od text_x,
 * wysrodkowana w pionie, obcinana "..." UI_CELL_PAD przed prawa krawedzia
 * - bez hover/kliku. text_x osobno od cell, bo skrajne komorki sa
 * rozciagniete do ramki boxa (ui_box_header_strip), a etykieta ma stac
 * nad tekstem kolumny (jej poczatek + UI_CELL_PAD, tak samo wciete sa
 * wiersze danych). Kolejna komorka zaczyna sie 1px PRZED granica kolumny
 * (zachodzi na poprzednia), zeby ramki sasiadow zlaly sie w jedna linie
 * 1px zamiast podwojnej (patrz utils/7atube.c). */
#define UI_CELL_PAD 4
void   ui_header_cell(UiCtx *ctx, UiRect cell, int text_x, const char *label);
int    ui_checkbox(UiCtx *ctx, UiRect r, const char *label, int *state);

/* dlugi prostokat pokazujacy wartosc jako proporcje dwoma kolorami (wypelniona
 * czesc = bar_active_bg, tlo = bar_inactive_bg, ramka = line_fg - patrz
 * activeBarBg/inactiveBarBg przy ui_theme_bar_active_bg wyzej) - do
 * przedstawienia wartosci typu "1.8G z 8.3G" (RAM) czy "Signal: 67%" jako
 * pasek zamiast samego tekstu, patrz utils/7asensors.c. frac spoza
 * zakresu 0..1 jest przycinany do tego zakresu. label (moze byc NULL/"")
 * rysowany wysrodkowany na wierzchu paska kolorem fg (tym samym wzorcem co
 * tekst w ui_button) - apka sama formatuje jego tresc, widget nie zna
 * jednostek. */
void   ui_meter(UiCtx *ctx, UiRect r, double frac, const char *label);

/* jak ui_meter, ale wypelniona czesc kolorem fill zamiast bar_active_bg -
 * do paska, ktorego kolor niesie dodatkowy stan (np. bateria na
 * zasilaniu bateryjnym vs AC w utils/7asensors.c). fill nalezy do
 * wolajacego (alokacja/zwolnienie po jego stronie). */
void   ui_meter_color(UiCtx *ctx, UiRect r, double frac, const char *label,
                      const XColor *fill);

/* jak ui_meter_color, ale czesc wypelnienia POWYZEJ split (0..1) rysowana
 * jasniejszym odcieniem fill (pol drogi do bialego, liczony i cache-owany
 * w bibliotece) - razem dwa kolory, np. pasek 62% przy split 0.5: do 50%
 * fill, 50-62% jasniejszy (utils/7asensors.c). */
void   ui_meter_split(UiCtx *ctx, UiRect r, double frac, double split,
                      const char *label, const XColor *fill);

/* rzad total rownych kwadracikow w dwoch kolorach (pierwsze active =
 * bar_active_bg, reszta = bar_inactive_bg, kazdy z ramka line_fg) -
 * odpowiednik ui_meter dla wartosci z natury DYSKRETNEJ/policzalnej
 * zamiast ciaglej, np. "ktore rdzenie CPU sa online" (4 z 8) zamiast
 * tekstu "Cores: 4/8", patrz utils/7asensors.c. Kwadracik ma bok =
 * min(szerokosc swojej kolumny, r.h), wyśrodkowany w kolumnie o
 * szerokosci (r.w - gap*(total-1))/total (patrz ui_rect_col) - przy zbyt
 * waskim r kwadraciki po prostu sie scisniete. active/total przycinane do
 * 0..total, total<=0 to no-op. */
void   ui_segment_meter(UiCtx *ctx, UiRect r, int active, int total, int gap);

/* mala "zaznaczalna" ikonka - kwadrat z ramka (line_fg), wypelniona
 * kropka (accent) w srodku gdy checked - do list z WYLACZNYM
 * zaznaczeniem (radio-jak: co najwyzej jeden wiersz na raz), gdzie
 * ui_checkbox (niezalezny bool + wlasna etykieta obok) nie pasuje, bo
 * apka sama decyduje, co "checked" znaczy (np. index == selected_index) -
 * patrz utils/7atodo.c. Tylko rysuje, nie hit-testuje ani nie zmienia
 * zadnego stanu - wykryj klikniecie osobno przez ui_hit_test na TYM
 * SAMYM rect i zaktualizuj wlasny stan PRZED wywolaniem tej funkcji
 * (ten sam wzorzec "najpierw stan, potem rysowanie na jego podstawie"
 * co ui_checkbox - w przeciwnym razie zmiana bedzie widoczna dopiero w
 * NASTEPNEJ klatce, nie w tej, w ktorej user faktycznie kliknal). */
void   ui_selection_mark(UiCtx *ctx, UiRect r, int checked);

/* r.h dzielone rowno na n wierszy (bez przewijania - to future work).
 * *selected to indeks aktywnego elementu, zmieniany po kliknieciu. */
int    ui_list(UiCtx *ctx, UiRect r, const char **items, int n, int *selected);

/* pasek zakladek w stylu Motif/IRIX (SGI): n etykiet w jednym rzedzie od
 * lewej krawedzi r, kazda o ukosnej lewej i prostej prawej krawedzi
 * (zaokraglone gorne rogi wg cornerRadius), kolejna zachodzi na
 * poprzednia. Zakladki niemieszczace sie w r.w nie sa rysowane.
 * Zakladki stoja NAD boxem: r ma lezec tuz nad nim (r.y + r.h = gorna
 * krawedz boxa), a ui_tabs wolac PO ui_box_begin tego boxa (box rysuje
 * tlo/ramke w ui_box_begin, zakladki musza byc na wierzchu). box to styl
 * tego boxa: obrys zakladek ma jego border_color/border_w, aktywna
 * zakladka (tej samej wysokosci) ma jego bg_color i wymazuje pod soba jego gorna
 * krawedz - wyglada na czesc boxa. Nieaktywne button_bg, pod myszka
 * obrys accent. r.x warto odsunac od rogu boxa o jego zaokraglenie.
 * *active to indeks aktywnej zakladki - wlasnosc apki, zmieniany po
 * kliknieciu PRZED rysowaniem (wzorzec ui_checkbox), zwraca 1 gdy sie
 * zmienil. Widget nie przelacza zadnych "ekranow" - apka sama rysuje
 * zawartosc zaleznie od *active (immediate-mode, patrz utils/demo.c). */
int    ui_tabs(UiCtx *ctx, UiRect r, const char **labels, int n, int *active,
               const UiBoxStyle *box);

/* pole tekstowe. buf to bufor apki, NUL-terminated, o pojemnosci buf_cap
 * (wraz z NUL) - apka go alokuje/inicjalizuje, widget go edytuje w miejscu.
 * *cursor to pozycja karetki (w BAJTACH bufora UTF-8, zawsze na granicy
 * punktu kodowego, 0..strlen(buf)), tez wlasnosc apki, zachowywana miedzy
 * klatkami tak jak *state w ui_checkbox.
 * Fokus klawiatury nabywany klikiem w widget, tracony klikiem poza nim -
 * identyfikowany przez wskaznik buf, wiec kazdy bufor to osobne pole.
 * Wejscie tekstowe idzie przez Xutf8LookupString (jesli ui_init zdolal
 * otworzyc lokalna metode wejscia - patrz XIM/XIC w ui_init), wiec pelny
 * UTF-8 (w tym polskie znaki diakrytyczne) dziala; Backspace/Delete/Left/
 * Right przeskakuja cale punkty kodowe. Ograniczenia v1: bez zaznaczania/
 * kopiowania. */
int    ui_textbox(UiCtx *ctx, UiRect r, char *buf, int buf_cap, int *cursor);

/* jak ui_textbox, ale odrzuca kazdy wpisywany znak spoza ASCII '0'-'9' -
 * do pol, ktore MAJA byc liczba (np. ISO w utils/7afilm.c), gdzie
 * walidacja "sparsuj i przytnij po fakcie" (jak przy HH/MM/SS/alarmach w
 * tej samej apce) nie wystarcza, bo apka chce wprost uniemozliwic wpisanie
 * litery, a nie tylko ja zignorowac przy uzyciu wartosci. Backspace/
 * Delete/strzalki/Home/End dzialaja tak samo jak w ui_textbox. */
int    ui_textbox_digits(UiCtx *ctx, UiRect r, char *buf, int buf_cap, int *cursor);

/* true jesli POLE ui_textbox identyfikowane (tak jak fokus) wskaznikiem buf
 * ma w tej klatce fokus klawiatury I zostal wcisniety klawisz sym - do
 * obslugi klawiszy, ktorych sam ui_textbox nie konsumuje (np. XK_Up/
 * XK_Down do zmiany wartosci liczbowej, patrz utils/7afilm.c). Apka
 * sama decyduje co dany klawisz robi z buf - biblioteka tylko mowi "tak,
 * to sie stalo". */
int    ui_textbox_key(UiCtx *ctx, const char *buf, KeySym sym);

/* programowe sterowanie fokusem ui_textbox (poza klikiem myszy) - do
 * obslugi klawiatury w apce, np. '/' wchodzi do pola, Escape z niego
 * wychodzi (utils/7atube.c). ui_set_focus(ctx, NULL) zdejmuje fokus z
 * kazdego pola; ui_has_focus mowi, czy pole buf go teraz ma (apka wie
 * wtedy, ze klawisz nalezy do pola, a nie do jej skrotow). */
void   ui_set_focus(UiCtx *ctx, char *buf);

/* on != 0: kursor zegarka (XC_watch) nad calym oknem, ma pierwszenstwo
 * nad I-beamem pola; on == 0 przywraca zwykly. Dziala od razu (XFlush),
 * wiec mozna go wlaczyc przed blokujaca praca bez czekania na klatke.
 * Apka z procesem w tle wlacza przy fork i wylacza po zamknieciu potoku. */
void   ui_set_busy(UiCtx *ctx, int on);
int    ui_has_focus(UiCtx *ctx, const char *buf);

/* true jesli w tej klatce doszlo do klikniecia WEWNATRZ r - do budowania
 * wlasnych klikalnych obszarow (np. komorek siatki dni w
 * utils/7acal.c), gdy zaden z gotowych widgetow (ui_button/ui_list/...)
 * nie pasuje do potrzebnego wygladu/kolorowania. */
int    ui_hit_test(UiCtx *ctx, UiRect r);

/* blocked=1: widgety (hover, klik, fokus ui_textbox) nie widza myszy, az
 * do ui_set_mouse_blocked(ctx, 0) - do rysowania warstwy POD popupem
 * rysowanym przez apke na wierzchu (np. ustawienia w utils/7atube.c), zeby
 * klik w popup nie trafial tez w przycisk lezacy pod nim. Klawiatura i
 * ui_mouse_state (surowy stan) bez zmian. */
void   ui_set_mouse_blocked(UiCtx *ctx, int blocked);

/* pozycja kursora (wspolrzedne w oknie) oraz czy LPM jest W TEJ KLATCE
 * wcisniety (surowy stan, nie "kliknieto") - do widgetow z przeciaganiem
 * (np. kciuk scrollbara w utils/7acenter.c), gdzie ui_hit_test (caly klik
 * = press+release) nie wystarcza, bo trzeba sledzic pozycje MIEDZY
 * ButtonPress a ButtonRelease. Sesja przeciagania (kiedy sie zaczyna/
 * konczy, punkt odniesienia) to wlasnosc APKI, nie biblioteki - ten sam
 * podzial odpowiedzialnosci co przy pozostalych widgetach "najpierw
 * stan, potem rysowanie". x/y/down moga byc NULL, jesli apka nie
 * potrzebuje danej wartosci. */
void   ui_mouse_state(UiCtx *ctx, int *x, int *y, int *down);

/* szerokosc tekstu w foncie ctx, w pikselach - do recznego zawijania
 * dlugich tekstow na wiersze (np. utils/7amessage.c), zeby apka nie
 * musiala otwierac wlasnego, drugiego fontu tylko do pomiaru. */
int    ui_text_width(UiCtx *ctx, const char *text);
/* ui_text_width fontem bold (niezaleznie od ui_set_bold) - do szerokosci
 * kolumny etykiet "Nazwa:" rysowanych pod ui_set_bold */
int    ui_bold_text_width(UiCtx *ctx, const char *text);

/* naturalna szerokosc przycisku: szerokosc tekstu + staly padding po lewej
 * i prawej (UI_BTN_PAD w ui.c) - uzywac zamiast dzielenia dostepnej
 * szerokosci przez ui_rect_col, zeby przycisk byl szeroki tyle ile potrzeba,
 * niezaleznie od rozmiaru okna. Do stabilizacji przycisku z etykieta
 * zmieniajaca sie miedzy dwoma wartosciami (np. "SMT On"/"SMT Off") przekazac
 * dluzszy wariant, zeby szerokosc sie nie zmienila przy przelaczaniu. */
int    ui_button_width(UiCtx *ctx, const char *label);

/* wysokosc pojedynczego wiersza tekstu (max ascent+descent z fontu zwyklego i bold), w
 * pikselach - do ukladania wielu wierszy jeden pod drugim (patrz
 * ui_text_width). Wysokosc UiRect o tej wartosci przekazana do ui_label
 * wyswietli tekst dokladnie od gory tego wiersza (formula centrowania w
 * ui_label_fg sprowadza sie wtedy do baseline = r.y + ascent). */
int    ui_line_height(UiCtx *ctx);

/* prymitywy */
void   ui_fill_rect(UiCtx *ctx, UiRect r, const XColor *c);
void   ui_draw_border(UiCtx *ctx, UiRect r, int thickness, const XColor *c);

/* jak ui_fill_rect/ui_draw_border, ale z zaokraglonymi rogami o promieniu
 * z zasobu X "cornerRadius"/"CornerRadius" (px, wczytywany raz w ui_init,
 * domyslnie 0, limit 32) - przy 0 rysuja DOKLADNIE to samo co
 * ui_fill_rect/ui_draw_border. Promien jest dodatkowo przycinany do 1/3
 * krotszego boku r, wiec male elementy maja lekko zaokraglone rogi
 * zamiast zamieniac sie w kolka. Wszystkie widgety z tlem/ramka (box,
 * button, textbox, checkbox, list, meter, segment_meter, selection_mark)
 * uzywaja ich wewnetrznie; apki - do wlasnych, recznie rysowanych
 * elementow (komorki siatki, wiersze list, menu, scrollbary), zeby
 * wygladaly spojnie z widgetami. Tla calego okna/paskow przy krawedzi
 * okna/kresek nadal przez ui_fill_rect. Rogi bez antyaliasingu. */
void   ui_fill_round_rect(UiCtx *ctx, UiRect r, const XColor *c);
void   ui_draw_round_border(UiCtx *ctx, UiRect r, int thickness, const XColor *c);
/* obrys jak widgetow (ui_draw_round_border + zasob borderStyle): przy
 * "borderStyle: 3d" line = ciemna czesc, lineHighlight = jasna, sunken=1
 * wklesly (ciemna gora/lewo), 0 wypukly; plasko = ui_draw_round_border(line).
 * Dla recznie rysowanych boxow/pol apki (np. 7aclock), zeby wygladaly
 * jak wbudowane widgety. */
void   ui_draw_bevel(UiCtx *ctx, UiRect r, int thickness, const XColor *line, int sunken);
/* drugi, wewnetrzny obrys 3D (tylko borderStyle: 3d, inaczej nic): 1 px
 * tuz pod ui_draw_bevel(r, thickness, line, sunken), kolory w pol drogi
 * miedzy tamtym obrysem a tlem fill - jak w boxach/przyciskach. Wolac PO
 * wypelnieniu tla i ui_draw_bevel, z tymi samymi argumentami. */
void   ui_draw_inner_bevel(UiCtx *ctx, UiRect r, int thickness, const XColor *line,
                           const XColor *fill, int sunken);
/* obrys przezroczystego boxa (UiBoxStyle.transparent): w 3D wklesly
 * rowek (wklesla ramka + tuz wewnatrz wypukla, kosztem paddingu, z
 * wewnetrznym obrysem pod tlem fill), plasko pojedyncza ramka grubosci
 * thickness. Dla recznie rysowanych boxow apki (np. 7amessage). */
void   ui_draw_groove(UiCtx *ctx, UiRect r, int thickness, const XColor *line,
                      const XColor *fill);
void   ui_draw_line(UiCtx *ctx, int x1, int y1, int x2, int y2, int thickness, const XColor *c);
void   ui_fill_circle(UiCtx *ctx, int cx, int cy, int radius, const XColor *c);
void   ui_draw_circle(UiCtx *ctx, int cx, int cy, int radius, int thickness, const XColor *c);
void   ui_fill_triangle(UiCtx *ctx, int x0, int y0, int x1, int y1, int x2, int y2, const XColor *c);
/* dowolny (takze wklesly/samoprzecinajacy sie) wielokat z n punktow
 * w kolorze c; n < 3 to no-op. Obrys wielokata/lamana o grubosci 1 px,
 * closed != 0 dorysowuje odcinek ostatni->pierwszy punkt; n < 2 to
 * no-op. Bez antyaliasingu, respektuja ui_set_clip, pts i c zostaja
 * wlasnoscia wywolujacego. Uzywane przez vicon.c (ikony wektorowe). */
void   ui_fill_polygon(UiCtx *ctx, const XPoint *pts, int n, const XColor *c);
void   ui_draw_polyline(UiCtx *ctx, const XPoint *pts, int n, int closed, const XColor *c);
/* plaska strzalka w kierunku dir (UI_ARROW_*) w kolorze foreground,
 * ostra (wyzsza niz szeroka), wysrodkowana w r - wspolny wyglad
 * strzalek scrollbarow/przyciskow stronicowania w apkach (dropdowny:
 * ui_draw_dropdown_arrow). Zawsze 2D, takze przy
 * "borderStyle: 3d" (cieniowanie trojkata bylo slabo widoczne) - 3D
 * zostaje na obrysie przycisku pod spodem. */
enum { UI_ARROW_UP, UI_ARROW_DOWN, UI_ARROW_LEFT, UI_ARROW_RIGHT };
void   ui_draw_arrow(UiCtx *ctx, UiRect r, int dir);
/* przycisk scrollbara w boxie: jak ui_button bez etykiety, ale tylko z
 * zewnetrznym obrysem (bez ui_draw_inner_bevel) i ze strzalka dir
 * (ui_draw_arrow) na wierzchu. Zwraca 1 przy kliknieciu. */
int    ui_arrow_button(UiCtx *ctx, UiRect r, int dir);
/* znacznik dropdownu: plaski, szeroki trojkat (podstawa 2x dluzsza niz
 * wysokosc) w kolorze foreground, wysrodkowany w r - odroznia "klik
 * rozwija liste" od ostrych strzalek przyciskow (ui_draw_arrow). dir:
 * UI_ARROW_UP (lista otwarta) lub UI_ARROW_DOWN (zamknieta); inne
 * wartosci rysuja sie jak DOWN. */
void   ui_draw_dropdown_arrow(UiCtx *ctx, UiRect r, int dir);

/* rysuje gotowa Pixmap p (o rozmiarze DOKLADNIE r.w x r.h, tej samej
 * glebi/wizualu co okno przekazane do ui_init) na backbufferze - do
 * osadzania zewnetrznych obrazkow, ktorych ui.c nie umie samo wczytac/
 * przeskalowac (np. ikon *.xpm zaladowanych przez libXpm w
 * utils/7acenter.c). Wlasnosc p (kiedy ja zwolnic przez XFreePixmap)
 * zostaje PO STRONIE WYWOLUJACEGO - ta funkcja tylko kopiuje piksele,
 * nie przejmuje pixmapy. Respektuje biezacy ui_set_clip (uzywa tego
 * samego ctx->gc co pozostale prymitywy). Brak obslugi maski ksztaltu/
 * przezroczystosci (v1) - obrazek rysuje sie jako pelny prostokat.
 * r.w<=0 lub r.h<=0 to no-op. */
void   ui_draw_pixmap(UiCtx *ctx, UiRect r, Pixmap p);

/* rysuje 1-bitowa bitmape w formacie XBM (bity od LSB, wiersz dopelniony
 * do pelnego bajtu - dokladnie to, co #include pliku .xbm daje jako
 * NAZWA_bits) w kolorze c, lewym gornym rogiem w (x, y). Kazdy ciagly
 * odcinek zapalonych bitow wiersza to jeden ui_fill_rect - bez Pixmap/
 * zasobow serwera do zwalniania, z kolorem motywu, respektuje
 * ui_set_clip. Bez skalowania. Ikony Material Symbols w utils/icons/
 * (utils/7atube.c, utils/7aexit.c). */
void   ui_draw_bitmap(UiCtx *ctx, int x, int y, int w, int h, const unsigned char *bits, const XColor *c);

/* ustawia ikone okna z bitmapy XBM (ten sam format co ui_draw_bitmap)
 * przez _NET_WM_ICON (kolor iconForeground, reszta przezroczysta) oraz
 * WM_HINTS icon_pixmap/icon_mask - pasek zadan/Alt-Tab/fvwm pokazuja ja
 * zamiast pustej ikony. Wolac po ui_init, najlepiej przed XMapWindow;
 * mozna wolac ponownie, zeby zmienic ikone w trakcie dzialania (np.
 * utils/7abiff.c - nowa poczta) - poprzednia bitmapa jest wtedy
 * zwalniana. Bitmapa serwera zyje do ui_destroy albo kolejnego wywolania
 * (WM ja czyta przez caly czas zycia okna). Ikony apek: utils/icons/NAZWA_48.xbm (Material
 * Symbols, 48 px). Zwraca 0 albo -1 (rozmiar > UI_ICON_MAX, blad Xlib). */
#define UI_ICON_MAX 64
int    ui_set_window_icon(UiCtx *ctx, int w, int h, const unsigned char *bits);

/* ogranicza kolejne rysowanie (fill/border/line/circle/tekst) do r,
 * dopoki nie wywolane ui_clear_clip - do przewijalnych obszarow (np.
 * siatka ikon w utils/7acenter.c), gdzie tresc poza widocznym viewportem
 * NIE ma sie rysowac na wierzchu sasiednich elementow UI.
 * Brak stosu (jeden poziom) - kolejne ui_set_clip zastepuje poprzednie. */
void   ui_set_clip(UiCtx *ctx, UiRect r);
void   ui_clear_clip(UiCtx *ctx);

/* dzieli row na n rownych kolumn z odstepem gap miedzy nimi (px) i zwraca
 * kolumne o indeksie col (0-based) - do osadzania widgetow obok siebie
 * w jednym wierszu zwroconym przez ui_box_next_rect */
UiRect ui_rect_col(UiRect row, int col, int n, int gap);

/* dzieli row na lewa/srodkowa/prawa czesc: left/right maja stala szerokosc
 * left_w/right_w (np. na przyciski), srodek wypelnia reszte (np. na tekst),
 * z odstepem gap po obu stronach srodka. Kazdy z wskaznikow wyjsciowych
 * moze byc NULL, jesli dana czesc nie jest potrzebna. */
void   ui_rect_split3(UiRect row, int left_w, int right_w, int gap,
                       UiRect *left, UiRect *mid, UiRect *right);

#endif
