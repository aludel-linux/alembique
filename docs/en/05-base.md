# The base and the ports

In Gentoo a compiler and a game are packages of the same kind, so updating a game can pull in a new system library. Aludel keeps the two worlds apart:

- **the base** is the system: the profile, what you add in `[base]`, and everything those need,
- **the ports** are all the rest.

## The rules

- Ports use the base but do not change it. If a port needs another version of something in the base, it is refused, and the message says what would have to change.
- The base is changed on purpose, with `--base`.
- Packages from other repositories than the ones you named never enter the base, not even with `--base`. Nothing from the AUR, from Exherbo or straight from git gets in.
- `alm -C` and `alm -c` do not remove packages of the base without `--base`.
- A port cannot overwrite a file that belongs to the base.

```
$ alm -p app-editors/nano
alm: app-editors/nano-9.4 belongs to the base; to change it:
     alm --base app-editors/nano
```

## Two updates

```
# alm -auDN @world             # programs
# alm --base -auDN @base       # the system
```

During the first, `alm` tells you if something is waiting in the base:

```
The base has 2 packages to update or build again; ports leave them alone.
To see them: alm --base -puDN @base
```

A sensible rhythm: programs whenever you like, the base every week or two, when you have time for a restart if one is needed.

`alm system apply` describes the whole system, so it may change the base without a further option.

## Switching it on in Gentoo

A section `[base]` in the description is enough, or the file `/etc/alembique/base.conf`:

```
repos gentoo
sys-fs/btrfs-progs
```

Without this file `alm` behaves like Portage.

::: note
This keeps things tidy; it is not a wall. Base and ports share `/usr` and `/etc`, and install scripts of ports run as root. It does not protect you from a malicious package.
:::

# Snapshots

A snapshot is a copy of the system's files at one moment. On btrfs and ZFS it takes no time and only as much space as changes later.

## They make themselves

One is taken before every installation and every removal:

```
# alm snapshots
    1  2026-12-25 08:33  kept       as installed
    2  2026-12-25 08:37  kept       before going back to 1
    3  2026-12-25 08:42  automatic  before installing 410 packages: ...
    4  2026-12-25 09:17  automatic  before removing sys-auth/pam_xdg-0.8.5
```

The ten newest `automatic` ones stay. Those marked `kept`, for example the ones you make by hand, stay until you delete them.

## Commands

| Command | Effect |
|:-----------------------------------|:-----------------------------------------|
| `alm snapshots` | list them |
| `alm snapshots create "before playing"` | one more, for good |
| `alm snapshots diff 3` | which packages are different now |
| `alm snapshots back 3` | make snapshot 3 the system |
| `alm snapshots restore 3 PATH` | bring back one file or directory |
| `alm snapshots delete 3 4` | delete |
| `alm snapshots boot-menu on` | add snapshots to the menu of GRUB, systemd-boot or Limine |

`back` without a number returns to the moment before the last change. The present system is kept as a snapshot, too (on btrfs), so you can return from there. The change takes effect at the next start.

## A snapshot is not a backup

::: note
Snapshots are on the same disk as the system. If the disk fails, they are gone with it. Make backups on another disk.
:::

A snapshot of the system does not include separate subvolumes, so not `/home`, nor a separate `/boot` partition.

## Settings of programs from before an update

Sometimes a new version of a program converts its settings and the old version can no longer read them. So before an update `alm` also puts aside the settings of programs in `/home` and `/root`, without documents, games or caches. It keeps one such copy, and the next update replaces it.

```
# alm snapshots restore 4 /home/anna/.config/kate
```

The present version stays beside it as `kate.before-4`.

## Settings in make.conf

| Variable | Meaning |
|:-----------------------------|:------------------------------------------------|
| `ALM_SNAPSHOTS="no"` | no snapshots |
| `ALM_SNAPSHOTS="must"` | refuse to work when no snapshot can be made |
| `ALM_SNAPSHOTS_KEEP="20"` | how many automatic ones stay |
| `ALM_SNAPSHOTS_DATA="/home /root /var/lib"` | where to look for settings of programs; `no` turns it off |

In the description they go into `[system]`. For a single command, `--no-snapshot` leaves the snapshot out.

# Two ways back

| | `alm system rollback` | `alm snapshots back` |
|:-------------------------|:---------------------------|:---------------------------|
| goes back to | a described state | a literal copy of the files |
| works on | any file system | btrfs and ZFS |
| packages | replaces what differs | all at once |
| `/etc` | what is described, the rest after asking | all of it |
| passwords and keys in `/etc` | only names them | goes back |
| `/var/lib`, such as databases | stays | goes back if it is part of the system |
| `/home` | stays | stays |
| the system does not start | no help | choose it in the boot menu |
| restart | not needed | needed |

**Which one when:**

- you changed the description and thought better of it: `alm system rollback`,
- an update broke something but the system runs: `alm snapshots back`,
- the system does not start: choose a snapshot in the boot menu, then make it permanent with `alm snapshots back NUMBER`.

::: note
Before you go back to a snapshot on a computer with a database or mail in `/var/lib`, copy that data. It goes back together with the system.
:::

# Boot menus

## DYBBUK

The default on Aludel. It finds systems on btrfs, their snapshots and kernels by itself, so there is no menu file to keep up to date. It works only with btrfs.

```
# dybbuk list
@
    Aludel Linux  aludel
    kernel 7.3.11-gentoo-dist-bin
        initramfs-7.3.11-gentoo-dist-bin.img
    @snapshots/.alm-snapshots/4/root
        Aludel Linux  2026-12-25 08:17  4  before removing sys-auth/pam_xdg-0.8.5
```

| Command | Effect |
|:------------------------------|:-----------------------------------------------|
| `dybbuk list` | what the menu would show |
| `dybbuk default @aludel` | what starts by itself; without a kernel, always the newest |
| `dybbuk once @aludel` | what starts next time only |
| `dybbuk forget once` | take that back |
| `dybbuk wait 5` | how many seconds the menu waits |

`once` is good for experiments: if something goes wrong, the start after that is the usual one.

## Limine

Works with btrfs, ext4 and xfs. Limine does not read btrfs, so `limine-menu` copies the two newest kernels to the EFI partition. This happens by itself whenever a kernel is installed.

## GRUB and systemd-boot

`alm kernel boot` handles both. A new `grub.cfg` replaces the old one only when it has something to start. See *Kernels*.
