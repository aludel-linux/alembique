# Programs from outside Gentoo

A good order to look in: Gentoo, then an overlay, then Exherbo, then the AUR, and last straight from git. The further down, the fewer people have checked it.

## Overlays

```
[system]
repo guru
```

or by hand in `/etc/portage/repos.conf/guru.conf`. Then `alm --sync guru`. Two colons name the repository for a single package: `alm -a app-misc/something::guru`.

## The AUR

```
# alm aur visual-studio-code-bin
visual-studio-code-bin 1.151.1-2, 1715 votes, maintainer: dcelasun
/var/db/repos/local/app-editors/visual-studio-code-bin/...-1.151.1-r2.ebuild
Look at these lines:
    16: the recipe says commercial
    75: visual-studio-code-bin.install runs this as root, post_install()...
Nothing was installed. Read the ebuild, then:
  alm --ask app-editors/visual-studio-code-bin::local
```

`alm aur` translates Arch's recipe into an ebuild and **installs nothing**. It never runs the script from the AUR, it only reads it. Places a human has to look at are marked `# REVIEW` and listed.

What to do next:

1. Open the file it names and go through the marked lines.
2. Check the addresses it downloads from.
3. `alm -a app-editors/visual-studio-code-bin::local`.

| Option | Effect |
|:-------------|:------------------------------------------------------------|
| `-f` | even if a repository has the package already |
| `-c CATEGORY` | where to put it |
| `--repo NAME` | into another overlay than `local` |
| `-o DIR` | into a directory instead of an overlay |
| `--no-fetch` | download no sources, write no `Manifest` |

What works well: `-bin` packages, fonts, themes, scripts, and programs that use make, CMake, Meson or Python. Programs that download something while building, and large, heavily patched projects, need work by hand. If a build fails because it wants the network, add `network-sandbox` to `RESTRICT` in the ebuild.

`alm try aur:NAME` does the same in a layer that disappears afterwards.

::: note
The AUR holds recipes from strangers that nobody checks before they are published. The number of votes guarantees nothing. Read what you install.
:::

## Exherbo

A repository of Exherbo is added like any other; `alm` recognises its kind:

```
[system]
repo arbor https://gitlab.exherbo.org/exherbo/arbor.git
```

```
# alm -a NAME::arbor
```

- Recipes are translated on the fly. What gets installed is an ordinary Gentoo package, so others can depend on it.
- Arbor only **fills gaps**. If Gentoo has the same package, Gentoo wins, unless you write `::arbor`.
- Exherbo gives no checksums for sources. `alm` remembers the first download and refuses a file that changes later. The first download itself cannot be checked.
- Recipes tied to their own init scripts, and their Ruby and LLVM slots, do not fit.

## Straight from git

```
# alm git https://github.com/jarun/nnn
/var/db/repos/local/app-misc/nnn/nnn-9999.ebuild (make)
Nothing was installed yet. To do it:
  echo '=app-misc/nnn-9999 **' >> /etc/portage/package.accept_keywords
  alm --ask =app-misc/nnn-9999::local
```

| Option | Effect |
|:--------------|:-------------------------------------------------------|
| `-i` | build and install it right away |
| `-t v1.14` | a certain tag instead of the newest code |
| `-b BRANCH` | another branch |
| `-d DIR` | the source is in a subdirectory |
| `-n CAT/NAME` | what to call it |

It recognises CMake, Meson, Autotools, `configure`, Cargo, Go, Python and a plain Makefile. It works out dependencies from the pkg-config modules the source asks for. What it does not know is marked `# REVIEW`.

Live recipes (version 9999) are not part of an ordinary update. They have a command of their own:

```
# alm git --update -p      # which repositories have new commits
# alm git --update         # rebuild those
```

## A recipe of your own

The overlay `local` is in `/var/db/repos/local`. Write an ordinary ebuild there, then:

```
# cd /var/db/repos/local/app-misc/my-program
# alm ebuild my-program-1.0.ebuild digest
# alm -a app-misc/my-program
```

`digest` downloads the sources and records their checksums. Single steps of a build can be run on their own: `alm ebuild FILE unpack`, `compile`, `install`, `merge`.

To correct somebody else's package you usually need no recipe of your own. A patch in `/etc/portage/patches/CATEGORY/PACKAGE/` is applied at the next build.

# Things Portage does not have

## Try and forget

```
# alm try app-misc/figlet -- figlet alm
[binary  N     ] app-misc/figlet-2.2.5-r2::gentoo
...
>>> Forgotten; the system is as it was.
```

`alm try` installs into a layer above the system. After `--` comes the command to run; without one, a shell opens in which the program is there. When you leave, `alm` asks whether to forget it or to install it for good from what was already built.

| Option | Effect |
|:-----------|:------------------------------------------------------------|
| `--keep` | keep it without asking |
| `--forget` | forget it without asking |
| `--home` | also forget what the program wrote to the home directory |

This protects you from clutter, not from an attack. The kernel is the same one, and without `--home` the home directories are the real ones.

## What changed in the recipes

```
# alm --recipes -puDN @world
```

Shows how the new recipes differ from the ones you built from last time. New download addresses, changed scripts that run as root and new calls of `curl` or `eval` come first. With `--ask`, the key `d` shows the same.

## Building that stays out of the way

```
[system]
ALM_PAUSE="battery,busy=40"
```

Builds wait while a laptop runs on its battery, or while other programs use more than 40% of the processor. For a single command: `--pause battery`.

`PORTAGE_NICENESS="19"` lets other programs go first. `PORTAGE_SCHEDULING_POLICY="idle"` and `PORTAGE_IONICE_COMMAND="ionice -c 3 -p \${PID}"` work as in Portage, too.

## Building in memory

Small and medium packages are built in memory, big ones on the disk. This happens by itself: each package gets a *tmpfs* of its own on its directory in `/var/tmp/portage`, and the memory is free again as soon as it is done. It saves the disk a lot of writing. On a fast SSD do not expect it to be much quicker.

`alm` remembers how much room every build took. For a package that was never built here it guesses from the size of the downloads. A package goes to the disk when it needs too much, when other programs need the memory, or when nobody can tell its size. If a build runs out of room after all, it is built once more on the disk. If a build fails, its directory is moved to the disk, so you find the log and the work where you expect them.

```
[system]
ALM_TMPFS="8G"
```

All builds together then take at most 8 GiB. Without the line it is half of the memory, and a quarter of the memory always stays free at the start of a build. `ALM_TMPFS="no"` turns it off.

If you have a *tmpfs* on `/var/tmp/portage` in `/etc/fstab`, as many Gentoo systems do, `alm` uses that and does nothing of its own. Send the big packages to the disk as usual:

```
[env notmpfs]
PORTAGE_TMPDIR=/var/tmp/big

[settings]
www-client/firefox env:notmpfs
```

## Progress bars

`--bars candy`, `blocks`, `plain` or `no`. Permanently: `ALM_BARS="candy"`. The bars hide the compiler's output; `--quiet-build=n` brings it back.

## How long it will take

Before an installation you see time and space, estimated from earlier builds, including those made by `emerge`. If a package was never built here, the program says plainly that it does not know.

## Builds shared between computers

```
[system]
ALM_CACHE="/mnt/nas/alm https://packages.example.org"
ALM_CACHE_WRITE="/mnt/nas/alm"
```

A package is found by a digest of its recipe, patches, sources, flags, compiler settings and everything it was built with. So a hit means exactly the same build. From the network, and from directories others can write to, only packages signed by a key you trust are taken; those keys are in `ALM_CACHE_GPG_HOME`. The computer that writes signs with the key named in `ALM_CACHE_KEY`. No special server is needed, just a web server or a shared directory.

## ASSAY: looking through packages

`assay` is a full-screen terminal program with four views: installed, not needed, updates, all packages.

| Key | Effect |
|:------------|:------------------------------------------------|
| `Tab`, `1`–`4` | views |
| `/`, `Esc` | search, show everything again |
| `s`, `r` | sort by the next column, reverse |
| `Enter` | the side with the details |
| `Space` | mark |
| `x`, `i`, `t` | remove, install, try |
| `w` | why is it here |
| `u` | update everything |
| `S` | snapshots |
| `?`, `q` | keys, quit |

It changes nothing itself. It calls `alm`, which shows its plan and asks.
