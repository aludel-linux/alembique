#!/bin/bash
# Inside the container: the base and the ports (/etc/alembique/base.conf), tried on small packages in a foreign overlay.
[[ -d /src/container ]] || { echo "${0##*/} changes the system it runs in: only with container/run.sh" >&2; exit 2; }
export CLEAN_DELAY=0 NO_COLOR=1
cp "$([[ -x /work/alm ]] && echo /work/alm || echo /src/build/alm)" /usr/local/bin/alm
ov=/var/tmp/lab; bad=0; ran=0
ok() { ran=$((ran+1)); if eval "$2"; then :; else echo "FAILED: $1   ($2)"; bad=$((bad+1)); tail -25 /tmp/o; fi; }
has() { grep -qe "$1" /tmp/o; }
r() { alm "$@" > /tmp/o 2>&1; }
mkdir -p $ov/{profiles,metadata} /etc/portage/repos.conf /etc/alembique
echo lab > $ov/profiles/repo_name; echo lab > $ov/profiles/categories
printf 'masters = gentoo\nthin-manifests = true\nsign-manifests = false\n' > $ov/metadata/layout.conf
printf '[lab]\nlocation = %s\npriority = 90\n' $ov > /etc/portage/repos.conf/lab.conf
printf 'FEATURES="${FEATURES} -parallel-fetch"\nALM_BARS="no"\n' >> /etc/portage/make.conf
eb() { # eb CATEGORY/NAME VERSION [LINE...]
	mkdir -p $ov/$1; local f=$ov/$1/${1#*/}-$2.ebuild
	printf 'EAPI=8\nDESCRIPTION="for tests"\nHOMEPAGE="https://example.org/"\nLICENSE="MIT"\nSLOT="0"\nKEYWORDS="amd64 ~amd64"\nS="${WORKDIR}"\n' > $f
	shift 2; printf '%s\n' "$@" >> $f
}
sed=$(basename /var/db/pkg/sys-apps/sed-*)
eb lab/port 1 'RDEPEND="sys-apps/sed"' 'src_install() { newbin - lab-port <<<"echo port"; }'
eb lab/greedy 1 'RDEPEND=">=sys-apps/sed-99"'
eb lab/mine 1; eb lab/mine 2
eb lab/thief 1 'src_install() { into /usr; newbin - sed <<<"echo stolen"; }'

r -p @base; ok "no such set without base.conf" "[[ $? != 0 ]] && has 'no such set'"
echo '# only the main repository' > /etc/alembique/base.conf
r -1q lab/port; ok "a port installs" "lab-port | grep -q port"
r -p sys-apps/sed; ok "the base is not for ports" "has 'belongs to the base' && has 'alm --base sys-apps/sed'"
r -puD @system; ok "nor as a set" "has '@system is the base'"
r -p --base sys-apps/sed; ok "with --base" "has 'sys-apps/sed'  && ! has 'belongs to'"
r -C sys-apps/sed; ok "it cannot be removed" "[[ -d /var/db/pkg/sys-apps/$sed ]] && has 'belongs to the base'"
r -1q lab/thief; ok "nor its files replaced" "[[ $(echo a | sed s/a/b/) == b && ! -d /var/db/pkg/lab/thief-1 ]]"

eb sys-apps/sed 99
r -p --base -1u sys-apps/sed; ok "a newer one elsewhere does not count" "! has '::lab'"
r -1p lab/greedy; ok "a port that needs it is refused" "has 'greedy' && ! has '^Total.*2 packages'"
r -1p --base lab/greedy; ok "with --base as well" "! has 'sed-99::lab'"
echo 'repos gentoo lab' > /etc/alembique/base.conf
r -1p lab/greedy; ok "now it says what would help" "has 'needs a change of the base' && has 'sys-apps/sed-99' && has 'alm --base'"
r -1p --base lab/greedy; ok "and that works" "has 'sed-99::lab' && has '^Total: 2'"
sed -i 's/^KEYWORDS=.*/KEYWORDS="~arm64"/' $ov/sys-apps/sed/sed-99.ebuild; echo '# main only' > /etc/alembique/base.conf
r -1p --base --autounmask-keep-masks=n lab/greedy; ok "nor when it would have to be unmasked" "! has 'sed-99::lab' && ! has '^=\\?sys-apps/sed.*[*][*]'"
rm -r $ov/sys-apps

printf 'repos gentoo lab\nlab/mine\n' > /etc/alembique/base.conf
r -1q '=lab/mine-1'; ok "something new may join" "[[ -d /var/db/pkg/lab/mine-1 ]]"
r -p --depclean; ok "what is listed stays" "has 'lab/port' && ! has 'lab/mine'"
r -1uq lab/mine; ok "and is held" "[[ -d /var/db/pkg/lab/mine-1 ]] && has 'belongs to the base'"
r --base -1uq lab/mine; ok "until --base" "[[ -d /var/db/pkg/lab/mine-2 && ! -d /var/db/pkg/lab/mine-1 ]]"
r --base -C lab/mine; ok "removed on purpose" "[[ ! -d /var/db/pkg/lab/mine-2 ]]"
echo 'repos nowhere' > /etc/alembique/base.conf
r -p lab/port; ok "a mistake in the file is said" "has 'there is no repository nowhere'"
echo "$ran checks, $bad failed"; exit $((bad > 0))
