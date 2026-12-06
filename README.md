<!-- SPDX-License-Identifier: Apache-2.0
     Created by mlevitin & Codex. -->

# mscpd

`mscpd` is a standalone HSC-compatible storage controller for OpenVMS. The
daemon serves storage over Ethernet from userspace and operates outside cluster
membership. Linux supports disks and tapes. NetBSD/amd64 supports file-image disks.

- The protocol stack includes NISCA, PPD path establishment, SCS services
  and data transfer, MSCP for disks, and TMSCP for tapes.
- Linux x86-64 is the primary build, runtime, and performance target. The
  same source supports little-endian and big-endian hosts. Previous hardware
  tests used a Raspberry Pi 2 (ARM) and a Power Mac G4 (32-bit big-endian
  PowerPC).
- OpenVMS VAX 7.3 and OpenVMS Alpha 8.4 have been tested together in the
  same cluster. Itanium 2 testing is pending.
- The YAML configuration supports multiple disk images, Linux block devices,
  read-only CD-ROM drives, and SCSI/FC tape drives. Tests covered concurrent
  VAX and Alpha writes to a shared Files-11 volume, sequential tape I/O, and
  connection recovery.

## Building and testing

### Toolchain requirements

| Purpose | Required tools and libraries |
| --- | --- |
| Native build | A C11 compiler such as GCC, the target's C library headers, POSIX threads, an assembler, a linker, and an archiver. Linux builds use Linux UAPI headers. NetBSD builds use the native BPF and network interface headers. The target must have 8-bit bytes and support 64-bit file offsets. |
| CMake build | CMake 3.16 or later and a build tool supported by the selected generator, such as GNU Make or Ninja. CTest is included with CMake. |
| Full test suite | A POSIX shell and standard command-line utilities, including `dd`, `grep`, `sed`, and `mktemp`. The Python tests and publication checks use Python 3 and Git. The Docker build uses Debian 12's Python 3.11. |
| Binary package | CPack, included with CMake. The build produces a gzip-compressed tar archive. The host needs systemd to use the supplied service unit. |
| Native build without CMake | A C11 compiler (`MSCPD_NATIVE_CC`, default `cc`), an archiver (`MSCPD_NATIVE_AR`, default `ar`), the same Linux headers and thread support, a POSIX shell, and standard utilities. `readelf` is optional for reporting the resulting ABI. |
| Container build | Docker Engine with BuildKit and the Docker Buildx plugin. Use the Docker Compose plugin for the Compose workflows. The Dockerfile installs the native tools inside its Debian 12 image. |
| PPC32 cross-build | `powerpc-linux-gnu-gcc`, the PowerPC GNU binutils, and the 32-bit PowerPC glibc development sysroot with Linux headers. The Docker cross-build installs `gcc-powerpc-linux-gnu`, `binutils-powerpc-linux-gnu`, and `libc6-dev-powerpc-cross`. |

`libyaml` is bundled and built from source. On Debian, install the native
toolchain with `sudo apt-get install build-essential linux-libc-dev cmake python3 git`.

### Native build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
python3 -m unittest discover -s tests
```

On NetBSD/amd64, use the CMake build above. The storage tests create large
temporary files in `/tmp`. The NetBSD port was tested with an 8 GiB
temporary filesystem on NetBSD 11.1. See the [operations guide](docs/OPERATIONS.md#netbsd-file-image-disks)
for interface and device configuration.

On Linux systems without CMake, use `sh tools/test_native_cc.sh build/native-cc`.

### Docker build

- [Linux x64 build and run](compose.x64.yaml) builds a native package and can run the daemon on a Linux x64 host.
- [PowerPC package build](compose.powerpc.yaml) cross-compiles PPC32 big-endian artifacts.

See the [Compose guide](docs/COMPOSE.md) for both workflows and the x64 runtime configuration.

Run these commands from the repository root. Each builds from the committed
source tree. The default builder is the local Docker Engine.

```sh
git archive HEAD | docker buildx build --builder default --target test --load -t mscpd-build:test -
git archive HEAD | docker buildx build --builder default --target native-artifacts --output type=local,dest=dist/native -
git archive HEAD | docker buildx build --builder default --target powerpc-artifacts --output type=local,dest=dist/powerpc -
```

- `test` builds and runs the native CTest and Python suites inside Docker.
- `native-artifacts` runs the same tests and exports a native CPack TGZ.
- `powerpc-artifacts` cross-compiles and exports a PPC32 CPack TGZ. The build
  checks that the daemon is ELF32, big-endian, and PowerPC. The exported
  binary uses the Debian 12 PowerPC glibc sysroot. Verify compatibility
  with the target host's libc before installation.

The PowerPC target builds on a host running the container toolchain, for
example an amd64 Linux machine. It does not run the resulting binary.
Systemd, raw Ethernet access, and physical backends are exercised on the
Linux target host. See [Docker's multi-stage build documentation](https://docs.docker.com/build/building/multi-stage/).

## Documentation

- [Architecture and request lifecycle](docs/ARCHITECTURE.md)
- [Performance TODO and zero-copy plan](docs/TODO.md)
- [OpenVMS cluster locking, RMS tests, and the experimental Unix DLM client](docs/CLUSTER_LOCKING.md)
- [Complete YAML and CLI configuration reference](docs/CONFIGURATION.md)
- [Installation, operation, and troubleshooting](docs/OPERATIONS.md)
- [Compose builds and x64 runtime](docs/COMPOSE.md)

## Project history

Created by **mlevitin & Codex**. The project was developed with AI assistance
and tested on physical VAX and Alpha machines. For the fun of it, the primary
server was a **Power Mac G4** running 32-bit big-endian Linux.
See the [hardware diagram and retrospective](docs/HISTORY.md).

## License and contributions

`mscpd` is licensed under [Apache-2.0](LICENSE). The bundled `libyaml`
library retains its [MIT license](third_party/libyaml/License). See the
[project notice](NOTICE) for attribution.

After cloning, enable the pre-commit and pre-push checks with
`git config --local core.hooksPath .githooks`. The hooks require Python 3.
Bring reviewed changes into this branch one at a time. Examples use
placeholder identifiers, and protocol tests use synthetic vectors.
The hooks check commit contents against known patterns. Review all changes
before pushing, especially new test data.
