#!/bin/sh
# rivr - the cases of tests/tools/fdisk.rv
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
mkdir -p $1 && cd $1 || exit 1
export LC_ALL=C

run() {
	printf '== %s\n' "$*"
	$PROG "$@" > out 2> err
	echo "-- exit $?"
	cat out
	sed 's/^/E: /' err
}

hex() {
	printf '%s: ' "$1"
	od -An -v -tx1 -j $2 -N $3 $4 | tr -s ' '
}

disk() {
	rm -f $1
	dd if=/dev/zero of=$1 bs=1M count=$2 2>/dev/null
}

G=01234567-89AB-CDEF-0123-456789ABCDEF
U=11111111-2222-3333-4444-555555555555
disk g.img 64
run g.img new gpt id=$G add 10M efi name=esp uuid=$U add 20M add 8M swap number=5 add rest name=root show
hex 'primary' 512 8 g.img
hex 'backup' $((64 * 1024 * 1024 - 512)) 8 g.img
hex 'pmbr' 446 16 g.img
run g.img delete 2 set 5 size=4M type=raid set 1 boot=on name=boot info 1 free
run g.img set 5 size=rest show
run -l g.img

disk m.img 64
run m.img new mbr id=0x12345678 add 8M boot add 8M swap add extended add 4M logical add 4M lvm logical add rest fat32
hex 'mbr' 440 72 m.img
hex 'ebr 5' $((34816 * 512 + 446)) 32 m.img
run m.img delete 6 add 2M logical type=0x07 delete 3
run m.img set 7 size=3M set 2 boot=on show info 5

disk a.img 64
run a.img new apm add 1M bootstrap name=boot add 20M hfs name=MacOS add rest name=linux
hex 'ddr' 0 8 a.img
hex 'map' 512 16 a.img
run a.img delete 1
run a.img delete 3 info 3 show

disk s.img 64
run s.img new sun add 10M add 5M swap add rest type=sunos-swap show
hex 'sun' 508 4 s.img
run s.img add 1M start=1000
run s.img set 1 size=1500K info 1
run s.img types

disk i.img 64
run i.img new sgi add 10M xfs add rest show
hex 'sgi' 0 8 i.img

disk k.img 64
run -b 4096 k.img new gpt id=$G add 25% add start=8192 size=1M swap
run k.img

printf '== script\n'
printf '%s\n' 'show # comment' 'add 2M name="EFI boot" efi' 'set 1 type=lvm' 'bogus' |
	$PROG g.img - > out 2> err
echo "-- exit $?"
cat out
sed 's/^/E: /' err
run g.img

run -n g.img new mbr add 1M
run g.img new mbr add 1M
hex 'old backup' $((64 * 1024 * 1024 - 512)) 8 g.img
run g.img add 1G
run g.img add 1M type=nothing
run g.img set 1 name=x
run g.img new hfs
run g.img info 9
run g.img frob
run missing.img
run
