# Everyday work

## Reading the plan

```
[ebuild     U  ] sys-apps/aludel-release-5::alembique [2]
[binary  NS    ] sys-devel/binutils-2.46.1:2.46::gentoo [2.47]  USE="(cet) nls -doc"
[ebuild  N     ] app-misc/tmux-3.8a::gentoo  USE="-debug (-selinux) -sixel"
```

| Mark | Meaning |
|:-----------|:-------------------------------------------------------------|
| `ebuild` | will be built here |
| `binary` | arrives as a finished package |
| `N` | new package |
| `NS` | new slot; the version in the other slot stays |
| `U` | newer version |
| `UD` | older version |
| `R` | the same version again, for example because flags changed |
| `[2]` | the version installed now |
| `+flag`, `flag` | on |
| `-flag` | off |
| `(flag)` | decided by the profile, cannot be changed |

Some options show more:

- `-v` lists all flags and the disk space,
- `-t` draws a tree: what a package needs stands below it,
- `--why` says why a package is in the plan,
- `--timing` says how long planning took.

## Installing

```
# alm -a www-client/firefox app-editors/vim
```

| Option | Effect |
|:----------|:---------------------------------------------------------------|
| `-1` | do not record it in *world* or in the description |
| `-n` | skip it if it is already here |
| `-o` | only the dependencies, not the package |
| `-O` | without dependencies (at your own risk) |
| `-f` | only download the sources |
| `-k` | use fitting binary packages from this computer |
| `-g` | use binary packages from the network, too |
| `-K`, `-G` | binary packages only |
| `-b` | also make a binary package of everything that is built |
| `-j 4` | four packages at a time |
| `-l 12` | do not start another while the load is above 12 |

`-j` says how many **packages** are built at the same time. `MAKEOPTS` says how many compiler processes one package starts. The two multiply, so for large programs `-j 2 -l 14` is better than `-j 8`.

GCC, the C library and the kernel headers are special, and so is clang when you compile with it: every build uses them. `alm` never replaces them while something else is being compiled, because that build would then start over. With `-j` it builds them first, and beside them only what will be finished sooner, judging by earlier builds. A package that was never built on this computer waits.

::: note
Watch your memory. Chromium, LLVM or Qt WebEngine can take 2 GB for each compiler process. With 16 GB of memory, `MAKEOPTS="-j6"` is sensible.
:::

## Updating

```
# alm --sync
# alm -auDN @world
```

| Option | Meaning |
|:------|:-------------------------------------------------------------------|
| `-u` | newer versions of what was asked for |
| `-D` | dependencies as well, the whole tree |
| `-N` | rebuild when flags changed, including new ones in the recipe |
| `-U` | rebuild only when flags that are switched on changed |

Three things are worth doing after a large update:

```
# alm @preserved-rebuild
# alm dispatch-conf
# alm -a -c
```

The first rebuilds programs that still hold on to an old version of a library (`alm` reminds you). The second goes through new configuration files. The third clears away what nothing needs.

## Configuration files

If a new version of a package brings a different file for `/etc` and you had changed yours, yours stays. The new one is put beside it as `._cfg0000_NAME`. `alm dispatch-conf` shows the differences one by one and asks what to do.

You can also name a single place: `alm dispatch-conf /etc/ssh`.

## When a build stops

One package failed and the rest were waiting:

```
# alm --resume
# alm --resume --skipfirst
```

The first goes on from where it stopped, the second leaves out the package that failed. If you know beforehand that one failure should not stop the others, add `--keep-going`. At the end you get a list of what failed.

## Logs

| File | What is in it |
|:-------------------------------|:-------------------------------------------|
| `/var/log/emerge.log` | what was installed and when, shared with Portage |
| `/var/tmp/portage/CATEGORY/PACKAGE/temp/build.log` | the whole build; stays after a failure |
| `/var/log/portage` | messages of packages, if you switch their logging on |
| `/var/log/alm-kernel/` | kernel builds |

## Gentoo's news

Gentoo's developers announce larger changes in short notes. `alm` says how many you have not read:

```
$ alm news list
# alm news read
# alm news read 3
```

Do look at them before a large update. This is usually where it says what has to be done by hand.

## Why is this here

```
$ alm why dev-vcs/git
dev-vcs/git-2.98.0:0::gentoo
  Stupid content tracker: distributed VCS designed for speed and efficiency
  It came with something: @system > virtual/package-manager >
                          sys-apps/alembique > git
  Built 2026-12-25 03:01, takes 51 MiB
  Needed by:
    sys-apps/alembique-0.3                     to run: dev-vcs/git
  Flags:
    +curl                       the default of the ebuild
    +iconv                      the profile default/linux/amd64/23.0/../..
    -rust                       /etc/portage/package.use
```

Beside each flag stands who decided about it: the recipe, the profile, or a file of yours. This is the quickest answer to "why did that get installed at all".

# When the plan does not work out

`alm` does not start until the plan is valid. The message always ends the same way, and the reason stands below it:

```
Errors, the plan is not valid:
  unsatisfied: www-client/google-chrome  (needed by argument or set)
    www-client/google-chrome-159.0.8154.112: masked by license: google-chrome
```

## Licence

Accept it in the description, beside the package:

```
[packages]
www-client/google-chrome license:google-chrome
```

On a Gentoo without a description, a line in `/etc/portage/package.license` does the same.

## Keyword

The version is a testing one, or there is none for your processor. In the description add `~amd64`, or `**` for live recipes from git:

```
[packages]
app-misc/nnn **
```

## Flag

Something needs another package with a certain flag. `alm` chooses such flags itself and says for whom. It never turns round a flag that you set, though. It says which line is missing, and you decide.

## Mask

The reason for a mask is printed with it. The section `[unmask]` lifts it, but read the reason first. It is usually a good one.

## Automatic help

On a plain Gentoo, the options you know from Portage are useful:

```
# alm --autounmask=y -p NAME
# alm --autounmask-write NAME
# alm dispatch-conf
```

The first shows which changes to `/etc/portage` would make the plan possible. The second writes them as a proposal, and the third lets you accept it.

## Two packages exclude each other

Usually one of them is only a leftover. Check both with `alm why` and remove the one you do not need. If you need both, it generally helps to mask the version that caused the conflict until the rest has caught up:

```
[mask]
>=dev-libs/openssl-4
```

## A library that lost functions

Before it installs a new library, `alm` compares the functions it offers with those the installed programs use. If a program would break and is not being rebuilt in the same run, the library is not installed. It is kept as a finished binary package, and the message says what to rebuild.

`--abi=warn` only warns, `--abi=no` does not look at all. The check is about the **names** of functions. It does not notice when a function means something else or when a structure has a different layout.
