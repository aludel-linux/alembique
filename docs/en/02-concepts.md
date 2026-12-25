# Concepts

If you know Gentoo, you can skip this chapter.

## Package, recipe, version

A **recipe** (Gentoo calls it an *ebuild*) is a file that says where the source of a program comes from, how to build it and what it needs. A **package** is a program installed from a recipe. Its full name includes a category: `app-misc/jq`. Plain `jq` is enough where it is unambiguous.

A package with a condition on its version is called an *atom*:

| Written as | Meaning |
|:-----------------------|:-----------------------------------------------|
| `app-misc/jq` | any version |
| `=app-misc/jq-1.8.2` | exactly this one |
| `~app-misc/jq-1.8.2` | this one, any revision of the recipe (`-r1`, `-r2`…) |
| `>=dev-libs/openssl-4` | this or newer |
| `<dev-libs/openssl-4` | older |
| `dev-lang/python:3.14` | from slot 3.14 |
| `app-misc/jq::gentoo` | from the repository gentoo |

The shell has its own use for `<` and `>`, so put such atoms in quotes: `alm -p "<dev-libs/openssl-4"`.

## Slots

Some programs can be installed in several versions at once, for example Python, GCC, LLVM, or Qt 5 and Qt 6. Each of these versions lives in its own **slot**. In `dev-libs/oniguruma-6.9.10:0/5` the slot is `0` and `5` is the *subslot*. When the subslot changes, the library no longer fits the programs that use it, and `alm` rebuilds those programs by itself.

## USE flags

A recipe can have optional parts, switched on and off with flags: `ffmpeg +x264 -vaapi` means with the x264 encoder and without VA-API. Flags can be set for everything at once (`wayland -gnome`) or for one package.

## Keywords and testing versions

Gentoo marks versions that have been checked as `amd64`, and fresher ones that are still being checked as `~amd64`. Aludel takes `~amd64` everywhere. Its protection against a bad update is states and snapshots, not waiting.

## Masks and licences

A **masked** package has been switched off on purpose, by Gentoo or by you. If you have not accepted a package's **licence**, `alm` will not install it and says why. It never changes masks or licences on its own.

## World, system, sets

`@world` is the list of what you asked for, `@system` is the foundation that follows from the profile, and on Aludel `@base` is the whole separated base. Every other package is installed only because something needs it.

## Binary or compiled

By default Gentoo builds from source. When a finished package exists with **exactly the same flags** and a good signature, `alm -g` downloads it. Aludel has this switched on from the start. The more flags you change, the more you compile yourself; that is the price of a system that fits you.

## State and snapshot

A **state** is a remembered description: which packages, settings and services the system had after a successful `alm system apply`. A **snapshot** is a literal copy of the system's files at one moment. A state is small and readable; a snapshot is complete and can be booted. Aludel has both.
