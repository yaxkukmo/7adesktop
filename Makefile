CC = cc

# != dziala zarowno w GNU make, jak i w bmake (domyslny make na OpenBSD).
# $(shell ...) jest rozszerzeniem tylko GNU make, wiec go unikamy.
X11_CFLAGS != sh x11-flags.sh cflags
X11_LIBS != sh x11-flags.sh libs
SQLITE_CFLAGS != pkg-config --cflags sqlite3
SQLITE_LIBS != pkg-config --libs sqlite3
XPM_LIBS != sh x11-flags.sh xpm-libs
XRANDR_LIBS != sh x11-flags.sh xrandr-libs

CFLAGS = -Wall -Wextra -O2 -std=c99 $(X11_CFLAGS)
LIBS = $(X11_LIBS)

# 7askm-fetch nie uzywa X11/Xft (samodzielne narzedzie crona, patrz naglowek
# utils/7askm-fetch.c) - osobne CFLAGS bez X11_CFLAGS, zeby nie linkowac
# niepotrzebnych naglowkow/bibliotek do binarki, ktora ich nie potrzebuje.
CFLAGS_STD = -Wall -Wextra -O2 -std=c99

STRIP = strip

all: libui.a demo 7aweather 7asensors 7acal 7atodo 7atimer 7afilm 7amessage 7arss 7acenter 7abubbles 7aclip 7aexit 7abiff 7anotify 7askm 7askm-fetch 7aclock 7ajumps 7aping 7ashop 7agroff 7atube 7avol 7arun 7async 7async-serve 7acnc 7ascan 7aroot 7amount 7asnapshot 7awifi 7apicker 7adisplay
	$(STRIP) demo 7aweather 7asensors 7acal 7atodo 7atimer 7afilm 7amessage 7arss 7acenter 7abubbles 7aclip 7aexit 7abiff 7anotify 7askm 7askm-fetch 7aclock 7ajumps 7aping 7ashop 7agroff 7atube 7avol 7arun 7async 7async-serve 7acnc 7ascan 7aroot 7amount 7asnapshot 7awifi 7apicker 7adisplay

libui.a: ui.o vicon.o
	ar rcs $@ ui.o vicon.o

ui.o: ui.c ui.h
	$(CC) $(CFLAGS) -c ui.c -o ui.o

vicon.o: vicon.c vicon.h ui.h
	$(CC) $(CFLAGS) -c vicon.c -o vicon.o

demo: utils/demo.c utils/icons/widgets_48.xbm libui.a ui.h
	$(CC) $(CFLAGS) utils/demo.c -o demo -L. -lui $(LIBS)

7aweather: utils/7aweather.c utils/icons/partly_cloudy_day_48.xbm libui.a ui.h
	$(CC) $(CFLAGS) utils/7aweather.c -o 7aweather -L. -lui $(LIBS) -lm

7asensors: utils/7asensors.c utils/icons/monitor_heart_48.xbm libui.a ui.h
	$(CC) $(CFLAGS) utils/7asensors.c -o 7asensors -L. -lui $(LIBS)

7acal: utils/7acal.c utils/icons/calendar_month_48.xbm libui.a ui.h
	$(CC) $(CFLAGS) $(SQLITE_CFLAGS) utils/7acal.c -o 7acal -L. -lui $(LIBS) $(SQLITE_LIBS)

7atodo: utils/7atodo.c utils/icons/checklist_48.xbm libui.a ui.h
	$(CC) $(CFLAGS) $(SQLITE_CFLAGS) utils/7atodo.c -o 7atodo -L. -lui $(LIBS) $(SQLITE_LIBS)

7atimer: utils/7atimer.c utils/icons/timer_48.xbm libui.a ui.h
	$(CC) $(CFLAGS) utils/7atimer.c -o 7atimer -L. -lui $(LIBS)

7afilm: utils/7afilm.c utils/icons/camera_roll_48.xbm libui.a ui.h
	$(CC) $(CFLAGS) $(SQLITE_CFLAGS) utils/7afilm.c -o 7afilm -L. -lui $(LIBS) $(SQLITE_LIBS) -lm

7amessage: utils/7amessage.c utils/icons/chat_48.xbm utils/icons/info_48.xbm utils/icons/warning_48.xbm libui.a ui.h vicon.h
	$(CC) $(CFLAGS) utils/7amessage.c -o 7amessage -L. -lui $(LIBS)

7arss: utils/7arss.c utils/icons/rss_feed_48.xbm libui.a ui.h
	$(CC) $(CFLAGS) utils/7arss.c -o 7arss -L. -lui $(LIBS)

7acenter: utils/7acenter.c utils/icons/apps_48.xbm libui.a ui.h vicon.h
	$(CC) $(CFLAGS) utils/7acenter.c -o 7acenter -L. -lui $(LIBS) $(XPM_LIBS) -lm

7abubbles: utils/7abubbles.c utils/icons/bubble_chart_48.xbm libui.a ui.h vicon.h
	$(CC) $(CFLAGS) utils/7abubbles.c -o 7abubbles -L. -lui $(LIBS) $(XPM_LIBS)

7aclip: utils/7aclip.c utils/icons/content_paste_48.xbm libui.a ui.h
	$(CC) $(CFLAGS) utils/7aclip.c -o 7aclip -L. -lui $(LIBS)

7aexit: utils/7aexit.c utils/icons/power_settings_new_48.xbm utils/icons/restart_alt.xbm utils/icons/power_settings_new.xbm utils/icons/logout.xbm libui.a ui.h vicon.h
	$(CC) $(CFLAGS) utils/7aexit.c -o 7aexit -L. -lui $(LIBS)

7abiff: utils/7abiff.c utils/icons/mail_48.xbm utils/icons/mark_email_unread_48.xbm libui.a ui.h vicon.h
	$(CC) $(CFLAGS) utils/7abiff.c -o 7abiff -L. -lui $(LIBS)

7anotify: utils/7anotify.c utils/icons/notifications_48.xbm utils/icons/info_48.xbm utils/icons/warning_48.xbm libui.a ui.h vicon.h
	$(CC) $(CFLAGS) $(SQLITE_CFLAGS) utils/7anotify.c -o 7anotify -L. -lui $(LIBS) $(SQLITE_LIBS)

7askm: utils/7askm.c utils/icons/train_48.xbm libui.a ui.h
	$(CC) $(CFLAGS) $(SQLITE_CFLAGS) utils/7askm.c -o 7askm -L. -lui $(LIBS) $(SQLITE_LIBS)

7askm-fetch: utils/7askm-fetch.c
	$(CC) $(CFLAGS_STD) $(SQLITE_CFLAGS) utils/7askm-fetch.c -o 7askm-fetch $(SQLITE_LIBS)

7aclock: utils/7aclock.c utils/icons/schedule_48.xbm libui.a ui.h
	$(CC) $(CFLAGS) utils/7aclock.c -o 7aclock -L. -lui $(LIBS) -lm

7ajumps: utils/7ajumps.c utils/icons/apps_48.xbm utils/icons/checklist_48.xbm utils/icons/calendar_month_48.xbm utils/icons/volume_up_48.xbm utils/icons/monitor_heart_48.xbm utils/icons/power_settings_new_48.xbm libui.a ui.h
	$(CC) $(CFLAGS) utils/7ajumps.c -o 7ajumps -L. -lui $(LIBS)

7aping: utils/7aping.c utils/icons/network_ping_48.xbm libui.a ui.h
	$(CC) $(CFLAGS) utils/7aping.c -o 7aping -L. -lui $(LIBS)

7ashop: utils/7ashop.c utils/icons/shopping_cart_48.xbm libui.a ui.h
	$(CC) $(CFLAGS) $(SQLITE_CFLAGS) utils/7ashop.c -o 7ashop -L. -lui $(LIBS) $(SQLITE_LIBS)

7acnc: utils/7acnc.c utils/icons/precision_manufacturing_48.xbm libui.a ui.h
	$(CC) $(CFLAGS) utils/7acnc.c -o 7acnc -L. -lui $(LIBS) -lm

7agroff: utils/7agroff.c utils/icons/description_48.xbm libui.a ui.h vicon.h
	$(CC) $(CFLAGS) utils/7agroff.c -o 7agroff -L. -lui $(LIBS) $(XPM_LIBS)

7atube: utils/7atube.c utils/icons/smart_display_48.xbm utils/icons/menu.xbm utils/icons/hourglass_top.xbm utils/icons/hourglass_bottom.xbm libui.a ui.h vicon.h
	$(CC) $(CFLAGS) utils/7atube.c -o 7atube -L. -lui $(LIBS) $(XPM_LIBS)

7ascan: utils/7ascan.c utils/icons/camera_roll_48.xbm libui.a ui.h
	$(CC) $(CFLAGS) utils/7ascan.c -o 7ascan -L. -lui $(LIBS)

7aroot: utils/7aroot.c utils/icons/palette_48.xbm libui.a ui.h
	$(CC) $(CFLAGS) utils/7aroot.c -o 7aroot -L. -lui $(LIBS)

7amount: utils/7amount.c utils/icons/hard_drive_48.xbm libui.a ui.h vicon.h
	$(CC) $(CFLAGS) utils/7amount.c -o 7amount -L. -lui $(LIBS) $(XPM_LIBS)

7asnapshot: utils/7asnapshot.c utils/icons/screenshot_48.xbm libui.a ui.h vicon.h
	$(CC) $(CFLAGS) utils/7asnapshot.c -o 7asnapshot -L. -lui $(LIBS)

7awifi: utils/7awifi.c utils/icons/wifi_48.xbm libui.a ui.h vicon.h
	$(CC) $(CFLAGS) utils/7awifi.c -o 7awifi -L. -lui $(LIBS) $(XPM_LIBS)

7adisplay: utils/7adisplay.c utils/icons/computer_48.xbm libui.a ui.h vicon.h
	$(CC) $(CFLAGS) utils/7adisplay.c -o 7adisplay -L. -lui $(LIBS) $(XPM_LIBS) $(XRANDR_LIBS) -lm

7apicker: utils/7apicker.c utils/icons/colorize_48.xbm libui.a ui.h vicon.h
	$(CC) $(CFLAGS) utils/7apicker.c -o 7apicker -L. -lui $(LIBS) $(XPM_LIBS)

7avol: utils/7avol.c utils/icons/volume_up_48.xbm libui.a ui.h
	$(CC) $(CFLAGS) utils/7avol.c -o 7avol -L. -lui $(LIBS)

7arun: utils/7arun.c utils/icons/terminal_48.xbm libui.a ui.h vicon.h
	$(CC) $(CFLAGS) utils/7arun.c -o 7arun -L. -lui $(LIBS)

# 7async/7async-serve: synchronizacja organizer.db przez ssh (protokol w
# utils/7async-proto.h), bez X11 - jak 7askm-fetch.
7async: utils/7async.c utils/7async-proto.c utils/7async-proto.h
	$(CC) $(CFLAGS_STD) $(SQLITE_CFLAGS) utils/7async.c utils/7async-proto.c -o 7async $(SQLITE_LIBS)

7async-serve: utils/7async-serve.c utils/7async-proto.c utils/7async-proto.h
	$(CC) $(CFLAGS_STD) $(SQLITE_CFLAGS) utils/7async-serve.c utils/7async-proto.c -o 7async-serve $(SQLITE_LIBS)

clean:
	rm -f *.o *.a demo 7aweather 7asensors 7acal 7atodo 7atimer 7afilm 7amessage 7arss 7acenter 7abubbles 7aclip 7aexit 7abiff 7anotify 7askm 7askm-fetch 7aclock 7ajumps 7aping 7ashop 7agroff 7atube 7avol 7arun 7async 7async-serve 7acnc 7ascan 7aroot 7amount 7asnapshot 7awifi 7apicker 7adisplay

# install = install-bin + install-config. Domyslnie ~/bin, bez roota:
#   make install
# Do /usr/local/bin binarki jako root, konfiguracja jako uzytkownik
# (inaczej ~/.7a powstaloby w /root):
#   make && doas make install-bin BINDIR=/usr/local/bin && make install-config
# BINDIR musi byc w PATH - apki uruchamiaja sie nawzajem po nazwie.
# install-bin zalezy od binarek, nie od "all" (strip w "all" jako root
# zostawilby w drzewie pliki roota), "install -s" stripuje przy kopiowaniu.
# 7aconfigurator nie jest instalowany - szuka *.sample i organizer.sql
# obok siebie, wiec dziala z katalogu repo.
BINDIR = $(HOME)/bin
PROGS = 7aweather 7asensors 7acal 7atodo 7atimer 7afilm 7amessage 7arss 7acenter 7abubbles 7aclip 7aexit 7abiff 7anotify 7askm 7askm-fetch 7aclock 7ajumps 7aping 7ashop 7agroff 7atube 7avol 7arun 7async 7async-serve 7acnc 7ascan 7aroot 7amount 7asnapshot 7awifi 7apicker 7adisplay

install: install-bin install-config

install-bin: $(PROGS)
	install -d $(BINDIR)
	install -s -m 755 $(PROGS) $(BINDIR)

# ~/.7a, pliki *.sample i ~/.7a/organizer.db (patrz 7aconfigurator)
install-config:
	sh ./7aconfigurator -f

.PHONY: all clean install install-bin install-config
