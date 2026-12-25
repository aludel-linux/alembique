#!/bin/bash
# Makes a writable copy of a Gentoo system for the test container. The source is only read.
# On btrfs the copy shares its data with the source, so it takes almost no space.
#   container/make-root.sh /mnt/gentoo ~/.cache/resolver-p-work/gentoo
set -u
src=${1:?source root} dst=${2:?destination}
[[ -d $src/var/db/pkg ]] || { echo "$src is not a Gentoo root" >&2; exit 2; }
mkdir -p "$dst"/{usr,var/{db,lib,cache,tmp,log},proc,sys,dev,run,tmp,home,root,mnt,boot,media,srv}
copy() { cp -a --reflink=auto "$@" 2>>"$dst.skipped"; }
: > "$dst.skipped"
for l in bin lib lib64 sbin; do [[ -L $src/$l ]] && cp -a "$src/$l" "$dst/"; done
for d in "$src"/usr/*; do
    case ${d##*/} in src) mkdir -p "$dst/usr/src" ;; *) copy "$d" "$dst/usr/" & ;; esac
done
copy "$src/etc" "$dst/" &
[[ -d $src/opt ]] && copy "$src/opt" "$dst/" &
copy "$src/var/db/pkg" "$dst/var/db/" &
for d in portage gentoo; do [[ -e $src/var/lib/$d ]] && copy "$src/var/lib/$d" "$dst/var/lib/" & done
copy "$src/var/cache/edb" "$dst/var/cache/" &
wait
mkdir -p "$dst"/var/{cache/distfiles,cache/binpkgs,db/repos,log/portage}
chmod 1777 "$dst/tmp" "$dst/var/tmp"
echo "left out: $(wc -l < "$dst.skipped") paths, listed in $dst.skipped"
