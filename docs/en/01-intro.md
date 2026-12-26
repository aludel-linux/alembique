# What this is

**ALEMBIQUE** (*All Linux Ecosystems, Merged By Interpreting Quirky, Unrelated Ebuilds*) is a package manager for Gentoo and systems like it. It does what `emerge`, `ebuild` and `portageq` do, but it is written in C++ and needs no Python. The command is `alembique`; for everyday use there is the short form `alm`.

**Aludel** is an experimental Linux distribution with `alm` as its only package manager. One file describes the whole system.

The two are separate. You can put `alm` on an ordinary Gentoo next to Portage, and you can use Aludel without reading the chapters about Gentoo.

## What alm can do

- It reads the same files as Portage: `/etc/portage`, `/var/db/pkg`, the *world* list, binary packages. Both can be used on one system in turn.
- It builds ebuilds from Gentoo and overlays, recipes from the AUR, Exherbo's recipes, and plain git repositories.
- It keeps a description of the whole system in `/etc/alembique/system.conf`, makes the system fit it, remembers each state, and can go back.
- It takes a snapshot on btrfs or ZFS before every change. You can boot from a snapshot.
- It builds and cleans up kernels and looks after the boot menu.
- It plans the update of a large system in a fraction of a second.

## What state it is in

::: note
This is experimental software. Aludel has run in containers and virtual machines, and since 26 December 2026 on one real laptop, as a full desktop with 1211 packages. Do not put it on a computer that holds anything you have no backup of, and do not remove Portage from a working Gentoo.
:::

The chapter *What is missing and what is untested* says what was checked and what was not. Read it before you install, not after.

## How to read this manual

If you just want to start, read *The first hour*. If you know Gentoo, go to *Describing the system*, because that is the part Portage does not have. If you are installing Aludel, begin with *Installing Aludel*. At the end there are ready-made recipes, a list of error messages with explanations, and a full command reference.

In the examples, a line that starts with `#` as its prompt is run by root, one with `$` by an ordinary user. Do not type the prompt itself:

```
# alm app-misc/jq
$ alm -p app-misc/jq
```

The output in the examples comes from real runs on 25 December 2026, shortened where it was long. Your version numbers will differ.

# The first hour

This chapter assumes a running system with `alm` on it. Ten commands are enough for most days.

| I want to | Command |
|:-----------------------------|:-------------------------------------------|
| find a program | `alm -s NAME` |
| see what would happen | `alm -p NAME` |
| install | `alm -a NAME` |
| try without installing | `alm try NAME` |
| remove | `alm -c NAME`, then `alm -c` |
| fetch fresh recipes | `alm --sync` |
| update everything | `alm -auDN @world` |
| learn why something is here | `alm why NAME` |
| undo the last change | `alm snapshots back` or `alm system rollback` |
| see my system as a file | `less /etc/alembique/system.conf` |

## Find

```
$ alm -s tmux

*  app-misc/tmux
      Latest version available: 3.8a
      Latest version installed: [ Not Installed ]
```

`-s` searches names, `-S` searches descriptions as well.

## Look at the plan

```
$ alm -p app-misc/jq
[binary  N     ] dev-libs/oniguruma-6.9.10:0/5::gentoo  USE="-static-libs ..."
[binary  N     ] app-misc/jq-1.8.2:0/1::gentoo  USE="oniguruma -static-libs -test"

Total: 2 packages (0 upgrades, 0 downgrades, 2 new, 0 in new slots,
       0 reinstalls, 2 binaries)
```

`-p` changes nothing and works without root. Here `jq` brings the library `oniguruma` along, and both arrive as finished packages (`binary`).

## Install

```
# alm -a app-misc/jq
...
>>> Completed (2 of 2) app-misc/jq-1.8.2::gentoo
>>> Recording app-misc/jq in "world" favorites file...
>>> /etc/alembique/system.conf: + app-misc/jq
```

`-a` shows the plan and asks before it starts. The last line matters: installing added the program to the description of the system at once, so the two do not drift apart.

## Remove

A package is on your system for one of two reasons: **you asked for it**, or **something you asked for needs it**. When you installed `jq`, the library `oniguruma` came along. Removing goes the same way, in two steps:

```
# alm -c app-misc/jq        # I no longer want this program
# alm -c                    # clear away what is left over
```

| Step | What happens |
|:--------------------|:-----------------------------------------------------|
| `alm -c app-misc/jq` | `jq` goes away, also from the *world* list and the description. `oniguruma` is still there, but nothing needs it now |
| `alm -c` | looks through the whole system and removes every package that you did not ask for and that nothing needs. `oniguruma` goes away |

They are separate because the second step is about the whole system, not about `jq`. It may also find leftovers from other programs you removed earlier. So you can remove several programs first and clear up once at the end. `alm -a -c` shows the list and asks.

`alm -c NAME` is safe: if something still needs the package, it stays, and you are told what needs it.

```
# alm -c dev-libs/oniguruma
 dev-libs/oniguruma-6.9.10 is still needed by: app-misc/jq-1.8.2
```

::: note
`alm -C NAME`, with a capital C, does **not** check that. It removes the package even if other programs stop working. You need it only in special cases, for example when two packages block each other and you are about to install a replacement.
:::

## Update

```
# alm --sync
# alm -auDN @world
```

The first command fetches new recipes, the second works out a plan and asks. On Aludel the base of the system has an update of its own:

```
# alm --base -auDN @base
```

The chapter *The base and the ports* explains why the base is separate.

## Undo

If the system is on btrfs, a snapshot is taken before every change:

```
# alm snapshots
    3  2026-12-25 08:42  automatic  before installing 410 packages: ...
    4  2026-12-25 09:17  automatic  before removing sys-auth/pam_xdg-0.8.5
# alm snapshots back
```

If the system does not start at all, pick the same snapshot in the boot menu. *Two ways back* describes both routes and how they differ.
