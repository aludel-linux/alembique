# Kernels

There are three ways, the simplest first:

1. **A finished kernel**, `gentoo-kernel-bin`. This is what Aludel starts with. Nothing to compile, nothing to set.
2. **The distribution kernel from source**, `gentoo-kernel`. The same configuration, built on your computer, with your changes from `/etc/kernel/config.d`.
3. **Your own kernel from sources**, `gentoo-sources`, `zen-sources`, CachyOS and others, built by `alm kernel`.

## What is installed

```
$ alm kernel
kernel                  state      size  built       from
7.3.11-gentoo-dist-bin  ready   897 MiB  2026-12-25  sys-kernel/gentoo-kernel-bin-7.3.11
```

`alm kernel available` lists every package with a kernel and says which are ready to use (`finished`) and which are `sources`.

## Install and update

```
# alm kernel install gentoo-sources
# alm kernel install cachyos
# alm kernel update
```

A kernel from sources gets the configuration of the one you use now. `--config FILE`, `--config running` or `--config default` choose another. `--testing` allows testing versions.

A build goes in this order: sources with patches, configuration, `make`, snapshot, modules, modules of other packages (dkms, nvidia), installation, initramfs, menu, check. Until the build has finished, nothing in `/boot` changes.

::: note
Keep one kernel that certainly works before you start experimenting. `alm kernel boot next NAME` starts a new one only once, so after a failed start a restart is enough.
:::

## Settings

```
# alm kernel options                    # what there is to choose from
# alm kernel options hz=1000 preempt=full
# alm kernel options hz=                # forget one
# alm kernel preset desktop
# alm kernel build
```

| Setting | Values | What it does |
|:----------|:--------------------------|:-------------------------------------|
| `hz` | 100, 250, 300, 1000 | how often the clock ticks; more is smoother, less saves power |
| `preempt` | none, voluntary, lazy, full, rt | how soon something urgent may interrupt the kernel |
| `tick` | periodic, idle, full | the clock on idle processors |
| `optimize` | 2, 3, size | how the compiler works; 3 is for sources only |
| `cpu` | generic, v2, v3, v4, native | for which processors |
| `compiler` | gcc, clang | what builds it |
| `lto` | none, thin, full | optimise across files, clang only |
| `modules` | all, used | all of them, or only those used here |
| `builtin` | no, used, most | drivers in the image instead of modules |
| `sched` | eevdf, bore, bmq, pds | the scheduler; all but `eevdf` bring a patch |
| `scx` | yes, no | schedulers that can be exchanged while the system runs |
| `tcp` | cubic, bbr, bbr3 | congestion control |
| `qdisc` | fq, fq_codel, fq_pie, pfifo_fast | how packets queue |
| `governor` | schedutil, performance, powersave, … | who picks the frequency |
| `hugepages` | always, madvise, never | large memory pages |
| `zswap` | yes, no | compress memory before it goes to the swap |
| `ntsync` | yes, no | Windows' locks for Wine |
| `mitigations` | yes, no | protection against flaws of the processor; `no` is faster and unsafe |
| `debug` | none, btf, full | debugging data; `scx` needs `btf` |
| `name` | text | added to the version, to tell your kernels apart |

`alm kernel options` has the full list. Instead of a name you can also give `CONFIG_X=y` directly. After configuring, `alm` says what did **not** come out as you asked.

There are three presets: `desktop` (quick answers under load), `server` (throughput) and `small` (only what this computer uses).

## Patches

```
# alm kernel patches known
# alm kernel patches add mine.patch --for gentoo-sources-7.4
# alm kernel patches check 1
# alm kernel patches off 1
```

Some settings bring a patch by themselves: `tcp=bbr3`, `sched=bore`, `idle=nap`, `governor=reflex`, `poc=yes`. `alm` knows one exact state of each, with a checksum, shows the address and asks before it downloads. Patches are tried on the sources before anything is built.

::: note
`track=yes` looks for newer patches than the checked ones. Nobody has looked at what comes then, and it ends up in your kernel. It is off by default, and that is the better choice.
:::

## Cleaning up

```
# alm kernel remove 7.2.9-gentoo
# alm kernel clean --keep 2
```

Image, initramfs, modules, sources, package and menu entry go away. You see the whole list first. `alm` does not remove the running kernel or the last one that could start.

## The boot menu with GRUB and systemd-boot

| Command | Effect |
|:---------------------------------------|:-------------------------------------|
| `alm kernel boot` | what is in the menu |
| `alm kernel boot default ENTRY` | what always starts |
| `alm kernel boot next ENTRY` | what starts once |
| `alm kernel boot timeout 3` | how long the menu waits |
| `alm kernel boot args add quiet` | arguments of the kernel |
| `alm kernel boot check` | look for entries that would not start |
| `alm kernel boot update` | write the menu again |

With DYBBUK you can skip this section: its menu has no file, and `dybbuk default` and `dybbuk once` make the choice.

## The scheduler while the system runs

```
# alm kernel scheduler bpfland gaming
# alm kernel scheduler off
```

This needs a kernel with `scx=yes` and `debug=btf`, and the package `sys-kernel/scx-loader`. Modes: `auto`, `gaming`, `lowlatency`, `powersave`, `server`. With `--once` the choice lasts until the next start.

## HUSK

`husk` shows all of this on one screen with six pages: kernels, to install, settings, patches, boot, scheduler.

| Key | Effect |
|:-----------------|:---------------------------------------------|
| `Tab`, `1`–`6` | pages |
| `Enter` | the usual thing on this page |
| `b`, `B` | build; `B` opens the kernel's own menu first |
| `u` | the newest version |
| `x` | remove |
| `d`, `n` | default, once |
| `s` | write changed settings |
| `p` | a preset |
| `?`, `q` | the keys of this page, quit |
