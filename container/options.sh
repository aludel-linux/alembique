#!/bin/bash
# Inside the container: proposals for /etc/portage, written and carried out; and the tree.   options.sh PROGRAM OUTPUT
# With emerge and with alm it should print the same.
[[ -d /src/container ]] || { echo "${0##*/} changes the system it runs in: only with container/run.sh" >&2; exit 2; }
p=$1 ov=/var/tmp/lab P=/etc/portage; exec > "${2:-/dev/stdout}" 2>&1
export NOCOLOR=1 CLEAN_DELAY=0 EMERGE_WARNING_DELAY=0
mkdir -p $ov/{profiles,metadata,lab} $P/repos.conf
echo lab > $ov/profiles/repo_name; echo lab > $ov/profiles/categories; printf 'masters = gentoo\nthin-manifests = true\n' > $ov/metadata/layout.conf
printf '[lab]\nlocation = %s\npriority = 90\n' $ov > $P/repos.conf/lab.conf
printf 'EMERGE_DEFAULT_OPTS=""\nFEATURES="-news"\nACCEPT_LICENSE="-* @FREE"\nPORTAGE_ELOG_SYSTEM="save_summary"\n' >> $P/make.conf
echo '=lab/masked-1' > $ov/profiles/package.mask
eb() { local pn=${1%-*}; mkdir -p $ov/lab/$pn; { printf 'EAPI=8\nDESCRIPTION="for tests"\nHOMEPAGE="https://example.org/"\nLICENSE="%s"\nSLOT="0"\nKEYWORDS="%s"\nS="${WORKDIR}"\nIUSE="extra"\nsrc_install() { insinto /opt/${PN}; newins - ${PV} <<< "$(usev extra)"; }\n' ${3:-MIT} ${2:-amd64}; cat; } > $ov/lab/$pn/$1.ebuild; }
eb use-1 <<< ""; eb test-1 '~amd64' <<< ""; eb lic-1 amd64 NVIDIA-r2 <<< ""; eb masked-1 <<< ""; eb plain-1 <<< ""; eb plain-2 '~amd64' <<< ""
eb wuse-1 <<< 'RDEPEND="lab/use[extra]"'; eb wtest-1 <<< 'RDEPEND="lab/test"'; eb wlic-1 <<< 'RDEPEND="lab/lic"'; eb wmask-1 <<< 'RDEPEND="lab/masked"'
eb all-1 <<< 'RDEPEND="lab/wuse lab/wtest lab/wlic"'; eb wnew-1 <<< 'RDEPEND=">=lab/plain-2"'
mkdir /tmp/keep; cp -a $P /tmp/keep/
state() { echo "installed: $(cd /var/db/pkg; ls -d lab/* 2>/dev/null | xargs)"; (cd $P; find . -newer /tmp/then -type f | sort | while read -r f; do echo "[$f]"; diff <(cat "$(sed 's/\._cfg[0-9]*_//' <<< "/tmp/keep/portage/$f")" 2>/dev/null) "$f" | grep '^>' ; done); }
step() { rm -rf $P; cp -a /tmp/keep/portage $P; touch /tmp/then; sleep 0.02; echo "== $*"; "$p" "$@" > /tmp/o 2>&1; echo "exit $?"; cp /tmp/o /var/tmp/o-$((n++)); state; "$p" -C $(cd /var/db/pkg; ls -d lab/* 2>/dev/null | sed 's/^/=/') > /dev/null 2>&1; }
n=0
step -1 lab/wuse
step -1 --autounmask-write lab/wuse
step -1 --autounmask-write lab/wtest
step -1 --autounmask-write lab/all
step -1 --autounmask --autounmask-write --autounmask-license=y lab/wlic
step -1 --autounmask-continue lab/wuse
step -1 --autounmask-continue lab/all
step -1 --autounmask-continue --autounmask lab/all
step -1 --autounmask-continue --autounmask lab/wnew
step -1 --autounmask=n --autounmask-write lab/wuse
step -1 --autounmask-continue --autounmask lab/wmask
step -1 --autounmask-write --autounmask-keep-masks=n --autounmask lab/wmask
step -1 --autounmask-only --autounmask lab/wtest
step -1 --backtrack=0 lab/all lab/plain
CONFIG_PROTECT="" step -1 --autounmask-write lab/wuse
