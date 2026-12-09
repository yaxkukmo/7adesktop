#!/usr/local/bin/ksh93
export XAUTHORITY=~/.Xauthority 
export DISPLAY=:0 
export PATH=$PATH:/usr/X11R6/bin

SCRIPT_NAME=$(basename $0)

usage() {
  cat <<EOF

  Change screen temperature.

  Usage: ${SCRIPT_NAME} [-h] [-n] [-d]
    -h   This text.
    -d   Day temperature.
    -n   Night temperature.
EOF
}

case $# in
    0)
        usage
        exit
        ;;
esac

while getopts ":dnh" OPTION; do
  case $OPTION in
    h)
        usage
        exit
        ;;
    n)
        time=night
        ;;
    d) 
        time=day
        ;;
    ?)
        echo "Error: Invalid option -${OPTARG}"
        usage
        exit 1
        ;;
  esac
done


if [[ $time == 'day' ]]; then
    xrandr --output $(xrandr | grep " connected" | awk '{ print $1 }') --gamma 0.9:1.0:1.0 
fi
if [[ $time == 'night' ]]; then
    xrandr --output $(xrandr | grep " connected" | awk '{ print $1 }') --gamma 0.8:0.8:0.8
fi
