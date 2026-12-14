<!-- SPDX-License-Identifier: Apache-2.0
     Created by mlevitin & Codex. -->

# mscpd

### Bringing BSD and Linux into the OpenVMS Cluster

*Remember when you could sit down at any terminal in the machine room,
type `SHOW CLUSTER`, and see the whole family?*

**Now add a Unix machine to that picture.**

![SHOW CLUSTER with two OpenVMS nodes, NetBSD and Linux, all reporting MEMBER](docs/screenshots/show-cluster.svg)

*Four members, as seen from an OpenVMS node. The terminal views in this
README reproduce captured sessions with identifying details removed or
replaced.*

`mscpd` is an open-source implementation of DEC's cluster communication,
distributed locking and storage protocols for BSD and Linux.

A Unix system can **join an existing OpenVMS Cluster as a native member**,
master lock resources for OpenVMS processes, contribute votes, watch a
quorum disk and take part in cluster recovery. It can also **serve disks
and tapes as an HSC-compatible controller**.

All over ordinary Ethernet. No CI adapters, proprietary storage controllers
or additional software on your OpenVMS nodes.

[Cluster membership](#native-openvms-cluster-membership) ·
[Storage](#hsc-compatible-storage-controller) ·
[HSC console](#remember-set-hosthsc) ·
[Build](#building-and-testing) · [Configuration](docs/CONFIGURATION.md)

## What can you do with it?

- Mount the same Files-11 volume on several OpenVMS nodes and let them
  read and write it concurrently.
- Give an OpenVMS node access to a disk image, a modern block device,
  a Fibre Channel LUN or a physical CD-ROM drive.
- Let OpenVMS [watch a quorum disk served by mscpd](docs/OPERATIONS.md#serving-a-quorum-disk)
  over a direct HSC50 path.
- Put a SCSI or Fibre Channel LTO drive on a Linux host and make it
  available to OpenVMS through TMSCP.
- Type `SET HOST/HSC` at a DCL prompt and inspect the controller.
- Have an OpenVMS process call `SYS$ENQ` on a resource mastered by NetBSD
  or Linux.
- Lose the resource master and watch the surviving members rebuild lock
  state and resume processing.

The executable has two independent roles. The packaged YAML service runs
the storage controller, which stays outside cluster membership. The
experimental [member profile](docs/CONFIGURATION.md#native-cluster-member-options)
runs as a separate process with its own cluster identity.

## Native OpenVMS Cluster membership

### Connection Manager

A Unix member can join a running cluster, coordinate the admission of
another node and participate in cluster state transitions. It tracks
membership and node incarnations, contributes votes and takes part in
reconfiguration when a member leaves. Exclusion can restart the member
process without rebooting the Unix host.

### Distributed Lock Manager

One of the defining features of a VMScluster is its Distributed Lock
Manager. Consider a single request for an exclusive lock. An OpenVMS
process can hold the lock, a Linux member can master the resource, and a
NetBSD member can keep the directory entry that tells the other nodes
where to find the master.

`mscpd` supports the following DLM operations and data structures.

- All six VMS lock modes — `NL`, `CR`, `CW`, `PR`, `PW` and `EX`.
- Lock acquisition, conversion and release, with granted, conversion
  and waiting queues.
- Distributed resource directories, resource mastering and remastering.
- Lock compatibility, distributed deadlock searches and lock value blocks.
- Recovery after losing a resource master, lock owner or waiter.

The built-in Unix lock operations exercise one named root resource per
process. A general-purpose Unix application API is planned. OpenVMS
applications continue to use their existing system services.

### Quorum disk support

A Unix member with a direct storage path can act as a quorum disk watcher.
It validates the disk, accesses the OpenVMS-managed `QUORUM.DAT` file and
coordinates with the other watchers. The cluster accounts for node votes
and disk votes independently.

### A little experiment

An OpenVMS process is waiting for an exclusive lock. A Linux member
masters the resource, holds the lock and is the only active quorum disk
watcher.

Disconnect its disk. Leave Ethernet up.

The cluster now has two votes and needs three. Ask the Linux member to
release the lock. The OpenVMS process keeps waiting.

Reconnect the disk.

Quorum returns. The waiting process acquires the lock exactly once and
reads all 16 bytes of the lock value block written by Linux.

We repeated the experiment with NetBSD.

**It worked on both.**

[Read the lock and quorum recovery results](docs/CLUSTER_LOCKING.md#unix-as-a-quorum-disk-watcher)

## HSC-compatible storage controller

For many installations the most useful feature is considerably simpler.

**Give an old VMS node access to modern storage.**

![SHOW DEVICE on OpenVMS with three online disks and a generic SCSI tape drive](docs/screenshots/show-device.svg)

*One controller, four devices. DUA1 was a disk image, DUA7 a Fibre
Channel LUN, DUA9 a physical CD-ROM and MKB0 a physical LTO drive.*

### Disk storage — MSCP

Mix up to eight devices in one controller configuration. OpenVMS uses
its standard drivers and retains responsibility for Files-11, XQP, RMS
and coordination between nodes.

| Storage backend | Linux | NetBSD/amd64 |
| --- | :---: | :---: |
| Disk images | Yes | Yes |
| Block devices, including Fibre Channel LUNs | Yes | — |
| Physical CD-ROM drives, read-only | Yes | — |
| SCSI and Fibre Channel tape drives | Yes | — |

Choose [native HSC50 or EMULA disk addressing](docs/CONFIGURATION.md#disk-profiles).
OpenVMS sees the capacity of the backing disk in 512-byte blocks. Geometry
adjusts per unit, so a large FC LUN and a small image can share a controller.
On HSC50, choose [RA81, RA82, RA90 or RA92](docs/CONFIGURATION.md#drive-profiles)
per disk to see the model and geometry in `SHOW DEVICE/FULL`. A size mismatch
warns and preserves the full disk as generic DU media.
The storage device or array handles physical bad blocks.

Each disk has one ordered command queue shared by its clients and an
independent worker. The controller accepts READ, WRITE and COMPARE HOST DATA
commands up to 16 MiB, using at most 1 MiB of disk data buffer per command.
Up to 16 ready writes of 1 MiB or less can share one synchronization.
Larger writes run individually and synchronize each chunk before requesting
the next. The client receives one completion per command.

MSCP READ and WRITE support the compare modifier. By default, the
controller retries a mismatch once and can send Compare Error log
datagrams to subscribed clients. COMPARE HOST DATA checks a host buffer
against the disk without writing to either one. [Disk command handling](docs/ARCHITECTURE.md)

The offline [mscpd-ra81 utility](docs/RA81_RCT.md#offline-conversion)
imports, checks and exports RA81 images with replacement tables.
It can [repair one damaged table copy](docs/RA81_RCT.md#recovering-one-damaged-rct-copy)
from three verified copies. The extended image format is not yet a daemon backend.

### Tape storage — TMSCP

An OpenVMS node can read and write records, write file marks, position
the tape and rewind a physical drive attached to Linux. Each drive has
one owner at a time. Tests covered ownership transfer between nodes and
recovery after interrupted operations.

### Remember SET HOST/HSC?

So do we.

![An OpenVMS SET HOST/HSC session listing two available disk units with SHOW DISKS](docs/screenshots/hsc-console.svg)

Enable `controller.console` to connect from DCL through `MSCP$DUP`.
Use `SHOW SYSTEM`, `SHOW DISKS` and `SHOW CONNECTIONS` to inspect the controller.
Changing a CD? Dismount it on every host, swap discs and type
[`REFRESH DU9`](docs/OPERATIONS.md#changing-an-optical-disc) at the
`HSC>` prompt for optical unit 9. The controller reports the new capacity
without restarting or interrupting other units.

No browser required.

[Console setup, supported commands and limitations](docs/OPERATIONS.md#hsc-console)

## The protocol stack

```text
    Native cluster member                 HSC controller
  +----------------------------+  +---------------------------+
  | Connection Manager         |  | MSCP     Disks            |
  | Voting and quorum          |  | TMSCP    Tapes            |
  | DLM and resource directory |  | MSCP$DUP HSC console      |
  +----------------------------+--+---------------------------+
  |            System Communications Services (SCS)           |
  |      Connections, credits, messages and block transfers   |
  +-----------------------------------------------------------+
  |             Port-to-Port Driver Protocol (PPD)            |
  +-----------------------------------------------------------+
  |                  NISCA over Ethernet                      |
  +----------------------------+------------------------------+
  |      NetBSD / BPF          |     Linux / AF_PACKET        |
  +----------------------------+------------------------------+
```

The implementation runs in userspace and is written in portable C11.
Explicit wire encoding keeps the protocol independent of host byte order.

## Tested systems

| Platform | What we tested |
| --- | --- |
| OpenVMS VAX 7.3 | Physical DEC 4000/90 VAX workstation for storage and an emulated VAX for cluster recovery, RMS and console tests. |
| OpenVMS Alpha 8.3 | Emulated cluster membership, DLM recovery, RMS and console tests. |
| OpenVMS Alpha 8.4 | Physical AlphaServer DS10 for shared storage and tape. Console access was also tested on 8.4-2L2. |
| Linux x86-64 | Primary build, runtime and performance target. Storage, cluster membership, DLM and quorum disk watching. |
| NetBSD/amd64 | File-image disks, cluster membership, DLM and quorum disk watching. |
| Linux on ARM and PowerPC | Storage interoperability on a Raspberry Pi 2 and a 32-bit big-endian Power Mac G4. |

Other OpenVMS platforms remain unverified. Itanium testing is planned.

### Beyond SHOW CLUSTER

Physical OpenVMS nodes mounted the same Files-11 volume, wrote to it
concurrently and verified each other's writes. The [RMS tests](docs/CLUSTER_LOCKING.md)
exercised contention for the same indexed record on two emulated OpenVMS nodes.

The four-member virtual cluster passed **14 recovery scenarios in 16
attempts**. They covered quorum loss, reconnection, exclusion, rejoining,
directory reconstruction and loss of a lock owner, waiter or master.
Two guest faults remain under investigation. The [recovery report](docs/CLUSTER_LOCKING.md#four-member-recovery-tests)
records both failures and the successful reruns.

## Why?

Because some of us still remember what a computer cluster was supposed
to look like.

DEC built an environment where machines of different generations could
share storage, coordinate access to individual records and recover from
failures together. Decades later, much of that architecture remains
remarkably elegant.

We wanted to see whether a modern Unix machine could become a part of it.

It turns out it can.

### About that Power Mac...

For the fun of it, our original primary storage controller was a
**Power Mac G4 Digital Audio** running 32-bit, big-endian Linux.

At one point, a Macintosh was serving disks and a physical Fibre Channel
LTO drive to a VAX and an AlphaServer using DEC storage protocols
over Ethernet.

Somewhere along the way, this also became a rather effective test of
byte-order portability.

Created by **mlevitin & Codex** with AI assistance.
[Hardware diagram and project retrospective](docs/HISTORY.md)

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
- [Run the P01–P08 OpenVMS disk benchmark on two cluster members](docs/BENCHMARK.md)
- [Performance TODO and zero-copy plan](docs/TODO.md)
- [Native DLM, quorum disk watching and OpenVMS RMS tests](docs/CLUSTER_LOCKING.md)
- [Complete YAML and CLI configuration reference](docs/CONFIGURATION.md)
- [Installation, operation, and troubleshooting](docs/OPERATIONS.md)
- [Compose builds and x64 runtime](docs/COMPOSE.md)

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
