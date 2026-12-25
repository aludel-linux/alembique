# alm on an existing Gentoo

`alm` uses the same files as Portage, so the two can live side by side and work in turn.

::: note
Keep Portage. Tools such as `equery` from `gentoolkit` use its Python modules and do not work without it. `alm` has not yet run on anybody's real, everyday Gentoo, only on copies in containers.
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
