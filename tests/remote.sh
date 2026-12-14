#!/bin/sh
# rivr - test runner helper: runs an executable on $REMOTE (user@host),
# all runs over one shared ssh connection; prints the remote machine with -m
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
ssh_() {
	ssh -o BatchMode=yes -o ControlMaster=auto -o ControlPath="$HOME/.ssh/rivr-%r@%h:%p" -o ControlPersist=120 "$REMOTE" "$@"
}
[ "$1" = -m ] && { ssh_ uname -m; exit; }
# -e: the byte order (le or be), for machine names that do not tell
[ "$1" = -e ] && { ssh_ "printf '\\001\\000' | od -An -tu2" | grep -q 256 && echo be || echo le; exit; }
# -c: the CPU capabilities Linux lists in /proc/cpuinfo (SPARC: cpucaps,
# Alpha: the cpu model, x86: flags)
[ "$1" = -c ] && { ssh_ "sed -n 's/^cpucaps[^:]*: *//p; s/^cpu model[^:]*: *//p; s/^flags[^:]*: *//p' /proc/cpuinfo | head -1"; exit; }
# the program's arguments are plain words, the remote shell splits them;
# REMOTE_LOCK (a file there) runs each program under flock, between other
# users' timed runs on a machine they share
exe=$1
shift
ssh_ 'd=$(mktemp -d ~/.rivr-XXXXXX) || exit 125; cat > $d/x && chmod +x $d/x && (cd $d && '"${REMOTE_LOCK:+flock $REMOTE_LOCK} "'./x '"$*"'); r=$?; rm -rf $d; exit $r' < "$exe"
