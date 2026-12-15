<!-- SPDX-License-Identifier: Apache-2.0
     Created by mlevitin & Codex. -->

# Architecture

`mscpd` presents OpenVMS clients with an HSC-compatible storage controller
over Ethernet. The server host owns the backing storage. OpenVMS owns Files-11
metadata, mounts, and cluster-wide filesystem coordination. The daemon
participates as a storage endpoint and runs outside cluster membership.

The [disk profile](CONFIGURATION.md#disk-profiles) controls how OpenVMS
addresses a unit. File images and physical disks share the same MSCP
transfer path.

## Generic MSCP disks

OpenVMS learns the media ID and exact user block count from ONLINE.
GET UNIT STATUS (GTUNT) supplies geometry. Both controllers default to
DUX00 media. In HSC50 mode an exact [RA drive profile](CONFIGURATION.md#drive-profiles)
sets the media ID, model byte and geometry together before the first
connection. A mismatch selects the complete generic profile below.
The eight-byte HSC50 drive identifier uses disk class 2 and, for generic
disks, the historical model byte 5 (RA81). Its low 48 bits encode
the allocation class shifted left by 16 and the unit number. This identifies
the virtual drive slot. Changing the effective model can change the
identifier. A serial derived from that slot cannot detect a media swap.

The OpenVMS geometry has one byte each for sectors per track and tracks
per cylinder, and two bytes for cylinder count. For each generic unit select the
first row that satisfies `floor(last_lbn / blocks_per_cylinder) < 65535`.
The group count per cylinder is one.

| Sectors per track | Tracks per group | Blocks per cylinder |
| ---: | ---: | ---: |
| 128 | 32 | 4,096 |
| 128 | 64 | 8,192 |
| 128 | 128 | 16,384 |
| 128 | 255 | 32,640 |
| 255 | 255 | 65,025 |

Only the cylinder count rounds up. The last LBN stays at the end of the
backend. For 146 GB the second row gives 34,810 cylinders. Requests past
block 285,156,249 fail even though that last cylinder has unused positions.
The geometry representation reaches 4,261,413,375 blocks. Larger disks
fail validation. Client and filesystem limits may be lower.

In HSC50 mode STCON sets CF_REPLC. GTUNT, ONLINE and SET UNIT
CHARACTERISTICS set UF_REPLC and retain any write protection. The client
leaves physical defect handling to the storage stack. The drive or array
owns physical spares and remapping. No replacement sectors or RCT copies
are exposed to the host. A file image inherits the guarantees of its
underlying storage. An I/O error still reaches the MSCP error path and
never triggers a guessed remap. The [offline RA81 tool](RA81_RCT.md)
operates on a separate container format.

A WRITE with Suppress Error Recovery (SEREC) still waits for storage
synchronization. If a requested compare fails, the target reports the
mismatch without repeating the write. This is the path used by an
OpenVMS logical block write with IO$M_INHRETRY.

## Storage and membership profiles

The executable selects one role at startup. The packaged service uses the
HSC controller profile. The experimental Unix member profile connects to
`VMS$VAXcluster` over the same NISCA, PPD and SCS layers. Each role has
its own identity and process lifetime. A member can lose quorum while
other software on the same host continues running.

| Member component | Responsibility |
| --- | --- |
| [Connection Manager](../src/cluster/) | Negotiate SCS connections, stage membership changes, coordinate admission and advance recovery barriers. |
| [Resource directory](../src/cluster/directory_store.c) | Map a root resource to the member that arbitrates its locks. |
| [DLM](../src/dlm/) | Track process and master copies, schedule grants and conversions, search for deadlocks and restore surviving locks. |
| [Quorum disk I/O](../src/cluster/quorum_io.c) | Access the quorum file through a direct disk path outside the network loop. |

A directory node, a resource master and a lock holder can be three
different members. For example, after a failure the directory can redirect
a holder to a new master. The holder keeps its process lock ID and records
the new master lock ID. A pending request stays queued until granted.
See [master recovery](CLUSTER_LOCKING.md#loss-of-the-resource-master).

## Layers and responsibilities

| Layer | Implementation | Responsibility |
| --- | --- | --- |
| Ethernet | [`src/net/`](../src/net/) | Send and receive frames on the configured interface through Linux AF_PACKET or NetBSD BPF, then route them to transport peers. |
| NISCA | [`src/nisca/`](../src/nisca/) | Group discovery, channel establishment, acknowledgement, sequencing, retransmission, and timers. |
| PPD | [`src/net/active_main.c`](../src/net/active_main.c) and [`src/wire/scs.c`](../src/wire/scs.c) | Establish a path, exchange node identities and limits, and track the remote software incarnation. |
| SCS | [`src/scs/`](../src/scs/) and [`src/transfer/`](../src/transfer/) | Directory registration and queries, service connections, credits, and segmented block transfer. |
| MSCP and TMSCP | [`src/mscp/`](../src/mscp/) and [`src/tmscp/`](../src/tmscp/) | Track unit state and access, validate requests, dispatch I/O, and translate completion into protocol status. |
| DUP | [`src/dup/`](../src/dup/) | The optional `MSCP$DUP` server and the HSC console program it runs. |
| Local storage | [`src/storage/`](../src/storage/), [`src/tape/`](../src/tape/), and [`src/daemon/`](../src/daemon/) | Open and claim backends, check identity and capacity, perform I/O, and notify the event loop of completions. |

The [wire codecs](../src/wire/) use explicit byte-order helpers, fixed-width
integers, and checked bounds. The server and OpenVMS clients may have different CPU byte
orders and ABIs. Frame parsing and serialization are independent of host
structure layout, pointer size, and alignment.

## Process and thread model

The installed unit launches two invocations in sequence. A short-lived
preflight process verifies the configuration, password file, and backends
before exiting. The long-running process opens its own descriptors and brings
the controller online. Both run under the same service account.

The active daemon runs one event loop and one worker thread per configured
backend. The event loop owns transport channels, SCS connections, credits,
command slots, and timers. It polls the Ethernet descriptor and worker notification
descriptors. Workers perform blocking file, block, optical, or tape I/O. Each
worker returns a typed completion through its queue and signals the event
loop through a pipe. The event loop alone sends protocol replies. A slow
backend can hold up its own queue while other backend workers continue.

Each disk has its own FIFO for ordered MSCP commands from all clients.
A writable disk can fetch the payloads of successive ordinary WRITE commands
for disjoint byte ranges concurrently. It submits ready writes in arrival
order across all clients. Overlapping ranges, comparison writes, READ, FLUSH,
ERASE and unit-state changes wait for earlier writes.

Successive ordinary reads on a writable disk can share the available execution slots
across online clients. The disk worker reads each request in order while
the event loop can still be transferring data for earlier reads. The next
WRITE, FLUSH, ERASE or unit-state change waits for the final transport
acknowledgements of those reads. Later reads stay behind that command.
A read with comparison also runs alone on a writable disk. If one disk
read faults the unit, the controller discards later worker results and
reports the number of bytes already acknowledged for a partial read.
An END already sent with the final data remains valid.
Read-only disks also support overlapping reads. When an execution slot
becomes available, the event loop visits ready disks in round-robin order. A disk waiting for
write data, durable storage completion, or a final ACK can be skipped.
GTCMD can report the status of a waiting command. ABORT can remove it
from the disk queue. Both look up the command in its client connection.

`COMPARE HOST DATA` (opcode 0x20) requests the client buffer once, then
compares it with a fresh disk read. It runs on read-only and writable
disks. A difference returns Compare Error and the byte count preceding
the first difference. It causes no retry, error datagram or disk write.

`READ` and `COMPARE HOST DATA` accept Express Request (0x8000), Suppress
Error Correction (0x0200) and Suppress Error Recovery (0x0100). Express
requests retain disk queue order. The controller performs no software
ECC correction and cannot disable correction inside the drive. Suppressing
recovery disables the controller's comparison retry on a verified READ.
A subscribed client still receives one final event on a failed verification.

For `WRITE` with `MD_COMP`, the controller fetches the client buffer, writes
the data and waits for durable completion. It then requests the same client
range again and compares those bytes with a fresh read of the disk. The
request keeps its place in the disk queue through verification. A mismatch
retries the entire write once, including both host transfers. A second
mismatch returns Compare Error for that command. An ordinary write completes
after durable storage, with a single host transfer.

For each failed verification attempt on a compare READ or WRITE, a client can
receive an MSCP Compare Error event as an SCS application datagram. STCON
flags select events independently on each disk connection. CF.THIS (0x10)
selects the client's own commands, and CF.OTH (0x20) selects commands from
other clients. Both are initially clear. Datagrams consume no sequential
message credits. The first failed attempt sets Operation Continuing while a
retry is pending. A second mismatch ends the retry sequence.

Each event has one 16-bit sequence number across recipients. The first
datagram sent to each peer after controller startup carries Sequence Number
Reset. Reconnecting the disk service preserves the event sequence. The
issuing client's END carries EF.LOG and the number of its last generated
datagram when it subscribed. An observer receives a zero command reference.

The Disk Transfer Errors record reports the first differing block. Its
header code has 28 bits for the LBN. For a larger LBN, mscpd reports its
verification failure in the Controller Errors format. In that format,
mscpd puts the unit number at byte 22 and the full LBN at byte 24 of the
record, both little-endian, in the controller-dependent data.

Each channel schedules ready disk reads, tape sends and DUP console output
in round-robin order, one data segment per turn. Even a one-frame window
resumes after the last sender when an ACK arrives. Larger windows reserve
one position for control traffic. A retransmission reuses its original
sequence number and leaves the next sender unchanged. A new channel starts
a fresh rotation.

For an outgoing disk, tape or console data segment the transport lends
the encoder a free retransmission slot for the duration of one call.
The encoder copies the payload once from the worker or console buffer,
placing it after the headers and any final SCS message. Only a successful
build consumes a sequence number. The packet socket or BPF descriptor
sends directly from that slot. Until acknowledgement or channel teardown
the cache owns the complete frame, even if the command is cancelled.
A retry refreshes the transport header and preserves the original PPC
bytes. Each active channel has 31 transmit slots of 2,048 bytes each.
No worker buffer is pinned by the retransmission cache.

The client grants SCS credits for traffic in the reply direction. When a
client runs out of reply credits or the transport transmit cache fills,
the event loop holds disk output for that connection. A new credit grant
or transport acknowledgement resumes delivery. This queue grows only while
output is waiting and is bounded by the credits granted to the connection.
Disconnecting discards its pending output.

A standalone NISCA acknowledgement needs no SCS credit or transmit slot.
If the Linux packet socket or NetBSD BPF descriptor would block, the peer
arms its existing delayed ACK timer. Further arrivals advance the cumulative
acknowledgement without postponing the retry. The timer rebuilds the ACK
from current receive state. A channel reset discards it. Persistent pressure
exhausts the peer's retransmission budget and requests channel closure.
A blocked retransmission stays in its original cache slot on its existing
retry schedule. The packet layer retries one interrupted system call inline.
Short writes and permanent errors still report failure.

The passive diagnostic executable decodes observed Ethernet frames without
advertising a controller. The wire decoder works on supplied byte vectors
without opening an Ethernet interface.

## Controller and connection lifecycle

1. Load YAML and derive the authorization value from the configured password
   file. Open the selected Ethernet interface, resolve the logical controller
   identity, and initialize the configured storage units and workers.
2. Send NISCA group announcements. Valid traffic is associated with a bounded
   peer pool. NISCA establishes a channel and PPD confirms the path and
   remote SCS identity. Channel state and remote node identity are kept
   separately so a node can reconnect.
3. Answer SCS directory queries for the enabled disk and tape services. The
   client opens its service connection and enumerates units. The target
   processes unit status, online, and access commands before normal data I/O.
4. On disconnect, retire the old connection generation and its transfers.
   Completions belonging to an old generation may release their resources
   without completing a request on a new path.

The default dynamic profile keeps known node identities for the lifetime of
the process. An accepted change of a peer's Ethernet address can reopen its
path without creating another node identity. When a directory response
advertises a service and the corresponding connection fails to appear, the
controller can retry that peer's path once per remote PPD incarnation. The
current policy uses a 90-second timer and waits for the daemon to become idle.

If a client finds a service in the SCS directory but never connects, the
discovery timer can restart that client's channel once. It waits for the
client's pending output, unacknowledged frames, active transfers, disk and
tape commands, buffers still held by workers, and console media refresh to
finish. Work on another channel cannot keep the stalled channel waiting.
Shutdown still drains work across the entire controller.

## Data and completion paths

```text
OpenVMS client
  Ethernet / NISCA / PPD / SCS
    MSCP disk target  -> per-device worker -> image, block device, or CD-ROM
    TMSCP tape target -> per-device worker -> non-rewinding tape device
```

**Disk command size.** READ, WRITE and COMPARE HOST DATA accept up to 16 MiB.
The target checks the entire disk range and host buffer offset before I/O.
A command keeps one request slot, one command reference and one buffer of
at most 1 MiB. Each chunk advances both offsets. Only the final plain READ
transfer carries the END. A verified transfer compares each chunk before
advancing and retries a mismatch on that chunk alone. The reported mismatch
offset counts bytes from the start of the command. The 16 MiB limit is a
server capability. The EMULA STCON reply still omits MAXBCNT, so a client
may issue much smaller commands.

**Disk reads.** The target validates the unit, access state, byte count, and
logical block range. The backend reads the requested bytes. The event loop
then sends the data through the SCS block-transfer engine and completes the
command. Request state and its buffer stay valid until the relevant
worker and transport stages are finished.

**Disk writes.** The target validates write access, requests the data from the
client, and waits for the receive transfer to finish. Only then does it submit
the local write. When the disk worker is available, the target takes the
ready prefix of the disk queue, up to sixteen ordinary writes of at most
1 MiB each. It does not wait for more writes to arrive. The worker writes
each range and synchronizes the file or block device once. Each client
receives its own successful end only after that synchronization.
A write or synchronization error fails the group
with zero confirmed bytes and takes the unit offline. Earlier writes may have
modified storage. A comparison write runs individually and verifies the data
after synchronization.

A larger WRITE runs alone on its disk. Each chunk completes a storage sync
before the controller requests the next chunk. Other disks can keep working.
On a write or sync failure the END counts only previously completed chunks.
ABORT stops further work once the current operation drains. Neither ABORT
nor disconnect rolls back data already written. A lost connection or reply
can leave the client uncertain whether the write reached storage. The
protocol path does not guarantee exactly-once execution or survival
through physical power loss.

**Tape operations.** Each tape unit has an exclusive owner because the drive
has one physical position. One worker serializes record I/O, file marks, and
position changes. Read data is returned through the same SCS transfer
machinery as disk data. A disconnect during an operation can leave position
or completion uncertain. In this case the daemon can require a restart
instead of repeating the operation automatically.

**Shared disks.** Multiple nodes in one cluster can use a disk unit. Access
state is tracked per host. The daemon retains one handle and worker per
backend. The clients coordinate updates to Files-11 through their own
cluster services.

## Resource ownership and errors

- YAML permits eight devices total and up to eight peer slots. The controller
  grants each disk connection `controller.mscp_credits` incoming SCS credits
  (default 8). It reserves space for that many command headers per configured
  peer. With the default grant, two clients can have sixteen disk commands
  awaiting replies. A READ whose end message has been committed can still
  occupy an execution slot until its final transport ACK. Waiting commands
  consume no I/O buffers. The disk target has sixteen execution slots, and
  the tape target has eight. The controller has 32 disk I/O buffer slots,
  including buffers a worker still owns after disconnect. Each disk worker
  can track up to 32 jobs through completion; a tape worker can track four. A peer serving both disk and tape has
  transfer descriptors for both sets of execution slots. Each active transfer
  can register up to 1 MiB of data.
- Requests, SCS connections, and transfers carry generation information
  to reject stale completions. An in-flight worker keeps its buffer until
  it returns, even when the remote request has been retired.
- File images use an exclusive cooperative lock. Fixed block devices use
  an exclusive open and check capacity and device identity. Arrange exclusive
  use at the host level, including by other programs that ignore locks.
- Linux optical drives with no disc or an open tray have zero addressable
  blocks. The daemon keeps the exclusive device descriptor and advertises
  the drive in GET UNIT STATUS. ONLINE reports OFFLINE with the no-volume
  subcode. A missing device or a failing status query still fails startup.
  A capacity of zero on a drive reporting a loaded disc is invalid.
- The optical backend checks the medium before and after reading. A detected
  change invalidates the result. Existing claims on that disc must be released
  by AVAILABLE or disconnect before the server can accept a new disc.
- The [`REFRESH DUn` console command](OPERATIONS.md#changing-an-optical-disc)
  addresses one configured optical unit. The event loop checks host claims,
  queued and running requests, worker jobs and outstanding transfer buffers.
  It takes the unit offline before submitting the check to its own worker.
  While the worker runs, ONLINE reports no volume. The network loop keeps
  servicing other drives.
- The worker retains the exclusive descriptor and lock. A brief second
  read-only open lets Linux revalidate the device capacity and cached blocks.
  The worker checks device identity and rejects a further media change during
  inspection. A successful check publishes the new size and geometry together.
  A failed check leaves the unit offline. Changing the device itself can
  require a daemon restart.
- Each submitted check has an ID. The completion updates the drive even if the
  operator has disconnected. Only the console session holding that ID gets
  the reply. A reconnect cannot collect another session's response.
- The main loop runs periodic transport and transfer checks. When stopping
  it attempts to drain pending work, closes paths, joins device workers,
  then releases their backends. A blocked kernel I/O can outlast the
  network drain timer. See [stopping and maintenance](OPERATIONS.md#stopping-and-maintenance).

The module boundaries allow tests to substitute time, frame delivery, and
backend results independently. The automated suite covers codecs, state
machines, storage operations, mixed backends, and service configuration.
Compatibility with a particular OpenVMS release also depends on live
discovery and I/O on that client. The [README](../README.md) lists tested
client platforms.
The [project history](HISTORY.md) describes the hardware tests and the
decisions that shaped this design.
