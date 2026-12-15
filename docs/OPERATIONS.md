<!-- SPDX-License-Identifier: Apache-2.0
     Created by mlevitin & Codex. -->

# Operations guide

## Choosing a role

Use the packaged service to serve disks or tapes. OpenVMS clients coordinate
their own shared access. The service requires no DLM configuration.

For native participation, start a separate instance with the
[Unix member options](CONFIGURATION.md#native-cluster-member-options).
Check its identity and the cluster's vote configuration before joining.
A cluster admission changes membership even when the new node has zero votes.
Enable the quorum disk watcher only after verifying the shared device,
the quorum file location and the intended vote count. The watcher writes
to the device.

Check `SHOW CLUSTER` from two OpenVMS members. Compare `CLUSTER_VOTES`,
`CLUSTER_QUORUM` and `CLUSTER_EVOTES` with `F$GETSYI`. For a lock test,
verify the waiting client's completion status and value block as well.
After release, the member can wait for a cumulative acknowledgement
from an idle master. See [orderly exit](CLUSTER_LOCKING.md#cm-acknowledgments-and-orderly-exit).

When quorum is lost the participant defers lock operations that require
quorum. Other host processes continue to run. Explicit exclusion can
restart the participant with a fresh incarnation. Verify membership
again before starting another test.

## Build and install

Use a C11 toolchain and POSIX threads. Linux builds use Linux UAPI headers.
NetBSD builds use the native BPF and interface headers.
The build requires 8-bit bytes and 64-bit file offsets. CMake 3.16 or newer
builds the daemon, the passive diagnostic tool, and the offline wire decoder.
The source tree includes the YAML parser.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build --parallel
ctest --test-dir build --output-on-failure
python3 -m unittest discover -s tests
DESTDIR="$PWD/build/stage" cmake --install build
```

Inspect the staging tree before installing its contents on a host. It
contains the binaries, systemd unit, sysusers and tmpfiles definitions,
configuration examples, and documentation. Build a binary TGZ with
`cpack --config build/CPackConfig.cmake -B dist`. On a Linux system without CMake,
use `sh tools/test_native_cc.sh build/native-cc`, then
`sh tools/stage_fallback_install.sh build/native-cc "$PWD/build/stage" /usr`.
The [README](../README.md#toolchain-requirements) lists all build tools and
the [Docker build targets](../README.md#docker-build) for native testing
and PPC32 big-endian package export.
See [Docker Compose](COMPOSE.md) to export a package or run the x64 service in a container.

## NetBSD file-image disks

On NetBSD/amd64, configure the cluster Ethernet interface by name (for
example, `wm0`) and each disk with `service: mscp` and `backend.type` set to `file-image`.
The daemon opens `/dev/bpf` for reading and writing. Its account also needs
access to the cluster password file and to each image in its configured
access mode.

BPF puts the selected interface in promiscuous mode while the descriptor
is open. A kernel filter selects NISCA frames for the interface MAC or the
configured cluster group. NetBSD releases the descriptor's promiscuous
mode reference when the process exits, including after an abnormal exit.

Use the CMake binaries directly on NetBSD. With your configured images
and password file in place, run the preflight and then start the daemon.

```sh
mscpd-nisca-active --config /etc/mscpd/mscpd.yaml --preflight-config
mscpd-nisca-active --config /etc/mscpd/mscpd.yaml
```

Physical block, optical and tape backends and the packaged systemd service
are Linux features.

## Measure file-image reads and durable writes

Build the developer benchmark in Release mode and pass an existing absolute
directory on the filesystem you want to measure. It creates a new 32 MiB
temporary image, fills and synchronizes it, and removes it on normal exit.
Use a disk-backed filesystem for durability measurements.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target mscpd-profile-file
build/mscpd-profile-file /tmp > file-io.csv
build/mscpd-profile-file /tmp --worker > worker-io.csv
```

Each of three rounds reads cached data and overwrites sequential ranges with
512-byte, 4 KiB and 64 KiB requests. Group size 1 uses the synchronous path for a
single WRITE. Sizes 2, 4, 8 and 16 model requests already available
on one disk. Each command still performs its own write, and the whole group waits
for one successful `fdatasync`. The program reads back and compares every
written range outside the timed interval. This experiment exercises the
file-image backend directly by default. With `--worker`, writes pass through
the production disk worker, and the measurement includes queue submission,
wake-up and retrieval of all completion records. Both runs assume that all
payloads in each measured group are available.

Compute KiB/s as `commands * bytes * 1000000000 / (1024 * elapsed_ns)`.
The CSV includes measured syscall counts and time for `fstat` and
`fdatasync`. Timing these calls adds some overhead, especially to cached
reads. For writes, `group_p95_ns` is the 95th percentile from all requests in
a group being ready until synchronization completes. It excludes network
transfer and time spent waiting to collect a group. The read rows set this
column to zero. Compare the three rounds on the same host and filesystem.

### Mixed reads and writes on one file image

Run `ctest --test-dir build -V -R '^active-multipeer$'` to exercise two
in-process MSCP clients sharing a disk. Each client issues eight 4 KiB
commands per burst. The four access patterns include 25%, 50% and 75%
writes, with two different orderings at 50%. Both clients revisit the
same disk blocks. The test checks every returned byte, the connection
and command reference on each completion, restored credits and the final
image. Reads and writes use the disk worker and a temporary file.

The same test delays one client's final acknowledgement while the other
client issues a WRITE to the block both have just read. It verifies that
the next READ returns the replacement bytes. It also exercises ABORT
and disconnect with two active readers using the same command reference,
and checks that buffers, transfer slots and credits are released.

Each `mixed_disk` line reports the command order (`R` or `W`), completed
read and write counts, elapsed nanoseconds and a group histogram. For
example, `5:4` means that four synchronizations each covered five writes.
The time includes the simulated clients, transport processing and file I/O.
Physical Ethernet and OpenVMS client timing require a separate measurement.

## First configuration

1. Install the staged files or binary package. If your packaging workflow
   does not apply the shipped sysusers and tmpfiles definitions, apply them
   with `sudo systemd-sysusers mscpd.conf` and
   `sudo systemd-tmpfiles --create mscpd.conf`. The unit expects the
   `mscpd` account and the supplementary groups `disk`, `cdrom`,
   and `tape` to exist.
2. Use the [service configuration example](../configs/mscpd-service.yaml.example)
   to create `/etc/mscpd/mscpd.yaml`. Set the cluster Ethernet interface,
   group, controller name, and allocation class. Review the
   [configuration reference](CONFIGURATION.md) for the supported fields.
3. Prepare a dedicated file image with known contents or an explicitly
   selected device. Start in read-only mode. Verify that no other daemon,
   mount, or storage service owns the backend. The example names two images,
   so either supply both or remove the second entry.
4. Install the cluster password file at the path selected in the YAML
   configuration. Use mode `0600` and give ownership to `mscpd`. For an
   initial install from an administrator-controlled local file, use
   `sudo install -o mscpd -g mscpd -m 0600 /secure/cluster-password /etc/mscpd/cluster-password`.
   Keep secret values out of command-line arguments and shared logs.
5. Verify that the service account can traverse the configuration and image
   directories and open the selected backends. Group permissions for physical
   devices still have to allow the requested operation. The unit grants
   `CAP_NET_RAW` to the service and limits network sockets to AF_PACKET.

Use a trusted cluster Ethernet segment. Before enabling a newly configured
controller, check for identity and unit-name collisions in the cluster.

## Validate and start

With the programs installed under `/usr/sbin`, run these commands after
installing the configuration and storage:

```sh
sudo -u mscpd /usr/sbin/mscpd-nisca-active --config /etc/mscpd/mscpd.yaml --validate-config-only
sudo -u mscpd /usr/sbin/mscpd-nisca-active --config /etc/mscpd/mscpd.yaml --preflight-config
sudo systemctl daemon-reload
sudo systemctl start mscpd.service
sudo systemctl status mscpd.service
journalctl -u mscpd.service -b
```

The first diagnostic validates configuration syntax and supported fields.
The second checks the password file and attempts to open each backend
without opening the network. On failure, stderr identifies the check and
the configured path. For example, a missing password file reports the
failed open and the operating system error. The password itself is never
printed. A busy image may fail its exclusive lock before the duplicate
device check runs.
The service repeats preflight before launch
with a 15-second readiness window. It retries eligible transient failures,
such as a missing or busy block device, within that window. The direct
preflight command checks host permissions. The packaged preflight also
runs within the unit's systemd restrictions.

From OpenVMS, use `SHOW CLUSTER` and `SHOW DEVICE/FULL` to confirm discovery
and that the expected MSCP or TMSCP unit belongs to the controller. Start
with a controlled read from a known volume. Once the expected controller is
visible and I/O works, enable startup if desired with
`sudo systemctl enable mscpd.service`.

## Enabling writes

Set `access: read-write` only for the intended unit and use media dedicated
to the cluster. The default unit mounts `/var/lib/mscpd` read-only inside its
systemd sandbox. For writable files in that directory, review the
[example drop-in](../packaging/mscpd-write.conf.example) and place it under
`/etc/systemd/system/mscpd.service.d/`. The example keeps `/etc/mscpd`
read-only and opens `/var/lib/mscpd` for writes, subject to its ordinary
Linux permissions. Reload systemd and apply the change using the stop and
start procedure below. An optical backend always remains read-only.

The Linux optical drive can start with its tray open or empty. In this
state OpenVMS can list the drive as online while MOUNT reports
`%MOUNT-F-MEDOFL`. This means the controller is reachable and has no
volume available. A missing device path still fails preflight. See
[changing an optical disc](#changing-an-optical-disc) for the insertion procedure.

OpenVMS coordinates Files-11 access within the cluster. Keep the backing
storage unavailable to other writers. A file image's cooperative lock
depends on other processes honoring it. A writable tape remains exclusive
to one OpenVMS owner at a time. See the [write completion path](ARCHITECTURE.md#data-and-completion-paths)
for the durability and recovery boundaries.

## Stopping and maintenance

1. Quiesce clients and dismount all affected units on OpenVMS.
2. Stop with `sudo systemctl stop mscpd.service`.
3. Check `systemctl status mscpd.service` and the journal. Verify that the
   daemon has exited and released its devices before copying an image,
   changing device mappings, or handing media to another process.
4. Make the configuration or storage changes, then validate, run preflight,
   start the service, and rediscover the same units from OpenVMS.

The daemon attempts a five-second network drain. The systemd unit allows
30 seconds for service stop, including cleanup. Blocked kernel I/O can
hold a worker beyond the network drain. Treat a timeout or cleanup error as
an incomplete stop. Inspect the kernel log and whether the daemon still owns
the device before touching the backend. Shutdown status alone may miss a
late cleanup error in the current implementation.

For a planned upgrade, keep a copy of the previous package and configuration,
quiesce the clients, and check the new build with preflight before opening
the volumes again. Copy or back up disk images only after confirming
the old process has released them. Recover uncertain writes or tape
position from the OpenVMS client and the media state.

## Serving a quorum disk

With `controller.profile: hsc50`, the daemon can provide the storage
path for an OpenVMS quorum disk. OpenVMS nodes act as the watchers and
manage `[000000]QUORUM.DAT`. The controller remains outside membership.
The separate [Unix watcher](CLUSTER_LOCKING.md#unix-as-a-quorum-disk-watcher)
options are unnecessary for this role. Never open the same backend with a
second writer.

Use a dedicated writable volume with a stable identity. Verify direct
access from each intended watcher. In `SHOW DEVICE/FULL`, check the host,
availability, allocation class and total blocks. A path through another
VMS node can give ordinary file access while the watcher stays remote.
Check the OpenVMS connection manager messages for local access on each
node. Keep the controller available before booting the watchers.

Follow the OpenVMS procedures for configuring DISK_QUORUM, QDSKVOTES
and EXPECTED_VOTES. Calculate the effect of losing the disk and its
controller before changing any votes. Preserve the original settings
and a boot path independent of the test disk. Let OpenVMS create and
initialize the quorum file. Never synthesize it on the server.

On each member, inspect the following values at DCL.

```text
$ SHOW CLUSTER
$ WRITE SYS$OUTPUT F$GETSYI("CLUSTER_VOTES")
$ WRITE SYS$OUTPUT F$GETSYI("CLUSTER_QUORUM")
$ WRITE SYS$OUTPUT F$GETSYI("CLUSTER_EVOTES")
```

### What was verified

Two virtual machines running OpenVMS VAX 7.3 and Alpha 8.3 used a
256 MiB file image on Linux x86-64. Each node had one vote. The disk
contributed one more. The two node votes alone could sustain quorum.
These counts describe this test configuration only.

| State | Votes | Quorum | Expected votes |
| --- | ---: | ---: | ---: |
| Before access to the quorum file (observed on VAX) | 2 | 2 | 3 |
| Both watchers using the disk | 3 | 2 | 3 |
| Controller stopped, disk host unavailable | 2 | 2 | 3 |
| Same controller and backing image back online | 3 | 2 | 3 |

The mounted volume remained attached during the interruption. The vote
returned without a manual remount. Both machines remained members.
This exercise verifies loss of a disk vote while the cluster retains
quorum. It does not demonstrate a freeze below quorum or physical FC
failover. Do not interrupt the only remaining quorum path on a live
production cluster to reproduce this test.

During initial preparation, INITIALIZE/NOERASE reported NOBADDATA on
the blank image. One Alpha MOUNT attempt reported ACCVIO before any
device operations were counted. Repeating the command succeeded.
The cause remains undetermined. Both nodes subsequently mounted the
volume with zero disk errors for the vote test.

## Offline RA81 maintenance

Use `mscpd-ra81 check IMAGE` for a read-only metadata check. If it reports
a bad RCT checksum, keep the image offline and preserve a full backup.
Follow the [recovery procedure](RA81_RCT.md#recovering-one-damaged-rct-copy)
before running `mscpd-ra81 recover IMAGE`. This command can rewrite sectors
of one RCT copy in place. It cannot resolve conflicting generations,
repair user data or finish an interrupted block replacement. Never supply
the extended image as a plain file-image disk.

## Verify COMPARE HOST DATA from OpenVMS

Copy [MSCP_COMPARE.C](../tests/openvms/mscp_compare.c) to a writable
OpenVMS directory. Choose an idle, foreign-mounted MSCP scratch disk
with at least 66 blocks. Use its device name in place of the example.

```text
$ CC MSCP_COMPARE.C
$ LINK MSCP_COMPARE.OBJ
$ MSCP_COMPARE :== $'F$ENVIRONMENT("DEFAULT")'MSCP_COMPARE.EXE
$ MSCP_COMPARE $1$DUA1:
```

The test reads 1,024 bytes at LBN 64, then uses `IO$_WRITECHECK` three
times. Only the local buffer changes. Expect a match, `SS$_DATACHECK`
with a count of 777, and another match after restoring the byte.
`RESULT=1` indicates success. The test passed on emulated OpenVMS VAX
7.3 and Alpha 8.3 with both read-only and writable images.

## HSC console

With `controller.console: true`, a VMS node can open the controller's
console the way it did on an HSC:

```
$ SET HOST/HSC HSC001
%HSCPAD-I-LOCPROGEXE, Local program executing - type ^\ to exit, ^Y for prompt
HSC> SHOW DISKS
```

Check `SHOW DEVICE FYA0` first. If the driver is absent, load it once per
boot using the command for your OpenVMS node.

| Tested system | DCL command |
| --- | --- |
| OpenVMS Alpha 8.3 | `MCR SYSMAN IO CONNECT FYA0/NOADAPTER/DRIVER=SYS$FYDRIVER` |
| OpenVMS VAX 7.3 | `MCR SYSGEN CONNECT FYA0/NOADAPTER/DRIVER=FYDRIVER` |

The console accepts `SHOW SYSTEM`, `SHOW DISKS`, `SHOW Dn`,
`SHOW CONNECTIONS`, `SHOW LINES`, `SHOW MEMORY`, `SHOW POOL`,
`SHOW REQUESTORS`, `SHOW SERVER CACHE` and `SHOW SERVER DISK`, in the
layout of the HSC V6.5 software user guide. An abbreviation must fit only
one SHOW command in the guide. `SHOW LINES` lists one pseudo-terminal per
open console session.
Ctrl/Y gives a new prompt and Ctrl/\ returns to VMS. Fields for hardware
the controller does not have, such as requestor, port, CI node number and
HSC memory, show `--`; `SHOW REQUESTORS` lists no requestors.

### Changing an optical disc

`REFRESH DUn` is an mscpd extension to the HSC console. It works with
both `cmdnas-hsc` and `hsc50` on Linux. Enabling `controller.console: true`
allows any user who can reach that console to request a refresh. With the
console disabled, accepting a different disc requires a planned service
restart. No signal or automatic scan accepts a new disc.

Use the MSCP unit number from YAML. For example, optical unit 9 on
controller HSC001 with allocation class 1 is `$1$DUA9:` at DCL and
`DU9` in the refresh command. Spell out `REFRESH` and use a decimal
number from 1 to 255. Leave off the allocation class, the A and the
trailing colon. The command accepts either case.

1. Dismount the volume on **every** host using the drive. If the tray
   was empty at startup, skip this step. Wait for I/O to finish.
2. Exchange the disc at the drive and let it spin up. The console never
   ejects, loads, mounts, formats or writes a disc.
3. Connect from DCL, check the unit and request a refresh. Wait for the
   result before mounting. This example uses a 700-block test disc.

```text
$ DISMOUNT/NOUNLOAD $1$DUA9:
$ SET HOST/HSC HSC001
HSC> SHOW D9
HSC> REFRESH DU9
REFRESH-I DU9 ready, 700 blocks
HSC> SHOW D9
```

4. Exit with Ctrl/\. Mount the disc as appropriate for its format.
   For a read-only check of the size, use the following commands.

```text
$ MOUNT/FOREIGN/NOWRITE/NOASSIST $1$DUA9:
$ SHOW DEVICE/FULL $1$DUA9:
$ DISMOUNT/NOUNLOAD $1$DUA9:
```

| Console response | Meaning and action |
| --- | --- |
| `ready, N blocks` | The new disc is available. N counts 512-byte blocks. Mount it from OpenVMS. |
| `empty` | No disc or tray open. Insert a disc, then run the command again. |
| `busy` | A host still holds the unit or I/O is pending. Finish the dismount on all hosts and retry. The request is never queued for later. |
| `refresh already in progress` | This session already has a request pending. Wait for the result. |
| `media changed during check` | The drive reported another change. The unit stays offline. Wait for the medium to settle, verify the intended disc and retry. |
| `offline` or `refresh could not start` | Check the controller log, device path and drive status before retrying. Replacing the drive itself can require a restart. |
| `is not a configured optical drive` | Check the unit number and `backend.type`. Fixed disks and tapes cannot be refreshed this way. |

`SHOW DISKS` and `SHOW D9` report the controller's current state.
An empty or invalidated unit appears as `Offline`. After a successful
refresh the drive is `Available` until a host brings it `Online`.
OpenVMS can still list a reachable drive as online and retain the previous
block count after ejection. `MOUNT` then reports `%MOUNT-F-MEDOFL`.
Use the refresh result and check the size again after mounting.

If you replaced a loaded disc and tried to mount the replacement before
running `REFRESH`, the first read can return a media change and OpenVMS
can report `%MOUNT-F-DEVOFFLINE`. Verify that no host still has the old
volume mounted. Run `REFRESH DUn`, wait for `ready`, then mount again.
The device error count can retain the failed attempt. This recovery does
not require restarting the controller.

To reproduce the change test, repeat the sequence with a different-sized
disc and then two ISO 9660 discs of equal size but distinct volume IDs.
On a foreign-mounted ISO, `DUMP/BLOCKS=(START:64,END:64) $1$DUA9:`
shows the primary volume descriptor for a standard single-session image
with the primary descriptor at sector 16. Check the volume ID after each
swap. As a negative test, run `REFRESH DU9` from a second host while
the first still has the disc mounted. Expect `busy` and verify that the
first host still reads its original disc. Keep that disc in the drive
until all hosts have dismounted it.

### Console limitations

- Each host gets one console session; a second `SET HOST/HSC` from the
  same host is disconnected. A console fault ends that session only.
- Console access has been tested on OpenVMS Alpha 8.4-2L2 and on emulated
  OpenVMS Alpha 8.3 and VAX 7.3. The latter two ran `SHOW DISKS` and
  `SHOW CONNECTIONS`. OpenVMS x86-64 and simultaneous host sessions remain
  untested.
- Exit messages vary. On Alpha 8.4-2L2, Ctrl/\ produced `%HSCPAD-S-END`.
  When the emulator console sent Ctrl/\ followed by a carriage return,
  Alpha 8.3 and VAX 7.3 sometimes reported `DUPWRTERR` or `DUPRDERR`
  with `DEVINACT`, then `%HSCPAD-S-END` and returned to DCL. The
  cause of the extra diagnostics is still open.
- Other KMON and SETSHO commands (`SHOW TAPES`, `SHOW HOSTS`, `SET`,
  `RUN`, `DIRECT`) answer `KMON-F Invalid or Ambiguous Command`. Tape
  units do not appear in `SHOW DISKS`.
- `SHOW CONNECTIONS` lists disk, tape and console connections, not the
  `SCS$DIRECTORY` connection.

## Troubleshooting

| Symptom | Checks |
| --- | --- |
| Configuration rejected | Run `--validate-config-only` and inspect the reported field, line, or schema error. |
| Password or backend fails preflight | Check path, mode, directory traversal, device type, and ownership. If the direct check passes and the service fails, inspect the unit's sandbox and supplementary groups. |
| Service runs but the controller is absent | Check the selected interface, cluster group and password, the controller's identity, and available peer slots. Raw Ethernet access needs `CAP_NET_RAW`. |
| Controller is visible but a unit is absent | Check the configured service, unit number, allocation class, and OpenVMS SCS connection. Confirm that the intended unit opened at startup. |
| A write is rejected | Check the YAML access mode, Linux permissions, the systemd write drop-in when required, and physical write protection. |
| An optical disc changes | Dismount on all hosts and follow [the refresh procedure](#changing-an-optical-disc). |
| A drive disappears or its identity changes | Check the device path and Linux driver messages. Confirm the intended device and medium before restarting the daemon. |
| A tape command loses its connection | Check the tape owner and current media position. An interrupted motion or write can require restart and position recovery before normal I/O resumes. |

The active daemon logs commands, I/O completions, and operational events.
CMake Debug builds also trace individual NISCA frames, acknowledgements,
retransmissions, and SCS and transfer sends. Configure a diagnostic build
with `cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug`. For a
multi-configuration generator, select `--config Debug` at build time.
Other configurations and the native compiler fallback omit frame tracing
at preprocessing time. Use a Debug build for log-based ACK and
retransmission analysis. Preserve host-local logs for diagnosis. Review any capture
before sharing it, since wire traffic can include authorization fields and
storage data.
