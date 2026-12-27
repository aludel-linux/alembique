# Installing Aludel

## What you need

- an x86-64 computer with UEFI,
- a disk of at least 16 GiB, better 60 GiB for a desktop,
- a network, best by cable,
- 4 GB of memory for the system itself, 16 GB to compile a desktop in comfort,
- a backup, if there is anything important on the disk.

The disc is **a place to build in**, not a finished system. It has a compiler, `alm`, the descriptions and the installer. The new system is made from nothing, out of packages from the network and compiling. Nothing is copied from the disc.

To write it to a USB stick from Linux, first find the right disk with `lsblk`, because its contents will be lost:

```
# dd if=aludel.iso of=/dev/sdX bs=4M oflag=sync status=progress
```

Secure Boot has to be switched off in the firmware settings.

## The menu: aludel-install

After the start you are in a shell. Type `aludel-install`. The menu asks one question after another. **Nothing is written to the disk until you confirm the last one.** Pages that do not concern you are left out.

| Question | What to choose |
|:------------------|:-------------------------------------------------------------|
| Where to | where the system will be; see below |
| File system | btrfs (recommended), ext4 or xfs. Only btrfs has snapshots |
| Boot menu | DYBBUK (recommended, needs btrfs), Limine, GRUB or none |
| Order | only beside another system: whether Aludel starts by itself or just once |
| Services | s6 + OpenRC (recommended) or sysvinit + OpenRC |
| Desktop | ZORIA, KDE Plasma, GNOME, Cinnamon, Budgie, XFCE, MATE, LXQt, or the base alone |
| Software | further repositories (guru, arbor) and sshd |
| Time zone | type to search |
| Language | language and formats |
| Names | name of the computer, user and password |
| Last question | a summary; `Description` shows the whole description, `Install` begins |

## Where to: four possibilities

**The whole disk.** An EFI partition and a system partition are made. Everything that was on the disk is lost.

**Beside another system.** The installer found a btrfs with another Linux and adds subvolumes of its own there, for example `@aludel`, `@aludel-home` and `@aludel-snapshots`. It formats nothing, and the other system stays unchanged with its own boot menu. If that system is hibernated, the installer refuses.

**Two partitions.** You name the system partition, whose contents are lost, and the EFI partition, which stays.

**Mounted.** You prepared the disks yourself and mounted them at `/mnt/aludel`.

## How long it takes

The base alone, in a virtual machine beside another system, took less than 12 minutes. XFCE added to a finished base, 410 packages, took 35 minutes. It depends on the network, the processor, and how many packages have finished binaries. ZORIA compiles more.

## Without the menu

`aludel-install.sh ANSWERS` does the same from a file:

```
disk=/dev/vda
name=aludel
user=anna
timezone=Europe/Warsaw
locale=en_GB.UTF-8
keymap=pl
boot=dybbuk
what=kde
```

The password comes from standard input, so that it is in no file and no list of processes. Two options are safe to try: `--look` lists what is on the disks, and `--describe ANSWERS` shows the description the system would be made from.

# Installing by hand

The same steps as in the menu. The disc has them in `install.txt`, too. Replace `/dev/sdX` with your disk.

## Network

A cable works by itself. Without one: `iwctl station wlan0 connect NAME`.

## Disk

```
# lsblk
# cfdisk /dev/sdX             # 512 MB "EFI System", the rest "Linux filesystem"
# mkfs.vfat -F 32 /dev/sdX1
# mkfs.btrfs /dev/sdX2
```

Beside another system on btrfs, leave this step out **completely**.

## Subvolumes

Root, home and snapshots each have their own, so that every change of the system can have a snapshot without your documents in it.

```
# mount -o subvolid=5 /dev/sdX2 /mnt
# btrfs subvolume create /mnt/@
# btrfs subvolume create /mnt/@home
# btrfs subvolume create /mnt/@snapshots
# umount /mnt
# mkdir -p /mnt/aludel
# mount -o noatime,compress=zstd:1,subvol=@ /dev/sdX2 /mnt/aludel
# mkdir -p /mnt/aludel/home /mnt/aludel/efi /mnt/aludel/.snapshots
# mount -o noatime,compress=zstd:1,subvol=@home /dev/sdX2 /mnt/aludel/home
# mount -o noatime,compress=zstd:1,subvol=@snapshots /dev/sdX2 /mnt/aludel/.snapshots
# mount -o umask=0077 /dev/sdX1 /mnt/aludel/efi
```

Beside another system use other names, for example `@aludel`. From here on the menu can take over: *Where to*, *Mounted*.

## Description

```
# cp /usr/share/aludel/system.conf /root/my.conf
# nano /root/my.conf
```

A desktop is one line at the end, for example `include desktops/kde.conf`. `ls /usr/share/aludel/desktops` shows what there is.

## Recipes

They go onto the new disk, because the disc lives in memory.

```
# mkdir -p /mnt/aludel/var/db/repos /mnt/aludel/var/cache/distfiles
# mkdir -p /mnt/aludel/var/tmp /var/db/repos
# mount --bind /mnt/aludel/var/db/repos /var/db/repos
# git clone --depth 1 https://github.com/aludel-linux/overlay.git /var/db/repos/alembique
# cp /usr/share/aludel/*.tar.xz /mnt/aludel/var/cache/distfiles/
# alm webrsync
```

When GitHub does not answer, take the older copy of the disc: `cp -r /usr/share/aludel/overlay /var/db/repos/alembique`. The new system then has that directory in its description, with a note on how to change over. Otherwise `alm --sync` brings later recipes.

## System

```
# export DISTDIR=/mnt/aludel/var/cache/distfiles
# export PKGDIR=/mnt/aludel/var/cache/binpkgs
# export PORTAGE_TMPDIR=/mnt/aludel/var/tmp
# mkdir -p /etc/alembique /mnt/aludel/etc/alembique
# cp /root/my.conf /etc/alembique/system.conf
# cp -r /usr/share/aludel/desktops /etc/alembique/
# cp -r /usr/share/aludel/desktops /mnt/aludel/etc/alembique/
# alm system apply --settings
# bash /usr/share/aludel/new-root.sh /mnt/aludel /root/my.conf /usr/share/aludel/overlay
# umount /var/db/repos
```

## The rest, from inside the new system

```
# for d in dev proc sys run; do mount --rbind /$d /mnt/aludel/$d; done
# cp -L /etc/resolv.conf /mnt/aludel/etc/resolv.conf
# cp /usr/share/aludel/finish.sh /mnt/aludel/var/tmp/
# chroot /mnt/aludel /bin/bash -l
# bash /var/tmp/finish.sh
# passwd
# nano /etc/fstab             # blkid shows the UUIDs
```

## Boot menu

DYBBUK:

```
# mkdir -p /efi/EFI/dybbuk
# cp /usr/lib/dybbuk/dybbuk.efi /efi/EFI/dybbuk/
# efibootmgr -c -d /dev/sdX -p 1 -L Aludel -l '\EFI\dybbuk\dybbuk.efi'
```

Limine:

```
# limine-menu install
# efibootmgr -c -d /dev/sdX -p 1 -L Aludel -l '\EFI\limine\limine.efi'
```

GRUB:

```
# grub-install --target=x86_64-efi --efi-directory=/efi --bootloader-id=Aludel
# grub-mkconfig -o /boot/grub/grub.cfg
```

Then `exit` and `reboot`.

# Living with Aludel

## What is there from the start

A kernel, the network by cable, the clock from the network (chrony), the system log with rotation (sysklogd, logrotate), timed jobs (cronie), `sudo`, `nftables` and a boot menu. Once a week the recipes are refreshed. Nothing is installed by that.

## The first day

```
$ sudo -i
# alm system diff                 # should match
# alm snapshots create "fresh system"
# alm --base -auDN @base
# alm -auDN @world
```

## Services

Process number 1 is s6, and OpenRC looks after the services. Day to day you only use OpenRC:

| Command | Effect |
|:--------------------------------|:-------------------------------------------|
| `rc-status` | what is running |
| `rc-service sshd start` | start now |
| `rc-service sshd restart` | start again |
| `rc-update add sshd default` | start with the system |
| `rc-update del sshd default` | no longer |

Whatever you switch on with `rc-update` should also go into `[services]`, because the next `alm system apply` arranges services by the description. It is simplest to change the description first and run `alm system apply --no-packages`.

## A desktop later

Add at the end of the description:

```
include desktops/xfce.conf
```

then `alm system diff` and `alm system apply`. The desktop files are in `/etc/alembique/desktops` and are yours to change. To change desktops, replace the `include` line. You will be offered to remove the old one.

Before you do, make a snapshot of your own: `alm snapshots create "before KDE"`.

## Firewall

`nftables` is installed without rules and not started, as in Gentoo. A simple set that lets in only replies and SSH; save it as `/root/firewall.nft`:

```
flush ruleset
table inet filter {
  chain input {
    type filter hook input priority 0; policy drop;
    ct state established,related accept
    iif lo accept
    meta l4proto { icmp, ipv6-icmp } accept
    tcp dport 22 accept
  }
}
```

```
# nft -c -f /root/firewall.nft     # only check
# nft -f /root/firewall.nft        # switch on
```

When everything works, save the rules where the service reads them, and switch the service on:

```
# rc-service nftables save
```

```
[services]
default nftables
```

Leave the other services in that section as they are and only add `nftables`. Be careful over SSH: a mistake in the rules locks you out of the computer.

## A new user

```
[users]
anna wheel video audio
```

```
# alm system apply --no-packages
# passwd anna
```

The group `wheel` allows `sudo`.

## Name, language, time zone

Change `[host]` and run `alm system apply --no-packages`. Missing locales are generated.

## Your own compiler settings

Aludel builds for any x86-64 processor, so that finished packages fit. If you prefer speed:

```
[system]
COMMON_FLAGS="-O2 -pipe -march=native"
MAKEOPTS="-j12"
```

New packages are built that way from now on. Old ones follow bit by bit with updates, or all at once with `alm -e @world`, which takes many hours.

## Disk space

| Directory | What is there | May I delete it |
|:----------------------|:-----------------------------|:--------------------------------|
| `/var/cache/distfiles` | downloaded sources | yes |
| `/var/cache/binpkgs` | binary packages, also those for going back | yes, but going back will need compiling |
| `/var/tmp/portage` | leftovers of interrupted builds | yes, while nothing is being built |
| `/.snapshots` | snapshots | with `alm snapshots delete` |

On btrfs plain `df` can mislead you. `btrfs filesystem usage /` is better.
