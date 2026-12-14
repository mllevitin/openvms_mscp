<!-- SPDX-License-Identifier: Apache-2.0
     Created by mlevitin & Codex. -->

# Project history

**Created by mlevitin & Codex.** The project was developed with AI assistance
and tested against real OpenVMS machines. mlevitin set the project goals,
operated the hardware, and directed the acceptance tests. Codex helped turn
protocol observations into an implementation, repeatable tests, and
documentation. The first storage tests used physical machines. Later cluster recovery
tests also used emulated systems.

## A Power Mac G4, for the fun of it

We chose a **Power Mac G4 Digital Audio** as the primary `mscpd` machine
for the fun of running a new storage controller on a vintage Mac. It ran
Linux on 32-bit, big-endian PowerPC and served the disks and tape during
acceptance tests. That choice also gave us a demanding portability target.
The same C implementation had to handle the same Ethernet messages on the G4
and on little-endian Linux. A Raspberry Pi 2 provided a separate little-endian
test host.

## Hardware used for validation

The following diagram shows the roles in the mixed-device tests. It uses
hardware model names and omits site-specific addressing and identifiers.

```text
DEC 4000/90 VAX workstation            AlphaServer DS10
OpenVMS VAX 7.3                        OpenVMS Alpha 8.4
        |                                     |
        +------- OpenVMS cluster Ethernet ----+
                           |
                    Ethernet / NISCA
                           |
               Power Mac G4 Digital Audio
               Linux / 32-bit big-endian PowerPC
                         mscpd
                    /       |       \
              Disk image  IDE CD-ROM  Linux Fibre Channel devices
                                       |                 |
                                File-backed FC LUN   Physical LTO drive
```

The VAX and Alpha could use the same disk volume simultaneously. Each tape
unit had one owner at a time. OpenVMS handled Files-11. The G4 handled the
backing devices and storage protocol.

## Development milestones

1. **Establish the controller.** Work started with protocol observations and
   offline tests for Ethernet, NISCA, PPD, SCS, and the transfer engine.
   OpenVMS discovery and a successful read from a known image confirmed the
   complete path through the first read-only MSCP unit.
2. **Add writable disks and two clients.** The VAX and Alpha mounted one
   shared volume, wrote concurrently, and verified data written by the other
   node. Recovery tests covered disconnects and interrupted operations.
3. **Serve mixed media.** One daemon gained support for multiple disk images,
   Linux block devices, a read-only CD-ROM, and a physical LTO drive via
   TMSCP. Tests exercised tape reads, writes, file marks, and exclusive
   ownership handoff. A packaged systemd service loaded a multi-device YAML
   configuration.
4. **Test startup order.** With the controller already running, the Alpha's
   boot sequence exposed a discovery problem. The server gained limited
   recovery for that peer's path. A subsequent run restored disk and tape
   connections without restarting the daemon or interrupting the VAX.

## Retrospective

- **Endian portability is a design constraint.** Explicit byte-order codecs
  and bounds checks kept protocol parsing independent of the G4's CPU
  layout. Running the same code on physical PowerPC verified that the
  assumptions also held at runtime.
- **Discovery is only the first checkpoint.** A visible controller still
  needs a working service connection, unit enumeration, and data
  verification. Boot order and recovery deserved their own tests.
- **Disks and tape have different ownership rules.** Shared disk writes
  rely on the OpenVMS cluster's filesystem coordination. Tape positioning
  is stateful and the hardware has a single logical position. Recovery
  has to account for the possibility that a command already changed it.
- **AI shortened the iteration loop.** Codex helped write code and tests,
  and the physical machines provided the checks for compatibility. A
  passing local build was useful evidence at the build level. Live
  discovery and I/O established compatibility for the tested clients.

The current compatibility claims cover the tested VAX and Alpha releases.
Itanium 2 validation is planned. See [Architecture](ARCHITECTURE.md) for how
those results shaped the implementation.

## From storage controller to cluster member

The first shared-volume tests relied on OpenVMS to coordinate file and record
access. To test the distributed lock manager directly, we added a separate
Unix member profile. Linux and NetBSD could then take turns holding a lock
or mastering the same resource while an OpenVMS process waited.

A four-member test could distinguish three events that look similar to a
waiting application. A short outage preserved the lock. Losing an EX owner
invalidated the value. Losing the master required the survivors to rebuild
their copies and queues. The [recovery report](CLUSTER_LOCKING.md#four-member-recovery-tests)
documents those outcomes and the limits of the tests.
