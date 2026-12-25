#!/bin/bash
# Inside the container: the kernel manager, on sources that only look like a kernel. They build in a second.
#   kernels.sh [PART]...     parts: options patches known sources build remove boot loader finished
[[ -d /src/container ]] || { echo "${0##*/} changes the system it runs in: only with container/run.sh" >&2; exit 2; }
export NO_COLOR=1 CLEAN_DELAY=0 ASAN_OPTIONS=detect_leaks=0:verify_asan_link_order=0:log_path=/work/san UBSAN_OPTIONS=print_stacktrace=1:log_path=/work/san
cp "$([[ -x /work/alm ]] && echo /work/alm || echo /src/build/alm)" /usr/local/bin/alm
ov=/var/tmp/lab; bad=0; ran=0; want=" ${*:-options patches known sources build remove boot loader finished} "
part() { [[ $want == *" $1 "* ]] && echo "== $1"; }
ok() { ran=$((ran+1)); if eval "$2"; then :; else echo "FAILED: $1   ($2)"; bad=$((bad+1)); tail -${LINES_:-30} /tmp/o; fi; }
has() { grep -qe "$1" /tmp/o; }
r() { alm "$@" >/tmp/o 2>&1 </dev/null; }
rm -rf /lib/modules/* /usr/src/linux* /boot/* /var/db/pkg/sys-kernel/*-sources-*; # of this throw-away copy
mkdir -p /usr/src /boot; rm -rf /etc/kernel/postinst.d /etc/kernel/config.d /var/db/pkg/x11-drivers/nvidia-drivers-* /var/db/pkg/app-laptop/omen-space-*
mkdir -p $ov/{profiles,metadata,eclass} /etc/portage/repos.conf
echo lab > $ov/profiles/repo_name; echo sys-kernel > $ov/profiles/categories
printf 'masters = gentoo\nthin-manifests = true\nsign-manifests = false\n' > $ov/metadata/layout.conf
printf '[lab]\nlocation = %s\npriority = 90\n' $ov > /etc/portage/repos.conf/lab.conf
printf 'FEATURES="${FEATURES} -parallel-fetch"\nALM_BARS="no"\nMAKEOPTS="-j3"\n' >> /etc/portage/make.conf
# Eclasses of the same names, so that these count as kernels.
cat > $ov/eclass/kernel-2.eclass <<'X'
DESCRIPTION="sources for tests"; SLOT=${PV}; KEYWORDS="amd64 ~amd64"; LICENSE="MIT"; S=${WORKDIR}/linux-${PV}-${PN%-sources}
kernel-2_src_unpack() {
	mkdir -p "${S}"/{arch/x86/boot,arch/x86,include,scripts,init} || die
	printf 'line one\nline two\nline three\n' > "${S}"/init/main.c; printf 'config X86_NATIVE_CPU\n' > "${S}"/arch/x86/Kconfig.cpu
	sed -e "s/@V@/${PV}/; s/@N@/${PN%-sources}/" "${FILESDIR}"/Makefile > "${S}"/Makefile || die
}
kernel-2_src_install() { dodir /usr/src; cp -a "${S}" "${ED}"/usr/src/ || die; }
kernel-2_src_compile() { :; }
EXPORT_FUNCTIONS src_unpack src_compile src_install
X
cat > $ov/eclass/kernel-install.eclass <<'X'
DESCRIPTION="a finished one"; SLOT=${PV}; KEYWORDS="amd64 ~amd64"; LICENSE="MIT"; S=${WORKDIR}
kernel-install_src_install() {
	local r=${PV}-${PN%-kernel}-dist; insinto /lib/modules/${r}/kernel; newins - a.ko <<<x; insinto /lib/modules/${r}; newins - modules.dep <<<x; newins - config <<<CONFIG_MODULES=y
	insinto /usr/src/linux-${r}; newins - Makefile <<<all:
}
kernel-install_pkg_postinst() { bzimage ${PV}-${PN%-kernel}-dist > "${EROOT}"/boot/vmlinuz-${PV}-${PN%-kernel}-dist; }
kernel-install_src_compile() { :; }
EXPORT_FUNCTIONS src_compile src_install pkg_postinst
X
cat > /usr/local/bin/bzimage <<'X'
#!/usr/bin/python3
import sys
b=bytearray(300000); b[0x202:0x206]=b"HdrS"; b[0x20e:0x210]=b"\0\x30"; t=(sys.argv[1]+" (me@lab) #1").encode()+b"\0"; b[0x3200:0x3200+len(t)]=t
sys.stdout.buffer.write(bytes(b))
X
chmod +x /usr/local/bin/bzimage
for v in 9.1.0 9.2.0 9.10.0; do mkdir -p $ov/sys-kernel/lab-sources/files; printf 'EAPI=8\ninherit kernel-2\n' > $ov/sys-kernel/lab-sources/lab-sources-$v.ebuild; done
printf 'EAPI=8\ninherit kernel-2\nKEYWORDS="~arm64"\n' > $ov/sys-kernel/lab-sources/lab-sources-9.20.0.ebuild; sed 's/~arm64/~amd64/' $ov/sys-kernel/lab-sources/lab-sources-9.20.0.ebuild > $ov/sys-kernel/lab-sources/lab-sources-9.21.0.ebuild
echo 'ACCEPT_KEYWORDS="amd64"' >> /etc/portage/make.conf
for n in done-kernel done-kernel-bin; do mkdir -p $ov/sys-kernel/$n; for v in 9.3.0 9.4.0; do printf 'EAPI=8\ninherit kernel-install\n' > $ov/sys-kernel/$n/$n-$v.ebuild; done; done
# A build system in which settings depend on each other and one of them does not exist.
cat > $ov/sys-kernel/lab-sources/files/Makefile <<'X'
# The name is known from auto.conf, as in a real kernel: only a build or syncconfig renews that.
.DEFAULT_GOAL := all
R = @V@-@N@$(shell sed -n 's/^CONFIG_LOCALVERSION="\(.*\)"/\1/p' include/config/auto.conf 2>/dev/null)
syncconfig:
	@if grep -qs on nosync; then exit 0; fi; mkdir -p include/config; cp .config include/config/auto.conf
sync: syncconfig
	@cp .config include/config/auto.conf
all: sync
	@$(MAKE) -s real
real: vmlinux.o
	@mkdir -p include arch/x86/boot; echo '#define X' > include/x.h; bzimage $$(cat liar 2>/dev/null || echo $(R)) > arch/x86/boot/bzImage; echo "x $(R)" > System.map; mkdir -p include/config; echo $(R) > include/config/kernel.release
	@if grep -q BROKEN=y .config; then echo "init/main.c:3: error: broken on purpose"; exit 1; fi
vmlinux.o: init/main.c
	@for i in 1 2 3 4 5 6; do echo "  CC      kernel/$$i.o"; done; cp init/main.c vmlinux.o; echo "$(KCFLAGS)|$(LLVM)" > flags
clean:
	@rm -f vmlinux.o; echo cleaned >> cleaned
defconfig:
	@printf 'CONFIG_MODULES=y\nCONFIG_DEF=y\n' > .config
olddefconfig:
	@grep -v 'CONFIG_SCHED_BORE\|^CONFIG_CC_IS_CLANG' .config > .c2; { [ -z "$(LLVM)" ] || echo CONFIG_CC_IS_CLANG=y; } >> .c2; mv .c2 .config
localmodconfig:
	@read a; echo "$(LSMOD)" > lsmod; sed -i '/CONFIG_UNUSED/d' .config
kernelrelease:
	@echo $(R)
image_name:
	@echo arch/x86/boot/bzImage
modules_install:
	@mkdir -p /lib/modules/$(R)/kernel; echo x > /lib/modules/$(R)/kernel/a.ko; echo > /lib/modules/$(R)/modules.dep; ln -sfn $(CURDIR) /lib/modules/$(R)/build
X
# What installkernel, dracut and depmod would do.
mkdir -p /usr/local/sbin; export PATH=/usr/local/sbin:/usr/local/bin:$PATH
printf '#!/bin/sh\nset -e\nfor f in vmlinuz:$2 System.map:$3 config:.config; do t=$4/${f%%%%:*}-$1; [ ! -e $t ] || mv $t $t.old; cp ${f#*:} $t; done\n[ -e /tmp/no-initramfs ] || head -c 20000 /dev/zero > $4/initramfs-$1.img\nfor h in /etc/kernel/postinst.d/*; do [ ! -x $h ] || $h $1 $4/vmlinuz-$1; done\n' > /usr/local/sbin/installkernel
printf '#!/bin/sh\nfor f; do :; done; echo "$@" >> /tmp/dracut; head -c 21000 /dev/zero > $f\n' > /usr/local/sbin/dracut
printf '#!/bin/sh\necho "$@" >> /tmp/depmod\n' > /usr/local/sbin/depmod
printf '#!/bin/sh\nexit 0\n' > /usr/local/sbin/dkms; for p in bc flex bison pahole clang ld.lld; do type -P $p >/dev/null || printf '#!/bin/sh\n' > /usr/local/sbin/$p; done
chmod +x /usr/local/sbin/*
cat > /usr/bin/grub-editenv <<'X'
#!/bin/bash
# the real one wants to know the disk, and there is none
f=$1 c=$2; shift 2; case $c in create) echo '# GRUB Environment Block' > $f;; list) grep -v '^#' $f;; unset) for x; do sed -i "/^$x=/d" $f; done;; set) for x; do sed -i "/^${x%%=*}=/d" $f; echo "$x" >> $f; done;; esac; :
X
grub() { # a stand-in: what grub-mkconfig writes, for the kernels in /boot
	mkdir -p /boot/grub
	cat > /usr/local/bin/grub-mkconfig <<'X'
#!/bin/bash
. /etc/default/grub; [[ $GRUB_FAIL ]] && { echo "syntax error"; exit 1; }
{ printf '#\n# DO NOT EDIT THIS FILE\n#\nif [ "${next_entry}" ] ; then\n   set default="${next_entry}"\nelse\n   set default="%s"\nfi\nset timeout=%s\n' "$([[ $GRUB_DEFAULT == saved ]] && echo '${saved_entry}' || echo $GRUB_DEFAULT)" "$GRUB_TIMEOUT"
for k in $([[ $GRUB_EMPTY ]] || ls -r /boot/vmlinuz-*[0-9]* | grep -v old); do v=${k#/boot/vmlinuz-}; printf "menuentry 'Lab, with Linux %s' --class lab \$menuentry_id_option 'lab-%s' {\n\tlinux\t/@%s root=/dev/lab ro %s\n\tinitrd\t/@/boot/initramfs-%s.img\n}\n" $v $v $k "$GRUB_CMDLINE_LINUX_DEFAULT" $v; done; } > $2
X
	chmod +x /usr/local/bin/grub-mkconfig; printf 'GRUB_DEFAULT=0\nGRUB_TIMEOUT=5\nGRUB_CMDLINE_LINUX_DEFAULT="quiet mitigations=off"\n' > /etc/default/grub; grub-editenv /boot/grub/grubenv create; grub-mkconfig -o /boot/grub/grub.cfg
}
have() { [[ -e /boot/vmlinuz-$1 && -d /lib/modules/$1 && -e /boot/initramfs-$1.img ]]; }

if part options; then
	r kernel options; ok "lists" "has 'hz .*1000' && has 'lto' && ! has '^\*'"
	r kernel options hz=1000 name=mine CONFIG_FOO=m; ok "sets" "has '^\* hz *1000' && has '^\* name *-mine' && has 'CONFIG_FOO=m' && grep -q '^CONFIG_HZ_1000=y' /etc/kernel/config.d/90-alm.config"
	r kernel options hz=7; ok "refuses" "[[ $? != 0 ]] && has 'hz can be 100 250 300 1000'"
	r kernel options hz= name= CONFIG_FOO=; ok "forgets" "[[ ! -e /etc/kernel/config.d/90-alm.config ]]"
	su portage -s /bin/bash -c "alm kernel options hz=100" >/tmp/o 2>&1; ok "only root" "has 'only root'"
	r kernel available; ok "packages with kernels" "has 'lab-sources *9.10.0 *9.21.0 .*sources' && has 'done-kernel  *9.4.0 .*finished' && has 'gentoo-sources' && ! has 'linux-headers'"
	r kernel; ok "none yet" "has 'There are no kernels here'"
	r kernel nonsense; ok "usage" "[[ $? == 2 ]] && has 'alm kernel install'"
	r kernel install lab-9.21.0 --yes; ok "testing" "[[ $? != 0 ]] && has 'marked as testing; --testing accepts it' && [[ ! -e /etc/portage/package.accept_keywords/alm-kernel ]]"
	r kernel install lab-9.20.0 --yes --testing; ok "not for another processor" "[[ $? != 0 ]] && has 'no keyword for this kind' && ! grep -rq 9.20.0 /etc/portage/package.accept_keywords"
	r kernel install lab --yes --testing; ok "the newest of all" "have 9.21.0-lab && grep -rq '=sys-kernel/lab-sources-9.21.0 ~amd64' /etc/portage/package.accept_keywords"; rm -rf /boot/* /lib/modules/* /usr/src/linux*
	r kernel install nosuch --yes; ok "unknown" "has 'no repository has a kernel called'"
	ln -s alm /usr/local/bin/alm-look; alm-look kernel options hz=100 >/tmp/o 2>&1; ok "the one that only looks changes nothing" "[[ ! -e /etc/kernel/config.d/90-alm.config ]]"
fi

if part patches; then
	r kernel install lab-9.1.0 --yes; ok "sources, built" "have 9.1.0-lab && has '9.1.0-lab is installed'"
	printf 'Subject: [PATCH] Second line\n--- a/init/main.c\n+++ b/init/main.c\n@@ -1,3 +1,3 @@\n line one\n-line two\n+line 2\n line three\n' > /tmp/two.patch
	printf -- '--- a/init/main.c\n+++ b/init/main.c\n@@ -1,3 +1,3 @@\n line one\n-line 2\n+line 2b\n line three\n' | gzip > /tmp/again.diff.gz
	printf -- '--- a/init/main.c\n+++ b/init/main.c\n@@ -1,3 +1,3 @@\n line one\n-nothing like it\n+x\n line three\n' > /tmp/wrong.patch
	r kernel patches add /tmp/two.patch; ok "asks" "[[ $? != 0 && ! -d /etc/portage/patches ]] && has 'no terminal'"
	r kernel patches add /tmp/two.patch --order 10 --yes; ok "adds, for the one in use" "has 'Second line' && has 'fits *10-two.patch' && [[ -s /etc/portage/patches/sys-kernel/lab-sources/10-two.patch ]]"
	r kernel patches add /tmp/again.diff.gz --order 20 --yes; ok "one that needs the first, packed" "has 'fits *20-again.diff'"
	r kernel patches add /tmp/wrong.patch --yes; ok "one that does not fit" "has 'DOES NOT FIT wrong.patch' && has 'FAILED'"
	r kernel build --yes; ok "is told before anything is built" "[[ $? != 0 ]] && has 'wrong.patch does not fit' && [[ \$(cat /usr/src/linux-9.1.0-lab/init/main.c | sed -n 2p) == 'line two' ]]"
	r kernel patches off wrong.patch; ok "off" "has 'off wrong.patch'"
	r kernel build --yes; ok "built with them" "has 'installed again first' && grep -qx 'line 2b' /usr/src/linux-9.1.0-lab/vmlinux.o"
	r kernel build --yes; ok "not patched twice" "! has 'installed again first' && has 'is installed'"
	r kernel patches check; ok "are in" "has 'is in *10-two.patch' || has 'is in *20-again.diff'"
	r kernel patches off 10-two.patch; r kernel patches off 20-again.diff
	r kernel build --yes; ok "taken out again, objects too" "has 'installed again first' && grep -qx 'line two' /usr/src/linux-9.1.0-lab/vmlinux.o"
	r kernel patches remove 1 --yes; r kernel patches; ok "deleted" "! has '10-two.patch' && has '20-again.diff'"
	echo '<html>' > /tmp/x.patch; r kernel patches add /tmp/x.patch --yes; ok "not a patch" "has 'is not a patch'"
	printf -- '--- a/../../etc/passwd\n+++ b/../../etc/passwd\n@@ -1 +1 @@\n-a\n+b\n' > /tmp/x.patch; r kernel patches add /tmp/x.patch --yes; ok "outside" "has 'outside the sources'"
	r kernel patches add /tmp/two.patch --for done-kernel-bin --yes; ok "not for finished ones" "has 'comes built already'"
	r kernel patches add /tmp/two.patch --for lab-9.2.0 --yes; ok "for one version" "[[ -e /etc/portage/patches/sys-kernel/lab-sources-9.2.0/two.patch ]]"
fi

if part known; then
	mkdir -p /tmp/www /etc/alembique; (cd /tmp/www; exec python3 -m http.server --bind 127.0.0.1 8765 >/dev/null 2>&1) & web=$!; sleep 1
	printf 'Subject: Faster\ndiff --git a/init/main.c b/init/main.c\nindex 123abc..456def 100644\n--- a/init/main.c\n+++ b/init/main.c\n@@ -1,3 +1,3 @@\n line one\n-line two\n+line of bbr3\n line three\n' > /tmp/www/bbr3
	printf -- '--- a/init/main.c\n+++ b/init/main.c\n@@ -1,3 +1,3 @@\n line one\n-from another kernel\n+x\n line three\n' > /tmp/www/bore; echo '<html>' > /tmp/www/poc
	sum=$(grep -v '^index ' /tmp/www/bbr3 | sha256sum | cut -d' ' -f1); K=/etc/alembique/kernel-patches P=/etc/portage/patches/sys-kernel/lab-sources-9.1.0 M=/usr/src/linux-9.1.0-lab/init/main.c
	printf '# mine\nbbr3 9.1 %s http://127.0.0.1:8765/bbr3\nbore 9.1 - http://127.0.0.1:8765/bore\npoc 9.1 - http://127.0.0.1:8765/poc\n' $sum > $K
	r kernel patches known; ok "the list, with yours" "has '^bbr3 *9.1 6.18 7.3 7.4' && has '^bore *9.1 6.18'"
	r kernel preset; ok "presets" "has '^desktop' && has 'tcp=bbr3'"; r kernel preset nosuch; ok "no such preset" "[[ $? != 0 ]] && has 'there is no preset'"
	r kernel preset server; ok "a preset" "has '^\* tcp *bbr3' && has '^\* builtin *most'"; r kernel preset small; ok "leaves other settings alone" "has '^\* tcp *bbr3' && has '^\* builtin *used'"
	rm /etc/kernel/config.d/90-alm.config; r kernel install lab-9.1.0 --yes; ok "none is wanted" "have 9.1.0-lab && ! has '^Patch  *tcp' && [[ ! -d $P ]]"
	r kernel options tcp=bbr3; r kernel build 9.1.0; ok "asks first" "[[ $? != 0 && ! -d $P ]] && has 'tcp=bbr3 needs one: http://127'"
	sed -i "s/$sum/${sum//[0-4]/7}/" $K; r kernel build 9.1.0 --yes; ok "another text than the known one" "[[ $? != 0 && ! -d $P ]] && has 'another checksum'"; sed -i "s/^bbr3 9.1 [^ ]*/bbr3 9.1 $sum/" $K
	r kernel build 9.1.0 --yes; ok "brings it and builds with it" "[[ $? == 0 && -s $P/50-alm-bbr3.patch ]] && has 'installed again first' && grep -qx 'line of bbr3' $M"
	r kernel build 9.1.0 --yes; ok "once is enough" "[[ $? == 0 ]] && ! has 'needs one' && ! has 'installed again first'"
	r kernel options sched=bore; r kernel build 9.1.0 --yes; ok "one that does not fit is left out" "[[ $? == 0 && ! -e $P/50-alm-bore.patch && -e $P/50-alm-bbr3.patch ]] && has 'does not fit'"
	r kernel options sched= poc=yes; r kernel build 9.1.0 --yes; ok "one that is no patch" "[[ $? != 0 && ! -e $P/50-alm-poc.patch ]] && has 'is not a patch'"
	r kernel options poc= tcp=; r kernel build 9.1.0 --yes; ok "taken away with the setting" "[[ $? == 0 && ! -d $P ]] && has 'not needed by any setting' && grep -qx 'line two' $M"
	r kernel options tcp=bbr3; r kernel install lab-9.2.0 --yes; ok "none for this series" "have 9.2.0-lab && has 'none is known for 9.2, so it is left out'"
	r kernel patches add bbr3 --for lab-9.1.0 --yes; ok "by its name" "[[ $? == 0 && -s $P/50-bbr3.patch ]]"; r kernel build 9.1.0 --yes; ok "not a second time" "[[ $? == 0 && ! -e $P/50-alm-bbr3.patch ]] && grep -qx 'line of bbr3' $M"
	r kernel patches add bbr3 --for lab-9.2.0 --yes; ok "not for another series" "[[ $? != 0 ]] && has 'is known for 9.2'"
	r kernel scheduler nosuch; ok "no such scheduler" "[[ $? != 0 ]] && has 'there is no scheduler'"
	printf '#!/bin/sh\n' > /usr/local/bin/scx_lab; chmod +x /usr/local/bin/scx_lab; r kernel scheduler lab fast; ok "no such mode" "[[ $? != 0 ]] && has 'there is no mode' && has 'lowlatency'"
	kill $web; rm $K
fi

# The newest patches, the kernels of CachyOS and other names: against a GitHub that is a directory with a server.
if part sources; then
	H=/tmp/hub; mkdir -p $H/{CachyOS,firelzrd} /tmp/web /etc/alembique; export ALM_GITHUB=file://$H ALM_GITHUB_RAW=http://127.0.0.1:8766
	export GIT_AUTHOR_NAME=x GIT_AUTHOR_EMAIL=x@x GIT_COMMITTER_NAME=x GIT_COMMITTER_EMAIL=x@x
	(cd /tmp/web; exec python3 -m http.server --bind 127.0.0.1 8766 >/dev/null 2>&1) & web=$!
	g() { git -C $H/$1 "${@:2}" >/dev/null 2>&1; }
	new() { git init -q -b master $H/$1; g $1 config uploadpack.allowFilter true; g $1 config uploadpack.allowAnySHA1InWant true; }
	fix() { printf -- '--- a/init/main.c\n+++ b/init/main.c\n@@ -1,3 +1,3 @@\n line one\n-line %s\n+%s\n line three\n' "$1" "$2"; }
	say() { g $1 add -A; g $1 commit -m "$2"; local c=$(git -C $H/$1 rev-parse HEAD); mkdir -p /tmp/web/$1; rm -rf /tmp/web/$1/$c; cp -a $H/$1 /tmp/web/$1/$c; }
	B=firelzrd/bore-scheduler P=/etc/portage/patches/sys-kernel/lab-sources-9.1.0 M=/usr/src/linux-9.1.0-lab/init/main.c F=/etc/portage/patches/sys-kernel/lab-sources-9.1.0/50-alm-bore.patch
	new $B; mkdir -p $H/$B/patches/stable; fix two 'bore 1' > $H/$B/patches/stable/0001-linux9.1-bore-1.0.0.patch; fix two 'too new' > $H/$B/patches/stable/0001-linux9.10-bore-3.0.0.patch; say $B one
	new CachyOS/kernel-patches; mkdir -p $H/CachyOS/kernel-patches/9.2/sched; fix two 'bore of cachy' > $H/CachyOS/kernel-patches/9.2/sched/0001-bore.patch; fix two 'bore for cachy' > $H/CachyOS/kernel-patches/9.2/sched/0001-bore-cachy.patch; say CachyOS/kernel-patches one
	new CachyOS/linux; echo 1 > $H/CachyOS/linux/f; say CachyOS/linux 'Linux 9.1'; git -C $H/CachyOS/linux branch 9.1/bbr3; g CachyOS/linux checkout 9.1/bbr3; echo 2 > $H/CachyOS/linux/f; g CachyOS/linux commit -am one; echo 3 > $H/CachyOS/linux/f; g CachyOS/linux commit -am two; T=$(git -C $H/CachyOS/linux rev-parse HEAD); g CachyOS/linux checkout master
	r kernel install lab-9.1.0 --yes; r kernel options sched=bore; r kernel build 9.1.0 --yes; ok "does not look unless told to" "[[ $? == 0 && ! -d $P ]] && has 'none is known for 9.1.*track=yes'"
	r kernel options track=yes; ok "says what that means" "has 'nobody has checked'"; r kernel build 9.1.0; ok "asks first, with address and name of the file" "[[ $? != 0 && ! -d $P ]] && has '127.0.0.1:8766/firelzrd.*bore-1.0.0' && has 'not checked by anybody; file [0-9a-f]\{40\}'"
	r kernel build 9.1.0 --yes; ok "takes the newest" "[[ $? == 0 ]] && head -1 $F | grep -q '^Found-by-alm: [0-9a-f]\{40\} http' && grep -qx 'bore 1' $M"
	r kernel build 9.1.0 --yes; ok "nothing newer" "[[ $? == 0 ]] && has 'the newest is there' && ! has 'installed again first'"
	fix two 'bore 2' > $H/$B/patches/stable/0001-linux9.1-bore-1.0.10.patch; say $B two; r kernel build 9.1.0 --yes; ok "a newer one" "[[ $? == 0 ]] && has 'has a newer one' && has 'installed again first' && grep -qx 'bore 2' $M"
	fix 'of nothing' 'bore 3' > $H/$B/patches/stable/0001-linux9.1-bore-1.1.0.patch; say $B three; r kernel build 9.1.0 --yes; ok "a newer one that does not fit" "[[ $? == 0 ]] && has 'newer patch \"bore\" does not fit' && has 'stays as it was' && grep -qx 'bore 2' $M"
	echo '<html>' > $H/$B/patches/stable/0001-linux9.1-bore-1.2.0.patch; say $B four; r kernel build 9.1.0 --yes; ok "one that is no patch" "[[ $? == 0 ]] && has 'is not a patch' && grep -qx 'bore 2' $M"
	mv $H/$B $H/away; r kernel build 9.1.0 --yes; ok "nobody answers" "[[ $? == 0 ]] && has 'No newer patch for sched=bore' && grep -qx 'bore 2' $M"; mv $H/away $H/$B
	r kernel options sched= tcp=bbr3; r kernel build 9.1.0; ok "commits on top of a release" "has \"compare/$T~2...$T.diff\" && has 'commit $T'"
	r kernel options tcp= track=; r kernel build 9.1.0 --yes; ok "all taken away" "[[ $? == 0 && ! -d $P ]] && grep -qx 'line two' $M"
	# CachyOS: an archive for each release, here with the pretended build system
	L=$H/CachyOS/linux; cat >> $ov/eclass/kernel-2.eclass <<'X'
detect_version() { SLOT=${PVR}; EXTRAVERSION=-${PN/-*}; [[ ${PR} == r0 ]] || EXTRAVERSION+=-${PR}; KV_FULL=${PV}${EXTRAVERSION}; S=${WORKDIR}/linux-${KV_FULL}; }
unpack_set_extraversion() { sed -i -e "s:^\(EXTRAVERSION =\).*:\1 ${EXTRAVERSION}:" "${S}"/Makefile || die; }
unpack_fix_install_path() { :; }
env_setup_kernel_makeopts() { :; }
X
	lo=/var/tmp/local; mkdir -p $lo/{metadata,profiles}; echo local > $lo/profiles/repo_name; printf 'masters = gentoo lab\nthin-manifests = true\n' > $lo/metadata/layout.conf; printf '[local]\nlocation = %s\n' $lo > /etc/portage/repos.conf/local.conf
	for t in 9.1.0-1 9.2.0-1 9.2.0-2 9.3-rc1-1; do g CachyOS/linux tag cachyos-$t; d=/tmp/web/CachyOS/linux/releases/download/cachyos-$t; mkdir -p $d /tmp/k/cachyos-$t/{init,scripts,include,arch/x86/boot}; v=${t%-*}
		printf 'line one\nline two\nline three\n' > /tmp/k/cachyos-$t/init/main.c; echo 'config X86_NATIVE_CPU' > /tmp/k/cachyos-$t/arch/x86/Kconfig.cpu
		{ printf 'VERSION = 9\nEXTRAVERSION =\n'; sed "s/@V@-@N@/$v\$(EXTRAVERSION)/" $ov/sys-kernel/lab-sources/files/Makefile; } > /tmp/k/cachyos-$t/Makefile; tar czf $d/cachyos-$t.tar.gz -C /tmp/k cachyos-$t; done
	export ALM_GITHUB=http://127.0.0.1:8766; cat > /usr/local/bin/git <<'X'
#!/bin/bash
for a; do [[ $a == http://127.0.0.1:8766/* ]] && a=file:///tmp/hub/${a#http://127.0.0.1:8766/}; v+=("$a"); done; exec /usr/bin/git "${v[@]}"
X
	chmod +x /usr/local/bin/git; C=$lo/sys-kernel/cachyos-sources
	r kernel install cachyos-8; ok "no such release" "[[ $? != 0 && ! -d $C ]] && has 'CachyOS has no kernel 8'"
	r kernel install cachyos; ok "asks first" "[[ $? != 0 && ! -d $C ]] && has 'cachyos-sources-9.2.0-r2: http.*cachyos-9.2.0-2.tar.gz'"
	r kernel options name=mine; r kernel install cachyos-9.1 --yes; ok "one of a series" "[[ $? == 0 ]] && have 9.1.0-cachyos-r1-mine && grep -q 'SHA512' $C/Manifest"
	r kernel options sched=bore track=yes; r kernel update cachyos --yes; ok "the newest, with the patch for these sources" "[[ $? == 0 ]] && have 9.2.0-cachyos-r2-mine && grep -qx 'bore for cachy' /usr/src/linux-9.2.0-cachyos-r2/init/main.c"
	r kernel update cachyos --yes; ok "nothing newer" "[[ $? == 0 ]] && has 'newest sources already'"
	r kernel options sched= track= name=; r kernel available; ok "is listed" "has 'sys-kernel/cachyos-sources.*sources, here'"
	printf 'broken' > /tmp/web/CachyOS/linux/releases/download/cachyos-9.3-rc1-1/cachyos-9.3-rc1-1.tar.gz; r kernel install cachyos-9.3 --yes; ok "candidates only when asked for" "[[ $? != 0 ]] && has 'testing looks'"
	# other names
	r kernel rename nosuch other --yes; ok "no such kernel" "[[ $? != 0 ]]"
	r kernel rename 9.2.0-cachyos-r2-mine 'a b' --yes; ok "a wrong name" "[[ $? != 0 ]] && have 9.2.0-cachyos-r2-mine && ! grep -q CONFIG_LOCALVERSION /etc/kernel/config.d/90-alm.config"
	r kernel rename 9.2.0-cachyos-r2-mine tail --yes; ok "another name" "[[ $? == 0 ]] && have 9.2.0-tail && [[ ! -e /boot/vmlinuz-9.2.0-cachyos-r2-mine && ! -e /lib/modules/9.2.0-cachyos-r2-mine && -s /usr/src/linux-9.2.0-cachyos-r2/Makefile ]] && has '9.2.0-cachyos-r2-mine becomes 9.2.0-tail'"
	r kernel rename 9.2.0-tail tail --yes; ok "is called that already" "[[ $? == 0 ]] && has 'already' && have 9.2.0-tail"
	r kernel options only_name=no; r kernel build 9.2.0-tail --yes; ok "with the name of the sources again" "have 9.2.0-cachyos-r2-tail"
	r kernel options only_name=yes; r kernel install cachyos-9.2.0-1 --yes; ok "never over another kernel" "[[ $? != 0 ]] && has 'is there already, built from /usr/src/linux-9.2.0-cachyos-r2'"
	r kernel options name=other; r kernel rename 9.1.0-cachyos-r1-mine fails --yes; have 9.1.0-fails; ok "another one renamed" "have 9.1.0-fails && [[ ! -e /boot/vmlinuz-9.1.0-cachyos-r1-mine ]]"
	r kernel remove 9.1.0-fails --yes; ok "goes with its sources and package" "[[ $? == 0 && ! -e /usr/src/linux-9.1.0-cachyos-r1 && ! -d /var/db/pkg/sys-kernel/cachyos-sources-9.1.0-r1 && ! -e /boot/vmlinuz-9.1.0-fails ]]"
	r kernel check; kill $web; rm -rf /usr/local/bin/git $lo /etc/portage/repos.conf/local.conf /etc/kernel/config.d/90-alm.config; unset ALM_GITHUB ALM_GITHUB_RAW
fi
if part build; then
	mkdir -p /etc/kernel/config.d; echo 'CONFIG_MINE=y' > /etc/kernel/config.d/my.config
	r kernel options name=me optimize=3 bore=yes modules=used >/dev/null
	mkdir -p /root/.config; echo ext4 > /root/.config/modprobed.db; printf 'CONFIG_MODULES=y\nCONFIG_UNUSED=m\n%s\n' "$(seq -f 'CONFIG_N%.0f=y' 30)" > /tmp/config
	r kernel install lab-9.1.0 --yes --config /tmp/config; T=/usr/src/linux-9.1.0-lab
	ok "built" "have 9.1.0-lab-me && [[ \$(readlink /usr/src/linux) == linux-9.1.0-lab ]]"
	ok "settings" "grep -q CONFIG_MINE=y $T/.config && grep -q CONFIG_N30=y $T/.config && ! grep -q UNUSED $T/.config && grep -qx 'LSMOD=\|/root/.config/modprobed.db' $T/lsmod && [[ \$(cat $T/flags) == '-O3|' ]]"
	ok "says what the kernel does not have" "has 'CONFIG_SCHED_BORE: y was asked for, it is n'"
	r kernel update --yes; ok "the newest, set up the same way" "have 9.10.0-lab-me && grep -q CONFIG_N30=y /usr/src/linux-9.10.0-lab/.config && has 'that of 9.1.0-lab-me'"
	r kernel update --yes; ok "nothing newer" "has 'from the newest sources already'"
	r kernel options lto=thin optimize= modules= bore=; r kernel build --yes; ok "clang for lto" "[[ \$(cat /usr/src/linux-9.10.0-lab/flags) == '|1' ]] && has 'Compiler *clang'"
	ok "cleaned for another compiler" "[[ -e /usr/src/linux-9.10.0-lab/cleaned ]]"
	r kernel options lto= CONFIG_BROKEN=y; before=$(md5sum /boot/*); r kernel build 9.1.0 --yes; ok "a failure is shown and changes nothing" "[[ $? != 0 ]] && has 'broken on purpose' && [[ \$(md5sum /boot/*) == '$before' ]]"
	r kernel options CONFIG_BROKEN=; touch /tmp/no-initramfs; rm /boot/initramfs-9.1.0-lab-me.img; r kernel build 9.1.0 --yes; ok "makes an initramfs when nobody else does" "have 9.1.0-lab-me && grep -q 'kver 9.1.0-lab-me' /tmp/dracut"
	r kernel options hz=1000 CONFIG_N5=m; r kernel build 9.1.0 --yes; r kernel options hz= CONFIG_N5=; r kernel build 9.1.0 --yes; ok "a forgotten setting is as it was" "! grep -q HZ_1000 $T/.config && grep -q CONFIG_N5=y $T/.config"
	echo CONFIG_HAND=y >> $T/.config; r kernel build 9.1.0 --yes; ok "changes by hand stay" "grep -q CONFIG_HAND=y $T/.config"
	r kernel build --no-install --yes; ok "without installing" "has 'Built, not installed'"
	r kernel build; ok "asks" "[[ $? != 0 ]] && has 'no terminal'"
	r kernel initramfs 9.1.0; ok "initramfs again" "has '^20.* KiB\|^21.* KiB'"
	r kernel list; ok "the list" "has '9.10.0-lab-me *ready .*sys-kernel/lab-sources-9.10.0' && has '9.1.0-lab-me *ready'"
	rm /boot/initramfs-9.1.0-lab-me.img; r kernel boot check; ok "finds what is missing" "[[ $? == 1 ]] && has '9.1.0-lab-me has no initramfs'"
	# modules of another package
	mkdir -p /lib/modules/9.1.0-lab-me/video; echo > /lib/modules/9.1.0-lab-me/video/big.ko; rm -r /boot/vmlinuz-9.10*old 2>/dev/null; echo > /boot/initramfs-9.1.0-lab-me.img
	cp /boot/vmlinuz-9.1.0-lab-me /boot/vmlinuz-current; r kernel boot check; ok "modules from elsewhere" "has '9.10.0-lab-me lacks modules .*: big' && has 'initramfs-9.1.0-lab-me.img is empty'"
	# two kernels from the same sources
	r kernel build 9.1.0 --yes; before=$(md5sum /boot/*9.1.0-lab-me); r kernel options name=two hz=1000; r kernel build 9.1.0 --yes
	ok "another name is another kernel" "have 9.1.0-lab-two && [[ \$(md5sum /boot/*9.1.0-lab-me) == '$before' ]] && has 'Building 9.1.0-lab-two'"
	echo on > $T/nosync; r kernel options name=three; r kernel build 9.1.0 --yes; echo off > $T/nosync
	ok "the name is asked for after the build, too" "have 9.1.0-lab-three && [[ \$(md5sum /boot/*9.1.0-lab-me) == '$before' ]]"
	r kernel remove 9.1.0-lab-two --yes; ok "sources that another one needs stay" "[[ ! -e /boot/vmlinuz-9.1.0-lab-two && ! -d /lib/modules/9.1.0-lab-two && -e $T/Makefile && -d /var/db/pkg/sys-kernel/lab-sources-9.1.0 ]] && have 9.1.0-lab-me && have 9.1.0-lab-three"
	echo 9.1.0-lab-me > $T/liar; before=$(md5sum /boot/*); r kernel build 9.1.0 --yes; ok "an image of another name stays out" "[[ $? != 0 ]] && has 'nothing was installed' && [[ \$(md5sum /boot/*) == '$before' ]]"
fi

if part remove; then
	for v in 9.1.0 9.2.0 9.10.0; do r kernel install lab-$v --yes; done; ok "three" "have 9.1.0-lab && have 9.2.0-lab && have 9.10.0-lab"
	r kernel remove 9.1.0; ok "asks first" "[[ $? != 0 ]] && have 9.1.0-lab && has '/usr/src/linux-9.1.0-lab' && has 'Together'"
	r kernel remove 9.1.0 --yes; ok "all of it" "[[ \$(ls -d /boot/*9.1.0* /lib/modules/9.1.0* /usr/src/*9.1.0* /var/db/pkg/sys-kernel/lab-sources-9.1.0 2>/dev/null) == '' ]] && have 9.2.0-lab && have 9.10.0-lab"
	r kernel remove 9; ok "which one" "has 'can be more than one'"
	r kernel remove 9.10.0 --keep-sources --yes; ok "sources stay" "[[ -e /usr/src/linux-9.10.0-lab/Makefile && ! -e /boot/vmlinuz-9.10.0-lab && ! -d /lib/modules/9.10.0-lab ]]"
	r kernel remove 9.2.0 --yes; ok "not the last one" "[[ $? != 0 ]] && has 'without one' && have 9.2.0-lab"
	r kernel build 9.10.0 --yes; r kernel remove 9.10.0 --yes; ok "the link follows" "[[ \$(readlink /usr/src/linux) == linux-9.2.0-lab ]] && has '/usr/src/linux is linux-9.2.0-lab now'"
	mkdir -p /lib/modules/7.0.0-old/kernel /lib/modules/keepme /usr/src/linux-7.0.0-x/built /usr/src/other; echo x > /boot/initramfs-7.0.1-half.img; echo > /boot/grubby
	for v in 6.1.0 6.2.0; do bzimage $v-x > /boot/vmlinuz-$v-x; mkdir -p /lib/modules/$v-x; echo > /lib/modules/$v-x/modules.dep; done
	bzimage 6.2.0-x > /boot/vmlinuz-kept; ln -s /etc /lib/modules/6.1.0-x/outside; ln -s /var/lib /usr/src/linux-link
	r kernel clean --keep 1 --yes; ok "leftovers go, the rest stays" "[[ ! -d /lib/modules/7.0.0-old && ! -e /boot/initramfs-7.0.1-half.img && ! -d /usr/src/linux-7.0.0-x && ! -e /boot/vmlinuz-6.1.0-x ]] && have 9.2.0-lab && [[ -e /boot/vmlinuz-6.2.0-x && -d /lib/modules/keepme && -d /usr/src/other && -e /boot/grubby && -e /etc/passwd && -d /var/lib/portage && -L /usr/src/linux-link ]]"
	r kernel clean --yes; ok "nothing to do" "has 'Nothing to remove'"
	cp /etc/fstab /tmp/fstab; echo '/dev/none /boot ext4 noauto 0 0' >> /etc/fstab
	for a in "build" "clean" "remove 9.2.0" "install lab"; do r kernel $a --yes; ok "/boot is not mounted: $a" "[[ $? != 0 ]] && has 'not mounted: mount /boot' && have 9.2.0-lab"; done; r kernel boot check; ok "says so" "has '/boot is in /etc/fstab and not mounted'"; cp /tmp/fstab /etc/fstab
	r kernel clean --keep x; ok "a number" "has 'wants a number'"
	r=$(uname -r); bzimage $r > /boot/vmlinuz-$r; mkdir -p /lib/modules/$r; echo > /lib/modules/$r/modules.dep
	r kernel remove $r --yes; ok "not the running one" "has 'is the kernel that runs' && [[ -e /boot/vmlinuz-$r ]]"
	r kernel; ok "says which one runs" "has '$r *running'"
	mkdir -p /tmp/other/{boot,lib/modules/5.5.0-o,etc,var/db/pkg}; cp -a /etc/portage /tmp/other/etc/; mkdir -p /tmp/other/usr/share; cp -a /usr/share/portage /tmp/other/usr/share/; bzimage 5.5.0-o > /tmp/other/boot/vmlinuz-5.5.0-o; bzimage 5.6.0-o > /tmp/other/boot/vmlinuz-5.6.0-o; mkdir /tmp/other/lib/modules/5.6.0-o; touch /tmp/other/lib/modules/5.{5,6}.0-o/modules.dep; mkdir -p /tmp/other/var/db; ln -s /var/db/repos /tmp/other/var/db/repos
	r kernel remove 5.5.0-o --root /tmp/other --yes; ok "in another system" "[[ ! -e /tmp/other/boot/vmlinuz-5.5.0-o && -e /tmp/other/boot/vmlinuz-5.6.0-o ]] && have 9.2.0-lab"
fi

if part boot; then
	for v in 9.1.0 9.2.0; do r kernel install lab-$v --yes; done; r kernel boot; ok "no menu" "has 'There is no boot menu here'"
	mkdir -p /etc/kernel/postinst.d; printf '#!/bin/sh\necho "$1 $2" > /tmp/hook\n' > /etc/kernel/postinst.d/90-elsewhere; chmod +x /etc/kernel/postinst.d/90-elsewhere
	r kernel boot default 9.1.0 --yes; ok "a script that serves another menu" "[[ \$(cat /tmp/hook) == '9.1.0-lab /boot/vmlinuz-9.1.0-lab' ]]"; r kernel boot hooks 9.2.0 --yes; ok "and by its name" "[[ \$(cat /tmp/hook) == '9.2.0-lab /boot/vmlinuz-9.2.0-lab' ]]"; rm /etc/kernel/postinst.d/90-elsewhere
	r kernel boot hooks 9.2.0 --yes; ok "none left" "[[ $? != 0 ]] && has 'no script'"
	grub; r kernel boot; ok "the menu" "has '^ \*  1  Lab, with Linux 9.2.0-lab  (default)' && has '    2  Lab, with Linux 9.1.0-lab'"
	r kernel boot default 9.1.0 --yes; ok "another default" "has 'Starts by default: Lab, with Linux 9.1.0-lab' && grep -q GRUB_DEFAULT=saved /etc/default/grub && grub-editenv /boot/grub/grubenv list | grep -q saved_entry=lab-9.1.0-lab"
	r kernel boot; ok "it is" "has '^ \*  2 .*9.1.0-lab  (default)'"
	ok "copies of what was changed" "ls /var/lib/alembique/boot/*/etc-default-grub /var/lib/alembique/boot/*/boot-grub-grub.cfg >/dev/null 2>&1"
	r kernel boot next 9.2.0; ok "once" "has 'only then' || has 'btrfs'"
	r kernel boot args add nosmt mitigations=auto --yes; ok "arguments" "grep -q 'quiet mitigations=auto nosmt' /etc/default/grub && [[ \$(grep -c 'ro quiet mitigations=auto nosmt' /boot/grub/grub.cfg) == 2 ]]"
	r kernel boot args remove nosmt --yes; r kernel boot args; ok "and away" "[[ \$(cat /tmp/o) == 'quiet mitigations=auto' ]]"
	r kernel boot args add 'a$(reboot)' --yes; ok "nothing a shell would run" "has 'would not take'"
	r kernel boot timeout 2; ok "timeout" "grep -q 'set timeout=2' /boot/grub/grub.cfg"
	cp /boot/grub/grub.cfg /tmp/cfg; cp /etc/default/grub /tmp/def; echo GRUB_FAIL=1 >> /etc/default/grub; r kernel boot update; ok "a menu that cannot be made" "[[ $? != 0 ]] && has 'the old menu stays' && cmp /tmp/cfg /boot/grub/grub.cfg"
	sed -i 's/GRUB_FAIL=1/GRUB_EMPTY=1/' /etc/default/grub; r kernel boot args add x --yes; ok "one that would start nothing" "[[ $? != 0 ]] && has 'would start nothing' && cmp /tmp/cfg /boot/grub/grub.cfg && ! grep -q ' x\"' /etc/default/grub"; cp /tmp/def /etc/default/grub
	r kernel boot check; ok "GRUB without its modules" "has 'modules are not in /boot/grub'"; mkdir -p /boot/grub/x86_64-efi; echo > /boot/grub/x86_64-efi/loadenv.mod
	r kernel boot check; ok "all is well" "[[ $? == 0 ]] && has 'Everything the menu starts'"
	r kernel install lab-9.10.0 --yes; ok "a new kernel is in the menu" "has 'the boot menu has 3 entries' && grep -q 9.10.0-lab /boot/grub/grub.cfg"
	r kernel remove 9.2.0 --yes; ok "a removed one is not" "! grep -q 9.2.0-lab /boot/grub/grub.cfg && has 'the boot menu has 2 entries'"
	r kernel remove 9.1.0 --yes; ok "says what starts now" "has 'is what starts by default'"
	r kernel boot; ok "the first that is left" "has '  1 .*9.10.0-lab  (default'"
	sed -i 's/DO NOT EDIT/by hand/' /boot/grub/grub.cfg; cp /boot/grub/grub.cfg /tmp/cfg; r kernel boot update; ok "one written by hand is left alone" "has 'was not made by grub-mkconfig' && cmp /tmp/cfg /boot/grub/grub.cfg"
	rm /boot/vmlinuz-9.10.0-lab; r kernel boot check; ok "an entry for nothing" "has 'starts /@/boot/vmlinuz-9.10.0-lab, which does not exist'"
	r kernel boot nonsense; ok "usage" "[[ $? != 0 ]] && has 'default|next'"
	r kernel scheduler; ok "schedulers" "has '^Now: '"
fi

if part loader; then
	for v in 9.1.0 9.2.0; do r kernel install lab-$v --yes; mkdir -p /boot/loader/entries; printf 'title Lab\nversion %s-lab\nlinux /vmlinuz-%s-lab\ninitrd /initramfs-%s-lab.img\noptions root=/dev/lab quiet\n' $v $v $v > /boot/loader/entries/lab-$v.conf; done
	echo 'timeout 3' > /boot/loader/loader.conf; mkdir -p /etc/kernel; echo 'root=/dev/lab quiet' > /etc/kernel/cmdline
	r kernel boot; ok "entries" "has 'systemd-boot' && has '\*  1  Lab (9.2.0-lab)  (default)'"
	r kernel boot default 9.1.0; ok "default" "grep -qx 'default lab-9.1.0.conf' /boot/loader/loader.conf && grep -q 'timeout 3' /boot/loader/loader.conf"
	r kernel boot args add nosmt --yes; ok "arguments" "[[ \$(grep -hx 'options root=/dev/lab quiet nosmt' /boot/loader/entries/* | wc -l) == 2 && \$(cat /etc/kernel/cmdline) == 'root=/dev/lab quiet nosmt' ]]"
	r kernel boot args set quiet --yes; ok "not without root=" "[[ $? != 0 ]] && has 'without root=' && grep -q root= /etc/kernel/cmdline"
	r kernel boot timeout 7; ok "timeout" "grep -qx 'timeout 7' /boot/loader/loader.conf"
	r kernel remove 9.2.0 --yes; ok "the entry goes, too" "[[ ! -e /boot/loader/entries/lab-9.2.0.conf && -e /boot/loader/entries/lab-9.1.0.conf ]]"
	r kernel boot check; ok "check" "[[ $? == 0 ]]"
fi

if part finished; then
	alm -1q =sys-kernel/lab-sources-9.2.0 >/tmp/o 2>&1; ok "says what sources are for" "has 'alm kernel build 9.2.0'"
	r kernel remove lab-sources-9.2.0 --yes; ok "sources without a kernel" "[[ ! -d /var/db/pkg/sys-kernel/lab-sources-9.2.0 && ! -d /usr/src/linux-9.2.0-lab ]]"
	r kernel install done-kernel-9.3.0 --yes; ok "a finished one" "[[ -e /boot/vmlinuz-9.3.0-done-dist && -d /lib/modules/9.3.0-done-dist ]]"
	r kernel; ok "in the list" "has '9.3.0-done-dist *ready .*sys-kernel/done-kernel-9.3.0'"
	r kernel options hz=300; r kernel install done-kernel-bin-9.3.0 --yes; ok "says that settings do not get into it" "has 'comes built already'"
	r kernel build 9.3.0-done-dist --yes; ok "again" "has 'done-kernel-9.3.0'"
	r kernel remove done-kernel-bin-9.3.0 --yes; r kernel update done-kernel --yes; ok "update" "[[ -e /boot/vmlinuz-9.4.0-done-dist ]]"
	r kernel remove 9.3.0-done-dist --yes; ok "removed" "[[ ! -e /boot/vmlinuz-9.3.0-done-dist && ! -d /lib/modules/9.3.0-done-dist && ! -d /var/db/pkg/sys-kernel/done-kernel-9.3.0 ]]"
	r kernel update --yes; ok "nothing newer" "has 'nothing newer is there'"
	mv /etc/portage/make.profile /etc/portage/make.profile-away # as on a new system, before its repository was fetched
	r kernel; ok "the list without a repository" "[[ $? == 0 ]] && has '9.4.0-done-dist *ready'"
	r kernel boot; ok "the menu, too" "[[ $? == 0 ]]"; r kernel options hz=250; ok "and settings" "[[ $? == 0 ]] && has 'hz *250'"
	bzimage 8.0.0-own > /boot/vmlinuz-8.0.0-own; mkdir -p /lib/modules/8.0.0-own; echo > /lib/modules/8.0.0-own/modules.dep; r kernel remove 8.0.0-own --yes; ok "one of no package goes" "[[ ! -e /boot/vmlinuz-8.0.0-own ]]"
	r kernel remove 9.4.0-done-dist --yes --force; ok "one of a package needs it" "[[ $? != 0 ]] && has 'no profile' && [[ -e /boot/vmlinuz-9.4.0-done-dist ]]"
	r kernel available; ok "and so do packages" "[[ $? != 0 ]] && has 'no profile'"
fi
echo "$ran checks, $bad failed"; exit $((bad>0))
