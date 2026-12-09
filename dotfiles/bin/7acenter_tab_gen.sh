#!/usr/local/bin/ksh93
#set -x

SCRIPT_NAME=$(basename $0)

usage() {
  cat <<EOF

  Generate 7acenter tab config.

  Usage: ${SCRIPT_NAME} [-h] [-t type]
    -h   This text.
    -t type   File type.
EOF
}

case $# in
    0)
        usage
        exit
        ;;
esac

while getopts ":t:h" OPTION; do
  case $OPTION in
    h)
        usage
        exit
        ;;
    t)
        type=$OPTARG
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

set -o globstar
gen_line()
{
    name="$(basename "${1}")"
    echo "${name}|open.sh -n ${1}|~/.fvwm/icons/scalable/mimetypes/${type}.svg"
}

additionalePattern=""

if [[ $type = mm ]]; then
    additionalePattern=~/projects/groff/*.${type}
fi

for i in ~/**/*.${type} $additionalePattern
do
    gen_line "${i}"
done
