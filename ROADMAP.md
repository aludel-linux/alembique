# Roadmap

What is planned, in this order. What exists is in README.md. The goal is a whole Linux system of our own; it is the next thing
after the 175 updates of the real Gentoo are built and checked. Its desktop is ZORIA;
glibc, OpenRC, and s6 as process 1 (user, 2026-12-25).

0. **The package manager is called ALEMBIQUE** - done 2026-12-25: `alembique`, for short `alm`; nothing answers to the old name.
   Before anything is public: a proper search for trademarks (near it: Alembic, a database tool in Python and a format for 3D
   scenes). **The distribution is called Aludel** (user, 2026-12-25; no backronym); it needs the same search
1. **The system from its description** - done 2026-12-23, services, users, files, boot loader and kernel options 2026-12-25
2. **It starts by itself** - done 2026-12-23 in a virtual machine, with s6 as process 1 and ZORIA 2026-12-25
3. **A week of ordinary use** in the virtual machine; only corrections meanwhile
4. **The installer** (user, 2026-12-25): the disc is small and starts to a shell, never to a finished system; `aludel-install` is a
   menu as FreeBSD has it, or one installs by hand (`/root/install.txt`). Recommended: btrfs, DYBBUK, s6 with OpenRC, the
   repository of Gentoo, our own programs. Beside other systems it makes subvolumes on their btrfs and touches nothing else.
   Boot menus: DYBBUK (only with btrfs), Limine, GRUB, none. Desktops: ZORIA, KDE Plasma, GNOME, Cinnamon, Budgie, XFCE, MATE,
   LXQt, one file each in `distro/desktops/`. In the base: the clock (chrony), logs (sysklogd, logrotate), cronie, sudo, a weekly
   look for new recipes, and nftables as Gentoo has it, without rules and not started (user)
   - On btrfs there are always `@`, `@home` and `@snapshots` (user); `alm` keeps its snapshots in what is mounted at `/.snapshots`
   - Budgie is in no repository of Gentoo; it comes from SarahMiaOverlay, which is one person's work
   - Still missing: firmware for wireless cards, encryption, a swap. Later a graphical front, Calamares (`app-admin/calamares`
     is in Gentoo), with the same script behind it
   - Going back works from DYBBUK's own menu, too, and keeps the old system in `@snapshots` (its session, 2026-12-25)
   - ZORIA comes from the network alone since its public release 28 (built and installed that way 2026-12-25)
   - Whole disk with DYBBUK and beside another system with Limine: installed, started and gone back in virtual machines
     2026-12-25; the last also with DYBBUK, and once with Gentoo's packages alone, GCC compiled. The menu
     itself was walked to the end in one, too (beside, "As before"). Of the desktops ZORIA and XFCE were seen running
   - The next disc is made on the user's word, when DYBBUK is ready (user, 2026-12-25 08:31). The row "order" of the last
     question was compiled, but is on no disc yet
   - DYBBUK is a prototype and was started in virtual machines only. Its own plan of tests says what is open
   - **CI**: `distro/ci.sh` is made for it and needs no Gentoo on the computer. The workflow in `aludel` never
     ran: it makes the disc when that repository becomes public, then once a week (user). Not tried: a stage3 as the lender, and a run without finished
     packages (39 of 217 would be compiled, GCC and glibc among them)
5. **Real hardware**: in the end the system lives in a btrfs subvolume of its own that can be booted (user, 2026-12-24), beside
   what is on the disk already. Before the subvolume and the boot entry are made on the real disk, the user is asked

6. **Before the release: a benchmark against `emerge`** (user, 2026-12-25). `tests/bench.py` in turns on the same system: plan of
   `@world`, `--depclean`, installing and removing small and large packages, binary packages, `--sync`; wall time, processor
   time, peak memory. On a computer with nothing else to do, with the final version, and the numbers of 2026-12-23 beside them.
   Building is the compilers' time and is not counted as a gain

Later, in no order:

- **Snapshots that start from the boot menu, by themselves** (user, 2026-12-25). Done with GRUB in a virtual machine: the desktop
  broken on purpose, an old snapshot with its own kernel started from the menu, and made the system again with `alm snapshots
  back`. The installer switches it on by itself, seen in a
  virtual machine. Still open: Limine on a real start (written, tested on
  files only); rEFInd (it finds kernels by itself and reads `refind_linux.conf`, so it needs another way than the others).
  A second copy on another disk (`btrfs send`) would make a backup of it; today it is on the same disk
- **Only an idea, no code: a boot menu for btrfs like ZFSBootMenu** (user, 2026-12-25). A small image with a kernel of its own
  (one EFI file, so any firmware or boot loader can start it) that finds btrfs file systems, lists their systems and snapshots
  by itself, shows what is different between two of them, makes a snapshot the system again or a copy of it to boot, asks for
  the password of an encrypted disk, and starts the kernel that lies in the snapshot with `kexec`. Then `/boot` belongs to
  the snapshot, and no boot loader has to be told about each one. To be looked at first: whether something like it exists.
  From ZFSBootMenu (looked at in another session): there a system is recognised by a property of the data set, and its kernel
  arguments are one, too. btrfs has none, so a subvolume with `/etc/os-release` and a kernel in `/boot` would count, and the
  arguments and the default would lie in a small file
- **An editor for `system.conf`, in the terminal and in Qt 6** (user, 2026-12-25). One core, two faces: the terminal one works on
  the console of a system without a desktop, like `assay` and `husk`; the Qt one is for everybody with a graphical desktop,
  whichever it is, on an ordinary Gentoo too, and needs nothing of ZORIA. The core reads and writes through `src/declare.cpp`;
  NixOS has graphical editors for its configuration to learn from. What it should do (agreed with the user, 2026-12-25):
  - it changes only the lines it is asked to: comments, the order and everything it does not know stay as they are, and the
    file can still be written by hand. `alm install` and `alm remove` do so already (`describe` in `src/declare.cpp`)
  - a page for each section, `[packages @HOST]` and files that are included too, and it says which file a line lies in
  - packages are looked up in the repositories; USE flags come with their descriptions, what they are now and why
  - services, users, time zone, locale, keyboard and boot arguments are picked from what there is, not typed
  - mistakes are shown on their line while writing, by the same parser that `alm system` uses
  - before saving: what changes in the file, then the plan of `alm system apply`, how many packages are compiled, and only on
    a clear yes the apply itself
  - a page of the generations (`alm system history`): when each was made and what it changed, two of them side by side, the
    file as it was then, and the way back to one, which is planned and asked about like every other change
  - someone else's change to the file while it is open is noticed, never written over; passwords are not shown
  Its name is **STEMMA**, the family tree of a manuscript's copies: System Text Editor: Modifies, Merges, Applies (user,
  2026-12-25; INCIPIT, the first pick, is an open-source writing program for Linux already). Registers of trademarks before
  anything is public: Adafruit's plugs are called STEMMA. The look (user, 2026-12-25): in Qt the file
  itself with notes in the margin, joined to their lines: flags to click, what a change costs, mistakes with a way out; a list
  of the sections at the side, a search for packages, colours from the desktop's own theme. In the terminal pages like those
  of `husk`, one of them the text. Generations as a tree: a state made by going back says so in
  its `info` ("back to state 7"), so the older ones can be drawn, too. Beside a
  state it says plainly what each way back is for (user, 2026-12-25): "packages, settings and /etc" (`alm system rollback`,
  the system runs, a version does not suit) or "the whole copy" (a snapshot, the system does not start). It shows what is
  different in `/etc`, from `alm system etc`, and single files can be fetched from there. It comes after the
  installation is settled; the terminal face first, because the disc can use it, too
- **An experimental Aludel with musl and the proprietary NVIDIA driver** (user, 2026-12-25). A second description beside the
  ordinary one; Aludel itself stays with glibc. It comes after Aludel runs on the user's real disk. Researched and tried
  2026-12-25; patches, programs and results are in `patches/musl/` (repository musl-patches)
  - **The driver stays unmodified.** NVIDIA's licence forbids changing what is delivered in binary form (2.3) and allows
    passing it on only unmodified (1.1 d), and Chimera Linux changes it with `patchelf`. Our own loader in musl does the
    same work in memory instead. Tried with 620.85.02 on an RTX 4050: `nvidia-smi`, a CUDA kernel and a Vulkan device work,
    also with what the recipes below build with GCC. Still open: a picture on a screen, OpenGL, Wayland, video, suspend
  - **Open or closed kernel module makes no difference to musl**: the kernel's side never sees the libc, it only has to be of
    the same version as the libraries. All was tried with the open one. The closed one is left for older cards (driver 580)
  - What it takes besides (Chimera, November 2026: <https://chimera-linux.org/news/2026/11/musl-nvidia.html>): GLVND,
    `gcompat` from git, their small library for glibc's static recursive mutexes, and two patches for musl: IFUNC
    relocations, and spare static TLS for libraries loaded with `dlopen`. All of it is in their main branch, drivers 580 and
    620 since 2026-12-05 (pull request 6531 is closed because it went in directly). Recipes BSD-2, patches free to use by
    their word
  - To learn from: SoLo (github.com/pg83/solo, MIT) loads the unmodified glibc drivers into a static program with musl, and
    knows more of glibc than `gcompat` does
  - **The allocator is mimalloc** (user, 2026-12-25), inside of musl and hardened (`MI_SECURE 4`) as Chimera Linux has it, not
    musl's own mallocng, which has one lock for all threads. Our settings, compiled in, because inside of the libc mimalloc
    reads no environment (`MI_NO_GETENV`; `MIMALLOC_PURGE_DELAY` does nothing there): **`purge_delay` 1** (was 10),
    **`arena_purge_mult` 1** (was 10), `purge_decommits` stays 1, and no huge pages for its memory (Alpaquita's patch with
    `madvise`; its own switch uses `prctl`, which every program started from there would inherit)

    Measured on musl 2026-12-25 on a busy computer, best of three or five; programs in `patches/musl/research/`:

    | | mallocng | mimalloc as at Chimera | **ours** | delay 0 | jemalloc | glibc |
    |---|---|---|---|---|---|---|
    | held after 220 MiB were freed: at once | 3 | 221 | **52** | 3 | 15 | 205 MiB |
    | after 1 s / 3 s of light work | 3 / 3 | 79 / 15 | **21 / 14** | 4 / 4 | 16 / 16 | 205 / 205 MiB |
    | small program | 0.1 | 2.1 | **0.4** | 0.4 | 6.2 | 0.1 MiB |
    | 6 threads that take and free 16 MiB again and again | 1.38 | 0.27 | **0.31** | 1.10 | 0.30 | 0.25 s |
    | 8 threads, small blocks | 0.65 | 0.04 | **0.02** | 0.03 | 0.01 | 0.01 s |
    | freed twice | stops | harmless | **harmless** | harmless | same memory given out twice | stops |

    Mimalloc has no thread that gives memory back; it does so while the program goes on allocating, so an idle program keeps
    what is left. Delay 0 gives it back at once, for a high price where much is taken and freed. jemalloc 5.4.0 was looked at,
    too: faster, but a double free goes unnoticed even with its checks on, and there are no patches for it inside of musl;
    single programs can be linked with it. mallocng stays as a second build. Mimalloc v3 is to be tried when this starts
  - **Sources** (user, 2026-12-25): from GitHub, unless something speaks against it, always a fixed commit or a release with
    checksums. Not from GitHub: `gcompat` (git.adelielinux.org, the copies on GitHub are old or private forks), musl
    (musl.libc.org, with Gentoo's mirror behind it: on 2026-12-25 it did not answer), the driver (download.nvidia.com; on
    GitHub is only the open kernel module)
  - Gentoo has the profiles `23.0/musl` and `23.0/musl/llvm`, but masks `nvidia-drivers` on them, and `gcompat` is not in its
    repository. **Every part has a repository of its own** (user, 2026-12-25): the recipes in `overlay`, the patches in `musl-patches`. Done:
    `sys-libs/musl` with USE `mimalloc` and `glibc-objects`, `sys-libs/gcompat`, `sys-libs/libnvcompat`, built with the real
    Portage. Still to do: a recipe for `nvidia-drivers` that asks for these and not for glibc, and a profile that lifts the masks
  - The installer gets no row for musl before there is a system to install: Aludel's bootstrap knows only glibc so far
  - Without 32-bit libraries and without glibc: no Steam and few `-bin` packages, other than from Flatpak or a container
  - Steps: a system with musl from a description, in a container; then in a virtual machine with a desktop on Mesa; the driver
    last, on the real computer. ZORIA, DYBBUK and `alm` itself have to be built on musl for that
  - Every new driver and every new musl can break it. So it is an experiment beside the others, never the recommended one
- **A manual, and lessons with the user** (user, 2026-12-25): how to use all of it in full, step by step with real examples in
  Aludel. Not a second Nix: "80 %" of its comfort on an ordinary Gentoo is the aim (same day)
- **Binary packages that need a library nobody brings.** Their index says which libraries they use (`REQUIRES`) and which
  they have (`PROVIDES`), so a plan could notice it before anything is installed, and take the package that has it. Seen
  2026-12-25: quickshell from guru names `dev-cpp/cpptrace` only for building; installed from a binary package it did not
  start, and ZORIA with it. `emerge` would have done the same. Our ebuild of ZORIA asks for the library since then
- When the kernel kills a compiler for want of memory, the message should say so, and the package be tried again alone. Seen
  2026-12-25: librsvg in a machine with 6 GB and `--jobs 4`. The installer chooses the number by memory since then
- A binary package that its server lists but does not have any more ends the whole installation. The next run asks for a new
  list at once since 2026-12-25; better still would be to do so in the same run, and to take another build of it, or the source
- `emerge -p sys-apps/portage` is blocked by `alembique` on a system that was changed over: the way back needs a look
- Recipes of the AUR that link with `-lncurses` alone (nsnake) fail, because Gentoo keeps `tinfo` apart and Arch does not
- `eix-update` cannot read overlays without `metadata/md5-cache` any more once Portage is gone
- `container/when-idle.sh`: a container at its memory limit throws the compiler itself out of memory and reads it back all the
  time. The kernel's threads that do so count as "others", so the queue paused itself for an hour on 2026-12-24 (four clang++
  of webkit-gtk, 8 GB). It should notice (`memory.pressure`, `workingset_refault_file`) and use fewer jobs or say so
- With `--usepkg` and no `--with-bdeps=y`, one update more than `emerge` on a real system (`imagemagick`, which only an
  installed package needs to be built). Not looked into yet
- **Kernels of another package manager.** On Arch, `alm kernel` and `husk` say "no package" for kernels that pacman installed,
  and would remove their files behind its back. They should name the owner (pacman, later dpkg and rpm), refuse to remove such
  a kernel, in `clean` too, and point to `pacman -R`. Until then: only look there, remove nothing

Open questions: ZFS and systemd-boot on a real system.
- **The last package of a run looks like a standstill.** When 231 of 232 are done and gcc still compiles for an hour, the screen
  says nothing. A line like "still building: sys-devel/gcc, 40 min" after a minute of silence (seen 2026-12-25)
- **The name before anything is public.** The distribution is called Aludel (user, 2026-12-25). In the USA somebody applied for
  ALUDEL for software on 2026-11-11 (classes 9 and 42, not registered yet); to be looked at again, Europe too
