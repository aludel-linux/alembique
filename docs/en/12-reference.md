# Command reference

Every command has `--help`. Here is everything in one place.

## alm: what to do

| Option | Effect |
|:-------------------------------|:-------------------------------------------|
| `-p`, `--pretend` | only the plan |
| `-a`, `--ask` | the plan and a question |
| `-c NAME` | remove it if nothing needs it |
| `-C`, `--unmerge` | remove without checking what needs it |
| `-c`, `--depclean` | remove everything that nothing needs |
| `-P`, `--prune` | remove old slots |
| `-s`, `-S` | search names, descriptions as well |
| `--sync [REPO]` | fetch recipes |
| `--resume`, `--skipfirst` | go on with an interrupted list, leaving out the first |
| `--deselect ATOM` | take out of the *world* list |
| `--config ATOM` | configuration after installing |
| `--info [ATOM]` | settings for a bug report |
| `--quickpkg ATOM` | make a binary package of an installed one |
| `--regen` | make missing metadata of repositories |
| `--fixpackages` | apply renames |
| `--env-update` | refresh `/etc/profile.env` |
| `--list-sets`, `--check-news` | sets, number of news items |

## alm: which packages

| Option | Effect |
|:-------------------------------|:-------------------------------------------|
| `-u`, `--update` | newer versions |
| `-D`, `--deep` | dependencies as well |
| `-N`, `--newuse` | rebuild when flags or their list changed |
| `-U`, `--changed-use` | rebuild when enabled flags changed |
| `--newrepo` | rebuild when the recipe comes from another repository |
| `--changed-deps`, `--changed-slot` | when dependencies or the slot changed |
| `-e`, `--emptytree` | everything again |
| `-n`, `--noreplace` | skip what is installed |
| `-O`, `-o` | no dependencies, only dependencies |
| `-X`, `--exclude ATOMS` | leave these alone |
| `--with-bdeps y\|n` | dependencies needed for building |
| `--base` | the base may change |
| `--backtrack N` | how many versions may be given up on to find a plan |

## alm: how

| Option | Effect |
|:-------------------------------|:-------------------------------------------|
| `-1`, `--oneshot` | do not record as wanted |
| `-j N`, `-l N` | packages at a time, limit of the load |
| `--keep-going` | one failure does not stop the rest |
| `-f`, `--fetchonly` | only download |
| `-b`, `-B` | make binary packages, only make them |
| `-k`, `-K` | binary packages from here, nothing but those |
| `-g`, `-G` | binary packages from the network, nothing but those |
| `-v`, `-q`, `-t` | more, less, as a tree |
| `--quiet-build y\|n` | compiler output only in the log |
| `--root DIR` | install into another directory |
| `--system DIR` | look at another system, only with `-p` |
| `--why`, `--timing` | reasons, planning time |
| `--recipes` | what changed in the recipes |
| `--abi stop\|warn\|no` | libraries that lost functions |
| `--pause RULES` | when builds should wait |
| `--bars STYLE` | progress bars |
| `--no-snapshot` | no snapshot this time |

## alm: when something is in the way

| Option | Effect |
|:------------------------------------|:--------------------------------------|
| `--autounmask y\|n` | assume the changes that make a plan possible, and list them |
| `--autounmask-only` | only show them |
| `--autounmask-write` | write them as a proposal for `dispatch-conf` |
| `--autounmask-continue` | write them for good and go on |

## alm system

| Command | Effect |
|:-------------------------------|:-------------------------------------------|
| `init [--full]` | write a description of the present system |
| `diff` | what does not match |
| `apply [-p -y -u]` | make the system fit |
| `apply --locked` | the exact versions from `system.lock` |
| `apply --settings`, `--no-packages`, `--no-clean` | only part of the work |
| `lock` | write down exact versions |
| `history` | the states |
| `rollback [N] [--etc\|--no-etc]` | go back to a state |
| `etc [N]`, `etc log` | differences in `/etc`, their history |
| `etc save [WHY]` | keep `/etc` as it is now |
| `etc back N [FILE…]` | bring back `/etc`, or some files |

## alm snapshots

`list`, `create [TEXT]`, `diff [N]`, `back [N]`, `restore N PATH`, `delete N…`, `boot-menu on|off|grub|loader|limine`

## alm kernel

| Command | Effect |
|:------------------------------------|:--------------------------------------|
| `list`, `available` | what is here, what there could be |
| `install NAME[-VERSION] [--testing]` | install |
| `update [NAME]` | the newest version, same configuration |
| `build [KERNEL] [--config … --menu --clean --no-install]` | build again |
| `rename KERNEL NAME` | build under another name |
| `remove KERNEL…`, `clean [--keep N]` | cleaning up |
| `options [NAME=VALUE…]` | settings |
| `preset [NAME]` | settings that go together |
| `diff KERNEL KERNEL` | differences in configuration |
| `patches [known\|add\|on\|off\|remove\|check]` | patches |
| `initramfs [KERNEL]` | make the initramfs again |
| `boot [default\|next\|timeout\|args\|hooks\|check\|update]` | boot menu |
| `scheduler [NAME [MODE]\|off] [--once]` | the scheduler while the system runs |

## The rest

| Command | Effect |
|:------------------------------------|:--------------------------------------|
| `alm why ATOM` | where from, for whom, who set its flags |
| `alm try [OPTIONS] PACKAGE… [-- COMMAND]` | try and forget |
| `alm aur NAME\|DIRECTORY` | an ebuild from a recipe of the AUR |
| `alm git URL [OPTIONS]`, `alm git --update [-p]` | an ebuild from a git repository |
| `alm news [list\|read] [N]` | Gentoo's news |
| `alm dispatch-conf [PATH…]` | new configuration files |
| `alm ebuild FILE STEP…` | a single step of a build |
| `alm portageq COMMAND` | questions for scripts |
| `alm webrsync [--revert=YYYYMMDD]` | recipes from the daily archive, or from that of a certain day |
| `assay`, `husk` | packages and kernels on the screen |
| `alm-look` | `alm` that cannot change anything |

# Files and variables

## Files

| Path | What it is |
|:-----------------------------------|:-----------------------------------------|
| `/etc/alembique/system.conf` | the description of the system |
| `/etc/alembique/system.lock` | exact versions |
| `/etc/alembique/base.conf` | what belongs to the base |
| `/etc/alembique/desktops/` | descriptions of desktops (Aludel) |
| `/etc/alembique/kernel-patches` | further known patches |
| `/etc/portage/` | settings shared with Portage |
| `/etc/portage/patches/` | your patches |
| `/etc/portage/exherbo-names` | your own translations of Exherbo's names |
| `/etc/kernel/config.d/90-alm.config` | kernel settings |
| `/var/lib/portage/world` | what you want |
| `/var/db/pkg/` | what is installed |
| `/var/db/repos/` | recipes |
| `/var/lib/alembique/` | states, the history of `/etc`, original files |
| `/var/cache/binpkgs/`, `/var/cache/distfiles/` | binary packages, sources |

## Variables

They go into `[system]` of the description or into `make.conf`.

| Variable | Meaning |
|:----------------------------|:------------------------------------------------|
| `ALM_SNAPSHOTS` | `no` turns them off, `must` demands one |
| `ALM_SNAPSHOTS_KEEP` | how many automatic ones stay (10) |
| `ALM_SNAPSHOTS_DATA` | where to look for settings of programs |
| `ALM_PAUSE` | `battery`, `busy=40` |
| `ALM_TMPFS` | building in memory: `yes`, `no`, or how much, like `8G` |
| `ALM_BARS` | `candy`, `blocks`, `plain`, `no` |
| `ALM_ABI` | `stop`, `warn`, `no` |
| `ALM_CACHE`, `ALM_CACHE_WRITE` | shared builds: where from, where to |
| `ALM_CACHE_KEY` | the key to sign your builds with |
| `ALM_CACHE_GPG_HOME` | directory with the keys you trust |
| `ALM_CACHE_SIGN_HOME` | directory with the key for signing |
| `MAKEOPTS`, `CFLAGS`, `FEATURES`, … | as in Portage |

# Glossary

| Word | Meaning |
|:----------------|:-------------------------------------------------------------|
| atom | the name of a package, often with a condition on its version |
| base | the packages that make up the system itself |
| binary package | a finished, already built package |
| binhost | a place to download binary packages from |
| btrfs | a file system with snapshots |
| depclean | removing what nothing needs |
| ebuild | a recipe of Gentoo |
| exheres | a recipe of Exherbo |
| generation | NixOS's word; here we say *state* |
| initramfs | a small system that starts the real one |
| OpenRC | starts and looks after services |
| overlay | an additional repository of recipes |
| port | a package outside the base |
| profile | Gentoo's default settings for a kind of system |
| s6 | the first process of the system on Aludel |
| slot | a place for one of several versions side by side |
| snapshot | a copy of the system's files at one moment |
| state | the remembered description of the system after a successful `apply` |
| subvolume | a separate part of a btrfs, for example `@home` |
| world | the list of what you asked for |
