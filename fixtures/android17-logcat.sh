#!/system/bin/sh
# logcat for a guest that has no logd: Nestvane keeps the last part of Android's log itself and gives
# it as a file, the caller's own lines to an app and everything to the shell and the system. This
# prints what is kept and ends, as logcat -d does, whatever else is asked: there is no following the
# log, and no filtering by tag or priority. -t <n> prints the last n lines; -c and -g do nothing.
last=
while [ $# -gt 0 ]; do
    case "$1" in
        -c|--clear|-g|--buffer-size|-G|-S|--statistics|-p|--prune|-P) exit 0 ;;
        -t|-T|--tail) last=$2; shift ;;
        -t*) last=${1#-t} ;;
        -v|--format|-b|--buffer|-e|--regex|-m|--max-count|-f|--file|-r|-n|--pid|--uid) shift ;;
    esac
    shift
done
case "$last" in
    ''|*[!0-9]*) exec toybox cat /dev/nestvane-log ;;
    *) exec toybox tail -n "$last" /dev/nestvane-log ;;
esac
