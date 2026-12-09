#!/bin/ksh
#
# scan.sh - skan jednej klatki na Plustek OpticFilm 8100 pod OpenBSD.
#
# Backend genesys po każdej sesji potrzebuje resetu USB, którego libusb
# na OpenBSD nie obsługuje, więc skaner blokuje się po każdym skanie.
# Ten skrypt przed skanem wyłącza i włącza zasilanie portu USB skanera
# (usbportcycle), czeka na jego ponowne wykrycie przez system, sprawdza,
# czy skaner odpowiada (ahbtest -n 2), i dopiero wtedy skanuje.
#
# Użycie:
#   scan.sh plik.tiff [dodatkowe opcje scanimage]
# Przykłady:
#   scan.sh klatka01.tiff
#   scan.sh podglad.tiff --resolution 600
#
# Domyślnie: Color, 16 bitów, 3600 dpi. Opcje podane po nazwie pliku
# nadpisują domyślne, bo scanimage stosuje je w kolejności.

# --- konfiguracja ---------------------------------------------------------
USBBUS=/dev/usb0        # kontroler, do którego podłączony jest skaner
PORT=${PORT:-}          # port huba; puste = wykryj z dmesg ("ugen0 at uhub0 port 3")
VIDPID=07b3:130c        # Plustek OpticFilm 8100
TRIES=3                 # ile razy próbować resetu portu
BIN=$(dirname "$0")
PORTCYCLE=${PORTCYCLE:-$BIN/usbportcycle}
AHBTEST=${AHBTEST:-$BIN/ahbtest}
# ---------------------------------------------------------------------------

if [ $# -lt 1 ]; then
	echo "użycie: $(basename "$0") plik.tiff [opcje scanimage]" >&2
	exit 2
fi
out=$1
shift

if [ -e "$out" ]; then
	echo "$out już istnieje, nie nadpisuję" >&2
	exit 1
fi

bus=${USBBUS#/dev/usb}
PORT_FIXED=$PORT        # port podany ręcznie wyłącza wykrywanie

# "ugenN addr" skanera z usbdevs, np. "ugen0 3"
find_dev() {
	usbdevs -v -d "$USBBUS" 2>/dev/null | awk -v id="$VIDPID" '
	    /^addr / { addr = $2; sub(":", "", addr) }
	    $0 ~ id { f = 1 }
	    f && /driver:/ { print $2, addr + 0; exit }'
}

attach_count() {
	dmesg | grep -ac "at uhub[0-9]* port $PORT "
}

# port huba skanera: ostatni wpis "ugenN at uhubM port P" w dmesg dla
# ugen, który usbdevs przypisał skanerowi; wykrywany przy każdej próbie,
# więc przełożenie kabla do innego gniazda nic nie psuje
detect_port() {
	set -- $(find_dev)
	if [ -z "$1" ]; then
		echo "brak skanera $VIDPID w usbdevs, nie da się ustalić portu" >&2
		return 1
	fi
	p=$(dmesg | sed -n "s/^$1 at uhub[0-9]* port \([0-9]*\) .*/\1/p" | tail -1)
	if [ -z "$p" ]; then
		echo "brak wpisu \"$1 at uhub... port\" w dmesg;" \
		    "podaj port ręcznie: PORT=N $(basename "$0") ..." >&2
		return 1
	fi
	PORT=$p
}

reset_port() {
	if [ -z "$PORT_FIXED" ]; then
		detect_port || return 1
	fi
	before=$(attach_count)
	echo "reset portu $PORT na $USBBUS ..."
	"$PORTCYCLE" -f "$USBBUS" -p "$PORT" >/dev/null || return 1

	# czekaj na NOWE podłączenie w dmesg (do ok. 15 s), żeby nie złapać
	# starego wpisu sprzed odłączenia
	i=0
	while [ $(attach_count) -le $before ]; do
		((i = i + 1))
		if [ $i -gt 30 ]; then
			echo "system nie wykrył skanera ponownie" >&2
			return 1
		fi
		sleep 0.5
	done

	set -- $(find_dev)
	ugen=$1
	addr=$2
	if [ -z "$ugen" ]; then
		echo "brak skanera $VIDPID w usbdevs" >&2
		return 1
	fi
	echo "skaner wykryty jako $ugen, adres $addr"

	# uprawnienia; w OpenBSD /dev to zwykłe pliki, więc chown zostaje
	# na stałe, dopóki skaner dostaje ten sam numer ugen
	if [ ! -w "/dev/$ugen.00" ]; then
		echo "brak uprawnień do /dev/$ugen.*, poprawiam przez doas ..."
		doas chown "$(id -un)" /dev/"$ugen".* || return 1
	fi

	# chwila dla firmware skanera, potem sprawdzenie, czy odpowiada
	sleep 1
	if ! "$AHBTEST" -n 2 >/dev/null 2>&1; then
		echo "skaner nie odpowiada po resecie" >&2
		return 1
	fi
	return 0
}

n=1
until reset_port; do
	if [ $n -ge $TRIES ]; then
		echo "nie udało się przywrócić skanera po $TRIES próbach;" \
		    "odłącz i podłącz kabel USB" >&2
		exit 1
	fi
	((n = n + 1))
	echo "ponawiam ($n/$TRIES) ..."
done

dev=$(printf 'genesys:libusb:%03d:%03d' "$bus" "$addr")
echo "skanuję do $out ($dev) ..."
exec scanimage -d "$dev" --source 'Transparency Adapter' \
    --mode Color --depth 16 --resolution 3600 \
    "$@" --format=tiff --progress -o "$out"
