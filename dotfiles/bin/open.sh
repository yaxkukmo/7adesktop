#!/usr/local/bin/ksh93
#set -x
SCRIPT_NAME=$(basename "${0}")
newTerminal=0

usage() {
  cat <<EOF

  Open file.

  Usage: ${SCRIPT_NAME} [-h] [-n] file
    -h   This text.
    -n   New terminal.
EOF
}

case $# in
    0)
        usage
        exit
        ;;
esac

while getopts ":nh" OPTION; do
  case $OPTION in
    h)
        usage
        exit
        ;;
    n) 
        newTerminal=1
        ;;
    ?)
        print "Error: Invalid option -${OPTARG}"
        usage
        exit 1
        ;;
  esac
done

shift $((OPTIND - 1))

provided_file="${*}"

if [[ -z $provided_file ]]; then
    print "Error: No file provided."
    usage
    exit 1
fi


if [[ ! -r $provided_file ]]; then
    print "Error: File does not exist."
    usage
    exit 1
fi

ftype_output=$(file "$provided_file")
ftype="${ftype_output/${provided_file}:/}"

case "${ftype}" in
    *"ASCII"*)
        if [[ $newTerminal -eq 0 ]]; then
            nvim "$provided_file" 
        else
            urxvtc -e nvim "$provided_file" 
        fi
        ;;
    *"text executable")
        nvim "$provided_file" ;;
    *"PDF document"*)
        gv "$provided_file" ;;
    *"EPUB document"*)
        epr "$provided_file" ;;
    *"image"*)
        feh "$provided_file" ;;
    *"SQLite"*)
        visidata $provided_file ;;
esac
