// The parts of the kernel manager that need no kernel.
#include "kernels.hpp"
#include "sys.hpp"

#include <cstdio>
#include <cstring>
#include <unistd.h>

using namespace rp;
using namespace rp::kernel;
static int bad = 0, good = 0;
#define CHECK(x) ((x) ? void(++good) : void((++bad, std::printf("line %d: %s\n", __LINE__, #x))))
static bool has(const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); }
static std::string bz(const std::string& release) { // the header of a bzImage, padded like a small one
    std::string s(300000, '\0');
    s[0x1fe] = '\x55', s[0x1ff] = '\xaa';
    std::memcpy(&s[0x202], "HdrS", 4);
    s[0x20e] = 0x00, s[0x20f] = 0x30;
    std::string t = release + " (me@here) #1 SMP";
    std::memcpy(&s[0x3200], t.c_str(), t.size() + 1);
    return s;
}
static std::string uki(const std::string& release) {
    std::string s(4096, '\0');
    s[0] = 'M', s[1] = 'Z', s[0x3c] = '\x80';
    std::memcpy(&s[0x80], "PE\0\0", 4);
    s[0x86] = 2, s[0x94] = 0x10; // two sections, 16 bytes of optional header
    size_t t = 0x80 + 24 + 16;
    std::memcpy(&s[t], ".osrel", 6);
    std::memcpy(&s[t + 40], ".uname", 6);
    s[t + 48] = char(release.size()), s[t + 60] = 0x00, s[t + 61] = 0x04;
    std::memcpy(&s[0x400], release.data(), release.size());
    return s;
}

int main() {
    // versions
    CHECK(compare_releases("6.18.9-gentoo", "6.18.10-gentoo") < 0);
    CHECK(compare_releases("7.0.0-rc3", "7.0.0") < 0 && compare_releases("7.0.0", "7.0.0-rc3") > 0);
    CHECK(compare_releases("7.0.0-rc3", "7.0.0-gentoo") < 0);
    CHECK(compare_releases("6.18", "6.18.1") < 0 && compare_releases("6.18-gentoo", "6.18.1-gentoo") < 0);
    CHECK(compare_releases("6.18.52", "6.18.52") == 0 && compare_releases("6.18.052", "6.18.52") == 0);
    CHECK(compare_releases("", "1") < 0 && compare_releases("1", "") > 0 && compare_releases("", "") == 0);
    CHECK(compare_releases("99999999999999999999.1", "100000000000000000000.1") < 0);

    // names
    auto n = name_of("vmlinuz-6.18.52-gentoo-mine");
    CHECK(n && n->what == Named::Image && n->release == "6.18.52-gentoo-mine" && !n->old);
    n = name_of("vmlinuz-6.18.52-gentoo.old");
    CHECK(n && n->release == "6.18.52-gentoo" && n->old);
    n = name_of("initramfs-6.18.52-gentoo.img.old");
    CHECK(n && n->what == Named::Initramfs && n->release == "6.18.52-gentoo" && n->old);
    n = name_of("initramfs-6.18.52-gentoo-old.img");
    CHECK(n && n->release == "6.18.52-gentoo" && n->old && n->dash);
    n = name_of("kernel-genkernel-x86_64-5.4.0-gentoo");
    CHECK(n && n->what == Named::Image);
    n = name_of("vmlinuz-current");
    CHECK(n && n->release.empty() && n->stem == "current");
    n = name_of("vmlinuz");
    CHECK(n && n->release.empty() && n->stem.empty());
    n = name_of("System.map-6.1.2");
    CHECK(n && n->what == Named::Map && n->release == "6.1.2");
    n = name_of("config-6.1.2-x");
    CHECK(n && n->what == Named::Settings && n->release == "6.1.2-x");
    CHECK(!name_of("grub") && !name_of("amd-uc.img") && !name_of("linuxrc") && !name_of("current.kver"));

    // what an image says
    char d[] = "/tmp/alm-unit-kernels.XXXXXX";
    if (!mkdtemp(d)) return 2;
    std::string t = d;
    write_file(t + "/a", bz("6.18.52-gentoo-mine"));
    CHECK(image_release(t + "/a") == "6.18.52-gentoo-mine");
    write_file(t + "/b", uki("7.1.0-uki"));
    CHECK(image_release(t + "/b") == "7.1.0-uki");
    write_file(t + "/c", std::string(5000, 'x'));
    CHECK(image_release(t + "/c").empty() && image_release(t + "/none").empty());
    write_file(t + "/c", bz("6.1/../../etc"));
    CHECK(image_release(t + "/c").empty());
    write_file(t + "/c", "MZ");
    CHECK(image_release(t + "/c").empty());

    // settings
    Settings s;
    CHECK(s.set("hz=1000").empty() && s.of("hz") == "1000");
    CHECK(!s.set("hz=1001").empty() && s.of("hz") == "1000");
    CHECK(!s.set("nonsense=1").empty() && !s.set("hz").empty() && !s.set("=1").empty());
    CHECK(s.set("name=mine").empty() && s.of("name") == "-mine");
    CHECK(!s.set("name=a b").empty() && !s.set("name=../x").empty() && !s.set("name=\"$(x)").empty());
    CHECK(!s.set("cpus=0").empty() && !s.set("cpus=9000").empty() && !s.set("cpus=x").empty() && s.set("cpus=16").empty());
    CHECK(s.set("CONFIG_FOO=m").empty() && has(s.raw, "CONFIG_FOO=m"));
    CHECK(s.set("CONFIG_FOO=n").empty() && has(s.raw, "CONFIG_FOO=n") && s.raw.size() == 1);
    CHECK(s.set("CONFIG_T=words").empty() && has(s.raw, "CONFIG_T=\"words\""));
    CHECK(s.set("CONFIG_N=-5").empty() && s.set("CONFIG_H=0x1f").empty() && !s.set("CONFIG_X=a b").empty() && !s.set("CONFIG_=y").empty() && !s.set("CONFIG_A-B=y").empty());
    auto k = read_kconfig(s.text());
    CHECK(k["CONFIG_HZ_1000"] == "y" && k["CONFIG_HZ_250"] == "n" && k["CONFIG_HZ"] == "1000" && k["CONFIG_LOCALVERSION"] == "\"-mine\"" && k["CONFIG_FOO"] == "n" && k["CONFIG_MAXSMP"] == "n");
    CHECK(s.set("hz=").empty() && s.of("hz").empty());
    s = {};
    CHECK(s.set("lto=thin").empty() && s.set("compiler=gcc").empty() && s.remarks().size() == 1);
    CHECK(s.set("scx=yes").empty() && s.set("debug=none").empty() && s.remarks().size() == 2);
    // written once each, the later choice wins
    s = {};
    s.set("debug=btf"), s.set("scx=yes");
    size_t many = 0;
    each_line(s.text(), [&](sv l) { many += l == "CONFIG_DEBUG_INFO_BTF=y"; });
    CHECK(many == 1);
    s = {}, s.set("scx=yes"); // brings the debugging data that BTF is made from
    k = read_kconfig(s.text());
    CHECK(k["CONFIG_DEBUG_INFO_NONE"] == "n" && k["CONFIG_DEBUG_INFO_DWARF_TOOLCHAIN_DEFAULT"] == "y" && k["CONFIG_DEBUG_INFO_BTF"] == "y" && k["CONFIG_SCHED_CLASS_EXT"] == "y");
    s.set("debug=none"), k = read_kconfig(s.text());
    CHECK(k["CONFIG_DEBUG_INFO_NONE"] == "y");
    for (auto& o : options())
        for (auto* v : o.values) {
            Settings x;
            CHECK(x.set(std::string(o.name) + "=" + v).empty());
            CHECK(!config_lines(o.name, v).empty() || !std::strcmp(o.name, "compiler") || !std::strcmp(o.name, "modules") || !std::strcmp(o.name, "builtin") || !std::strcmp(o.name, "track") || !std::strcmp(o.name, "only_name"));
            std::map<std::string, int> on; // of a choice only one
            for (auto& [a, b] : read_kconfig(x.text()))
                if (b == "y") ++on[a.starts_with("CONFIG_HZ_") ? "hz" : a.starts_with("CONFIG_LTO_") ? "lto" : a.starts_with("CONFIG_NO_HZ") || a == "CONFIG_HZ_PERIODIC" ? "tick" : a];
            for (auto& [a, b] : on) CHECK(b == 1);
        }
    // the newest of the patches for a series
    std::vector<std::string> pp{"patches/stable/0001-linux7.4-rc7-bore-7.0.6.patch", "patches/stable/0001-linux7.40-bore-9.0.0.patch", "patches/testing/0001-linux7.4-bore-8.0.0.patch", "patches/stable/0001-linux7.3.9-bore-7.0.6.patch", "patches/stable/0001-linux7.3.10-bore-7.0.5.patch", "LICENSE.txt"};
    CHECK(best_bore(pp, "7.4") == pp[0] && best_bore(pp, "7.3") == pp[4] && best_bore(pp, "7.5").empty() && best_bore(pp, "7.40") == pp[1]);
    pp.push_back("patches/stable/0001-linux7.4-bore-7.0.6.patch"), CHECK(best_bore(pp, "7.4") == pp.back());
    pp.push_back("patches/stable/0001-linux7.4.2-bore-7.0.6.patch"), CHECK(best_bore(pp, "7.4") == pp.back());
    pp.push_back("patches/stable/0001-linux7.4.2-bore-7.0.10.patch"), CHECK(best_bore(pp, "7.4") == pp.back());
    // releases of CachyOS
    CHECK(cachyos_version("cachyos-7.4.0-3") == "7.4.0-r3" && cachyos_version("cachyos-7.4-rc7-1") == "7.4_rc7-r1" && cachyos_version("cachyos-7.4-2") == "7.4-r2");
    for (auto* x : {"v7.4", "cachyos-7.4", "cachyos-7-1", "cachyos-7.4.0-x", "cachyos-7.4.$(id)-1", "cachyos-7.4-rcx-1", "cachyos-1.2.3.4-1", "cachyos--1"}) CHECK(cachyos_version(x).empty());
    std::vector<std::string> tags{"cachyos-7.3.9-1", "cachyos-7.4-rc7-1", "cachyos-7.4.0-3", "cachyos-7.4.0-2", "cachyos-7.3.10-1", "cachyos-7.5-rc1-1", "other"};
    CHECK(cachyos_tag(tags, "", false) == tags[2] && cachyos_tag(tags, "", true) == tags[5] && cachyos_tag(tags, "7.3", false) == tags[4] && cachyos_tag(tags, "7.4.0", false) == tags[2]);
    CHECK(cachyos_tag(tags, "7.4.0-2", false) == tags[3] && cachyos_tag(tags, "7.4.0-r2", false) == tags[3] && cachyos_tag(tags, "7.4-rc7-1", false) == tags[1] && cachyos_tag(tags, "7.5", false).empty() && cachyos_tag(tags, "7.5", true) == tags[5] && cachyos_tag(tags, "7", false) == tags[2]);
    // the name of the sources, taken away and put back
    std::string mk = "VERSION = 7\nEXTRAVERSION = -gentoo-r1\nNAME = x\n", bare = named_makefile(mk, true);
    CHECK(bare.find("\nEXTRAVERSION = # ") != std::string::npos && named_makefile(bare, true) == bare && named_makefile(bare, false) == mk && named_makefile(mk, false) == mk);
    CHECK(named_makefile("A\nEXTRAVERSION = -rc7-cachyos\n", true).find("EXTRAVERSION = -rc7 #") != std::string::npos);
    // names of before, and what needs a patch
    s = {};
    CHECK(s.set("bore=yes").empty() && s.of("sched") == "bore" && s.set("bore=").empty() && s.of("sched").empty());
    s.set("sched=pds"), CHECK(s.set("bore=").empty() && s.of("sched") == "pds");
    s.set("tcp=bbr3"), s.set("poc=yes");
    auto need = needs(s);
    CHECK(need.size() == 3 && need[0].symbol == "TCP_CONG_BBR3" && need[1].patch == "prjc" && need[2].patch == "poc");
    for (sv mode : {"always", "madvise", "never"}) {
        Settings h;
        h.set("hugepages=" + std::string(mode));
        auto x = read_kconfig(h.text());
        CHECK(x["CONFIG_TRANSPARENT_HUGEPAGE"] == "y" && x["CONFIG_TRANSPARENT_HUGEPAGE_ALWAYS"] == (mode == "always" ? "y" : "n") && x["CONFIG_TRANSPARENT_HUGEPAGE_MADVISE"] == (mode == "madvise" ? "y" : "n") &&
              x["CONFIG_TRANSPARENT_HUGEPAGE_NEVER"] == (mode == "never" ? "y" : "n"));
    }
    k = read_kconfig(s.text());
    CHECK(k["CONFIG_TCP_CONG_BBR3"] == "y" && k["CONFIG_DEFAULT_BBR3"] == "y" && k["CONFIG_TCP_CONG_BBR"] == "n" && k["CONFIG_DEFAULT_BBR"] == "n" && k["CONFIG_NET_SCH_FQ"] == "y");
    CHECK(series_of("6.18.68-r1") == "6.18" && series_of("7.4.0") == "7.4" && series_of("7.5_rc1") == "7.5" && series_of("7").empty());
    CHECK(patch_digest("index 1234abc..5678def 100644\n+a\n") == patch_digest("index 1234abcd..5678defa 100644\n+a\n") && patch_digest("+a\n") != patch_digest("+b\n"));
    {
        std::string b = t + "/tree/";
        for (const char* d : {"fs/ext4", "fs/fat", "drivers/net", "drivers/net/wireless/x", "drivers/gpu/drm", "drivers/block/zram", "crypto", "drivers/nvme/host", "Documentation"}) make_dirs(b + d);
        write_file(b + "fs/Makefile", "obj-$(CONFIG_EXT4_FS) += ext4/ # one\nobj-$(CONFIG_FAT_FS) \\\n\t+= fat/\n");
        write_file(b + "fs/ext4/Makefile", "obj-$(CONFIG_EXT4_FS) += ext4.o\n"), write_file(b + "fs/fat/Makefile", "obj-$(CONFIG_FAT_FS) += fat.o\n");
        write_file(b + "crypto/Makefile", "obj-$(CONFIG_CRYPTO_A) += a.o\nobj-$(CONFIG_CRYPTO_TEST) += tcrypt.o\nobj-$(CONFIG_CRYPTO_OFF) += off.o\n");
        write_file(b + "drivers/net/Makefile", "obj-$(CONFIG_R8169) += r8169.o\nr8169-objs += main.o phy.o\nobj-$(CONFIG_E1000E) += e1000e.o\nobj-$(CONFIG_RARE) += rare.o\n");
        write_file(b + "drivers/net/main.c", "int a;\n"), write_file(b + "drivers/net/phy.c", "MODULE_FIRMWARE(\"x\");\n");
        write_file(b + "drivers/block/zram/Makefile", "obj-$(CONFIG_ZRAM) += zram.o\n");
        write_file(b + "drivers/gpu/drm/Makefile", "obj-$(CONFIG_DRM_X) += drm-x.o\n");
        write_file(b + "Documentation/Makefile", "obj-$(CONFIG_DOC) += doc.o\n");
        std::string conf;
        for (const char* n : {"EXT4_FS", "FAT_FS", "CRYPTO_A", "CRYPTO_TEST", "R8169", "E1000E", "RARE", "ZRAM", "DRM_X", "DOC"}) conf += std::string("CONFIG_") + n + "=m\n";
        std::vector<std::string> used{"r8169", "e1000e", "drm_x", "zram", "nobody"};
        auto x = build_in(b, conf, used, true, {"CONFIG_FAT_FS"});
        CHECK(join(x.in) == "CRYPTO_A E1000E EXT4_FS" && join(x.firmware) == "R8169");
        x = build_in(b, conf, used, false, {});
        CHECK(join(x.in) == "E1000E" && join(x.firmware) == "R8169");
        x = build_in(b, conf, used, true, {}, {"ext4", "nobody"});
        CHECK(join(x.in) == "CRYPTO_A E1000E FAT_FS" && join(x.set_up) == "EXT4_FS");
        CHECK(join(module_names("Module Size Used by\nkvm_amd 200 0 - Live\next4 3\n# no\n")) == "kvm_amd ext4");
    }
    for (auto& p : presets()) {
        Settings x;
        for (auto* a : p.settings) CHECK(x.set(a).empty());
    }
    CHECK(loader_config("# mine\ndefault_sched = \"scx_a\"\n[scheds.scx_a]\ndefault_mode = 1\n", "lavd", "lowlatency") == "default_sched = \"scx_lavd\"\ndefault_mode = \"LowLatency\"\n# mine\n[scheds.scx_a]\ndefault_mode = 1\n");
    CHECK(loader_config("default_sched = \"scx_a\"\ndefault_mode = \"Auto\"\n# x\n", "", "") == "# x\n");
    // files
    std::string repo = t + "/var/db/repos/gentoo/";
    make_dirs(repo + "profiles/base"), make_dirs(repo + "metadata"), make_dirs(t + "/etc/portage/repos.conf");
    write_file(repo + "profiles/repo_name", "gentoo\n"), write_file(repo + "metadata/layout.conf", "masters =\n"), write_file(repo + "profiles/base/make.defaults", "ARCH=\"amd64\"\nACCEPT_KEYWORDS=\"amd64\"\n");
    write_file(t + "/etc/portage/repos.conf/g.conf", "[DEFAULT]\nmain-repo = gentoo\n[gentoo]\nlocation = /var/db/repos/gentoo\n");
    if (symlink("../../var/db/repos/gentoo/profiles/base", (t + "/etc/portage/make.profile").c_str())) return 2;
    Config c(t);
    make_dirs(t + "/etc/modprobe.d"), write_file(t + "/etc/modprobe.d/a.conf", "# options no x=1\noptions kvm-amd nested=1\nblacklist pcspkr\nalias a b\n");
    CHECK(join(modules_set_up(c)) == "kvm-amd pcspkr");
    s = {};
    s.set("hz=300"), s.set("CONFIG_Q=\"a\""), s.save(c);
    auto l = Settings::load(c);
    CHECK(l.of("hz") == "300" && has(l.raw, "CONFIG_Q=\"a\"") && l.text() == s.text());
    s = {}, s.save(c);
    CHECK(!exists(t + "/etc/kernel/config.d/90-alm.config"));

    CHECK(merge_kconfig("CONFIG_A=y\n# CONFIG_B is not set\nCONFIG_C=m\n# a remark\n", {"CONFIG_B=y\n", "# CONFIG_A is not set\nCONFIG_B=m\n"}) == "CONFIG_C=m\n# a remark\nCONFIG_B=m\n# CONFIG_A is not set\n");
    CHECK(merge_kconfig("CONFIG_AB=y\n", {"CONFIG_A=y"}) == "CONFIG_AB=y\nCONFIG_A=y\n");
    CHECK(unmet("CONFIG_A=y\nCONFIG_B=y\n", {"CONFIG_A=y\nCONFIG_B=m\n# CONFIG_Z is not set\n"}).empty());
    CHECK(unmet("CONFIG_A=y\n", {"# CONFIG_A is not set\nCONFIG_C=y\n"}).size() == 2);

    // patches
    std::string p1 = "From x\nSubject: [PATCH 2/3] One thing\n---\n--- a/f.txt\n+++ b/f.txt\n@@ -1,3 +1,3 @@\n a\n-b\n+B\n c\n", p2 = "--- a/f.txt\n+++ b/f.txt\n@@ -1,3 +1,3 @@\n a\n-B\n+BB\n c\n", p3 = "--- a/f.txt\n+++ b/f.txt\n@@ -1,3 +1,3 @@\n x\n-y\n+z\n w\n";
    CHECK(touched(p1) == std::vector<std::string>{"f.txt"});
    CHECK(touched("-- a/x\n--- old line of a list\n+more\n").empty() && touched("<html>").empty());
    CHECK((touched("--- /dev/null\n+++ b/new/x.c\t2020\n") == std::vector<std::string>{"new/x.c"}));
    CHECK((touched("rename from a/b.c\nrename to a/c.c\n") == std::vector<std::string>{"a/b.c", "a/c.c"}));
    std::string g = t + "/etc/portage/patches/sys-kernel/";
    make_dirs(g + "gentoo-sources"), make_dirs(g + "gentoo-sources-6.18.52"), make_dirs(g + "zen-sources"), make_dirs(t + "/tree");
    write_file(g + "gentoo-sources/01-one.patch", p1), write_file(g + "gentoo-sources/02-two.patch", p2), write_file(g + "gentoo-sources/03-off.patch.off", p3), write_file(g + "zen-sources/a.patch", p1), write_file(g + "gentoo-sources/readme", "x");
    write_file(t + "/tree/f.txt", "a\nb\nc\n");
    auto v = patches(c);
    CHECK(v.size() == 4 && v[0].name == "01-one.patch" && v[0].about == "One thing" && !v[2].on && v[3].package == "sys-kernel/zen-sources");
    auto f = patches_for(v, "sys-kernel/gentoo-sources-6.18.52", "6.18.52");
    CHECK(f.size() == 2);
    std::vector<std::string> why;
    auto r = fits(f, t + "/tree", why); // the second fits only after the first
    CHECK(r.size() == 2 && r[0] == Fit::Yes && r[1] == Fit::Yes);
    CHECK(read_file(t + "/tree/f.txt") == "a\nb\nc\n"); // nothing is changed
    write_file(g + "gentoo-sources-6.18.52/02-two.patch", p3);
    f = patches_for(patches(c), "sys-kernel/gentoo-sources-6.18.52", "6.18.52");
    r = fits(f, t + "/tree", why);
    CHECK(f.size() == 2 && r[0] == Fit::Yes && r[1] == Fit::No && why[1].find("FAILED") != std::string::npos);
    CHECK(patches_for(patches(c), "sys-kernel/gentoo-sources-6.18.67", "6.18.67")[1].package == "sys-kernel/gentoo-sources");
    write_file(g + "gentoo-sources-6.18.52/02-two.patch", ""); // an empty one takes it out
    CHECK(patches_for(patches(c), "sys-kernel/gentoo-sources-6.18.52", "6.18.52").size() == 1);
    write_file(t + "/tree/f.txt", "a\nB\nc\n");
    f = patches_for(patches(c), "sys-kernel/gentoo-sources-6.18.52", "6.18.52");
    r = fits(f, t + "/tree", why);
    CHECK(r[0] == Fit::Already);
    CHECK(patches_for(patches(c), "sys-kernel/gentoo-sources-6.18.52-r1", "6.18.52-r1").size() == 1);

    // GRUB
    const char* cfg = R"(#
# DO NOT EDIT THIS FILE
if [ "${next_entry}" ] ; then
   set default="${next_entry}"
else
   set default="0"
fi
function load_video {
  insmod all_video
}
menuentry 'Gentoo Linux' --class gentoo $menuentry_id_option 'gnulinux-simple-abc' {
	load_video
	if [ x$feature_platform_search_hint = xy ]; then
	  search --no-floppy --fs-uuid --set=root abc
	fi
	echo	'Loading Linux 6.2 ...'
	linux	/@/boot/vmlinuz-6.2 root=UUID=abc ro  rootflags=subvol=@ quiet
	initrd	/@/boot/amd-uc.img /@/boot/initramfs-6.2.img
}
submenu 'Advanced options' $menuentry_id_option 'gnulinux-advanced-abc' {
	menuentry 'Gentoo, with Linux 6.2' $menuentry_id_option 'gnulinux-6.2-advanced-abc' {
		linux	/@/boot/vmlinuz-6.2 root=UUID=abc ro
	}
	menuentry 'Gentoo, with Linux 6.1 (recovery mode)' $menuentry_id_option 'gnulinux-6.1-recovery-abc' {
		linux	/@/boot/vmlinuz-6.1 root=UUID=abc ro single
	}
}
menuentry "It's Windows; \"new\"" --class windows {
	chainloader /EFI/Microsoft/Boot/bootmgfw.efi
}
menuentry 'UEFI Firmware Settings' $menuentry_id_option 'uefi-firmware' {
	fwsetup
}
)";
    auto m = grub_menu(cfg);
    CHECK(m.size() == 5);
    CHECK(m[0].id == "gnulinux-simple-abc" && m[0].image == "/@/boot/vmlinuz-6.2" && m[0].initrd.size() == 2 && m[0].options == "root=UUID=abc ro rootflags=subvol=@ quiet");
    CHECK(m[1].id == "gnulinux-advanced-abc>gnulinux-6.2-advanced-abc" && m[2].recovery);
    CHECK(m[3].title == "It's Windows; \"new\"" && m[3].image == "/EFI/Microsoft/Boot/bootmgfw.efi" && m[4].id == "uefi-firmware" && m[4].image.empty());
    auto first = [&](const char* w) {
        auto x = m;
        grub_default(x, w, false);
        int at = -1, count = 0;
        for (size_t i = 0; i < x.size(); ++i)
            if (x[i].first) at = int(i), ++count;
        return count == 1 ? at : -2;
    };
    CHECK(first("0") == 0 && first("1") == 1 && first("1>1") == 2 && first("2") == 3 && first("3") == 4 && first("9") == 0);
    CHECK(first("gnulinux-advanced-abc>gnulinux-6.1-recovery-abc") == 2 && first("Gentoo Linux") == 0 && first("UEFI Firmware Settings") == 4 && first("gone") == 0 && first("") == 0);
    CHECK(grub_menu("").empty() && grub_menu("menuentry").empty() && grub_menu("}\n}\nmenuentry 'x' {\nlinux /a\n}").size() == 1);

    CHECK(set_variable("A=1\n#GRUB_TIMEOUT=5\n", "GRUB_TIMEOUT", "3") == "A=1\n#GRUB_TIMEOUT=5\nGRUB_TIMEOUT=3\n");
    CHECK(set_variable("X=\"a\"\nX='b'\nY=1\n", "X", "c \"d\" $e") == "X=\"a\"\nX=\"c \\\"d\\\" \\$e\"\nY=1\n");
    CHECK(set_variable("GRUB_DEFAULT_X=1\n", "GRUB_DEFAULT", "saved") == "GRUB_DEFAULT_X=1\nGRUB_DEFAULT=saved\n");
    CHECK(change_args("quiet loglevel=3 mitigations=off", {"mitigations=auto", "nosmt"}, {}) == "quiet loglevel=3 mitigations=auto nosmt");
    CHECK(change_args("console=tty0 quiet", {"console=ttyS0", "quiet"}, {}) == "console=tty0 quiet console=ttyS0");
    CHECK(change_args("a b=1 b=2 c", {}, {"b"}) == "a c" && change_args("a b=1 b=2 c", {}, {"b=1"}) == "a b=2 c");
    CHECK(change_args("dyndbg=\"file x +p\" quiet", {}, {"quiet"}) == "dyndbg=\"file x +p\"");

    const char* mi = "24 1 0:22 / / rw - btrfs /dev/a rw\n30 24 8:1 / /boot rw - ext4 /dev/b rw\n";
    CHECK(not_mounted("/dev/a / btrfs defaults 0 0\n/dev/b /boot/ ext4 noauto 0 0\n", mi).empty());
    CHECK(not_mounted("# x\n/dev/a / btrfs defaults 0 0\n/dev/c /boot/efi vfat noauto 0 0\n", mi) == "/boot/efi" && not_mounted("", mi).empty() && not_mounted("/dev/c /efi vfat x\n", "") == "/efi");
    CHECK(not_mounted("/dev/c /efi vfat x\n/dev/d /boot/efi vfat x\n", "", true).empty() && not_mounted("/dev/c /efi vfat x\n/dev/d /boot ext4 x\n", "", true) == "/boot");

    // a whole system
    std::string b = t + "/boot/", mods = t + "/lib/modules/";
    make_dirs(b + "grub");
    for (std::string x : {"6.1.1-one", "6.2.0-new"}) {
        write_file(b + "vmlinuz-" + x, bz(x)), write_file(b + "initramfs-" + x + ".img", std::string(20000, 'i')), write_file(b + "config-" + x, "CONFIG_MODULES=y\nCONFIG_V=\"" + x + "\"\n");
        make_dirs(mods + x + "/kernel"), write_file(mods + x + "/modules.dep", "");
    }
    make_dirs(mods + "6.1.1-one/video"), write_file(mods + "6.1.1-one/video/nvidia.ko.xz", "x");
    write_file(b + "vmlinuz-current", bz("6.1.1-one")), write_file(b + "initramfs-current.img", std::string(20000, 'i')), write_file(b + "vmlinuz-6.2.0-new.old", bz("6.2.0-new"));
    make_dirs(mods + "5.9.0/kernel"), write_file(b + "initramfs-6.1.1-on.img", "x");
    make_dirs(t + "/usr/src/linux-6.3-x"), write_file(t + "/usr/src/linux-6.3-x/Makefile", "");
    write_file(b + "grub/grub.cfg", "# DO NOT EDIT THIS FILE\nset default=\"${saved_entry}\"\nmenuentry 'New' --id new {\nlinux /@/boot/vmlinuz-6.2.0-new root=/dev/a\ninitrd /@/boot/initramfs-6.2.0-new.img\n}\nmenuentry 'Current' --id cur {\nlinux /@/boot/vmlinuz-current root=/dev/a\n}\nmenuentry 'Gone' {\nlinux /@/boot/vmlinuz-6.0.0-gone root=/dev/a\n}\nmenuentry 'Other' {\nlinux /@/boot/vmlinuz-6.0.0-gone root=/dev/b\n}\n");
    write_file(b + "grub/grubenv", "# GRUB Environment Block\nsaved_entry=cur\nnext_entry=new\n####");
    Installed inst(c);
    auto all = inventory(c, inst);
    CHECK(all.size() == 5 && all[0].tree == "/usr/src/linux-6.3-x" && all[1].release == "6.2.0-new" && all[2].release == "6.1.1-one");
    CHECK(all[1].bootable && all[1].files.size() == 4 && all[1].copies.empty() && all[2].copies.size() == 2);
    CHECK(all[3].release == "6.1.1-on" && all[3].state() == "leftover" && all[4].release == "5.9.0" && all[0].state() == "not built");
    Boot o = boot(c, all);
    CHECK(o.kind == Boot::Grub && o.entries.size() == 4 && o.entries[1].first && o.entries[0].next && o.entries[1].release == "6.1.1-one" && o.entries[0].release == "6.2.0-new" && o.entries[2].release == "6.0.0-gone");
    auto q = check(c, all, o, inst);
    auto say = [&](const char* x) { return std::count_if(q.begin(), q.end(), [&](auto& e) { return e.text.find(x) != std::string::npos; }); };
    CHECK(say("\"Gone\" starts") == 1 && say("\"Other\"") == 0 && say("lacks modules that 6.1.1-one has from other packages: nvidia") == 1 && say("5.9.0 has no image any more") == 1);
    CHECK(pick(all, "6.2").release == "6.2.0-new" && pick(all, "linux-6.3-x").tree == "/usr/src/linux-6.3-x");
    bool thrown = false;
    try { (void)pick(all, "6.1"); } catch (const std::exception&) { thrown = true; }
    CHECK(thrown);
    write_file(b + "vmlinuz-6.2.0-new", bz("6.6.6-liar"));
    all = inventory(c, inst, false), q = check(c, all, boot(c, all), inst);
    CHECK(say("is really") + say("no modules") >= 1);
    // systemd-boot
    remove_tree(b + "grub"), make_dirs(b + "loader/entries");
    write_file(b + "loader/loader.conf", "timeout 4\ndefault gentoo-6.1*\n");
    write_file(b + "vmlinuz-6.2.0-new", bz("6.2.0-new"));
    for (std::string x : {"6.1.1-one", "6.2.0-new"}) write_file(b + "loader/entries/gentoo-" + x + ".conf", "title Gentoo\nversion " + x + "\nlinux /vmlinuz-" + x + "\ninitrd /initramfs-" + x + ".img\noptions root=/dev/a quiet\n");
    all = inventory(c, inst, false), o = boot(c, all), q = check(c, all, o, inst);
    CHECK(o.kind == Boot::Loader && o.timeout == "4" && o.entries.size() == 2 && o.entries[0].release == "6.2.0-new" && o.entries[1].first && o.entries[1].title == "Gentoo (6.1.1-one)" && o.args == "root=/dev/a quiet");
    CHECK(say("does not exist") == 0);
    for (auto& x : all)
        if (x.release == "6.1.1-one") CHECK(std::any_of(x.files.begin(), x.files.end(), [](auto& e) { return e.path == "/boot/loader/entries/gentoo-6.1.1-one.conf"; }));
    remove_tree(t);
    std::printf("%d passed, %d failed\n", good, bad);
    return bad != 0;
}
