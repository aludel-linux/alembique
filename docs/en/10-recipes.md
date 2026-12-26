# How do I…

Short answers. Each assumes that you know how to run `alm system diff` and `alm system apply`.

## Install a program with a non-free licence

```
[packages]
www-client/google-chrome license:google-chrome
```

## Switch to the NVIDIA driver

```
[system]
VIDEO_CARDS="nvidia"

[packages]
x11-drivers/nvidia-drivers license:NVIDIA-2025
```

The message at the first attempt tells you the name of the licence. After installing, run `alm kernel boot check`: it says if the module was not built for one of your kernels.

## Hold a package at its present version

```
[mask]
>media-video/obs-studio-32.0.1
```

## Have an old and a new version side by side

Only for packages with slots: `alm -a dev-lang/python:3.13 dev-lang/python:3.14`.

## Build one package with another compiler

```
[env gcc]
CC=gcc CXX=g++

[packages]
media-video/ffmpeg env:gcc
```

## Apply a patch of my own

```
# mkdir -p /etc/portage/patches/app-misc/jq
# cp fix.patch /etc/portage/patches/app-misc/jq/
# alm -1 app-misc/jq
```

## Change one flag and nothing else

```
[packages]
app-editors/vim +python
```

`alm system diff`, then `alm system apply`. Without `-u`, no newer versions come along.

## Change a flag for the whole system

Put it into `[use]`, look at `alm system apply -p`, then `alm system apply`. The chapter *system.conf and make.conf* has a full example.

## See what takes up space

`assay`, then `s` until it sorts by size. The second view shows packages that nothing needs.

## Download now, build later without a network

```
# alm -f -uDN @world
# alm -uDN @world
```

## Update overnight, with room for failures

```
# alm --sync && alm -uDN --keep-going --jobs 2 --load-average 8 @world
```

In the morning look through what failed, and run `alm dispatch-conf`.

## Make sure nothing changes without a snapshot

```
[system]
ALM_SNAPSHOTS="must"
```

## Bring back the settings of one program

```
# alm snapshots
# alm snapshots restore 4 /home/anna/.config/kate
```

## See what I changed in /etc since the last apply

```
# alm system etc
```

## Make a file I changed in /etc part of the description

```
# cp /etc/ssh/sshd_config.d/mine.conf /etc/alembique/sshd-mine.conf
```

```
[files]
/etc/ssh/sshd_config.d/mine.conf from sshd-mine.conf
```

## Recreate the same system in a virtual machine

Install Aludel in it, copy `system.conf` and `system.lock`, then `alm system apply --locked`.

## Try something big without risk

For a small program: `alm try`. For a big change, such as a desktop:

```
# alm snapshots create "before the experiment"
# alm system apply
# alm snapshots back 5        # if you do not like it
```

## Make binary packages for a second, weaker computer

On the strong one:

```
[system]
COMMON_FLAGS="-O2 -pipe -march=x86-64-v3"
FEATURES="buildpkg"
```

You can carry packages over on a USB stick: copy the files into `/var/cache/binpkgs` of the weak one, with the directory they were in, and install with `alm -k NAME`. `alm` notices new and changed files there by itself and leaves out damaged ones. `emerge` does so only after `emaint --fix binhost`, but once `alm` has seen them, `emerge` knows them, too.

Or share `/var/cache/binpkgs` as a directory or over the web. On the weak one:

```
[system]
binhost home http://address-at-home/binpkgs priority=10
FEATURES="getbinpkg"
```

Both need the same USE flags, otherwise the binary packages do not fit and compiling starts. Without signatures you trust such a source unconditionally, so use it only in a network you trust.

## Find out which package a file belongs to

```
$ alm portageq owners / /usr/bin/jq
```

## Run a script after a kernel is installed

Put an executable file into `/etc/kernel/postinst.d/`. For a kernel that is already there, `alm kernel boot hooks NAME` runs it.

## Replace the disk

Install Aludel on the new one with the menu, copy `/etc/alembique`, run `alm system apply`, then move `/home`. Move passwords and keys from `/etc` by hand, because the description leaves them out on purpose.

# Problems and messages

| Message | What it means and what to do |
|:-------------------------------------|:------------------------------------------------|
| `belongs to the base; to change it: alm --base …` | the package is part of the system; use the command it gives |
| `is not clear, write one of: …` | the name fits several packages; add the category |
| `there is no package called …` | a typo, or the repository it comes from is missing |
| `masked by license: …` | add `license:NAME` beside the package |
| `no ebuild` | no repository has it; run `alm --sync`, or see the chapter on programs from outside Gentoo |
| `no such version` | it exists, but not in this version or slot |
| `the description has mistakes, nothing was done` | correct the line printed above; the system is untouched |
| `only root can do this` | add `sudo` |
| `No snapshot: …` | no snapshot could be made, the reason stands beside it; work goes on unless `ALM_SNAPSHOTS="must"` |
| `no main repository found` | there are no recipes yet; `alm webrsync` |
| `Couldn't find '…' to unmerge` | it is not installed |
| `Every package is as it should be` | there is nothing to do |

## A package does not build

1. Read the end of `/var/tmp/portage/CATEGORY/PACKAGE/temp/build.log`. The real error is usually the **first** `error:`, not the last.
2. `Killed`, or a compiler that stops suddenly, means too little memory. Lower `MAKEOPTS` and `--jobs`.
3. Do you build with clang or with `-O3`? Try this one package with `env:gcc`. If many packages complain about unknown compiler options, build `dev-lang/perl` and `dev-build/libtool` again: they remember the compiler they were built with.
4. Run `alm --sync`. Testing versions are sometimes repaired within a day.
5. Mask this version and go on. The rest of the system does not have to wait for it.

## A program does not start after an update

```
# alm @preserved-rebuild
# alm -1 NAME
```

If that does not help, `alm snapshots back` gets you working again. You can look for the cause later.

## The system does not start

1. In the boot menu choose the snapshot from before the last change.
2. After the start look at `alm snapshots`, then make it permanent: `alm snapshots back NUMBER`.
3. If no snapshot starts, boot the Aludel disc, mount the system at `/mnt/aludel` as in *Installing by hand*, and enter it with `chroot`.

## The login screen shows an error

Themes for SDDM are not packages of Plasma's and are not updated with it. After a larger step of Plasma an old theme may ask for parts that are gone, and SDDM then shows its own plain screen with the message on it. You can still log in there. Choose another theme in `/etc/sddm.conf.d`, `Current=breeze` always fits, or get a newer version of yours.

## Messages while the computer goes down

`Failed to unmount /home` is harmless on Aludel. At that moment programs of the logged-in user are still running. s6 ends them afterwards and then unmounts what is left.

## No network after installing a desktop

A desktop replaces `dhcpcd` with NetworkManager. Look at `rc-status`: only one of them should be running. `nmtui` sets up a connection from the terminal.

## Clock, network and signatures

Strange errors about signatures and certificates often come from a wrong clock. Check `date`, then `rc-service chronyd restart`.
