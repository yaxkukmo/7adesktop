#!/usr/local/bin/ksh93
#
# terminal colors
#

SCRIPT_NAME=$(basename $0)

usage() {
  cat <<EOF

  Print 256 colors in terminal.

  Usage: ${SCRIPT_NAME} [-h]
    -h   This text.
EOF
}


while getopts ":h" OPTION; do
  case $OPTION in
    h)
        usage
        exit
        ;;
    :)
        echo "Error: Option -${OPTARG} requires an argument."
        usage
        exit 1
        ;;
    ?)
        echo "Error: Invalid option -${OPTARG}"
        usage
        exit 1
        ;;
  esac
done




for i in {0..255}; do 
    tput setaf $i; 
    print "color$i ######################################################"; 
done; 
tput sgr0;
