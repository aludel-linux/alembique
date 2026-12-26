# What is missing and what is untested

Better to learn it here than afterwards.

## Portage mechanisms that work

Slots and subslots, `:=` with rebuilds, blockers, flags and their requirements, `USE_EXPAND`, profiles, masks, keywords, licences, `package.env`, user patches, sets, `@preserved-rebuild`, protection of `/etc`, detection of file collisions, the build sandbox, binary packages in both formats and with signatures, `binrepos.conf`, `--resume`, `--keep-going`, parallel building, installing into another directory, `news`, package renames.

## What is missing

- **A Python interface.** `gentoolkit` (`equery`, `euse`) and other programs that import Portage's modules need Portage.
- **`etc-update`**, and the RCS archive of `dispatch-conf`.
- **Building for another architecture**, that is an `ESYSROOT` other than `/`, and `EPREFIX`.
- **`emerge-delta-webrsync`**, and syncing by other means than git, rsync and webrsync.
- **`--binpkg-respect-use`** and **`--binpkg-changed-deps`**. A binary package with other flags than the wanted ones is never taken with `-k` or `-g`.

## What works a little differently

- `--changed-deps` without `-u` or `-D` rebuilds more than `emerge` does.
- `-k` and `-g` take a binary package only if its version still has a recipe. `-K` and `-G` take any.
- Unsigned binary packages are accepted unless you set `verify-signature=true` for their source. Signed ones are always verified.

## What was not tested

- long everyday use. One laptop has run Aludel since 26 December 2026: NVIDIA and AMD graphics, wireless and wired network, sound cards, fans, swap. It was moved there from a Gentoo, not installed with the menu,
- the installer on a real computer; it was only used in virtual machines,
- machines other than amd64,
- EAPI 9, mail with STARTTLS,
- systemd-boot, Secure Boot, LVM and encrypted disks on a real start,
- snapshots in Limine's menu on a real start,
- `gentoo-kernel` built with clang and lld. Built with GCC it was installed and started, and so were `gentoo-kernel-bin` and own kernels from `gentoo-sources`.

## Security

No team watches over Aludel. Fixes come from Gentoo, and fetching them is up to you: `alm --sync`, then update.
