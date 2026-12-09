#!/bin/ksh
#
# negative.sh - konwersja skanu czarno-białego negatywu (16-bit TIFF ze
# scanimage, tryb Color) na pozytyw.
#
# Skaner zapisuje transmisję światła liniowo. Ludzkie oko i papier
# fotograficzny pracują w skali gęstości optycznej (logarytm transmisji),
# więc konwersja odbywa się w tej skali:
#   1. kanał zielony (najmniej szumu; film cz-b nie ma koloru),
#   2. obcięcie brzegów klatki (ramka nośnika zaburza poziomy),
#   3. log(transmisja) - liniowo w gęstości,
#   4. rozciągnięcie między najgęstszym a najrzadszym miejscem klatki,
#   5. odwrócenie na pozytyw, opcjonalnie gamma do smaku.
#
# Proste odwrócenie liniowe (1 - T) ściska gęste partie negatywu, czyli
# światła zdjęcia, w kilka procent zakresu - stąd brak szczegółów.
#
# Użycie:
#   negative.sh [-g gamma] [-k kontrast] [-m środek] [-c procent] [-s procent]
#           [-R kąt] [-H] [-V] [-r] wejście.tiff [wyjście.tif]
#     -g  gamma końcowa (domyślnie 1.0; >1 rozjaśnia, <1 przyciemnia)
#     -k  kontrast półtonów krzywą S (domyślnie 0 = bez zmian; 2-3 wyraźnie
#         więcej, 5+ mocno; ujemny zmniejsza). Nie obcina świateł ani cieni.
#     -m  środek krzywej kontrastu w % jasności (domyślnie 50)
#     -c  procent pikseli obcinanych na każdym końcu (domyślnie 0.05)
#     -s  procent obcinany z każdego brzegu klatki (domyślnie 4)
#     -R  obrót zgodnie z ruchem wskazówek zegara: 90, 180 albo 270
#         (270 = 90 w lewo)
#     -H  odbicie poziome (lewo-prawo), po obrocie
#     -V  odbicie pionowe (góra-dół), po obrocie
#     -r  to samo co -R 180 (zgodność wstecz)
#
# Wymaga ImageMagick (convert lub magick).

gamma=1.0
contrast=0
mid=50
clip=0.05
shave=4
rotate=
flop=
flip=

while getopts g:k:m:c:s:rR:HV opt; do
	case $opt in
	g) gamma=$OPTARG ;;
	k) contrast=$OPTARG ;;
	m) mid=$OPTARG ;;
	c) clip=$OPTARG ;;
	s) shave=$OPTARG ;;
	r) rotate="-rotate 180" ;;
	R) case $OPTARG in
	   90|180|270) rotate="-rotate $OPTARG" ;;
	   *) echo "-R: kąt musi być 90, 180 albo 270" >&2; exit 2 ;;
	   esac ;;
	H) flop=-flop ;;
	V) flip=-flip ;;
	*) echo "użycie: $(basename "$0") [-g gamma] [-k kontrast] [-m środek]" \
	       "[-c procent] [-s procent] [-R kąt] [-H] [-V] [-r] wejście.tiff [wyjście.tif]" >&2
	   exit 2 ;;
	esac
done
shift $((OPTIND - 1))

if [ $# -lt 1 ]; then
	echo "użycie: $(basename "$0") [-g gamma] [-k kontrast] [-m środek]" \
	    "[-c procent] [-s procent] [-R kąt] [-H] [-V] [-r] wejście.tiff [wyjście.tif]" >&2
	exit 2
fi
in=$1
out=${2:-${in%.*}-poz.tif}

# kontrast: krzywa S (sigmoida) wokół środka; ujemny = odwrotna krzywa
case $contrast in
0|0.0|"")	sigmoid= ;;
-*)	sigmoid="+sigmoidal-contrast ${contrast#-}x${mid}%" ;;
*)	sigmoid="-sigmoidal-contrast ${contrast}x${mid}%" ;;
esac

if command -v magick >/dev/null 2>&1; then
	IM="magick"
else
	IM="convert"
fi

$IM "$in" -channel G -separate +channel \
    -shave "${shave}%x${shave}%" +repage \
    -evaluate Log 65535 \
    -contrast-stretch "${clip}%x${clip}%" \
    -negate \
    -gamma "$gamma" \
    $sigmoid \
    $rotate $flop $flip \
    -depth 16 "$out" || exit 1

echo "$out"
