# Describing the system

This is the heart of `alm` and Aludel. The file `/etc/alembique/system.conf` says what the system should be, and `alm` makes the system fit the file.

## The first round

1. You change the file.
2. `alm system diff` says what does not match. It changes nothing.
3. `alm system apply` shows the plan, asks, and carries it out.
4. A new state exists, and you can go back to it.

A real example. Two lines are added to `[packages]`:

```
[packages]
app-misc/jq -oniguruma
app-text/tree
```

What would follow from that?

```
# alm system diff
/etc/portage/package.use
  + app-misc/jq -oniguruma
Wanted packages
  + app-misc/jq
  + app-text/tree
alm system apply -p shows the packages, too.
```

Then do it:

```
# alm system apply
[ebuild  N     ] app-misc/jq-1.8.2:0/1::gentoo  USE="-oniguruma ..."
[ebuild  N     ] app-text/tree-2.3.2::gentoo
...
# alm system history
    5  2026-12-25 16:56  back to state 3, 310 packages (+0 -3)
*   6  2026-12-25 16:57  applied, 312 packages (+2 -0)
```

The asterisk marks the present state. Note that `jq` is an `ebuild` this time, not a `binary`: we changed a flag, so the finished package no longer fitted.

## A mistake in the description breaks nothing

```
# alm system diff
tree is not clear, write one of: app-text/tree dev-cpp/tree
alm: the description has mistakes, nothing was done
```

The whole file is checked first. As long as it has a mistake, nothing happens. If a build fails later on, the settings and the *world* list go back to what they were. Packages that were finished by then stay, so the next `apply` goes on from there. To undo those as well, use one of the two commands that `alm` prints:

```
Or back to how it was:
  alm system rollback 4    the packages and settings of state 4, at once
  alm snapshots back 6     every file of the system, from the next start on
```

The second line appears when the system is on btrfs or ZFS.

## Where the file comes from

On Aludel it is already there, written by the installer. On a running Gentoo:

```
# alm system init
```

`init` looks at the system and writes down only what makes a difference. For a desktop with 1197 packages that came to 80 lines. It also says what is not in the file (your own patches, `savedconfig`, addresses with a password in them) and what would not work on another computer. `init --full` writes every setting.

## What is added by itself

What you install and remove by hand goes into the description at once:

| You run | In the file |
|:----------------------------|:--------------------------------------------|
| `alm games-misc/cowsay` | a new line in `[packages]` |
| `alm -c games-misc/cowsay` | the line goes away; the same with `-C` |
| `alm --deselect cowsay` | the line goes away, the package stays until `alm -c` |
| `alm -1 games-misc/cowsay` | nothing, as with *world* |
| `emerge games-misc/cowsay` | nothing; `alm system diff` shows the difference |

On Aludel `emerge` is a link to `alm`, so the last row does not apply there: plain `emerge` adds the line, too. Comments and the order of the lines stay. A line from a file brought in with `include` is changed in that file.

# The sections of the description

`alm` leaves alone whatever has no section. **An empty section means "none"**; a missing section means "none of your business". Comments start with `#`.

## [system]: profile, repositories, variables

```
[system]
profile default/linux/amd64/23.0/desktop/plasma
repo guru
repo mine https://example.org/mine.git priority=50
binhost gentoo https://distfiles.gentoo.org/releases/amd64/binpackages/23.0/x86-64 verify-signature=true
ACCEPT_KEYWORDS="~amd64"
FEATURES="getbinpkg"
COMMON_FLAGS="-O2 -march=native -pipe"
CFLAGS="${COMMON_FLAGS}" CXXFLAGS="${COMMON_FLAGS}"
MAKEOPTS="-j12"
```

- `profile` picks one of Gentoo's sets of default settings.
- `repo` with a name alone takes an overlay from Gentoo's list, with an address any git repository. The higher `priority` wins when the same version is in two places.
- `binhost` is a source of finished packages. It is not used without `getbinpkg` in `FEATURES`.
- Any variable from `make.conf` is allowed, except `USE`, which has its own section `[use]`.

::: note
`-march=native` builds programs for the processor of this one computer. They are faster, but such binary packages cannot be moved to another computer, and fewer finished ones from the network fit. Changing compiler flags alone rebuilds nothing, as in Portage. That takes `alm -e @world`.
:::

## [env NAME]: different settings for one package

```
[env gcc]
CC=gcc CXX=g++
COMMON_FLAGS="-O2 -pipe"

[packages]
media-video/ffmpeg env:gcc
```

Useful when you build the whole system with clang or with aggressive optimisation and one package cannot stand it.

## [base]: a separate base

```
[base]
repos gentoo alembique
sys-fs/btrfs-progs
```

See *The base and the ports*. An empty section switches the separation on with its defaults.

## [use]: flags for everything

```
[use]
wayland pipewire -gnome -kde
```

## [packages]: what I want

```
[packages]
firefox htop tmux
media-video/ffmpeg +x264 -vaapi ~amd64
www-client/google-chrome license:google-chrome
x11-drivers/nvidia-drivers license:NVIDIA-2025
media-libs/mesa VIDEO_CARDS: radeonsi intel
```

- One line can hold many names without settings.
- A package with settings gets **a line of its own**.
- Do not mix names with and without a category on one line.
- A name with a category is always unambiguous. Plain `jq` is not, because there is a `dev-python/jq` as well.

Settings beside a package:

| Written as | Meaning |
|:--------------------------|:--------------------------------------------|
| `+flag`, `-flag` | USE flags |
| `~amd64`, `**` | keyword |
| `license:NAME` | accept a licence |
| `env:NAME` | the settings from `[env NAME]` |
| `VIDEO_CARDS: intel` | flags of a group, up to the end of the line |

## [settings]: the same for dependencies

```
[settings]
dev-vcs/git -rust
sys-kernel/installkernel +dracut
```

The syntax is that of `[packages]`, but the package does not become "wanted". This is rarely needed, because `alm` chooses flags for dependencies itself. It marks what it wrote and removes it again when it is no longer needed.

## [mask], [unmask], [sets]

```
[mask]
>=dev-libs/openssl-4

[unmask]
=media-video/something-9999

[sets]
@my-games
```

A set is a list of packages in a file of the same name, here `/etc/portage/sets/my-games`. It has to exist before you name it.

## [host]: the computer

```
[host]
name aludel
timezone Europe/Warsaw
locale en_GB.UTF-8 pl_PL.UTF-8
keymap pl
```

The first locale is the language of the system, the others are only available.

## [services]

```
[services]
default dbus NetworkManager sshd
boot my-service
off netmount
```

First the runlevel, then the services. A service that is taken out of the list is switched off. `off` names services that should be in no runlevel although their package put them there.

## [users]

```
[users]
anna wheel video audio shell:/bin/zsh
guest shell:/bin/bash comment:"Guest account"
```

First the name, then the groups. `home:`, `uid:` and `comment:` can be added. A password cannot go into the description; that is what `passwd` is for. Taking a line out does **not** delete the account or its home directory.

## [files]: files of your own

```
[files]
/etc/issue "Hello\n"
/etc/ssh/sshd_config.d/50-mine.conf from sshd-mine.conf
/usr/local/bin/backup from backup.sh mode:0755
```

Only below `/etc` and `/usr/local`. The content stands on the line or comes from a file. When the line goes away, the file goes away, and if there was another file before, it comes back.

## [boot]

```
[boot]
args quiet loglevel=3
timeout 2
```

`args` are the arguments of the kernel. `timeout` is for GRUB. DYBBUK has its own command, `dybbuk wait`.

## [kernel]: kernel options

```
[kernel]
+BPF_LSM -FLOPPY HZ=1000
```

This only affects kernels compiled on this computer. Finished ones (`-bin`) take no settings.

## include, and sections for one computer

```
include desktops/zoria.conf

[system @laptop]
MAKEOPTS="-j8" VIDEO_CARDS="intel"

[packages @laptop]
app-laptop/tlp
```

`include` brings in another file. Its path is relative to the file it stands in. A section with `@NAME` counts only on the computer with that name, so one file can describe several machines.

# system.conf and make.conf

Both work together. `make.conf` stays an ordinary file that `alm` and `emerge` read. `alm system apply` writes the variables from `[system]` into a marked part at its end:

```
MAKEOPTS="-j9"                      # yours
GENTOO_MIRRORS="https://example.org/mirror"

# >>> alm system: written from /etc/alembique/system.conf, changes here are lost
MAKEOPTS=-j4
# <<< alm system
```

The last word counts in `make.conf`, and the marked part is last. So the rules are:

| Situation | What happens |
|:----------------------------------|:--------------------------------------------|
| a variable is only in your part | it counts, and the description leaves it alone |
| a variable is in both | the description wins, here `-j4` |
| you change the marked part by hand | it works until the next `apply`; `alm system diff` shows it |
| you write something below the marked part | the same; `apply` moves its part to the end again |
| you take a variable out of the description | your own line counts again, here `-j9` |

`alm system diff` and `apply` tell you about lines of yours that have no effect:

```
Lines of yours without effect, because the description says otherwise
  /etc/portage/make.conf:1  MAKEOPTS="-j9"   what counts: MAKEOPTS="-j4"
  /etc/portage/make.conf:2  USE="systemd"   what counts: [use] -systemd
```

## USE flags

`USE` in `make.conf` still works, but it does not belong in `[system]`; `alm` refuses it there. Flags go into `[use]`, which is stronger than `USE` in `make.conf`. A flag beside a package in `[packages]` is stronger than both.

## Adding a flag for everything

Say you want `lzma` wherever a package offers it. Add it to `[use]`:

```
[use]
lzma
-systemd
```

See what it would mean. The asterisk marks a flag that changes:

```
# alm system apply -p
/etc/portage/package.use
  - */* -systemd
  + */* lzma -systemd
[ebuild   R    ] sys-apps/file-5.48::gentoo  USE="lzma*"
[ebuild   R    ] sys-apps/kbd-2.10.0::gentoo  USE="lzma*"
Total: 2 packages (0 upgrades, 0 downgrades, 0 new, 0 in new slots, 2 reinstalls)
```

Then `alm system apply`. Only the packages that have this flag are built again, here two. Versions stay as they are, because there is no `-u`. Packages you install later get the flag from the start.

If one package should not have it, say so. In `[packages]` if you asked for that package, in `[settings]` if it only came along:

```
[settings]
sys-apps/kbd -lzma
```

If you change your mind, `alm system rollback` puts the flag and both packages back from binary copies, without compiling.

::: note
A popular flag can concern a large part of the system, and finished packages from the network fit only with their own flags. Look at `alm system apply -p` first. If you need something in one program only, put the flag beside that program instead.
:::

## Which of the two should I use

Keep each setting in one place. The simplest way is to let the description have everything: run `alm system init`, which takes over what matters from `make.conf`, then `alm system apply`. After that you can delete those lines from your part of `make.conf`. `init` itself deletes nothing.

# Working with the description

## apply

| Option | Effect |
|:----------------|:---------------------------------------------------------|
| `-p` | only show |
| `-y` | do not ask |
| `-u` | take newer versions, too |
| `--locked` | exactly what `system.lock` says |
| `--settings` | only the settings in `/etc/portage`, no packages |
| `--no-packages` | only services, users, files; needs no repositories |
| `--no-clean` | do not remove what is no longer needed |

Without `-u`, changing the description does not update half of the system on the side. You change one thing, and one thing changes.

## history and rollback

```
# alm system history
    3  2026-12-25 06:53  applied, 310 packages (+21 -0)
*   4  2026-12-25 06:53  applied, 313 packages (+3 -0)
# alm system rollback
Back to state 3: 2026-12-25 06:53  applied
...
All 310 packages of the lock are here, and nothing else.
This is state 5 now.
What else is different in /etc since state 3
  ~ /etc/hosts
```

- Without a number you go back to the previous state, with one to the state you name.
- Going back makes a new state. History only grows, so you can also return from a return.
- Before a package is removed or replaced, `alm` puts a binary copy of it aside. Going back therefore needs no compiling as long as the copy is in `/var/cache/binpkgs`.
- At the end you see what **else** is different in `/etc` and are asked whether to put that back, too. `--etc` does it without asking, `--no-etc` leaves it. `--yes` alone leaves it as well.

## The history of /etc

Every state has an entry in the git repository `/var/lib/alembique/etc.git`.

```
# alm system etc
# alm system etc log
# alm system etc save "before changing the network"
# alm system etc back 3 /etc/hosts
```

The first shows what differs from the present state, the second the history. The third keeps a moment by hand, and the fourth fetches one file from state 3.

Passwords, private keys and other files that not everybody may read are not in this history (`sudoers` and `doas.conf` are the exceptions). A rollback names them if they have changed but does not restore them.

## lock: exact versions

```
# alm system lock
/etc/alembique/system.lock: 310 packages
```

The description says "I want Firefox". The *lock* says "this version, with these flags, from this repository". `alm system apply --locked` recreates exactly that. It works as long as the repositories still have these recipes or you have the binary packages.

## A second computer with the same system

1. The new computer should run Gentoo with `alm`, or Aludel.
2. Copy `/etc/alembique/system.conf` together with the files it includes.
3. Add a section `[system @NAME]` with whatever depends on the hardware.
4. Run `alm system apply -u`. It asks before it fetches missing repositories, and again before it installs.

For the same versions copy `system.lock` as well and use `--locked`.

## Keep the description in git

The file is plain text without passwords. A repository of your own for `/etc/alembique` gives you a backup, a history with comments, and an easy way to move between computers.

## What this is not

If you know NixOS, you will find most of the comfort here, but not the same guarantee:

| | NixOS | Aludel |
|:----------------------------------|:--------------------|:--------------------|
| the system from one description | yes | yes |
| going back to the previous state | instant | through binary packages or a snapshot |
| starting an older state from the menu | yes | yes, from a snapshot |
| a change arrives whole or not at all | yes | no; the snapshot protects you |
| many versions of a package side by side | yes | only in slots |
| ordinary directories, ordinary binaries run | no | yes |
| finished packages for every combination | many | only for default settings |
| home directory from the description | with an add-on | no |
