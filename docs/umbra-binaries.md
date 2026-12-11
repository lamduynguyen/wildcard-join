# The binaries in `bin/`

Three x86-64 ELF executables are committed to this repository. They are the three systems the evaluation compares. This file records what they are, what a machine needs to run them, and how the container in `docker/` provides that.

## What is there

| | `duckdb` | `umbraNaive` | `umbraOurs` |
| - | - | - | - |
| bytes | 56734064 | 50883776 | 50992448 |
| GNU build id | `7ac478aa591c0b0a8c3faa06ede4c641fb1d2c34` | `137fe44358136616386a1809b089f840093d5611` | `ef35e013c8963f5d00e7e4338e86cd01e544987d` |
| ELF type | `ET_EXEC` | `ET_DYN`, position independent | `ET_DYN`, position independent |
| stripped | no | yes | yes |
| highest glibc symbol required | `GLIBC_2.25` | `GLIBC_2.39` | `GLIBC_2.39` |
| highest libstdc++ symbol required | `GLIBCXX_3.4.22` | `GLIBCXX_3.4.32` | `GLIBCXX_3.4.32` |
| `DT_RUNPATH` | none | `/usr/lib/llvm-21/lib` | `/usr/lib/llvm-21/lib` |
| rebuildable from this repo | no, but it is a stock release | no, closed source | no, closed source |

Full sha256 values are in `bin/SHA256SUMS`. Check them with `cd bin && sha256sum -c SHA256SUMS`. The container build runs the same check.

`umbraNaive` and `umbraOurs` are stripped release builds. The build ids are the ones the linker wrote, so they identify the exact builds used for the paper. Stripping removes symbol and debug sections only. Code and data are untouched, and the results check in `docker/` confirms that the shipped files give the same answers as the originals on every query.

## `duckdb`

A stock DuckDB release build, `v1.4.4 (Andium) 6ddac802ff`, MIT licensed and unmodified. You can get the same binary from https://github.com/duckdb/duckdb at tag `v1.4.4` instead of trusting this repository. It needs only glibc 2.25 and libstdc++, so it runs on any current Linux.

## `umbraNaive` and `umbraOurs`

Both are builds of Umbra, which is closed source. `umbraNaive` evaluates `LIKE` joins and filters the straightforward way. `umbraOurs` contains the techniques the paper describes. The algorithmic core of those techniques is published as source in `src/` and tested in `test/`. The engine around it is not.

Both link against eighteen shared libraries. Five of them are recent versions that older distributions do not carry:

| the binary needs | Ubuntu 24.04 | Ubuntu 26.04 LTS |
| - | - | - |
| `libabsl_*.so.20260107` | `libabsl20220623t64` | `libabsl20260107` |
| `libboost_context.so.1.90.0` | 1.74, 1.83 | `libboost-context1.90.0` |
| `libthrift-0.22.0.so` | 0.19 | `libthrift-0.22.0` |
| `libre2.so.11` | `libre2-10` | `libre2-11` |
| `libLLVM.so.21.1` | up to 20 | `libllvm21`, in `/usr/lib/llvm-21/lib` |

Ubuntu 26.04 LTS ships every one of them at the exact soname, and LLVM sits at the path the `DT_RUNPATH` names. So `docker/Dockerfile` starts from `ubuntu:26.04`, pinned by digest, and installs the runtime libraries from the Ubuntu snapshot archive at a fixed date. The build fails if `ldd` reports any library as `not found`. No library is bundled or rebuilt, and every package comes from the stock Ubuntu archive.

On a bare Ubuntu 26.04 host the same package list works without docker:

```
sudo apt-get install libabsl20260107 libboost-context1.90.0 libthrift-0.22.0 \
  libre2-11 libllvm21 libsnappy1v5 liburing2 libjemalloc2 libssl3t64 \
  libzstd1 liblz4-1 libbrotli1 zlib1g
```

## Command line

```
umbraOurs [options] <dbfile> <queryfiles...>
  -createdb    create <dbfile> and run the query files against it
  -readonly    open <dbfile> read-only
```

With no database file it reads SQL from standard input. Session settings are plain statements: `\set mode jsonlines|csv|tabs|trash`, `\set parallel N`. For every statement it prints one timing line:

```
INFO:    exec: 1.234 s, comp: 0.012 s, ...
```

`exec` is execution time and `comp` is query compilation time. The harness records both and uses their sum as the end-to-end query time.
