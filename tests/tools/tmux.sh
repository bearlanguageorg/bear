#!/bin/sh
# rivr - the cases of tests/tools/tmux.rv: CLI options, PTY command output,
# VT100 screen sequences, input forwarding, pane splits and window management
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
d=$1
mkdir -p "$d" || exit 1
export LC_ALL=C

CB=$(printf '\002')

echo "== version and help"
$PROG -V
echo "-- exit $?"
$PROG -h
echo "-- exit $?"

echo "== single pane command and scroll"
$PROG -x 32 -y 5 -s dev -n run -- /bin/sh -c 'printf "line1\nline2\nline3\nline4\nline5\n"' < /dev/null
echo "-- exit $?"

echo "== vt100 cup cursor erase sgr tab cr bs"
$PROG -x 32 -y 5 -s vt -n term -- /bin/sh -c 'printf "XXXX\rAB\010C\tZ\n\033[2;4H\033[1;32mhi\033[0m\033[s!\033[u?\033[3;1HkeepXXXX\033[3;5H\033[K\033[4;1H\033[2Cok"' < /dev/null
echo "-- exit $?"

echo "== input forwarding and literal ctrl-b"
printf '%s%sok\n' "$CB" "$CB" | $PROG new -x 30 -y 4 -s io -n sh -- /bin/sh -c 'IFS= read line; printf "\033[2J\033[Hgot:%s\n" "$line" | tr "\002" "B"'
echo "-- exit $?"

echo "== vertical and horizontal splits"
printf '%s%%%s"%sd' "$CB" "$CB" "$CB" | $PROG new-session -x 30 -y 7 -s work -n sh -- /bin/sh -c 'exec cat'
echo "-- exit $?"

echo "== cycle pane and close pane"
printf '%s%%%so%sx%sd' "$CB" "$CB" "$CB" "$CB" | $PROG -x 30 -y 5 -s work -n sh -- /bin/sh -c 'exec cat'
echo "-- exit $?"

echo "== windows create switch and close"
printf '%sc%sc%sp%s0%sn%sd' "$CB" "$CB" "$CB" "$CB" "$CB" "$CB" | $PROG -x 40 -y 4 -s win -n sh -- /bin/sh -c 'exec cat'
echo "-- exit $?"

printf '%sc%s&%sd' "$CB" "$CB" "$CB" | $PROG -x 40 -y 4 -s win -n sh -- /bin/sh -c 'exec cat'
echo "-- exit $?"

echo "== errors"
$PROG -Z 2> "$d/err"
echo "-- exit $?"
cat "$d/err"
$PROG -x 2 2> "$d/err"
echo "-- exit $?"
cat "$d/err"
rm -rf "$d"
