<!-- SPDX-License-Identifier: Apache-2.0
     Created by mlevitin & Codex. -->

# mscpd

`mscpd` is a standalone HSC-compatible storage controller for BSD and Linux.
NetBSD/amd64 and Linux hosts can serve disks to OpenVMS Cluster nodes over
Ethernet. Linux hosts can also serve tape drives. The protocol stack includes
NISCA, PPD path establishment, SCS connections and block transfers, MSCP for
disks, and TMSCP for tapes. The controller operates outside cluster membership.

## Platforms and storage

| Role | Support |
| --- | --- |
| Linux server | x86-64 is the primary build, runtime, and performance target. Backends include file images, Linux block devices (including Fibre Channel LUNs), read-only CD-ROM drives, and SCSI or Fibre Channel tape drives. |
| NetBSD server | NetBSD/amd64 serves file-image disks over Ethernet using BPF. See the [NetBSD setup guide](docs/OPERATIONS.md#netbsd-file-image-disks). |
| OpenVMS clients | Physical VAX/VMS 7.3 and OpenVMS Alpha 8.4 nodes mounted the same Files-11 volume and verified each other's writes. Tests also covered tape I/O and connection recovery. Itanium testing is pending. |

The controller uses the same wire format on little-endian and big-endian hosts.
Hardware tests covered both byte orders on Linux with a Raspberry Pi 2 and a
32-bit Power Mac G4.

## Controller features

- Configure up to eight devices per controller in YAML. OpenVMS manages
  Files-11 and coordinates shared access through its own lock manager.
- Each disk has an ordered command queue shared by its clients. Each backend
  has its own worker. Up to 16 ready ordinary writes to one disk can share
  one storage synchronization. Each command completes individually after
  synchronization succeeds.
- MSCP READ and WRITE support the compare modifier. The controller retries
  a mismatch once and can send Compare Error log datagrams to clients that
  request them. [Disk command handling](docs/ARCHITECTURE.md)
- Enable `controller.console` to use `SET HOST/HSC` over `MSCP$DUP`. The
  read-only console provides commands such as `SHOW DISKS` and
  `SHOW CONNECTIONS`. Console access was tested on OpenVMS Alpha 8.4-2L2.
  [Supported commands and setup](docs/OPERATIONS.md#hsc-console)

## Native OpenVMS Cluster participation

The same executable has a separate, experimental cluster member profile for
**NetBSD/amd64 and Linux x86-64**. It joins an existing OpenVMS Cluster over
SCS, can coordinate admission, and participates in the native distributed
lock manager (DLM). A member can hold or master a named lock, manage waiters,
and recover its lock state when another member leaves. It can contribute
node votes and watch a quorum disk through a direct storage path.

Four-node tests with VAX/VMS 7.3 and OpenVMS Alpha 8.3 covered quorum loss,
reconnection, exclusion, rejoining and resource master failure. The built-in
lock probes exercise one named root per process. A general Unix application
API remains out of scope for this version.

The packaged YAML service runs the storage controller. To experiment with
membership, use a separate process with its own cluster identity. Start with
the [member options](docs/CONFIGURATION.md#native-cluster-member-options)
and [recovery tests](docs/CLUSTER_LOCKING.md#four-member-recovery-tests).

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
(cd build && ctest --output-on-failure)
python3 -m unittest discover -s tests
```

On NetBSD/amd64, use the CMake build above. The storage tests create large
temporary files in `/tmp`. The NetBSD port was tested with an 8 GiB
temporary filesystem on NetBSD 11.1. See the [operations guide](docs/OPERATIONS.md#netbsd-file-image-disks)
for interface and device configuration.

On Linux systems without CMake, use `sh tools/test_native_cc.sh build/native-cc`.

### Validate an example configuration

From the repository root, run the freshly built daemon against the
[example configuration](configs/mscpd-service.yaml.example). This checks
the YAML before opening the network, password file, or backing devices.

```sh
./build/mscpd-nisca-active --config "$PWD/configs/mscpd-service.yaml.example" --validate-config-only
```

See the [operations guide](docs/OPERATIONS.md) to configure and start the service.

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
- [Native DLM, quorum disk watching and OpenVMS RMS tests](docs/CLUSTER_LOCKING.md)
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
