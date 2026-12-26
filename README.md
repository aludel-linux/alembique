# ALEMBIQUE (`alm`)

*All Linux Ecosystems, Merged By Interpreting Quirky, Unrelated Ebuilds.* The command is `alembique`, or `alm` for short;
`alm-look` is the same program, unable to change anything.

A package manager in C++23 for Gentoo and systems like it: what `emerge`, `ebuild` and `portageq` do, without Python.
Besides ebuilds it builds Exherbo's recipes, recipes of the AUR and plain git repositories, and an experimental system
can be set up with it as the only package manager.
Ebuilds are bash, so the part that runs them (`sh/ebuild.bash`) is bash too. It uses the same files
as Portage (`/etc/portage`, `/var/db/pkg`, the world file, `PKGDIR`, `emerge.log`), so both can be
used on one system in turn.

**Experimental.** It has run in containers and virtual machines, and since 2026-12-26 on one laptop, as the only package manager of
a desktop with 1211 packages. Do not remove Portage from a Gentoo you need, and do not let this near a system you
cannot restore from a copy.

    cmake -S . -B build -G Ninja && cmake --build build
    ./build/alm -puDN @world                          # show the plan
    ./build/alm-look --system /mnt/gentoo -puDN @world # the same program, can only show plans
    ./build/alm --help

The manual: [docs/manual.pdf](docs/manual.pdf), made by `docs/build.py` from `docs/en/`.

## What there is

- Resolver: slots, `:=` rebuilds, USE dependencies, `||`, blockers, masks, keywords, licences, sets, backtracking,
  `--newrepo`, `--changed-deps`, `--changed-slot`, `--tree`
- `--autounmask` and its relatives: which changes to `/etc/portage` a request needs, written there on demand
- `--root DIR`: installs into another directory, with the build tools going into `/`; `--config-root`, `--root-deps`
- All phases of EAPI 0-8, eclasses, helpers, `econf`, patches, the install checks of the tree, stripping,
  compression, sandbox and namespaces, parallel builds, `--keep-going`, `--resume`
- Fetching from mirrors with Manifest checks
- Merging: config protection, `INSTALL_MASK`, collisions, preserved libraries, `env-update`
- elog: `echo`, `save`, `save_summary`, `mail`, `mail_summary`, `custom`, `syslog`
- Removing: `-C`, `--depclean`, `--prune`
- Binary packages (gpkg and xpak), binhosts, `--quickpkg`
- `--sync` (git, rsync, webrsync), package moves, metadata cache, `--search`, `--info`, `--config`
- `alm ebuild FILE PHASE...`, `alm portageq COMMAND...` (all of its commands), `alm dispatch-conf`,
  `alm news list|read|...` (GLEP 42), `alm webrsync [--revert=YYYYMMDD]`; as links named `ebuild`, `portageq`,
  `dispatch-conf`, `emerge-webrsync`, `env-update`, `quickpkg` and `fixpackages` it behaves like those

## A whole system from one file: `alm system`

Portage has no counterpart to this. `/etc/alembique/system.conf` says what is wanted and with which settings; `alm` makes the
system fit, remembers each state it reached, and can go back.

    [system]
    profile default/linux/amd64/23.0/desktop/plasma
    repo guru                       # an overlay from the usual list; others: repo NAME https://ADDRESS
    binhost gentoo https://distfiles.gentoo.org/releases/amd64/binpackages/23.0/x86-64 verify-signature=true
    COMMON_FLAGS="-O2 -march=native -pipe" CFLAGS="${COMMON_FLAGS}" CXXFLAGS="${COMMON_FLAGS}"
    [base]                          # optional, see "The base and the ports"
    repos gentoo
    [system @laptop]                # only on the computer with this name
    MAKEOPTS=-j8 VIDEO_CARDS=intel
    [env gcc]                       # a file for env:gcc
    CC=gcc CXX=g++
    [use]
    wayland -gnome
    [packages]
    firefox jq zip dev-vcs/git
    ffmpeg      +x264 ~amd64 env:gcc
    [packages @laptop]
    tlp
    [settings]              # for what only comes along, seldom needed
    mesa        VIDEO_CARDS: intel

- `alm system init` writes the file from the system as it is, and only the settings that make a difference: 80 lines for a
  desktop with 1197 packages, 153 lines of settings below `/etc/portage`, 6 overlays and its `make.conf`. From this file
  alone the plan is the same as before: now, after an update, and on a computer where nothing is installed yet. `init`
  checks that itself and says what is not in the file (patches, `savedconfig`, addresses with a password in them) and what
  would stop it elsewhere. `--full` keeps every setting
- What dependencies need (flags, testing versions) `alm` chooses itself, says for whom, and writes it down marked. It never
  accepts a licence, never unmasks, never turns round a flag of the description; it says which line is missing instead
- A name needs its category only where it is not clear. `diff` and `apply -p` show what would change
- `alm system apply` shows the plan, asks, builds, then offers to remove what nothing needs any more. Newer versions only
  with `--update`. When a build fails, settings and world file are put back,
  finished packages stay, and `apply` prints the commands that undo those, too
- `alm system lock` writes the exact versions, flags and repositories; `apply --locked` installs just that
- `alm system history` and `alm system rollback [N]`: what is replaced or removed is kept as a binary package, so going back
  needs no compiling as long as `PKGDIR` still has it
- It writes ordinary files (`/etc/portage/package.*/zz-alm-system`, the world file), so `emerge` sees the same system.
  Your own files there stay and still count
- `[system]` holds the profile, the repositories, sources of binary packages and any variable of `make.conf` (`USE` belongs
  into `[use]`). The last word counts. They are written to a marked part at the end of `make.conf`, to
  `repos.conf/zz-alm-system.conf`, `binrepos.conf/zz-alm-system.conf` and `env/alm-system/`, and are part of every state: a rollback puts them back, too. Without a `[system]` nothing there is touched
- `diff` and `apply` name the lines of your own `make.conf` that have no effect because the description says otherwise
- A `binhost` that a file of your own names as well has to say the same there, else `alm` refuses and names the difference.
  Packages are only taken from it with `FEATURES="getbinpkg"`
- Files that you copy into `PKGDIR` are found and added to its list `Packages`. `emerge` needs `emaint --fix binhost` for
  that, as its `FEATURES` have `pkgdir-index-trusted` by default. The lists of both agree (136 packages in gpkg, two in the old format)
- `[base]` writes `/etc/alembique/base.conf`. An empty section turns the separation on with the defaults. `alm system` describes the
  whole system, so it may change the base; other commands still need `--base`
- Changed compiler flags alone rebuild nothing, as in Portage
- Besides packages: `[host]` (name, time zone, languages, keyboard), `[services]` (who runs in which runlevel), `[users]` with
  their groups, `[files]` below `/etc` or `/usr/local`, `[boot]` (arguments and time of GRUB), `[kernel]` (options for kernels
  compiled here). A section that is not there leaves that part of the system alone; an empty one means "none". What a line put
  there goes away with the line, and a file that was replaced comes back. `init` writes the sections from the system as it is.
  Passwords are refused in the description
- What is installed or removed by hand goes into the description at once: `alm games-misc/cowsay` adds a line to `[packages]`,
  `alm -C` and `--deselect` take it out, a renamed package is renamed there, too. Comments and the order of the file stay, a
  package that stands in an included file is changed there, and each change is printed. `--oneshot` changes nothing, as it does
  not in `world`. What `emerge` itself installs beside it is only shown by `alm system diff`
- `/etc` has a history of its own in a git repository, `/var/lib/alembique/etc.git`: an entry for each state, before and after
  a change. At its end a rollback shows what else is different there by now, services that were switched by hand and groups of
  people too, and asks whether to put that back (`--etc` does it unasked, `--no-etc` and `--yes` leave it). `alm system etc`
  shows it at any time, `alm system etc back N /etc/hosts` fetches a single file, `alm system etc save WHY` keeps a moment by hand
- Passwords, private keys and other files that not everybody may read are not in that history (only `sudoers` and `doas.conf`
  are); a rollback names those that are different by now. Accounts are never deleted or made again by it, only named
- Not like NixOS: one version of a package at a time, and no atomic switch. A rollback leaves `/home` and the data of programs
  alone; for these, and for a system that does not start, there are snapshots. A locked state can only be rebuilt as long as
  the ebuilds or the binary packages exist

### Another computer with the same system

On a Gentoo that boots, with `alm` on it: copy `/etc/alembique/system.conf`, give the new computer its own `[system @NAME]` (`init`
puts there what is about hardware and disks: `VIDEO_CARDS`, `MAKEOPTS`, directories), then `alm system apply -u`. It asks
before it fetches the overlays that are missing, shows the plan, and asks again. When the answer is no, the settings are as
they were. Overlays without an address have to be copied by hand. For the exact versions copy `system.lock`, too, and use
`alm system apply --locked`; that works as long as the repositories still have these ebuilds.

## Recipes from the AUR: `alm aur NAME`

Writes an ebuild into the overlay `local` (`--repo`, or `-o DIR`) and **installs nothing**. The recipe is read, never run.
If a repository has the package already, it says so and stops (`--force` goes on). Works on a directory, too.

- Dependencies are translated with `data/aur-names` (made by comparing the files both distributions install) and by name
- Lines a human has to look at are marked `# REVIEW` and listed; install scripts are only kept as comments
- Sources must have the checksums of the recipe. An outdated `.SRCINFO` is noticed, the PKGBUILD counts
- Good at: `-bin` packages, fonts, themes, scripts, make, CMake, Meson, Python. Needs work by hand: programs that
  download while building from inside CMake, big patched ones, Mercurial and Subversion sources. If a build fails
  because it downloads something, add `network-sandbox` to `RESTRICT` in the ebuild

## Packages of Exherbo: `NAME::arbor`

A repository of exheres in `/etc/portage/repos.conf` is used like any other; `alm` sees by itself what it is.

    [arbor]
    location = /var/db/repos/arbor
    sync-type = git
    sync-uri = https://gitlab.exherbo.org/exherbo/arbor.git

- Recipes are translated while they are read: names, slots, flags, dependencies, licences and masks (`data/exherbo-names`,
  own lines in `/etc/portage/exherbo-names`). What is installed is an ordinary package with Gentoo's names and records,
  so other packages can depend on it, and Portage can list, remove and `--depclean` it
- It only fills gaps. A package that a Gentoo repository has too is not taken from there unless you ask for it with
  `::arbor`, unmask it, or set `prefer = yes` for the repository
- Exherbo has no checksums for sources. The first download is remembered in `/var/lib/alembique/digests`, and a file that
  changes later is refused; the first one itself cannot be checked
- Everything is built for Gentoo's layout (`/usr/lib64`, no `/usr/x86_64-pc-linux-gnu`), without cross-compiling
- Recipes need `~amd64`, like testing packages of Gentoo
- Does not fit: recipes bound to Exherbo's own init scripts, their Ruby and LLVM slots, old versions Gentoo has dropped

## Packages from a git repository: `alm git URL`

Looks at the source, writes an ebuild into the overlay `local` and, with `-i`, builds and installs it.

    alm git https://github.com/jarun/nnn -i
    alm git https://github.com/zeux/pugixml -t v1.14      # a tag, a branch with -b, a directory in it with -d
    alm git --update -p                                   # which of them have newer commits
    alm git --update

- Knows CMake, Meson, Autotools, `configure`, Cargo, Go, Python (`pyproject.toml`, `setup.py`) and plain Makefiles
- Dependencies come from the pkg-config modules the source asks for, looked up among installed packages. What it cannot
  know is marked `# REVIEW`: libraries found in another way, a licence it does not recognise
- `--update` works for every installed package that was built from git, ebuilds of other repositories included
- **A build runs code of that repository as it is today.** Nobody has reviewed it, and there is no checksum

## The base and the ports

In Gentoo the system itself and a game are packages of the same kind. With a file `/etc/alembique/base.conf` they are kept apart:

    repos gentoo alembique     # where the base may come from; without this line, the main repository
    sys-fs/btrfs-progs          # belongs to it besides the profile's @system

The base is what the profile and this file name, with everything those need to run. The rest are ports.

- Ports use the base and never change it. `alm firefox` or `alm -uDN @world` leave its packages at their versions and flags. If a
  port cannot do with them, it is refused, and the message says which packages of the base would have to change
- The base is changed on purpose: `alm --base -uDN @base`, or `--base` with any other request. `alm -C` does not remove its
  packages without that either, and `--depclean` keeps them
- Nothing from another repository becomes part of it: no exheres, no recipes from the AUR or from git, not even with `--base`.
  A newer version there does not count
- Files of the base are not overwritten by ports (`protect-owned`, on by default)
- It is not a wall. Both share `/usr` and `/etc`, and install scripts of ports run as root. A snapshot before each change
  (btrfs, ZFS) and `alm system rollback` are the way back
- Without the file nothing is different from Portage

Tried with 32 common programs planned as ports on a base of stable packages, with testing versions accepted: the base was in
the way of one, `x11-base/xorg-server`, which wants a newer `sys-auth/pambase`.

## A system of its own: Aludel

[Aludel](https://github.com/aludel-linux/aludel) is an experimental Linux with `alm` as its only package manager, described by
one file. It has repositories of its own, and so has everything else around `alm`:

| Repository | What it is | Where it lies in this directory |
|---|---|---|
| [alembique](https://github.com/aludel-linux/alembique) | the package manager, the menu of the installer, the tests, the manual | here |
| [aludel](https://github.com/aludel-linux/aludel) | the distribution: its description, the desktops, the installer, the disc | `distro` |
| [overlay](https://github.com/aludel-linux/overlay) | our recipes | `distro/overlay` |
| [musl-patches](https://github.com/aludel-linux/musl-patches) | mimalloc inside of musl, NVIDIA's unmodified driver on musl | `patches/musl` |
| [dybbuk](https://github.com/aludel-linux/dybbuk) | the boot menu | beside this one, `../dybbuk` |

`alm` alone needs none of the others. Tests in `container/` that install it as a package need `distro/overlay`.

## Licence

ALEMBIQUE is free software under the **GNU General Public License, version 2 only** (`LICENSE`, `GPL-2.0-only`), like Portage
and Gentoo's recipes. What it builds keeps the licence of its authors.

### The recipes

- Gentoo's ebuilds and Exherbo's exheres are GPL-2. 1355 of the 1371 recipes and exlibs in `arbor` say so in their first
  lines, 16 say nothing. Copied or changed, they stay GPL-2. Gentoo's name must not suggest that it is behind a system like
  this one
- AUR: every recipe belongs to whoever wrote it, and older ones often name no licence. The guidelines now ask for a licence
  file, 0BSD if possible. So `alm aur` fetches and translates on the user's computer, and Aludel ships none of them. Its API
  allows 4000 requests per day and address. The terms of use of the AUR were not read (the site refuses programs)

## What Portage does not have

- **`alm why ATOM`**: where a package came from, what needs it (and for what), when it was built, and which file or
  profile decided about each of its flags; also which flags would be different today
- **`alm try ATOM [-- COMMAND]`**: installs into a layer above the system and opens a shell in it. Afterwards everything
  is gone, or installed the usual way from what was built. `aur:NAME` works, too. Home directories are the real ones
  unless `--home` is given. The kernel is the same one, so this keeps mistakes apart, not attackers
- **Changed recipes**: with `--ask` it says when recipes are different from the ones built here last, and `d` shows the
  lines; `--recipes` shows them at once. New addresses, changed scripts that run as root, and new calls of `curl`, `eval`
  and the like come first
- **Libraries that lost something**: before a package is merged, the functions its libraries offer are compared with what
  installed programs use. If one would break that is not replaced in the same run, the package is not installed but kept
  as a binary, and the message says what to rebuild. `--abi=warn` only says so (`ALM_ABI`). It is about names of
  functions: a changed meaning, or another layout of a structure, cannot be seen this way
- **Snapshots** on btrfs and ZFS before packages are installed or removed; `alm snapshots` lists them, `diff` compares the
  packages, `back` makes an old one the system. They are kept in the subvolume mounted at `/.snapshots`
  when there is one (Aludel has `@snapshots`), else at the top of the file system. The present state is kept as a snapshot, too (btrfs). `alm snapshots
  boot-menu on` puts them into the menu of GRUB, systemd-boot or Limine, each with its own kernel; `alm snapshots back N`
  makes the one that was started the system for good. With Limine it was only tested on files, not on a real start. The ten newest stay (`ALM_SNAPSHOTS_KEEP`), those made by
  hand all stay; `ALM_SNAPSHOTS=no` turns it off, `must` refuses to work without. A separate `/boot` is not in them
- **Settings from before the last update**: when an update replaces a version, what programs keep in `/home` and `/root` is
  copied as well (as far as these are file systems of their own beside the system's), without documents, caches, games,
  containers and tool chains, and without programs that keep more than 20,000 files. The next update replaces the copy; on
  btrfs it takes up space only for what changes. `alm snapshots back` leaves the present settings as they are.
  `alm snapshots restore N /home/me/.config/app` fetches what a newer program has spoiled; the present one stays as
  `app.before-N`. That works for `/var/lib/postgresql` or a file in `/etc`, too, but not for files of packages. ZFS can only keep
  the whole dataset. `ALM_SNAPSHOTS_DATA` in `make.conf` names other places, `no` turns it off
- **Time and room**: how long a plan will take, how much a build needs and how much larger the system gets, from
  earlier builds (also those by `emerge`, from its log)
- **The compiler first**: GCC, the C library and the kernel headers (and clang, when it is the compiler) are never replaced while
  something else is being compiled. With `-j` they are built first, and beside them only what will be finished sooner
- **`--pause battery,busy=40`** (`ALM_PAUSE`): builds stop while the computer runs on its battery, or while other programs
  use more than 40 % of the processor
- **Building in memory** (`ALM_TMPFS`: `yes`, `no`, `8G`): each package that is small enough gets a tmpfs of its own on its build
  directory, by what earlier builds took or a guess from the downloads. Without room, or when it runs full, it is built
  on the disk; a failed build is moved there. A tmpfs of your own on `/var/tmp/portage` is left alone
- **Finished builds shared between computers**: `ALM_CACHE` lists directories or addresses to look in, `ALM_CACHE_WRITE`
  where to put what was built. A build is found by a digest of the recipe, its eclasses, patches, sources, flags,
  compiler settings and everything it is built with, so a hit is the same build. From an address, or a directory others
  can write to, only what is signed by a trusted key is taken (the keys in `ALM_CACHE_GPG_HOME`; `ALM_CACHE_KEY` names the one to sign with). There is no server:
  any web server or shared directory will do. Exheres and live ebuilds are never shared
- **Bars** in a terminal: `--bars candy|blocks|plain|no` (`ALM_BARS`). They bring the quiet build along;
  `--quiet-build=n` shows the output of the compiler as before
- **`assay`** (ASSAY, A Size Survey of All Your packages) is a program of its own to look through the packages by size, date, build time or need, with the
  updates and all that could be installed. It changes nothing itself; `x`, `i`, `u` and `t` call `alm`, which asks

## Kernels and the boot menu: `alm kernel`

`alm kernel` lists the kernels: which one runs, which one starts by default, how much belongs to each, from which package it
came, and what old ones left behind. `husk` (HUSK, Handles, Updates and Settles Kernels) is a program of its own that shows
the same, and all of the following, on a screen; it calls `alm kernel`
for every change.

| | |
| --- | --- |
| `alm kernel available`, `install NAME`, `update` | every package of the repositories that is a kernel. From sources (`gentoo-sources`, `zen-sources`, ...) it is configured like the kernel in use, built and installed; `--config FILE\|running\|default`, `--testing` |
| `alm kernel install cachyos[-VERSION]` | the sources of CachyOS, from their releases on GitHub (`7.4`, `7.4.0-3`; without a version the newest finished one). alm writes an ebuild `sys-kernel/cachyos-sources` into the overlay `local`, so they are a package like the others; `update` finds newer ones |
| `alm kernel rename KERNEL NAME` | `7.4.0-gentoo` becomes `7.4.0-NAME`. The name is inside of the image and the modules, so it is built again, then the old one is removed; one that is running stays until you remove it |
| `alm kernel build [KERNEL]` | again, after a change of settings or patches; `--menu` opens the kernel's own menu, `--clean`, `--no-install` |
| `alm kernel remove KERNEL...`, `clean [--keep N]` | image, initramfs, modules, sources, package and menu entry, all listed before it asks. Not the running one, and never the last one that could start (`--force`) |
| `alm kernel options NAME=VALUE...` | `hz`, `preempt`, `tick`, `optimize`, `cpu`, `compiler`, `lto`, `modules=used`, `builtin`, `sched`, `scx`, `tcp`, `qdisc`, `io`, `governor`, `idle`, `debug`, `name`, `only_name`, `track` and others, or `CONFIG_X=y`. They are written to `/etc/kernel/config.d/90-alm.config`, which Gentoo's own kernel packages read, too. After `make olddefconfig` it says what did not come out as asked |
| `alm kernel preset [NAME]` | settings that go together: `desktop`, `server`, `small`. Your other settings stay |
| `alm kernel patches known` | patches that alm can fetch by itself, and for which kernels |
| `alm kernel patches add FILE\|URL\|NAME`, `on`, `off`, `remove`, `check` | your own patches, in `/etc/portage/patches` where Portage looks for them. They are tried on the sources, one after the other, before anything is built; one that is taken out leaves the sources clean |
| `alm kernel boot`, `boot default\|next\|timeout\|args\|update` | GRUB and systemd-boot. A new `grub.cfg` takes the place of the old one only when it can start something; what is changed is kept in `/var/lib/alembique/boot` |
| `alm kernel boot check` | entries for files that do not exist, kernels without modules or initramfs, modules of other packages (`nvidia`) that were not built for a newer kernel, too little room in `/boot` |
| `alm kernel boot hooks KERNEL` | runs your scripts in `/etc/kernel/postinst.d` for a kernel that is there already, for example one that feeds the menu of another system |
| `alm kernel scheduler [NAME [MODE]\|off]` | exchanges the scheduler while the system runs (sched-ext, through `scxctl` of `sys-kernel/scx-loader`); modes `auto`, `gaming`, `lowlatency`, `powersave`, `server`. It stays for the next start, too, unless `--once` is there. It says so when the scheduler did not start |
| `alm kernel diff A B`, `initramfs` | compared configurations; the initramfs again |

A build goes: sources with the right patches, configuration, `make`, snapshot, modules, modules of other packages (dkms and
`linux-mod-r1`), `installkernel` with its scripts and yours, an initramfs if none of them made one, the menu, and a check.
Nothing in `/boot` is touched before the build is finished, when `/boot` is in `fstab` and not mounted, or when the finished
image has another name than expected. With `name=...` a kernel stands beside the others that are made from the same sources; `only_name=yes` leaves out what the sources add (`7.4.0-mine`, not `7.4.0-gentoo-mine`). Kernels that are built elsewhere (`-bin`) take neither settings nor patches.

**Settings that need a patch** bring it: `tcp=bbr3`, `sched=bore`, `idle=nap`, `governor=reflex`, `poc=yes`. alm knows one exact
state of each patch, with a checksum, shows the address and asks before it downloads, and leaves the patch out when it does not
fit the sources. It goes away with the setting. The patches are the work of others and come from where they publish them
(github.com/CachyOS/linux and kernel-patches, github.com/firelzrd/bore-scheduler, GPL); nothing of them is in here. BBRv3 and BORE
are there for 6.18, 7.3 and 7.4, the others for 6.18. For `sched=bmq` and `sched=pds` Gentoo has patches of its own, with
`USE=experimental`. Others can be listed in `/etc/alembique/kernel-patches`, a line for each: name, series (`7.4`), SHA256 or `-`,
address.

**`track=yes`** looks for newer patches in these places at each build, and for series that alm does not know yet. Off unless you
turn it on: **nobody has checked what comes then**, and whoever gets into the account of an author gets into your kernel. alm shows
the address and the commit before it asks. A newer patch that does not fit is left out, and the one that was there stays. It needs git.

**CachyOS** comes without a check of the first download, too: its signature is not verified, only the checksum is remembered. BBRv3
is in these sources already, BORE is not and comes as their own variant. Exherbo has no kernel sources, only headers.

**`builtin=most`** makes modules part of the image when they are the same on every computer: file systems, disks, encryption,
the network's own parts, input, and all that this computer uses. What stays a module: drivers that load firmware from the disk,
graphics, what makes devices by merely being there, and all that `modprobe.d` names, since that does not count for built-in
drivers. `builtin=used` takes only what is used here. Finished kernels (`gentoo-kernel`) do not know this setting.

Tried for real on 2026-12-25: `gentoo-sources-7.4.0` from a distribution's configuration with `alm kernel preset desktop`. alm fetched
BBRv3, built 947 former modules into the image (32 MB) and left 41 as modules; it started in a virtual machine on ext4 and on btrfs in
about a second with one module loaded. Traffic went through BBRv3, and `bpfland` and `lavd` took turns while the system ran
(with a stand-in for `scxctl`, since the machine had no D-Bus). BBRv3 for 7.3 was only laid
on the sources (7.3.10), not built. `reflex`, `nap` and `poc` were laid on 6.18.71 and never built.

The same day, with a small configuration and `preset desktop`: `gentoo-sources-7.4.0` and `6.18.71` with BORE and BBRv3 together, and
`cachyos-sources-7.4.0-r3` with BORE, renamed to `7.4.0-madvise` (36 seconds). `track=yes` was on for the last two. 6.18 and CachyOS
passed every check in a virtual machine: BORE at work, BBRv3 in use, huge pages as chosen (`never`, `madvise`), `bpfland` and `lavd` in turn.

Tried for real on 2026-12-23: `gentoo-sources-6.18.69` built twice, the second time with a patch, `hz`, `scx`, `ntsync` and
others, then started in a virtual machine with GRUB on ext4 and on btrfs (six starts each: default, once, arguments, removal).
The patch and the settings were in the kernel that ran.

Not tested: systemd-boot on a real start (its files are), unified images, secure boot, LVM and encrypted disks.


## What is missing

- `--changed-deps` without `--update` or `--deep` rebuilds more than `emerge` does

- A Python interface. `gentoolkit` and other tools import Portage's modules; no C++ program can stand in for
  those, so they need Portage
- `etc-update`, and the RCS archive of `dispatch-conf`
- `--root` with `ESYSROOT` other than `/`, so no cross-compiling; `EPREFIX`
- `emerge-delta-webrsync`, sync types other than git, rsync and webrsync
- Unsigned binary packages are accepted, unless `verify-signature = true` is set for their binhost or
  `binpkg-request-signature` is in `FEATURES`; signed ones are always verified. As in Portage, `getuto`
  prepares the keys before the first package is installed
- `-k` and `-g` only use a binary whose version still has an ebuild; `-K` and `-G` use any
- `--binpkg-respect-use` and `--binpkg-changed-deps`; a binary with other flags than the wanted ones is never taken with `-k` or `-g`

- Mail with STARTTLS checks the certificate of the server; Portage does not
- `--backtrack N` limits how many versions are given up on; without it there is no limit

Not tested: `gentoo-kernel` built with clang and lld, mail with STARTTLS, EAPI 9, anything but amd64.

## Tests

`container/make-root.sh` makes a container root from a mounted Gentoo; `container/run.sh` starts it without
network, and whatever it writes is thrown away. The project itself is there as `/src`, read-only.
With `ALM_NET=1` it has a network. `container/binhost.sh` installs from Gentoo's own binhost there. `container/when-idle.sh WORKDIR PACKAGE...` builds large packages one by one
while the rest of the computer leaves the processor alone, and pauses when others need it.

| what | how |
| --- | --- |
| versions, atoms, plans on tiny systems | `build/unit` |
| plans against `emerge` | `tests/compare.py`, `tests/agree.py` (answers of `emerge` kept in `RESOLVER_P_CACHE`) |
| big made-up systems, checked independently | `tests/synth.py`, `tests/validate.py` |
| 81 steps done by both programs, state compared after each | `container/scenarios.sh`, `tests/compare-story.py` |
| 51 real packages built by both | `container/ref-build.sh`, `container/my-build.sh`, `tests/compare-installed.py` |
| jobs, interruptions, resuming, both package formats, syncing | `container/more.sh [PART...]` |
| `--root`, `--autounmask*`, elog, webrsync, done by both programs, output compared | `container/{root,options,elog,snapshot}.sh` |
| `dispatch-conf` with the same keys, `make.conf` with random values | `tests/dispatch.py`, `tests/makeconf.py` |
| metadata of the whole tree | `alm --check-metadata` |
| `alm system`: reading and writing the description | `build/unit_declare` |
| `alm system`: apply, go back, failures, the short description, what is left to a human | `container/system.sh PROGRAM story\|errors\|short\|open` |
| packages installed by hand and the description | `container/wanted.sh PROGRAM` |
| `alm aur`: versions, function bodies | `build/unit_aur` |
| base and ports: what belongs to the base, what a port may not do | `build/unit_base`, `container/base.sh` |
| what Portage does not have: differences, estimates, bars, mounts, boot entries, symbols | `build/unit_extras` |
| the same in the container, on packages made for it | `container/extras.sh [PART...]` |
| `alm kernel`: versions, settings, patches, GRUB's and systemd-boot's files | `build/unit_kernels` |
| `alm kernel` in the container, on sources that build in a second | `container/kernels.sh [PART...]` |
| the distribution in a virtual machine: commands typed at its console | `tests/boot-drive.py DIR FILE` |
| speed against `emerge` | `tests/bench.py` |
| exheres, `alm git`: names, versions, what a source needs | `build/unit_foreign` |
| a system from nothing | `distro/bootstrap.sh`, `distro/finish.sh` |

## Speed

`tests/bench.py`, 2026-12-23: Portage 3.0.83 and `alm` in turns, in the container on a copy of the Gentoo desktop with 1197
packages, Ryzen 7 7840HS, 8 processors, files in the page cache, other work going on beside it. The best of 2 to 5 runs:

| | `emerge` | `alm` | |
| --- | --- | --- | --- |
| `-puDN @world` | 40.8 s, 134 MiB | 0.21 s, 49 MiB | 190 x |
| `-pe @world` | 13.1 s | 0.21 s | 62 x |
| `-p --depclean` | 3.3 s | 0.15 s | 22 x |
| `-p` one package | 1.28 s | 0.11 s | 12 x |
| `-s tmux` | 0.55 s | 0.05 s | 12 x |
| removing 5000 files | 1.5 s | 0.15 s | 10 x |
| installing them from a binary package | 5.7 s | 0.79 s | 7 x |
| the same from an ebuild | 6.3 s | 1.2 s | 5 x |
| one tiny package from an ebuild | 3.8 s | 0.82 s | 4.6 x |
| 12 tiny ones, one at a time / `--jobs 8` | 27.5 s / 14.3 s | 7.2 s / 3.7 s | 3.8 x |
| `app-containers/catatonit` | 9.8 s | 6.1 s | 1.6 x |
| `sys-apps/attr` | 13.0 s | 9.2 s | 1.4 x |
| `sys-apps/sed` (two runs far apart, 47 and 58 s, 42 and 58 s) | 47.4 s | 41.6 s | 1.1 x |

What the compiler and `configure` need is the same for both, so the larger a package, the smaller the difference. Outside
the container `emerge -puDN @world` took 26 s. The plans were the same, except for `-e`: `alm` has 12 packages more there,
since it uses installed packages that are masked by now (`nodejs`, `clinfo`), and `emerge` leaves out what needs them.

## Results of 2026-12-22

Gentoo desktop, 1197 packages installed, compared with Portage 3.0.83:

- `-puDN @world`: the same 175 packages. `emerge` takes 26 s, this 0.2 s (files in the page cache).
- 1411 other requests: 998 accepted by both with the same plan, 409 refused by both, 4 only accepted by
  `emerge` (`ghostwriter`, `socnetv`, `kbibtex`, `zeal`: this does not find a way through a partial Qt upgrade).
  Plans of refused requests differ; they are leftovers of the search.
- Metadata of 37,996 ebuilds: 6 differ. Another 349 were left out because their overlay ships a stale cache.
- 51 packages built and installed: same files, modes, owners and records. 64 of 1704 files differ in content:
  60 `.pyc` files (they contain the time of the build; looked into for one of the two packages, where two builds by
  `emerge` differ in the same bytes), `/etc/hosts`, which the container makes, and 3 ELF files that also differ
  between two builds by this program.
- Over the network: sources from a mirror; `tmux`, `nano` and `git` from the Gentoo binhost, signatures verified,
  changed and unsigned packages refused; `--sync` with git, webrsync and rsync, the last one with the signed
  Manifest of the tree verified.

## Results of 2026-12-23

- `--newrepo -uD @world`: the same 175 packages; `--changed-deps`: the same 445.
- `--autounmask`: 14 plans and 15 runs that write or carry out the changes: the same packages, files and lines.
- `--root`: 15 steps, the same files, records and environment. Two packages that do not depend on each other are
  merged in another order.
- `portageq`: 49 of 53 answers the same; the others differ in the order of words, in Python notation or in the exit code.
- `dispatch-conf`: the same files after the same keys. News: the same items unread.
- elog: the same mails, files, syslog lines and commands. Not in ours: the lines Portage adds itself (`Package:`,
  `Final size of ...`), which only show with the class `info`; `mail_summary` keeps all messages of a package, Portage
  only those of its last step.
- webrsync: the real snapshot, 161,506 entries; the same names, kinds, modes, sizes and times. Owners are now set by the
  same rule, but that was only run with a small made-up repository.
- `make.conf`: 9000 random values read the same.
- Large packages: `binutils`, `python`, `boost`, `ffmpeg`, `qtbase`, `mesa`, `llvm`, `gcc` and `firefox` built and installed with the same set of
  files, modes, owners, links and dependencies as the installed ones. 2366 files differ in content; that was not looked
  into (compiled files, `.pyc`, manual pages with a date; the installed ones were built at another time, `boost`, `llvm`
  and `gcc` from an older ebuild).
- `gentoo-kernel` did not build: `make.conf` there has `LD=ld.lld` but no `OBJCOPY`, and `ld.lld` refuses the x32 files made
  by the `objcopy` of binutils. The real `emerge` fails there with the same message. In Aludel, with GCC, 7.3.11 built in
  75 minutes on 7 threads beside other builds, and started in a virtual machine from its binary package (2026-12-25)
- Found with `gcc`: object files (`crt1.o`) were missing from `NEEDED` and `NEEDED.ELF.2`. Repaired 2026-12-23, and part of
  the story in `container/scenarios.sh`. Until that day the library steps there compiled nothing, with either program, and
  counted as the same; `tests/compare-story.py` now reports steps that fail without being meant to.
- Found with 175 updates of a real system, built three at a time: `kate` failed, because `kio` was replaced while it was
  linked. The order only knew dependencies between the packages of the plan, and `kate` uses `kio` through `kate-lib`, which
  stayed as it was. Repaired 2026-12-23: what an installed package needs to run counts for those who use it, for the order
  and for `--jobs`. `tests/validate.py` checks that on its own.
- The same updates with their binary packages, `-p -uDN --with-bdeps=y --usepkg @world`: the same 175 as `emerge`, the same 160 of them
  from binaries. Two repairs were needed: `SLOT=0/0` is the same as `0`, and `--with-bdeps=y` counts for binaries, too.
- All 175 built by `alm`, then installed by the real `emerge` from the packages alone on a fresh copy of that system (2026-12-25):
  no error, and compared with what `alm` had installed 162551 files the same, none different.
- A binary package that wants an older library (`openssl` 3) made `alm` give up the newest version of another package that only
  wanted any `openssl`. Repaired 2026-12-25: the binary goes instead (`Resolver::drop_rival`).
- Not a fault of `alm`: GCC 16.2.1 (20260926) at `-O2` takes more than 8 GB for one file of LLVM 23.1.8, `RISCVInstructionSelector.cpp`;
  with `-fno-ipa-sra` it takes 2.3 GB. The package for the test was built with that option for this one file
- `alm system`, in the container: a changed flag and a removed package, back again (all 1197 packages with the same versions
  and flags, own settings and world file unchanged) and forth again, the way back from binary packages. A failed build, a
  mistake in the description and the answer "no" leave everything as it was.
- `alm aur`: 48 recipes of the AUR converted, all readable for `emerge`. 17 built with Portage's own `ebuild`: 11 work;
  2 lacked build tools in that test, the others download while building or do not build with today's libraries.
- Found on the way and fixed: `-N`, `--newrepo` and `--changed-use` with `@world` but without `--update` rebuilt 178
  packages where `emerge` rebuilds none; a blocker below a USE condition that is off counted for installed packages, so
  `-uDN @world` ended with 1; `--quickpkg` failed on packages with files in `/bin`.

- Exherbo, repository `arbor`: 1076 of 1081 recipes readable (the other five have no usable version for this). A plan was
  found for 770 on the desktop above, with `~amd64` accepted; most others are old versions, or masked there. Of 48
  recipes picked at random 37 were built: for five the source is gone from its address, two are masked by Gentoo, `alsa-oss`
  does not compile with clang, `minitest` needs Exherbo's Ruby, `libquadmath` (all of GCC) and `clamav` ran out of time
- An Exherbo package is seen, counted by `--depclean` and removed by Portage; its binary package installs with both programs
- `alm git`: `nnn` (make), `kilo` (make, no install rule), `hexyl` (Cargo, crates downloaded first), `pugixml` (CMake),
  `fzf` (Go), `colorama` (Python) built and used; a small program through a whole update after a new commit
- The system of `distro/` after its first stage: 191 packages, nearly all signed binaries, no program without its libraries, no Portage, nothing left
  to update or clean. From nothing in 2 to 6 minutes, depending on what else the computer does and what is downloaded already. It
  rebuilt `alm` with `alm`, installed one package each from Gentoo (binary and source), Exherbo, the AUR and git, updated,
  removed some again, and `alm system init` described it. Installed systems
  made this way start in a virtual machine, with GRUB and with DYBBUK; none has run on a real computer yet
- Found on the way and fixed: with `--jobs` a running build kept the lock of the package database, so everything else
  waited for it; two downloads of the same binary package got in each other's way; `FEATURES=getbinpkg` did nothing;
  `-k` and `-g` pulled in build dependencies of installed packages, which `emerge` does not; a binary package refused
  for its missing signature stayed in `PKGDIR` and could have passed for one of our own the next time; GCC was replaced while LLVM
  was being compiled beside it, whose finished half was then compiled again

Building does not get faster: that time belongs to the compilers.
