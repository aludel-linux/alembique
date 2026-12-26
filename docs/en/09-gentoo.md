# alm on an existing Gentoo

`alm` uses the same files as Portage, so the two can live side by side and work in turn.

::: note
Keep Portage. Tools such as `equery` from `gentoolkit` use its Python modules and do not work without it. To replace Portage altogether, do not remove it from a running Gentoo: build an Aludel beside it, as the next chapter shows.
:::

## Build it

```
$ cmake -S . -B build -G Ninja
$ cmake --build build
$ ./build/alm -puDN @world
```

The last command changes nothing. Compare the plan with `emerge -puDN @world`.

If you only want to look, use `alm-look`. It is the same program but cannot change anything. It can also look at another system, for example a mounted copy:

```
$ alm-look --system /mnt/gentoo -puDN @world
```

## Commands you know

The options of `emerge` work the same in `alm`, apart from the few in *What is missing and what is untested*. Only the names of the helper programs differ:

| Portage | alm |
|:------------------------------|:-----------------------------------------|
| `emerge` | `alm` |
| `emerge --sync` | `alm --sync` |
| `emerge-webrsync` | `alm webrsync` |
| `ebuild FILE step` | `alm ebuild FILE step` |
| `portageq` | `alm portageq` |
| `dispatch-conf` | `alm dispatch-conf` |
| `eselect news` | `alm news` |
| `quickpkg` | `alm --quickpkg` |
| `env-update` | `alm --env-update` |
| `equery depends`, `equery uses` | `alm why` |
| `etc-update` | none; use `dispatch-conf` |

## Using both in turn

- Do not run `alm` and `emerge` at the same moment.
- The description does not see at once what `emerge` did. `alm system diff` shows the difference.
- `alm system` writes to files of its own, `zz-alm-system` in `/etc/portage/package.*`, and to a marked part at the end of `make.conf`. Your files stay and still count.
- To back out, delete those files and the marked part of `make.conf`. What remains is an ordinary Gentoo.

## Speed

Measured on 23 December 2026 on a copy of a desktop with 1197 packages, Ryzen 7 7840HS:

| Task | `emerge` | `alm` | faster |
|:----------------------------------------|---------:|--------:|---------:|
| plan an update, `-puDN @world` | 40.8 s | 0.21 s | 190× |
| plan from nothing, `-pe @world` | 13.1 s | 0.21 s | 62× |
| what is not needed | 3.3 s | 0.15 s | 22× |
| plan one package | 1.28 s | 0.11 s | 12× |
| install 5000 files from a binary package | 5.7 s | 0.79 s | 7× |
| a small package from an ebuild | 3.8 s | 0.82 s | 4.6× |
| all of `sys-apps/sed` | 47.4 s | 41.6 s | 1.1× |

The compiler does the same work in both. The larger the program, the smaller the difference: `alm` does not speed up compiling, only everything around it.

# Moving a Gentoo to Aludel

You can turn a Gentoo you use into an Aludel with the same programs, the same settings and the same home. The old system is not converted. A new one is built beside it from a description, tried out, and only then put in its place. Until that last step the Gentoo stays as it was and can be used.

This was done with a desktop of 1211 packages: Plasma, Steam, the NVIDIA driver, clang with `-O3` and LTO for nearly everything. It started on the real laptop at the first attempt. What follows is what that taught.

## Make a copy, and check it

Send the system and the home to another disk. With btrfs:

```
# mount -o subvolid=5 /dev/sdX2 /mnt/top
# btrfs subvolume snapshot -r /mnt/top/@gentoo /mnt/top/@gentoo-copy
# btrfs send /mnt/top/@gentoo-copy | btrfs receive /mnt/backup
```

The copy is whole when `btrfs subvolume show` prints a `Received UUID` for it that equals the `UUID` of the snapshot it came from. Btrfs writes that field last, so an interrupted copy does not have it. A subvolume inside another one is **not** sent along. `btrfs subvolume list -o /mnt/top/@gentoo` lists them.

## Write the description

`alm system init` on the old system writes down what it finds: profile, repositories, flags, wanted packages, services. Read it before you use it, because years of trying things out are in there too. It leaves out what it cannot judge. Look through these yourself:

| Where | What to look for |
|:--------------------------------|:-------------------------------------------------|
| `/etc/portage/patches` | patches; some no longer fit the newest version |
| `/etc/modprobe.d`, `/etc/udev/rules.d`, `/etc/local.d` | your own files, for `[files]` |
| `/etc/X11/xorg.conf.d`, `/etc/sddm.conf.d` | screen, mouse, login screen |
| `/etc/default/grub` | the kernel's arguments, for `[boot]` |
| `/usr/local`, `/opt` | programs no package knows about |
| overlays kept in a home directory | copy them to `/var/db/repos`, or the system cannot be built without that home |

Leave out what replaces something Aludel does in its own way: `sysvinit`, `gentoolkit` (it needs Portage) and kernels Gentoo no longer has.

## Build it beside the old one

Build in a container or a `chroot`, in a directory or a subvolume of its own. The old system keeps running. Count on most of a day for a desktop compiled from source, and on 25 GB for the result.

A few things to do first:

- **With clang as the compiler, build `perl` and `libtool` again before anything else.** Gentoo's binary packages of the two remember that they were built with GCC, and pass GCC's name on to others together with your flags for clang.
- **Give LLVM, clang and GCC an environment with GCC and without LTO**, as in *Build one package with another compiler*.
- **Start with `--keep-going`.** A few packages out of several hundred will fail. It is quicker to look at them together at the end.

In the main run of 610 packages, four did not build at the first attempt. Each was a fresh version that did not yet get on with another fresh version, which is what `~amd64` means in practice. Two needed a patch of a few lines, one a patch left out, one only waited for another.

## Try it in a virtual machine

Make a disk image with the new system and a **copy** of your home, and start it without a network, so that the copy does not log in anywhere or synchronise anything. Look at the login screen, the desktop and the programs you use every day. Then restart it: a system that starts once does not always start twice.

A machine cannot show you the graphics driver, Wi-Fi, sound, fans or suspend. Those wait for the real computer, so keep a second system that starts, or a disc, at hand.

## Put it in place

Keep the description's rule in mind: passwords and keys are not in it. Take these from the copy:

- the password lines from `/etc/shadow`, and `/etc/subuid` and `/etc/subgid` if you use containers,
- `/etc/NetworkManager/system-connections`: Wi-Fi networks and their passwords,
- `/var/lib/bluetooth`: paired devices,
- `/var/lib/flatpak`, `/usr/local`, `/opt`: programs no package knows about,
- `/etc/machine-id`, if programs are licensed to it.

Give the new system a subvolume with a new name, for example `@aludel`, rather than the old one's. Then nothing that still points at the old system can start half of the new one. After that:

1. Write `/etc/fstab` with the new subvolume as `/` and the old home as `/home`.
2. Change the boot menu. An entry made by hand for the old system still points at the old subvolume. DYBBUK finds the new one by itself.
3. Restart, and use the new system.
4. Delete the old subvolume last. Subvolumes inside it have to go first. Snapshots of the old system elsewhere, for example those of `snapper`, keep its space until they are deleted, too.

To let DYBBUK start before GRUB, give it an entry in the firmware and put it first. GRUB stays the second:

```
# efibootmgr -C -d /dev/sdX -p 1 -L DYBBUK -l '\EFI\dybbuk\dybbuk.efi'
# efibootmgr                        # shows the numbers and the present order
# efibootmgr -o 0001,0002
```

Name only entries that exist. Some firmware keeps numbers in its order that belong to nothing, and `efibootmgr` refuses the whole list because of them.

Programs you brought along may still say Gentoo: `~/.config/fastfetch`, the prompt of your shell, the picture on the menu button. The system's own names come from `sys-apps/aludel-release`.

::: note
When you copy a system out of a container, owners and file capabilities have to come along. With rootless Podman the files on the disk belong to other numbers than inside. Pack them from inside, with `podman unshare tar --xattrs --xattrs-include='*' --numeric-owner`, and unpack as root with the same options.
:::
