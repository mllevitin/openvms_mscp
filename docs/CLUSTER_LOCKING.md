<!-- SPDX-License-Identifier: Apache-2.0
     Created by mlevitin & Codex. -->

# Native cluster membership and distributed locking

This guide covers two independent uses of cluster locking. OpenVMS
applications coordinate Files-11 access through RMS and XQP when the
storage server is a standalone HSC. A separate Unix member can participate
directly in the same lock domain using the Connection Manager and DLM.

- [OpenVMS record sharing](#running-the-first-same-record-test)
- [Unix member and lock probes](#native-dlm-membership-on-unix)
- [Directory placement](#resource-directory-placement) and [resource master failure](#loss-of-the-resource-master)
- [Four-member recovery tests](#four-member-recovery-tests)
- [Quorum disk watcher](#unix-as-a-quorum-disk-watcher)
- [Unix application API status](#deferred-unix-application-interface)

The indexed-file tests passed on emulated OpenVMS VAX 7.3 and Alpha 8.3.

## Who owns each resource?

OpenVMS XQP and RMS request locks from the OpenVMS distributed lock manager (DLM). The cluster member mastering a resource arbitrates incompatible requests. A standalone storage controller receives block requests. An application can hold a record lock while the controller sees no traffic at all. [OpenVMS Cluster Systems, §§2.6–2.8](https://docs.vmssoftware.com/vsi-openvms-cluster-systems/)

| Scenario | What requires coordination | Observable result |
| --- | --- | --- |
| RMS file sharing | A process opens a file for particular operations and grants other streams specific sharing rights. | Compatible opens succeed on both nodes. A conflicting open fails while the first is held and succeeds after close. |
| RMS record updates | Two streams open the same indexed or relative file for shared update and request incompatible access to the same key or relative record number. | A no-wait request reports a locked record. A waiting request obtains it after release and sees the preceding update. A different record can be updated while the first record remains locked when the chosen organization and access modes permit it. |
| RMS buckets and buffers | Different keys in an indexed file can occupy a common bucket. Insertions can split buckets. RMS coordinates bucket access and the validity of cached data across nodes. | Every inserted key and acknowledged update survives lookup from the other node and a close and reopen. Repeat with RMS global buffers enabled and disabled. |
| Files-11 metadata | XQP coordinates file access, directory changes, space allocation and cached file information. Two writers can contend here even when they use different files. | Concurrent creation, extension and rename within one directory leave the expected file identities, contents and lengths after reopen. Volume structure checks pass. |
| Application-defined resources | Cooperating programs can use a named lock for a database object, a shared sequence number, or election of a single worker. Applications using user-interlocked file sharing must supply their own coordination. | Compatible modes coexist, an incompatible request waits or fails as requested, and a waiting peer proceeds after release. A database's transaction and recovery guarantees require tests of that database. |
| Cluster services | Distributed queues use the DLM for notifications, device allocation coordinates ownership, and host-based volume shadowing uses it to coordinate a shadow set. | These are OpenVMS service workloads. Exercising them requires the relevant service or devices and has a separate acceptance criterion from RMS shared update. |
| Owner loss | Process rundown releases process-owned locks. Loss of a member can also require the surviving cluster to rebuild lock state. | A surviving waiter makes progress after rundown or cluster recovery. Previously confirmed data is readable. Loss of a storage path with both members alive is a separate case. |

RMS documents both the organization-specific sharing rules and options that deliberately bypass ordinary record locking. Use regular RMS locking for the record conflict tests. A user-interlocked sequential file, for example, leaves buffer and end-of-file coordination to the application. [Guide to OpenVMS File Applications, §§3.7 and 7.1–7.3](https://docs.vmssoftware.com/guide-to-openvms-file-applications/) · [Programming Concepts Manual, vol. I, ch. 7](https://docs.vmssoftware.com/vsi-openvms-programming-concepts-manual-volume-i/) · [Volume Shadowing Guide, §1.4](https://docs.vmssoftware.com/docs/vsi-openvms-volume-shadowing-guide.pdf#page=18)

## Current controller behavior

The MSCP target advertises multi-host support, tracks each host's online state and arbitrates exclusive access to a whole unit. Commands from all clients share a per-disk queue. The target checks overlapping write ranges and submits ready writes in order. Those mechanisms implement the storage side of the contract. Previously, two OpenVMS nodes mounted the same disk, wrote separate files concurrently and verified each other's data. The test below adds an observable conflict on the very same record. [Unit access](../src/mscp/unit_access.c) · [MSCP dispatch and write completion](../src/mscp/target.c) · [Controller architecture](ARCHITECTURE.md) · [Project history](HISTORY.md)

## Virtual and physical test environments

The two-node RMS test has run under OpenVMS VAX 7.3 and OpenVMS Alpha 8.3. Alpha 8.4 remains a physical qualification target. The operating systems can run on emulated machines. Use a cluster-mounted Files-11 scratch directory on an OpenVMS-served disk for the reference run and a second scratch volume served by Linux x86-64 for the comparison. The member-departure experiment also requires the survivor to retain quorum.

A virtual setup can use SIMH (MicroVAX 3900), AXPbox (AlphaServer ES40 with a DE500) and QEMU (Linux x86-64 with a virtio Ethernet interface). Connect the three NICs to a single isolated Ethernet bridge with distinct addresses. NISCA uses Ethernet type `0x6007`; check frame delivery across the bridge. Use private system disk copies and a dedicated writable data image. AXPbox provides an [OpenVMS installation guide](https://github.com/lenticularis39/axpbox/wiki/OpenVMS-installation-guide).

Before recording a result, confirm both guest versions, both members in the same OpenVMS cluster, and the same mounted volume on both nodes. Run both test roles and retain their transcripts. A firmware prompt, installer boot or visible Ethernet traffic is an intermediate milestone. Record the emulator versions with virtual results. Physical hardware remains useful for hardware timing, adapter and link-failure qualification.

## Running the first same-record test

The [native OpenVMS C client](../tests/openvms/rms_pair.c) implements both immediate and waiting requests for the same indexed record. Copy the source to each member and run these DCL commands from the directory containing it. Define the foreign command in each terminal.

```text
$ CC RMS_PAIR.C
$ LINK RMS_PAIR.OBJ
$ RMS_PAIR :== $'F$ENVIRONMENT("DEFAULT")'RMS_PAIR.EXE
```

Choose a **new file name** in an existing shared scratch directory. In the example, both nodes define `TEST_DISK` to refer to the same cluster disk. The holder creates version 1 without superseding an existing file. Use another new name for each run. Keep both terminals open and relay the complete phase lines between them, including the node and device/file ID. Each input phase has a 180-second deadline.

1. On A, start `RMS_PAIR holder TEST_DISK:[SCRATCH]PAIR01.IDX;1`. Wait for the `HELD` line. The key is `DLMTEST1` and its initial value is 0.
2. On B, start `RMS_PAIR contender TEST_DISK:[SCRATCH]PAIR01.IDX;1`. Paste A's `HELD` line into B. B must receive `RMS$_RLK` from its own synchronous keyed GET before it prints `LOCKED`. Paste that line into A.
3. A updates the value to 1 and closes the file. Paste its `RELEASED` line into B. B reads 1, writes 2, closes, reopens and reads 2. Paste B's `UPDATED` line into A. A also reopens and checks for 2.
4. Require `PASS` and successful OpenVMS image status on **both** nodes. Keep both transcripts. Repeat with the roles reversed, then run both directions on the other storage path. A file-ID or device-ID mismatch is a setup failure. Resolve naming or routing before interpreting the locking result.

For the waiting case, append `wait` to both commands. Relay `PENDING` in place of `LOCKED`. After the immediate conflict, the contender submits a second GET with the asynchronous, wait and timeout options. It checks for `RMS$_PENDING` and a zero initial completion status before signaling the holder. The holder updates and releases. The contender calls `SYS$WAIT` on the outstanding request and verifies the returned record contains 1. Use the remaining phase lines as above.

Eight runs passed across the two OpenVMS architectures. Both assignments of holder and contender passed on the OpenVMS-served reference disk and the Linux-served disk, with and without waiting. In the four waiting runs both the wait return and the completed GET reported success. In all eight runs each process reopened the file, read 2 and returned `SS$_NORMAL`. Linux served the disk. The two OpenVMS members managed the record locks.

Console input is independent of the disk under test. Missing input, EOF, a phase from the same node, a changed peer, a wrong file identity, unexpected RMS status or data all prevent a passing pair. On interruption, exit the remaining image before starting a fresh run.

## Implementation and acceptance

1. **Build the two-node test harness.** Write portable OpenVMS C clients with holder and contender roles. Use native RMS and lock system services on VAX 7.3 and Alpha 8.4. Use a separate control channel for phase acknowledgments, bounded deadlines and cleanup. Record the volume identity, file ID, key, role, immediate and completion status where applicable, old value and new value. Ensure both roles agree on the file ID and volume. A timeout alone cannot establish that a lock conflict occurred.

2. **Prove the same-record case first.** Run each case on a known-good, cluster-mounted OpenVMS-served Files-11 disk, then on a scratch Files-11 volume served by Linux x86-64. Use identical file definitions, seed data, sharing modes and binaries on the two storage paths. Swap VAX and Alpha roles. Start with an indexed file, then repeat with a relative file.

   - Seed value 0. A reads the record for update and holds it. B requests it for update without waiting and must receive `RMS$_RLK`. A updates it to 1 and releases it. B must read 1, update it to 2, and release it. Both nodes must read 2 after reopen.
   - Repeat with `RAB$V_WAT` and an outstanding asynchronous request. Establish that B is waiting before A releases. Record the completion status and returned value. Check that the wait ends after release. Use the ordinary update/unlock semantics of the selected RMS mode.
   - Use a second record in a different bucket as a control for independent updates. Run a separate repeated increment workload on one record with both writers and assert the exact total after reopen.

3. **Cover file and filesystem sharing.** Test compatible and conflicting file opens. Add disjoint keys in the same indexed file, enough inserts to force a bucket split, and verification by sequential scan and key lookup. Run the buffer variants from the table. On both nodes create, extend and rename files in one test directory. Verify their IDs, lengths and data. Run `ANALYZE/DISK_STRUCTURE` on the quiescent scratch volume.

4. **Exercise DLM independently of the disk.** Have both programs request the same resource name, scope and parent. Check compatible protected reads, an incompatible exclusive request, no-queue and waiting behavior, a blocking AST, conversion, and explicit release. Pass a generation number through a 16-byte lock value block for VAX/Alpha compatibility. Follow with a run in which the named lock protects a small, flushed on-disk update. The first run isolates VMS lock behavior. The second also tests data visibility through the controller. [Lock modes, conversions and value blocks](https://docs.vmssoftware.com/vsi-openvms-programming-concepts-manual-volume-i/)

5. **Separate failure domains.** First exercise exit of the holder process with a process-owned lock outstanding. Then cover a storage path interruption while the holder remains a live cluster member, using the reference run to establish expected RMS behavior. Record I/O errors or retries separately from lock grants. Test departure of a VMS member separately with a surviving quorate configuration. Use markers for the last application-confirmed value and the operation still in flight. Report ambiguous completions as such.

6. **Classify differences and fix the responsible layer.** A reference run with an unexpected result calls for checking RMS flags, process resource scope or cluster state first. If only the MSCP-served disk differs, correlate the two client transcripts with unit identity, MSCP status, block request ordering, durable write completion and reconnect handling. Add a regression for the first demonstrated controller defect, make the smallest fix on this branch, and rerun both storage paths. Acceptance requires matching documented outcomes and final data in both role assignments. Record failures and untested cases explicitly.

## Direct named-lock test on OpenVMS

Build `tests/openvms/dlm_pair.c` using `CC DLM_PAIR.C` and `LINK DLM_PAIR.OBJ` on each member. Define the foreign command as for RMS_PAIR above. Use accounts with SYSLCK privilege and choose a fresh resource name of 1 to 31 bytes. Use the same name on both nodes.

1. Run `DLM_PAIR holder named01` on the first member and wait for `HELD`. This image holds an exclusive system-wide lock and reports the master CSID returned by GETLKIW.
2. Run `DLM_PAIR contender named01` on the other member. It acquires a null lock, checks that a no-queue conversion to exclusive returns `SS$_NOTQUEUED`, and submits a waiting conversion.
3. Relay the contender's complete `QUEUED` line to the holder. The holder checks both its blocking AST and the master's conversion count before dequeuing with a 16-byte binary value. The contender waits for completion, checks all 16 bytes, queries the master CSID and dequeues.
4. Require `PASS` and `SS$_NORMAL` from both images. Reverse the roles with a new name. Each image times out after 120 seconds.

This test passed in both directions on emulated VAX 7.3 and Alpha 8.3. In these runs each initial holder mastered its resource. Both members reported the same master for each resource. Each holder observed one queued conversion. There was no mounted-volume dependency in this test.

### Owner image exit

Add `rundown` after the resource name (for example, `DLM_PAIR holder named02 rundown` and `DLM_PAIR contender named02 rundown`). The holder publishes a known value in EX, observes the waiter's conversion and exits with EX still held. The lock manager grants the waiting conversion and reports `SS$_VALNOTVALID` in the lock status block. The new owner publishes a replacement on conversion to NL, obtains EX again and verifies the 16 bytes with a normal completion. This passed with VAX and Alpha taking each role. Both cluster members remained online during these tests. [VSI OpenVMS Programming Concepts Manual, volume I, chapter 7](https://docs.vmssoftware.com/vsi-openvms-programming-concepts-manual-volume-i/)

## Native DLM membership on Unix

Linux x86-64 and NetBSD amd64 have both joined an existing cluster with
OpenVMS VAX and Alpha. Each Unix participant can hold a named lock that
blocks an OpenVMS process, wait for an OpenVMS holder or master a resource.
The [member profile](CONFIGURATION.md#native-cluster-member-options)
requires a separate identity. Its built-in probes operate independently
of the storage service.

To repeat the first cross-platform acceptance test, use a system-wide named resource with identical name bytes on both platforms, no parent and compatible access scope. Exercise compatible grants, a conflicting no-queue request, an outstanding waiter, release, and transfer of a 16-byte value block. Repeat with the Unix and OpenVMS roles swapped. A successful RMS run with a Unix storage server does not exercise this interface.

The offline utility accepts `mscpd-wire-decode cluster FILE.hex` for an SCS application payload from the cluster connection. It prints the cluster header and decodes a new-lock request, including the counted resource name in hex. For an asynchronous GRANTED message it reports both lock IDs, the granted mode, value sequence and value validity. The P27 grant codec also carries the 16-byte value and lock ranges. A member must match the IDs to an outstanding lock and check its recovery state before applying a grant. A response uses a different payload layout even when it carries the same function number.

Membership and recovery require separate evidence. Establish a normal connection-manager join and quorum before accepting operations. Verify that a Unix node can master a resource and recover ownership after an orderly departure and after an unexpected member loss. Observe the surviving members, their agreed membership, resource master, grants and value-block validity. A participant without quorum must suspend lock grants. Run the same acceptance tests on Linux and NetBSD, then with both present.

## Discovering the cluster service

The finite-duration Ethernet diagnostic accepts `--lookup-process 'VMS$VAXcluster'` with its standard interface, controller identity and peer options. Use a distinct identity on the cluster LAN. The diagnostic opens the remote SCS directory, submits the case-sensitive process name and closes the connection after the reply. Each peer produces a `present` flag and its directory status word. OpenVMS returns `0001` for a registered process and `20a4` for an unknown name. A successful diagnostic exit means every configured peer answered and completed disconnect. The diagnostic publishes no disks or tapes.

This exchange discovers a SYSAP. Cluster membership additionally requires the Connection Manager transaction and recovery steps described above.

## Joining an existing membership

The staging component in `src/cluster/join.c` handles node descriptions, empty cluster vector entries, a phase-one membership proposal and the coordinator's phase-two message. Give all candidate coordinator connections access to one local transition object and one high-water mark for transaction numbers. Process the coordination LOCK arriving on an established cluster connection. A fresh request records the coordinator's identity, transaction number and timestamp when local initialization is complete and no transition is running. Decline an old request or a conflicting change. A newer request observed while busy still advances the high-water mark. Preserve that mark if the coordinator connection is lost. Each described node must match an independently established system ID and software incarnation. Store the full CSID for each occupied slot. Empty-slot sequence numbers preserve the distinction between successive holders of a CSID index.

For a new member, the proposed membership bitmap must agree with the described systems, including the coordinator and the local node. A phase-one proposal prepares the view. Phase two moves it into recovery. When the proposal includes a voting quorum disk, admission also checks that a selected member of the same incarnation has reported an active disk path. Quorum decisions, coordinator election, reservation locks, recovery steps and permission to grant distributed locks belong to the subsequent member runtime.

The phase-one JOIN carries the next CSID
slot and the next cluster node ID (CNID). The pending values become current
on phase two. To assign a CSID, the coordinator scans from the committed
cursor for the first free slot, wrapping to slot 1. The low word of the CSID
is the slot and the high word is its previous sequence incremented modulo
65536. A committed departure preserves the last sequence for reuse.
Canceling a proposal leaves the committed allocation state intact.

A committed Unix member can answer a Connection Manager transition reservation
(`RESLOCK`) from another member. The coordinator uses this reservation before
starting a membership change. The reply echoes the request ID and reports the
highest transaction number the responder has seen. A grant lasts 600 ms.
A second request during that interval receives a negative reply, including a
repeat from the same member. The node that grants the reservation can differ
from the coordinator of the two-phase JOIN.

Tests on Linux and NetBSD replayed a mixed VAX/Alpha membership change. They matched the identities against independently observed PPD starts, processed the repeated description of the joining node and all 255 transmitted empty-slot descriptions, and found the same two CSIDs as OpenVMS. This was replay of an OpenVMS membership change. Both Unix platforms also performed live directory queries on both OpenVMS platforms.

The SCS session library supports an optional incoming `VMS$VAXcluster` listener. The member supplies the 16 bytes published by the SCS directory and a callback to examine each request before acceptance. The callback returns its current connection data or a SYSAP rejection reason. An accepted connection delivers the peer's original offer after the SCS handshake. A rejected request completes the SCS reject exchange and releases its connection slot. Standalone storage servers use their existing listeners. The member runtime must separately validate identities, coordinate simultaneous connections, and complete membership and recovery.

Fresh P27 connections can use `mscpd_cluster_initial_accept` as the SCS listener callback. Bind it to each peer's actual PPD endpoint IDs and maximum message sizes. When initial attempts cross, the lower system ID continues as initiator (compare the six bytes in wire order). A newer peer can accept an outbound P27 offer and advertise its own P30 data in return. The initial handler refuses a reconnect, a duplicate established link, a link with insufficient message space, and an incompatible version. The caller records the accepted endpoint only after SCS confirmation.

## Keeping a lock through an orderly master departure

The `departure` mode of `DLM_PAIR` runs on two OpenVMS members. It requires a disposable cluster where the administrator can reboot the resource master and restore normal cluster operation within 15 minutes. The test process on the surviving node must remain logged in.

1. Start `DLM_PAIR holder resource-name departure` on the node that will leave. Choose a new resource name. This node acquires EX, publishes a 16-byte value on conversion to PR and reports its own CSID in `SEEDED`.
2. Start `DLM_PAIR contender resource-name departure` on the survivor. Its compatible PR must read the same value. Compare its `RETAINED` master with the seed's CSID. Record the survivor's own CSID and lock ID.
3. Enter `RELEASE` on the seed. Require a successful holder exit. Enter `BEFORE` on the survivor. It checks that the departing node still masters the resource after releasing its own PR. The survivor keeps its original lock.
4. Shut down the seed node normally, reboot it and verify its new CSID and the membership view on both systems. With two votes and a quorum of two, allow for a quorum wait until the second member returns. Enter `AFTER` on the survivor once quorum is restored.
5. Require `REMASTERED` and successful exit. The survivor must have become resource master, upgraded its original PR to EX with the same lock ID and read the original 16 bytes with normal completion. The cluster can assign different masters in other topologies. Record an unexpected master or completion as a separate outcome.

This exercises an orderly departure with a surviving protected reader. Losing the last writer or abruptly losing a node with writes outstanding are separate cases.

## Synchronization after a join

After phase two of a join, the joining member completes its local recovery work
up to the next synchronization point. It sends READY with the transaction ID
and the one-based synchronization step. The coordinator acknowledges that
request by its response ID. The joining member can advance only when the
coordinator also sends DOSTEP for the same transaction and step. A negative
READY reply allows another request for the same step with a fresh response ID.

The join library tracks the last released step for one coordinator connection.
The caller must complete the local recovery work before calling
`mscpd_join_ready`, reserve transport capacity for the resulting P27 message,
and discard the staged join on channel loss. Receiving messages alone cannot
declare local work complete or grant quorum. The offline decoder displays READY,
its reply, and DOSTEP for inspection.

On Linux x86-64 and NetBSD amd64, a directory client can select
`--node-profile unix-x86-64` together with `--lookup-process NAME`. Use a
distinct SCS system ID and node name for this client. Its LAN channel advertises
the value 4 in `NISCA$B_NODE_HW_TYPE` at byte offset 97 from the start of
the HELLO CC body. A packet capture reported for OpenVMS x86-64 V9.2-3
showed 4 in that field. In the same capture, VAX/VMS 7.3 sent 0 and
VSI OpenVMS Alpha 8.4-2L2 sent 1.

In PPD START and STACK the Unix client publishes the local identifiers
`LNUX` or `NBSD`, hardware string `X64 `, and the first four characters of the
running kernel release, padded with spaces. All paths to one running process
advertise the same software incarnation. The directory lookup closes after it
receives the named process's status.

The same Unix profile supports a direct connection to the Connection Manager.
Select `--cluster-connect` with an explicit peer and a finite `--duration-ms`.
The client opens `VMS$VAXcluster`, advertises its initial P27 connection data,
and validates the peer's reply. Each `initial_accept` line reports the peer's
protocol version, ECO, current membership count, and quorum. The client closes
the connection immediately. Success requires a validated reply and completed
SCS disconnect for every selected peer. Membership and distributed lock
requests are later protocol operations.

Select `--cluster-status` to keep that connection open until the peer sends
its first standard P27 STATUS. The client reports the peer's membership flag,
member count, node quorum, node votes, and formation time before closing SCS.
The fresh client has sent no application messages and leaves extended status
disabled. Each peer must supply its own STATUS. The reported quorum and votes
belong to the sending node. A remote STATUS grants no membership or locks to
the client. The offline decoder also displays the sender's expected votes,
lock directory weight, and software version.

Select `--cluster-prepare` to exercise admission of a fresh, nonvoting Unix
candidate into an existing cluster. Configure a separate Unix identity and a
path to each current member. Each peer receives a candidate STATUS with zero
votes and no saved cluster generation. The lock directory weight defaults to zero. Once the
members report a common formation time, the client sends ENTER to the member
with the highest advertised protocol version and ECO.

The coordinator assigns a transition number and sends its coordination LOCK,
node descriptions, empty vector slots and a phase-one JOIN. The client matches
each described system and incarnation to its local identity or an established
PPD path and checks all 256 slots against the proposed view. It declines the
proposal using the coordinator's response ID. Success requires UNLOCK for that
transaction and a completed SCS disconnect on every path. The coordination
LOCK serializes a membership change. A named application lock requires a
committed member, quorum and a functioning distributed lock manager.

Linux x86-64 and NetBSD amd64 each completed this exchange with a cluster of
OpenVMS VAX 7.3 and Alpha 8.3 under emulation. Alpha coordinated both attempts.
The two OpenVMS nodes remained members and passed a conflicting named-lock
test after each attempt.

### Resource directory placement

The resource directory tells a requester where to look for the current
resource master. Each prepared proposal reports the directory ranges that
would take effect on commitment. Members contribute slots in ascending CSID
index order. Their `LOCKDIRWT` values set the lengths of those ranges. When
every member advertises zero, each member contributes one slot. This means a
joining Unix node with zero weight can acquire directory duties. Voting weight
and directory weight are independent.

The directory slot for a resource is its unsigned 16-bit directory hash
modulo the total number of slots. `mscpd_directory_lookup` returns the full
CSID of the responsible directory node. The member runtime must use the
committed view and the appropriate recovery state before routing a lock.

The native Unix member accepts `--lock-directory-weight N` with `--cluster-join`.
The range is 0 through 255, as reported by SYSGEN on VAX 7.3 and Alpha 8.3.
The member publishes the same weight in its status before and after joining
and uses it when computing its own share of the directory. If it supplies the
only nonzero weight, it receives the entire directory. Directory weight also
affects the OpenVMS choice of resource master when several nodes hold locks.
Quorum continues to depend on the cluster votes.

### Registration during directory rebuild

During recovery, a resource master sends `ENTER_DIR` to the directory node
for its root resource. A fresh directory stores the sending member's full CSID
under the resource's group, access mode and counted binary name. The request
includes the full resource hash and the current directory sequence. The
receiver checks the sender against the committed view and uses the high
16 bits of the hash to verify the destination. After inserting the entry it
returns `DO_LOCAL` with the request's response ID and the local rebuild and
directory sequences. A different sequence, an existing entry or lack of space
returns `RETRY`. Subsequent lookup returns the recorded master's CSID.

The recovery library creates a fresh store after synchronization step 4, with
a caller-supplied capacity and one owner for its lifetime. Discard the store
when the view changes. Processing a pre-existing directory during a remaster
also requires resolving outstanding lookups and process locks. The offline
decoder accepts both P27 `ENTER_DIR` requests and responses.

In two reference joins, OpenVMS registered directory entries after step 4
and before step 5. Linux x86-64 and NetBSD amd64 replayed the registrations
from a VAX rejoin, compared each generated response with the OpenVMS result
and verified the stored resource master. Those two reference runs exercised the registration codec. Subsequent
Linux and NetBSD runs completed admission and served lookups after commitment.

### Moving a resource between two remote masters

During an elective move, a Unix member that holds the directory entry tracks
the transfer with that entry. On `RM_SHUTDOWN` it records the proposed master
and the original rebuild generations. Until `RM_RBLD_START`, a lookup from the
proposed master receives `RETRY`. Requests from other members are redirected
to the proposed master. On START the directory changes the recorded CSID and
sends `RM_RBLD_DONE` to the new master with a zero expected count. The new
master's `RM_COMPLETE` releases the entry for removal. The old master cannot
remove the entry during the transfer. When the elected master is a Unix member holding a full-range EX on the
root, it pins the resource on RM_REQ and defers local release until it has
resumed the participants. It freezes remote activity on SHUTDOWN and restores
the same process lock on PREPARE. It retains the 16-byte value,
validity flag and sequence, comparing sequence numbers across wrap. It counts
DONE messages independently of their arrival order. After receiving the count
from the old master and all expected DONEs, it serves remote requests and
sends COMPLETE to the participating members. The local application resumes
after their correlated replies.

An elected Unix master rebuilds granted, waiting and converting full-range
process copies, including children. The process CSID and process LKID identify
each copy. A child must name its parent's new master LKID as well as that
parent's process LKID. Conversions retain their grant. Both pending queues are
rebuilt by priority and 16-bit request sequence, including sequence wrap.
The new master runs grant processing after all expected DONEs, before sending
COMPLETE. For a resource without a current value report and with no holder
above CR, fixup invalidates the value and advances its sequence.

In three-member trials VAX transferred a tree to Linux and to NetBSD. Alpha
received an EX conversion that was already waiting before the move. In a
second pair of trials Alpha submitted two fresh EX requests, kept an NL on
the root and PR on a child, and verified the original parent and child LKIDs
afterward. The first EX completed while the second remained pending. The
root and the child retained their distinct 16-byte values. A separate test
of the same tree with Alpha 8.3 as the initial master did not start a
transfer within the observation period. Crash recovery and byte-range
locks are outside the coverage of these elective transfers.

A process that retains a lock while two other members exchange the master
role must rebuild its copy at the new master. In two native reference runs,
the old master kept an NL lock while the other OpenVMS system held PR.
Both processes retained their LKIDs and read the same 16 bytes after the move.
The peer sent `RM_RBLD_LOCK` (function 18). The reply from VAX 7.3 used
`NEW_LOCK` (1). The reply from Alpha 8.3 used `REBLDLOCK` (8). Both supplied
the original response ID, the existing process LKID and a newly allocated
master LKID. The codec verifies the response ID and process LKID against the
outstanding rebuild. Both recorded exchanges were replayed on Linux and NetBSD.

A Unix process holding a full-range EX while the two OpenVMS peers exchange
the master role sends its existing process copy to the new master after
START. It keeps the local LKID, records the new master LKID from the
correlated reply, and sends DONE. Local release waits for COMPLETE and
then addresses the new master. In three-member runs, both OpenVMS processes
also kept an NL lock throughout the move. The new master could convert its
own NL to EX only after the Unix process released, and both OpenVMS processes
read all 16 value bytes with their original LKIDs.

### Root lookup and directory removal

When a root NEWLOCK reaches the directory for a resource with no recorded
master, the directory records the requester and replies `DO_LOCAL`. A later
lookup by another member receives `RESEND` with that master's complete CSID.
An old directory sequence receives `RETRY`. Apply this directory-only path
after checking for locally mastered resources and pending remasters. A lock
grant from the master has its own reply layout.

The master sends a one-way `RMVDIR` to remove its directory entry. The
decoder ignores both unused parent fields in this message. Removal checks
the directory sequence, destination, full sender CSID and binary resource
key. A successful removal frees the entry and its capacity. A subsequent
lookup may assign a new master.

Replaying the directory exchanges from two OpenVMS recordings on Linux and
NetBSD reproduced 100 root lookup replies and 95 removals. Each removal
matched a preceding assignment to the sending member. Replies that granted
locks at the master were outside this directory replay.

### Originating a root lock request

A new process lock identifies its root resource by group, access mode and
one to 31 bytes of binary name. The sender folds that scope and the name,
in zero-padded little-endian 32-bit words, into the full resource hash. The
high 16 bits select the directory node in the committed membership vector.
All bytes of a counted name, including embedded or trailing NULs, affect
the resource identity.

The P27 encoder starts a new root lock in NL, sends the requested mode and
range, and includes the response ID, process lock ID and current directory
and rebuild sequences. A directory reply may direct the requester to a
different master. Completion at the requesting process depends on the
master's grant. Linux and NetBSD reproduced the defined fields of 104 root
requests from OpenVMS recordings and the hashes in 95 directory removals.

### Cluster Server Process calls during admission

A member can issue Cluster Server Process (CSP) requests on the same SCS
connection that carries membership and DLM messages. In two OpenVMS joins
a CSP exchange took place during directory or lock recovery. An independent
remote GETSYI call in each direction identified its CSP client and both
successful writeback completions. The operation inside a CSP call cannot
be identified from facility 6 and function 0 alone.

The Unix admission client answers a member's CSP call with NOCSP and the
caller's response ID. Before joining, it learns remote membership from STATUS.
After phase two, it looks up the caller's SCS identity and incarnation in the
committed membership. This also covers a newly booted caller whose last
STATUS was sent before it joined. The reply starts no block transfer.
Integration tests exercise both membership sources. The offline decoder reports the client,
server and descriptor size in requests, or the completion code in replies.

For admission, the candidate prefers the highest CM protocol version, then
the highest ECO. A tie goes to the member with the greatest SCS system ID
under a signed byte-by-byte comparison, starting at the first wire byte.
The choice is independent of the order in which the Ethernet peers appeared.
If no coordination LOCK arrives, the candidate rescans after a random delay of
2,000 to 19,999 ms, even without another STATUS. Each retry uses the current
membership view. Accepting a JOIN LOCK cancels the timer and binds the transaction
to its sender. A second member cannot take over an active transaction by
sending a newer LOCK.

### Live recovery for a fresh Unix node

With the same connections and identity settings as `--cluster-prepare`,
`--cluster-join` accepts a directory rebuild or a merge. All proposed peers
must be connected. Their votes and the local votes must cover the proposed
quorum.

A directory rebuild advances the directory generation in phase two. At
step 4, the node installs the new map and accepts root registrations.
An incumbent that masters a root keeps its lock queue. If the new map
places the directory on another node, the master sends it `ENTER_DIR`.
Before sending READY for step 5 to the coordinator, the master waits for
`DO_LOCAL` with the matching request ID and both current generation
numbers. A retry or a generation change requires a new registration.
A process waiting at a surviving remote master keeps its original request.
Step 12 releases recovery.

A merge admits a zero-weight node when an existing member has a positive
lock directory weight. Existing members keep their directory entries,
masters, queues and generation numbers. The new Unix member starts with
an empty lock database. It installs the committed map in phase two and
can then request locks. The merge path uses no numbered recovery steps.
A changed directory map or generation prevents the incumbent from
accepting the merge.

In a virtual cluster with OpenVMS VAX 7.3 and Alpha 8.3, Linux owned the
directory and mastered an EX lock while NetBSD joined by merge. A VAX
waiter kept its place, received EX from the same Linux CSID after release,
and verified the 16-byte value. Both OpenVMS systems also reported all
four systems as members in a separate merge on the same Unix code.

### CM acknowledgments and orderly exit

The Unix member offers ten SCS receive credits on each CM connection.
Its CONNECT message sets the cumulative acknowledgment threshold to eight
(four fifths of the receive credits). This threshold is the same for
directory service and lock operations. A peer can also acknowledge earlier
by sending its next CM message.

After releasing its last process lock, the Unix probe waits for the
master's CM acknowledgment to cover the DEQUEUE sequence. There is no
deadline for a healthy, idle peer to acknowledge a message below its
threshold. Before disconnecting, the probe sends each connected peer any
remaining cumulative acknowledgment. Two members can then leave together.
A member that has finished releasing its lock can retire a peer that already
closed its SCS connection once every substantive outgoing message on that
connection is acknowledged. A pending release, queued replay, or broken
connection still follows CM recovery.

### Waiting for an OpenVMS lock from Unix

The active client accepts `--cluster-join --cluster-wait-ex NAME` for a
system-wide root resource (group zero, user access mode). NAME is case
sensitive and occupies 1 to 31 bytes. The resource must already have an OpenVMS master.
The client routes the request by the resource hash and the committed
directory weights. A local registration identifies the master directly.
A remote directory either handles the request or returns RESEND with the
master's CSID. Each hop gets a new request ID and preserves the process
lock ID. If the directory assigns an unmastered resource to Unix, the
probe returns the entry with RMVDIR, waits for acknowledgement, and exits
unsuccessfully. It also ends unsuccessfully on a retry or a routing loop.

After the twelfth recovery barrier the Unix process asks the resource
master for EX and the 16-byte lock value. A queued response keeps the
process waiting. An immediate grant or a matching asynchronous GRANTED
allows it to use the value. The diagnostic prints valid values in hexadecimal.
It then dequeues the lock without replacing its value. Success requires a
cumulative acknowledgement covering DEQUEUE from the master and closure
of both SCS paths. The master sends no separate lock-level DEQUEUE reply.

Add `--release-on-input` to keep EX until standard input becomes readable
or its writer closes. This permits an independent application to observe
the held lock while Unix continues processing cluster traffic. A timeout
or loss of the member before confirmed release returns an unsuccessful
result. Use the configured duration to allow for both admission and waiting.

All four combinations of Linux or NetBSD with a VAX or Alpha master
queued behind an OpenVMS PR lock, received EX with the published value,
and released it. In a three-node test an OpenVMS contender received
`SS$_NOTQUEUED` while either Unix platform held EX. After a normal release
the contender acquired EX and read the original value. Two loss tests stopped the Linux VM
and disconnected the NetBSD guest's cluster interface respectively. In both
cases the surviving OpenVMS nodes granted the waiting conversion with
`SS$_VALNOTVALID`. The contender published a replacement value and read all
16 bytes back. The NetBSD process reported failure after link loss.

### Mastering a named root on Unix

Use `--cluster-join --cluster-master-ex NAME --release-on-input` to acquire EX
on a fresh system-wide root after directory recovery. The member prints its
assigned CSID and the directory CSID. When another member owns the directory,
Unix waits for that member to assign the resource. An existing master keeps
ownership. Each run serves one case-sensitive name of 1 to 31 bytes.

A VAX or Alpha process can request a full-range lock on the root, convert
a granted lock to a higher mode, query standard lock information with
`SYS$GETLKIW`, and release its lock. Master copies are keyed by the originating
member's full CSID and process lock ID. Conversion and dequeue also require
the master lock ID. A failed NOQUEUE conversion preserves the original lock.
Queued requests receive an asynchronous GRANTED message when compatible.

To publish a value on release, add `--release-value` followed by exactly 32
hexadecimal digits. Standard input becoming readable releases the local EX.
The member continues serving remote locks, then returns a remotely assigned
directory entry and waits for acknowledgement before disconnecting.

To reproduce the three-member test, start the Unix member, then run these
commands against the same root using the printed CSID. Each guest needs a
foreign command for the compiled `tests/openvms/dlm_pair.c` image.

1. Run `DLM_PAIR witness name master-csid` on one OpenVMS member. It prints
   the master CSID reported by GETLKI and holds an NL lock.
2. Run `DLM_PAIR waiter name master-csid` on the other member. It verifies its
   own NL lock's master, checks for `SS$_NOTQUEUED` on conversion to EX, then
   waits for EX with a value block.
3. After Unix has queued the conversion, release its EX using standard input.
   This fixture expects `0021436587a9cbedffdebc9a78563412`. The waiter checks
   all 16 bytes and the master CSID again, then releases EX.
4. Enter `RELEASE` on the witness. Check the Unix exit status and the surviving
   members' cluster views. Repeat with the OpenVMS roles exchanged.

All four runs passed with OpenVMS VAX 7.3 and Alpha 8.3 in emulation.
Both OpenVMS members independently reported the Unix master CSID in each run.

| Unix master | OpenVMS waiter | Other NL holder | Root directory |
| --- | --- | --- | --- |
| Linux x86-64 | VAX | Alpha | Linux |
| Linux x86-64 | Alpha | VAX | Alpha |
| NetBSD amd64 | Alpha | VAX | VAX |
| NetBSD amd64 | VAX | Alpha | NetBSD |

Two additional runs exercised loss of the Unix master with a surviving
OpenVMS PR lock. Unix first released EX and published the expected value.
The protected reader recorded its own lock ID and the Unix master CSID.
Stopping the Linux VM left the Alpha reader in the cluster. Disconnecting
the NetBSD guest's interface left the VAX reader in the cluster. Each reader
reported its own CSID as the new master after reconfiguration, converted
the same lock to EX, and verified its original lock ID and all 16 bytes.

To repeat either case, start the NL witness as above and run
`DLM_PAIR contender name departure` on the other OpenVMS member. Release
Unix EX once the PR request is queued. After the contender reports RETAINED,
release the witness, then enter BEFORE on the contender. Remove the Unix VM
from the virtual cluster and wait for OpenVMS to complete reconfiguration.
Enter AFTER on the contender and check the REMASTERED and PASS lines.

### Blocking ASTs and down-conversion

A process can register a blocking AST when it first requests a lock or when
it converts. When a request must wait, the Unix master notifies each remote
holder whose granted mode conflicts with it. It sends a single BLKING message
to each eligible holder for that registration. The process node handles conflicts
between two of its own locks. A failed NOQUEUE conversion preserves the current
grant and its AST registration.

A full-range down-conversion can arrive as a one-way CVTLCKM. The master
changes the held mode and publishes any supplied EX/PW value before it grants
eligible waiters. CW and PR have different compatible modes and cannot use
this one-way path to switch between each other.

To exercise both operations, start the Unix master with a release value that
differs from the fixture's value. Run `DLM_PAIR downgrade name master-csid`
on one OpenVMS node and release the Unix EX after the new EX request queues.
When the holder prints HELD, run `DLM_PAIR waiter name master-csid` on the
other node. Relay its QUEUED line to the holder. The holder checks that its
AST ran and GETLKI reports a waiting conversion, then converts EX to NL with
the fixture's value. The waiter must get EX and verify all 16 bytes. Both
processes must exit successfully.

### Canceling an outstanding request

With a Unix member holding EX, run `DLM_PAIR cancel name master-csid` on
OpenVMS. At PENDING CONVERSION, wait for the master's queued conversion
response and enter CANCEL. SYS$DEQ with LCK$M_CANCEL cancels the conversion
with SS$_CANCEL. The original NL and its lock ID remain usable. At PENDING
NEW, wait for the queued NEWLOCK response and enter CANCEL again. OpenVMS
withdraws the new request completely. Its completion status is SS$_ABORT, and
a second dequeue of that ID returns SS$_IVLOCKID. Release Unix EX when the
retry conversion queues. The original lock must acquire EX and return the
16-byte value published by Unix.

If the process cancels a conversion while GRANTED is in flight, the master
restores the previous mode on the same lock. It checks both lock IDs, the
sending member, the previous mode, the full range and the recovery generations.
The crossed-message case is covered by a deterministic master-state test.

### Master lock identifiers

A Unix master issues a 32-bit LKID for each remote copy. Bits 0 through
23 hold a nonzero index. Bits 24 through 31 hold a generation from 1 to
255. The process LKID supplied by a remote member is opaque. Matching uses
all 32 bits along with the member ID. Requests for an existing copy must
also match its current master LKID.

The master takes a reusable ID from a FIFO before assigning a fresh index.
A release or member rundown puts the next generation at the tail. Index
reuse therefore does not let a late CONVERT or DEQUEUE affect another
lock with the same process LKID. Generation 255 retires the index until
the master is destroyed. An unsuccessful request consumes no ID. Space
for returns is reserved before granting or queuing a request, so releasing
a lock never needs to allocate a FIFO entry.

Normal admission and reconstruction of remote copies share the allocator.
Existing live copies keep their IDs through other members' departure.
A newly created master starts a separate ID space. Numbers may repeat
between masters, so the sender, membership and recovery sequences still
matter. A stale request from a different recovery view is rejected.
If no reusable ID and no unused index remain, an ordinary request returns
SS$_NOLOCKID. A rebuild that cannot allocate a copy fails instead of
installing a partial grant.

### Child locks and resource names

A child request goes to the master of its parent resource. The request
identifies the process and master copies of the parent lock. Unix checks
those IDs against the sending member and resolves the counted child name
under the parent's resource. Two members can have different parent lock IDs
for the same parent resource. Their requests for the same child share its
queues and value block. Equal names under different parents are independent.

Two hash indexes accelerate lookups. A resource key includes the parent
resource, the name length and every name byte, including embedded zeros.
A copy key contains the member ID and the complete process lock ID.
Collisions require an exact key comparison. The indexes never determine
grant, conversion, wait or notification order. They grow together before
admission, so a failed allocation leaves the existing queues intact.
Recovery rebuilds the same indexes. Member rundown walks copies in reverse
creation order to remove children before parents without allocating memory.

The master tracks the immediate children of each lock and resource separately
for GETLKI. Dequeueing a parent requires releasing its child locks first.
Once the last lock on a child resource goes away, the master can retire it
and its value independently of the other branches.

Build `tests/openvms/dlm_tree.c` on both OpenVMS members. With Unix holding
the root EX, run `DLM_TREE holder name master-csid` on one node, then
`DLM_TREE waiter name master-csid` on the other. Each process takes its own
NL parent locks. The holder takes EX on a counted binary name under LEFT.
The waiter takes EX on that same binary name under RIGHT, checks the
parent-dequeue restriction and the immediate conflict under LEFT, and prints
QUEUED LEFT. Enter RELEASE on the holder. The waiter must acquire LEFT
and verify the 16 bytes written by the holder. Release the Unix EX after
both processes print PASS.

The Unix master handles one system root tree per admission in a committed
membership view. Recovery of live Unix process and master copies across
membership changes and general-purpose application access remain separate
from these application-level checks on OpenVMS.

### A cycle across two resource masters

Build `tests/openvms/dlm_cycle.c` with `CC DLM_CYCLE.C` and
`LINK DLM_CYCLE.OBJ` on each OpenVMS node. Define a foreign command for
the resulting image in each terminal. Use accounts with SYSLCK privilege
and two fresh system resource names of at most 31 bytes each.

1. Run `DLM_CYCLE cycle_a cycle_b` on the first member and
   `DLM_CYCLE cycle_b cycle_a` on the second. Each process takes EX on
   its first resource and prints the lock ID and the resource master's CSID.
   For a distributed search, verify that the two master CSIDs differ.
2. After both terminals show `HELD`, enter `ARM` in each terminal. Each
   process keeps its first EX and requests EX on the other's resource.
3. Exactly one process must report `VICTIM` with lock completion
   `SS$_DEADLOCK` (0E0A). It releases its first EX. The other process
   must then report `GRANTED` with `SS$_NORMAL` (0001). Both print
   `PASS cycle` after releasing their remaining locks. Either process
   can be selected. A timeout fails the test.

This test exercises applications on two native OpenVMS members. Verifying a
Unix member as an application lock owner in the cycle requires running an
owner on that member.

### Deadlock at a process with a remote master

Run `DLM_CYCLE LOCK_A LOCK_B witness` on the first member. Its additional NL
lock establishes both root resources there. Start `DLM_CYCLE LOCK_B LOCK_A`
on the other member, and confirm that both `HELD` lines report the same
master. Enter `ARM` on both terminals. The second member now contributes a
held process copy and a pending process copy to the same search.

For a conversion cycle, use `DLM_CYCLE --convert LOCK_C` on each member.
Wait for both `HELD` lines, then enter `ARM` on both terminals. Each process
starts with PR and asks to convert that same lock to EX. The victim must
report `SS$_DEADLOCK` with its original LKID still held in PR. Once it
releases PR the other process must report `SS$_NORMAL` with its original
LKID held in EX. Both participants query their actual modes with `SYS$GETLKIW`.
Repeat with the other member starting first and a fresh resource name.

The internal `--cluster-convert-ex NAME --release-on-input` client obtains
PR at the remote master. The first input requests EX. A second input releases
the resulting EX or the original PR after a canceled conversion. The OpenVMS
`--convert` test accepts `CHECK` while holding PR to print its LKID, master
CSID and conversion count; `RELEASE` explicitly releases that PR.

VAX OpenVMS 7.3 reported one pending conversion before and after voluntarily
moving the resource to Linux x86-64 or NetBSD amd64. VAX retained its PR and
LKID. Releasing it allowed the Unix client to acquire EX on the new master.
With Alpha OpenVMS 8.3 as master, two competing PR-to-EX conversions caused
the Unix request to be selected as the victim. Unix canceled only its
conversion and kept PR. Alpha acquired EX after Unix explicitly released PR.

### Deferred Unix application interface

Exposing cluster locks to external Linux and NetBSD programs is on the
backlog. The public C API and ABI, compatibility with Linux libdlm, and any
operating-system interface will be decided in that work. Native cluster
membership, lock messages, recovery and internal interoperability tests
continue independently of this decision.

One candidate application test for that backlog is concurrent updates to one
indexed RMS file from VAX, Alpha, Linux and NetBSD. A writer reads a counter
by key while holding it for update, increments it, and commits the update.
A competing writer must wait or receive a record-lock conflict. After a
successful retry it must see the previous writer's value. With no injected
failures the final counter must equal the initial value plus the total number
of successful updates. Check a second key independently and reopen the file
from every participant to verify the results.

The existing two-OpenVMS test above supplies the reference. Extending it to
native Unix writers requires an RMS-compatible record-access implementation
and a shared-file access design, including index and cache coordination.
Serving the backing disk over MSCP exercises storage. Sending record requests
to an OpenVMS process exercises remote record access. Record which member
owns the lock when claiming native participation by a Unix writer. The choice
of a Unix RMS implementation remains open.

### A long wait on a remote process lock

The member in the first slot of the committed lock directory issues timestamps
for distributed deadlock searches. An elected Unix issuer accepts a timestamp
request from its originating member and sends SRCHDLCK to that member. The
expiration is an OpenVMS absolute time. The interval is 50 ms multiplied by
two to the power of the request's lifetime field. While that timestamp is in
use the issuer sends REDO_SRCH for the original lock. A directory rebuild
resets the issuer's expiration. Issuing the timestamp starts the search.
Following dependencies and choosing a victim are separate operations.

An incoming SRCHDLCK names a process lock by its local LKID. The process
search follows the owner's other waiting and converting locks to their masters.
Each hop carries the receiving master's LKID, the original search identity
and its timestamp. A lower deadlock priority wins. A zero-priority candidate
already in the message stays selected. A search preempted by a newer timestamp
requests a retry at the origin with a longer lifetime. An owner visited twice
under the same timestamp follows its waits once.

The one-lock command-line client has no other waiting locks while it holds
EX. The search ends at that owner and EX stays held until the application
releases it. The multi-lock traversal is tested in the DLM library. A live
cycle with an application owning multiple Unix locks is a separate check.

To exercise this path, seed a resource on one OpenVMS member and acquire EX
from Unix with `--cluster-wait-ex NAME --release-on-input`. On the other
OpenVMS member start `DLM_PAIR contender NAME` and wait for its `QUEUED`
line. Leave the Unix owner running until it prints `action=search_end` with
the local process lock ID. Release EX from standard input. Verify the
contender acquired EX with the published value and Unix acknowledged the
dequeue. An elapsed delay on its own does not establish that OpenVMS sent
a search.

### A proposal to remove a member

On an established cluster connection, the coordinator locks the transaction
and exchanges TOPOLOGY messages with existing members. Each reports its own
reachable slots. Two nodes can report different maps while they detect the
loss of a third node. RECONFIG carries the proposed membership, the quorum,
the expected votes and the rebuild type. Its membership sequence and
expected votes occupy different offsets from those in JOIN. A proposal
alone leaves the previous membership in effect.

The offline decoder accepts a P27 TOPOLOGY request or reply and a phase-one
RECONFIG request. In a capture between OpenVMS VAX and Alpha after a third
member left, the coordinator proposed the two surviving members and a
directory rebuild. The topology reply encoder reproduced the captured
response fields on Linux x86-64 and NetBSD amd64. In a separate live run, the
Unix client still exited when the connection to its OpenVMS master closed.

The membership library stages a removal against the last committed view.
It checks the coordinator's full CSID, the transaction number, the cluster
formation and the extended membership sequence. The proposed set must
include the receiver and the coordinator and fit both reported maps. An
UNLOCK before commitment discards the proposal. Phase two removes the
departed slots, advances the rebuild generations and starts barrier one.
Granting application locks requires a quorate membership and completion
of the node's own recovery work.

For clusters in which only nodes vote, the phase-one receiver considers every
fully connected group that includes itself. Links must be present in both
directions. The group score is 256 times its total votes plus its member count.
A strictly higher attainable score causes the receiver to decline the proposal.
An equal score leaves the proposal eligible. Slot zero is reserved for the
quorum disk. An active voting disk contributes its votes once for a group with a verified path.

Tests cover every directed four-node topology with the coordinator link
present. On both Unix platforms, replaying an OpenVMS exchange accepted the
captured score of 514 and declined a modified proposal with a score of 513.
The live tests below cover a narrower case in which all reachable members
remain together.

In two four-member virtual cluster runs, one Unix member voted and held
an EX lock at an OpenVMS master. The other Unix member released its own
lock, left and rejoined with the same system ID, a different software
incarnation and a new CSID. Linux retained its lock at Alpha in one run.
NetBSD retained its lock at VAX in the other. The waiting OpenVMS request
stayed queued through removal and readmission. It obtained EX once after
release and verified all 16 value bytes. These runs used directory rebuilds.
Partial directory cleanup also ran with live OpenVMS waiters at both Unix masters.

The selection of the surviving group matters. In a separate run, all three
remaining nodes reported identical connectivity. The two OpenVMS nodes
could count one disk vote together. Adding a nonvoting Unix member without
a path to that disk cost the group that vote. The coordinator selected
the two-node group (770 points) over the three-node group (515 points).
A connected node can therefore be excluded before phase one.

### Fatal local membership errors

In `--cluster-join` mode, the Unix member restarts its complete process image
if an open CM connection belongs to a different incarnation of the same SCS system than
the established path. A first connection and a peer returning after its CM
connection closed have separate lifecycles. A single PPD offer cannot update
the identity bound to an open connection.

SCS preserves the peer's SYSAP reason through the disconnect callback.
An explicit cluster removal (`DISC_REQ` with status `0x800A`) triggers the
same restart. A cluster reason marked fatal also applies to a rejected
connection attempt. A nonfatal rejection with the removal code does not
prove that an established member was removed. An ordinary network timeout
only starts connection recovery.

The member logs the cause, stops servicing requests, closes its transports
and backends, and executes the daemon again with its original arguments.
The PID stays available to the service manager. The new image generates its
own incarnation and performs a fresh admission. Process locks, grants, value
blocks and CM sequence numbers from the old image have no owner in the new
image. Surviving cluster members perform their normal owner-loss recovery.
An operator stop takes precedence if requested during cleanup.

On Linux x86-64 and NetBSD amd64, a test build introduced a one-time mismatch
in its own open-connection record while holding an exclusive lock. The VMS
waiter received the lock with an invalid value block, published a replacement
and verified all 16 bytes. The restarted Unix executable kept its PID, joined
under a different incarnation and obtained a fresh exclusive lock with the
published bytes. Fault injection is confined to the test build.

In separate four-member tests, VAX sent an explicit removal to each of
Linux and NetBSD after the voting Unix member left. The other Unix member
held EX and had no direct quorum disk path. The waiting OpenVMS process
received `SS$_VALNOTVALID` and checked its replacement value. In each case
the removed participant rejoined with a new incarnation and CSID, queued
for a new EX and verified all 16 value bytes after the holder released it.

### Membership generation during admission

A member records its membership sequence when it joins and whenever it loses
quorum. It retains that value across committed transitions while quorum is
absent. An incoming ENTER can carry a saved generation from the candidate's
previous membership. The receiver checks the founder and formation time before
using it. An incumbent also checks the valid generation forwarded in a JOIN
proposal from its reserved coordinator. A newer low 16-bit sequence while
below quorum takes the participant's fatal restart path. Ordinary quorum loss
continues to permit recovery.

A competing ENTER can arrive during an existing transition or after a candidate
selected its coordinator. Busy and outranked members can defer it while keeping
their sessions. An elected Unix member handles one admission at a time.
A second ENTER while that admission is pending leaves the original
candidate and transaction intact.

### Coordinator reservation and lock ordering

The coordinator reserves the first incumbent in signed system ID order whose
connection has no long break. When that member is local, the coordinator
allocates a transition number directly. A remote reservation carries the
previous transaction number, the current phase and the JOIN operation code.
The responder reports its own transition context. Only an ACK matching the
member CSID and outstanding response ID can advance the transaction number.
Allocation skips zero on wrap.

Before requesting LOCK, the coordinator selects the current membership and
one candidate. It starts with the committed expected votes, raises them to
the largest selected node's expectation or the total votes, whichever is
higher, and calculates a majority. A quorate cluster declines an addition
that would leave it below the new quorum.

The assigned disk votes and the votes currently counted toward quorum have
different lifetimes. A coordinator with a direct path includes the committed
disk vote limit when taking the minimum across accessible paths. The disk
contributes once when the names match and at least one path is active.
A coordinator without a local path can learn the disk name from the selected
remote systems. A remote system reporting no access cannot confirm a match.

The proposal preserves the founder, formation time and current membership
and lock generations. It marks an incoming generation valid only for the
same cluster formation. A zero-weight candidate joining a cluster that
already has a weighted directory member can use MERGE. Other additions
require a directory rebuild.

After provisional CSID assignment, the coordinator takes its local lock and
requests one remote lock at a time in system ID order, including the joining
node. Each accepted reply extends the list of peers to unlock on cancellation.
If cancellation races an outstanding LOCK, its ACK still obliges the
coordinator to send that member an UNLOCK.

Once every selected node has granted LOCK, the coordinator describes each
selected node to the candidate. It waits for every DESC reply before sending
the candidate's description to all remote participants, including the
candidate itself. Replies can arrive out of order. Both the sender's full
CSID and the outstanding response ID must match. A refusal cancels the
description exchange and requires the coordinator to unlock the participants.

After both rounds succeed, the coordinator sends the candidate a VEC message
for each free slot in descending order. These messages carry the last
committed generation and require no individual reply. The candidate's
provisional slot is still free in the committed vector, so the candidate
receives both its new CSID in DESC and the preceding generation in VEC.

Phase one sends each locked remote participant a JOIN with its own response
ID and send time. A refusal prevents commitment even if the remaining
participants accept. When every recipient has accepted, the coordinator
queues a PH2 notification on each remote stream and applies the same
membership change locally. Directory recovery still has to finish before
the new generation can serve requests.

If a candidate disconnects before commit, the Unix coordinator cancels its
pending admission and unlocks the surviving participants. An outstanding
LOCK to another member can still return a grant. Cancellation waits for
that response so the grant is released too. A Unix candidate receiving
UNLOCK retains its SCS connection and highest transaction number and
schedules a new admission attempt after the short CM timeout.

### Recovery after an incoming JOIN

For a directory rebuild, the coordinator records the local node and the
remote READY responses for the current transaction. It releases a step
only when the complete membership has responded. It sends DOSTEP in
descending slot order. After step four, registration of a locally mastered
root at a remote directory must finish before the local node is ready
for step five.

A MERGE can be followed by a separate RECONFIG initiated by OpenVMS.
The Unix receiver reports its own reachable slots in TOPOLOGY. It accepts a
directory or partial rebuild when the proposed set matches all its reachable
members, includes the receiver and coordinator, and fits the coordinator's
map. It checks formation, generation, quorum and merit before agreeing.
When a process copy loses its master, the participant checks the proposed
directory before voting. The proposed map must assign the root to a
surviving member. A zero directory weight permits late recovery.

Phase two retires the departed connection and preserves its slot generation.
At step four a directory rebuild redistributes the ranges. A partial rebuild
keeps the existing ranges and removes registrations owned by departed masters.
Local release resumes after step twelve if the remaining votes meet quorum.
An isolated node cannot elect itself by expiring a reconnect timer.

In separate virtual cluster tests, OpenVMS Alpha 8.3 selected Linux x86-64
and NetBSD amd64 as JOIN coordinators alongside VAX/VMS 7.3. Each Unix
member already held an exclusive lock. Alpha joined by MERGE, initiated
a directory rebuild and released all twelve steps. A nonblocking request
from Alpha could not acquire the lock. Its queued request acquired it once
after explicit release and read the original 16-byte value. The reverse
direction, with Unix releasing the recovery steps, has integration test
coverage.

### Loss of a lock owner at a surviving Unix master

At step two the master removes the committed departure's copies by full
CSID, visiting each child before its parent. An abandoned PW or EX grant
invalidates the value block and advances its sequence. For a conversion
the held mode controls invalidation. A pending request with no grant
cannot invalidate the value. The master retains the order of surviving
requests. At step eight it may grant unprotected requests. A protected
queue head waits until step eleven without blocking other resources.

Four partial rebuilds exercised this path in a virtual cluster with
Linux x86-64, NetBSD amd64, OpenVMS VAX 7.3 and Alpha 8.3. Each Unix
master survived loss of the other Unix participant in two states. When
the departing member held EX, the OpenVMS waiter received EX once with
`SS$_VALNOTVALID`, published a new value and verified all 16 bytes.
When the departing member was queued for EX, the master retained EX
until explicit release. The OpenVMS client then read all 16 original bytes.

### Loss of the resource master

The participant projects the directory using reachable members and their
committed weights. At step four surviving masters register their roots.
Members with a positive weight rebuild their process copies at step five.
Members with a zero weight do so at step six. A local directory can assign
an unclaimed root to the first survivor to request it, including a remote
member that arrives before the local process starts recovery.

With a remote directory or a known replacement master the process sends
`REBLDLOCK`. The request includes the process lock ID, current and requested
modes, queue state, request sequence and value information. The second
generation field contains the directory generation during failover and the
partial generation during a planned move.

The process waits for a correlated reply before reporting readiness for
the next recovery step. The directory can authorize local ownership or
redirect the request to the selected master. A retry restarts the directory
lookup after one second. A successful remote rebuild updates the master
CSID and master lock ID. A waiter retains its queue state until a separate
grant arrives. A new local master keeps the remote directory association
so it can remove the registration when the last copy goes away.

At step eight a new local master checks value validity and processes eligible
waiters. A surviving EX preserves its value. When the old master held EX
and only waiters remain, the next grant carries an invalid value. The
participant handles one named process root and remote copies of that tree.
It does not provide a general application lock interface.

### Four-member recovery tests

The same source revision ran on Linux x86-64 and NetBSD amd64 alongside
VAX/VMS 7.3 and OpenVMS Alpha 8.3. All 14 scenarios passed in 16 attempts.
One attempt timed out waiting for a cumulative acknowledgement and the
VAX test program later reported an AST fault. Another stopped during JOIN
with a kernel double fault in the emulated Linux guest. The two scenarios
passed on repeat. The causes of the guest faults remain unresolved.

| Scenarios | Change | Required result |
| ---: | --- | --- |
| 2 | Isolate each Unix member in turn while it holds EX. | Defer release below quorum. After reconnect, each OpenVMS waiter receives EX once with the original 16 bytes. |
| 2 | Remove and readmit a member while another holds EX. | The returning member keeps its system ID, changes incarnation and CSID, and makes a fresh request. The surviving lock stays held. |
| 2 | Explicitly exclude a Unix holder. | Restart the member process. Verify the invalid value warning on OpenVMS, replace the value and check the new grant after rejoining. |
| 4 | Lose an owner or waiter at a surviving Unix master during partial or directory recovery. | Losing the EX owner invalidates the value. Losing a waiter preserves it. Check the order of the grants. |
| 4 | Lose the master while the surviving Unix process holds EX or waits for it. | Restore the OpenVMS request and preserve queue order. Verify the 16-byte value or the warning and a replacement value. |

Each accepted run checked membership and votes on both OpenVMS systems
before and after the failure sequence. The two original OpenVMS members
remained after the Unix processes left. Additional tests exercised remote
directory decisions, including redirection to a third member. The separate
[quorum disk tests](#unix-as-a-quorum-disk-watcher) cover loss of the last
storage path.

### Acknowledged CM messages

Each CM peer owns a FIFO of pending and transmitted P27 messages.
SCS send credits and the NISCA transmit window independently limit a burst
of VEC messages. When either runs out, later messages wait in sequence.
An acknowledgement cannot advance past a message that has yet to go
on the wire. A cumulative CM
acknowledgement frees the corresponding transport copies. A DLM request
that expects a reply keeps its response ID and lock state until the DLM
operation completes. The send sequence skips zero. The sender keeps the
unacknowledged span within the positive range of a signed 16-bit sequence
difference, including wrap.

For a short reconnect to the same member incarnation, the stream accepts
the peer's last received sequence and selects the remaining messages in
order. Replay preserves their request IDs and send sequences and refreshes
the cumulative acknowledgement in each header. If the transport stops
accepting data, replay retains the first unsent entry. Another reconnect
uses the peer's newly confirmed position. A fresh CM incarnation starts
with an empty stream.

### Short reconnect in the member runtime

A committed P27 member keeps its lock state, membership view and message
queues while a path is down. On reconnect, the peers identify the same
software incarnations, exchange type-2 connection data and resume from
each other's cumulative CM acknowledgement. Incoming and outgoing SCS
connections use the same receive stream. When outgoing attempts cross,
the lower SCS system ID has precedence. Each replay uses available SCS
send credit. Lock traffic that still has a destination in the committed
view can wait for that member's path.

The reconnect offer reports the committed member count, votes and quorum.
The Unix member counts its own node votes and votes from members on open
connections when deciding whether a local lock release can proceed. It also
counts the committed disk votes while its own quorum disk watcher is active.
A release waits while the total is below quorum. The
`--cluster-join` option accepts `--reconnect-seconds N` (1 through 65535,
default 20). The short-break interval starts when the connection breaks
and uses the larger of that setting and the peer's advertised maximum VC
timeout, in seconds.

On Linux x86-64 and NetBSD amd64, a virtual link outage closed both
connections to OpenVMS. Tests held an EX lock across the outage, lost a
DEQUEUE in transit, and requested release after both voting connections
closed. VAX and Alpha acted as resource masters. The held lock kept its
CSID association and lock ID. In the lost-DEQUEUE case the master reported
the preceding sequence on reconnect and accepted the retransmitted
DEQUEUE. In each case the waiting VMS client acquired EX once and verified
all 16 bytes of the value block. A second Linux run delayed the local dial
in the test build. Both OpenVMS peers then initiated reconnects and the
running Linux member accepted them with the same held lock.

During a longer outage, expiration of the reconnect interval stops retries
for the old connection. The member records `long_break` and waits for a
coordinator decision. A timeout alone cannot release a lock, acknowledge
a DEQUEUE or remove a member. The member logs `removal_complete` after
the last recovery step. If OpenVMS explicitly removes the Unix node itself,
the [restart path](#fatal-local-membership-errors) discards the old process
image before the node requests a fresh admission.

### Adding a member while Unix holds a lock

A joined Unix node can receive the coordinator's transaction to add one
member. It checks the newcomer's system ID and incarnation against its own
connection, stages the proposed membership, and publishes it at phase two.
For a directory rebuild it replaces the old directory map and accepts the
surviving masters' registrations. A granted process lock at a surviving
master retains its lock IDs and value throughout this transition.

Use `--accept-cluster-peers N` with `--cluster-join` to discover up to
`N` authenticated peers on the selected interface. A candidate waits until
its known members cover the membership count advertised by the cluster
before requesting entry. With `--run-forever` and no lock probe, it
continues serving the directory after joining.

A four-member virtual cluster exercised both DIR and MERGE with Linux
and NetBSD taking turns as the incumbent. When Unix mastered the root,
the VAX waiter kept its queue position and received EX with the original
16-byte value. After a directory move, a new Alpha lookup found the
original master. When Unix waited at an Alpha master instead, the
pending conversion survived the JOIN and received the same value before
Unix released the lock to VAX. The two Unix participants then closed
their SCS connections and exited successfully.

The Unix member links each remote process copy to its local owner until dequeue.
An asynchronous grant addresses a copy by its process LKID and carries the LKID
assigned by its master. The member checks both IDs and the sending master's
CSID before changing that copy. A grant arriving after removal of its process
copy is consumed without waking another waiter. The command-line lock client
currently holds one root. The in-process tests register multiple outstanding
copies and give two masters the same numeric master LKID.

### Clusterwide logical names during an OpenVMS boot

When OpenVMS announces that its clusterwide logical name service is active,
a Unix member acknowledges the announcement on the CM connection. The reply
carries the original response ID and the Unix member's local status and
database sequence, both zero. Linux and NetBSD do not host the logical name
database. OpenVMS members continue to replicate their logical names among
themselves.

In the VAX 7.3 and Alpha 8.3 interoperability test, Alpha first joined the
cluster. Its normal startup procedure then ran with Linux x86-64 and NetBSD
amd64 each holding a separate EX lock. Both Unix members answered Alpha's
ACTIVE request, and the two OpenVMS nodes could create, change and remove
a clusterwide logical name. Each OpenVMS waiter was granted EX once after
its Unix owner released the lock and verified the original 16-byte value.
This test exercised the Unix members as recipients of the announcement.
Coordination of an incoming member's ENTER request is a separate role.

### Unix as a quorum disk watcher

The target includes Linux x86-64 and NetBSD amd64 as quorum disk watchers.
A watcher's disk votes and a node's own votes have separate sources. A member
can have zero node votes and still verify the disk. For an installation that
requires the loss of the storage node to suspend cluster operations, choose
node votes, disk votes, available paths and the expected vote count together.
A storage daemon can also fail while its host remains a member.

The offline diagnostic `mscpd-wire-decode quorum-file FILE.hex` reads the two
512-byte blocks of an OpenVMS version 2 quorum file in hexadecimal. It also
accepts the native 516-byte transfer containing the owner block and the
four-byte activity counter. An activity-only update transfers four bytes at
the start of the second block. The decoder checks
the owner block checksum, signature and format version and displays recorded
ownership, quorum and activity. A checksum-valid initial template can have
the ignore flag set and no owner. Record decoding alone cannot establish
that the disk is currently accessible to the cluster.

To inspect a disk image or raw device directly, use
`mscpd-wire-decode quorum-disk DEVICE_OR_IMAGE FIRST_LBN`. Supply the decimal
logical block number for virtual block 1 of `[000000]QUORUM.DAT;1`, obtained
from the mounted volume's file header on OpenVMS. Verify that virtual block 2
occupies the next logical block and that the input starts at the same volume
origin. The command opens the input read-only and reads exactly those two
512-byte blocks. A valid sample reports the recorded owner and activity at
the time of that read. Two samples can be compared while a watcher is active.

The allocation extent may be larger than the two blocks used by the protocol.
During a native OpenVMS watcher test the file occupied three blocks. Its owner
record retained the vote count from the last owner write while the second
block's activity counter advanced. Query the Connection Manager for the
current vote count and watcher status.

The Unix member can watch the same quorum file through a direct block path.
Use the following options with `mscpd-nisca-active --cluster-join --run-forever`.
The standalone storage controller keeps its existing operating mode.

| Option | Meaning |
| --- | --- |
| `--quorum-disk PATH` | Direct Linux block device or NetBSD raw character disk for the same volume that OpenVMS selected. |
| `--quorum-name NAME` | Counted OpenVMS disk name as shown in the cluster block. Match its spelling exactly. Quote dollar signs in shell commands. |
| `--quorum-lbn N` | First of the two consecutive 512-byte blocks allocated to the quorum file. Confirm the allocation on OpenVMS before enabling the watcher and after a volume or file replacement. |
| `--quorum-disk-votes N` | Proposed vote count for this disk, 0 through 127, default 1. Every observer of one disk refers to the same contribution. |
| `--quorum-interval SECONDS` | Poll interval, 1 through 32767 seconds, default 3. |

Supply the path, name, and LBN together. The member writes a current owner
record and confirms four consecutive activity updates before it answers a
same-disk inquiry as a trusted watcher. Disk I/O runs outside the network
event loop. A failed transfer or flush withdraws the local role. A quorum
change from the coordinator stages the disk contribution in phase one and
installs it in phase two. A quorum-only transaction preserves the membership
sequence and lock directory. Other members can still supply an active path.

This implementation covers a member joining an established cluster. Supply
a storage path whose identity and block mapping remain stable. Maintaining
a pending owner refresh across member eviction, arbitrating two independent
formations, and forming a new cluster from Unix remain separate scenarios.
An unresolved connection to a committed member suspends local disk arbitration.
A foreign owner leaves this watcher inactive.

In virtual-cluster tests, OpenVMS observed Linux x86-64 and NetBSD amd64 as
active watchers. Removing the only direct disk path dropped the vote total
from three to two while the Unix member stayed in the cluster. OpenVMS VAX
7.3 and Alpha 8.3 both observed the NetBSD path loss and restoration. The
quorum threshold stayed at two throughout.

A four-member run gave Linux and NetBSD independent paths to the same
virtual disk. Both OpenVMS systems reported the following vote totals. The
cluster system IDs and membership of both Unix nodes survived both path
removals.

| Linux path | NetBSD path | Active watchers | Cluster votes | Quorum |
| --- | --- | --- | ---: | ---: |
| Up | Up | Linux and NetBSD | 3 | 2 |
| Down | Up | NetBSD | 3 | 2 |
| Down | Down | None | 2 | 2 |

The following tests crossed the quorum threshold with an EX conversion already
queued. Each Unix watcher had zero node votes. Its network connection stayed
up while its only disk path was removed and restored.

| Lock clients | Sole disk watcher | Node votes | Disk votes | Quorum | Votes before, during and after path loss |
| --- | --- | ---: | ---: | ---: | --- |
| VAX/VMS 7.3 | VAX/VMS 7.3 | 1 | 1 | 2 | 2 → 1 → 2 |
| OpenVMS Alpha 8.3 | Linux x86-64, then NetBSD amd64 in separate runs | 1 | 1 | 2 | 2 → 1 → 2 |
| OpenVMS Alpha 8.3 | Linux x86-64, then NetBSD amd64 in separate runs | 2 | 1 | 3 | 3 → 2 → 3 |

On the client system, one process held EX and a second queued its conversion
to EX. In each healthy control the waiting process acquired EX within 1.2
seconds of the input authorizing the holder to release it. In the path-loss
runs the same input arrived below quorum. The waiting process received no
grant during the observation interval of over eight seconds. When the same
disk returned, the conversion completed once, the contender verified all
16 bytes written by the holder, and both processes returned normal status.

For the Unix-watcher cases, Alpha reported loss and restoration of dynamic
quorum. An independent VAX kernel measurement recorded the corresponding
vote count and threshold. These checks distinguish the committed cluster
vote total from the consumer's ability to continue processing locks.

A further test placed the EX holder and resource master on the Unix watcher.
An Alpha process queued an EX conversion. A second Alpha process held NL and
verified the master's cluster system ID with GETLKI. When the last disk path
disappeared, the Unix member deferred its local release with two votes and a
quorum of three. Restoring that path allowed the Alpha waiter to acquire EX
once and verify the 16-byte value published by Unix. Linux x86-64 and NetBSD
amd64 each passed this sequence. After both node votes again sufficed, each
Unix member closed its two SCS sessions with the disk still attached.

A CM STATUS request reports whether each peer has a quorum file path
(`qf_noaccess`), is active on that path (`qf_active`), or currently verifies
the file (`qf_watcher`). The reply also carries the node's dynamic quorum
status, its proposed disk vote count and a counted disk name. A peer can
report one proposed disk vote with no direct access. Do not sum the disk
votes reported by different peers. Use the cluster-wide count reported by
the Connection Manager.

For a Unix member joining an existing cluster, `--cluster-join --node-votes N`
sets its own vote contribution (0 through 127, default 0). `--expected-votes N`
sets the total votes the node expects in the cluster (1 through 127, default 1).
The node advertises a quorum of half its expected votes, rounded down, plus one.
The cluster maintains its own committed quorum and expected vote count.
The standalone HSC storage profile has no node vote settings.

On OpenVMS, query `F$GETSYI("CLUSTER_VOTES")`, `F$GETSYI("CLUSTER_QUORUM")`
and `F$GETSYI("CLUSTER_EVOTES")` on each surviving member. With two OpenVMS
nodes contributing one vote each and a Unix member contributing one, the
two remaining OpenVMS votes still meet a quorum of two after the Unix
member leaves. The cluster's expected vote count can remain at three.
