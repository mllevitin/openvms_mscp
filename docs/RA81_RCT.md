<!-- SPDX-License-Identifier: Apache-2.0
     Created by mlevitin & Codex. -->

# RA81 replacement control table design

**Design for issue #10.** The released controller profile remains
`cmdnas-hsc`. The experimental disk address tests do not establish that a
writable RA81 can be mounted. Do not enable the proposed profile until its
recovery and interoperability tests pass.

## Implementation status

The [RA81 codec](../include/mscpd/storage/ra81.h) classifies nonempty
physical ranges and validates one unpadded RCT copy in memory. A clean
table must match the supplied 64-bit volume serial and have a unique LBN
for every active mapping. Interrupted phases require recovery before the
descriptors can be trusted. The validator deliberately returns
`MSCPD_RCT_RECOVERY_REQUIRED` for these phases, even if the descriptors
are incomplete. The image profile writes zeroes in unused control fields
and rejects unsupported flags. Data in sector 1 and bytes after the
terminator are opaque to the validator.

Run `ctest --test-dir build -R ra81 --output-on-failure` after building.
The offline utility handles clean V1 images and existing replacement
mappings. Online replacement, recovery and the network profile are pending.

## Offline conversion

Use a regular raw file of exactly 456,228,864 bytes. The source must be
idle. The tool opens the file read-only and obtains an exclusive advisory
lock. It rejects input symlinks and existing output names. Choose a
destination directory you control on a filesystem with hard links and
directory synchronization. The utility creates a temporary file with mode
0600 in that directory, verifies the converted bytes and publishes the
result without replacing another file. Zero-filled ranges can remain sparse.

```sh
mscpd-ra81 import disk.raw disk.ra81
mscpd-ra81 check disk.ra81
mscpd-ra81 export disk.ra81 restored.raw
```

To reproduce a particular volume identity, use a decimal unsigned 64-bit
value, for example `mscpd-ra81 import --serial 1234 disk.raw copy.ra81`.
Otherwise import generates a serial from the operating system random source.
Export resolves all remapped sectors, including alternate spares. Raw files
cannot store the RCT, the volume serial or forced-error bits. The tool
refuses export if any forced-error bit is set.

`check` prints the serial, committed generation, number of mappings and
whether any forced errors exist. It verifies both anchors, the selected
bank, the four RCT copies and their descriptors. It does not checksum the
user payload, inspect Files-11, repair an image or trust a previous
generation after corruption. A failed directory sync can leave a verified
output name in place. Inspect it before retrying.

**Do not serve the extended file as a plain image.** Its first sector is
a private header. Only the exported raw file has user LBN 0 at byte zero.

## Who owns a replacement

The HSC owns bad block replacement (BBR). All hosts reach the same mapping
through the same controller. A host that loses its path during a remap must
never have to finish the controller's transaction. The controller recovers
the disk before announcing it again. Host-managed replacement, including an
xDA-style host REPLACE command, is a different protocol contract.

[DEC's DSA course, section 13.3](https://bitsavers.trailing-edge.com/pdf/dec/dsa/DSA_Troubleshooting_Course_Student_Guide_Mar89.pdf#page=382)
assigns this work to the HSC. [RAUTIL, section 16.4.4](https://bitsavers.trailing-edge.com/pdf/dec/dsa/DSA_Troubleshooting_Course_Student_Guide_Mar89.pdf#page=466)
describes the host view of the first copy. Advertising zero copies while
leaving host replacement enabled is unsafe. A writable mount can lead a
VAX class driver into a recovery path with no table to read.

This decision applies to MSCP disks. The separate TMSCP connection retains
the EMULA controller, server-local unit numbers and the generic MKX00 media
type. Sharing a process does not turn a SCSI tape drive into a TA78.

## Disk contract

| Field | Proposed value |
| --- | --- |
| STCON | Controller class 1, model 1, controller-managed replacement (CF_REPLC) |
| GTUNT | RA81, 51 logical blocks per track, 1 track per group, 14 groups per cylinder |
| GTUNT service area | 765 blocks between copies, 1 replacement block per track, 4 copies |
| Unit flags | UF_REPLC on all unit-characteristic replies, plus the actual write protection |
| ONLINE | 891,072 blocks of 512 bytes, 1,248 user cylinders |
| Unit identifier | Class 2, model 5, low 48 bits equal to (allocation class × 65536) + unit |
| Volume identity | Persistent per medium, independent of the controller and unit number |

The [DKUTIL drive report](https://bitsavers.trailing-edge.com/pdf/dec/dsa/DSA_Troubleshooting_Course_Student_Guide_Mar89.pdf#page=415)
and [RAUTIL parameters](https://bitsavers.trailing-edge.com/pdf/dec/dsa/DSA_Troubleshooting_Course_Student_Guide_Mar89.pdf#page=465)
agree on the geometry. The 17,528 physical spares include 56 tracks in
the service area. Only 17,472 spares belong to the host area.
The controller must check the flags and the RCT fields together before
making the unit available. No support for mechanical diagnostics or a
physical format control table is implied.

### Address decoding

Keep the raw container, host area, service area and replacement pool in
separate address spaces. Never extend the ordinary I/O range check to cover
a whole container. Validate the entire request before allocating a transfer
or touching the first sector, including requests split into 1 MiB chunks.

* User LBNs are 0 through 891071. Reject a transfer crossing the boundary
  as Invalid Byte Count even when only the last byte crosses.
* RCT copies start at LBNs 891072, 891837, 892602 and 893367. The last
  physical span is 561 blocks. All four copies have 139 meaningful blocks.
  Reject padding, overflow and addresses at or above 893928. Require one
  512-byte block for an RCT read. Never expose a replacement block number
  (RBN) as a host LBN.
* Provide the logical first copy to the host. Before enabling the profile,
  verify whether RAUTIL translates requests for other copies itself or
  sends their absolute LBNs to the controller. The utility output alone
  cannot establish that distinction. Test the exact rejection statuses for
  writes to the table and unsupported commands. No host operation may
  mutate the RCT directly.
* Apply the same translation to READ, WRITE, COMPARE, verification and
  every other supported operation that touches data. A short write must
  preserve the remaining bytes of a remapped block. A read-only open
  prohibits all repairs, including recovery writes.

See [MSCP Basic Disk Functions, sections 4.11 and 4.12](https://vt100.net/dec/aa-l619a-tk.pdf#page=46)
and [transfer bounds](https://vt100.net/dec/aa-l619a-tk.pdf#page=64).

### RCT contents

Sector 0 contains the volume serial at byte 0, flags at 8, a reserved word
at 10 and the LBN, new RBN and failed RBN at offsets 12, 16 and 20.
Use explicit little-endian reads and writes. Preserve the volume identity.
FE (bit 7) records invalid data during replacement, BR (13) a failed spare,
RP2 (14) and RP1 (15) the current phase. Both phase bits set is invalid.
Sector 1 holds the saved sector. Keep the permanent forced-error state
separate from the transaction flag in sector 0.

Sectors 2 through 138 hold 128 little-endian 32-bit descriptors each.
Descriptor `r` occupies bytes `4 * (r % 128)` through the next three bytes
of sector `2 + r / 128` using integer division. Bits 0–27 hold the LBN.
Bits 28–31 encode free (0), primary (2), alternate (3), unusable (4 or 5)
or terminator (8). The first terminator is at sector 138, byte 256.
The primary RBN is `LBN / 51`. Reject duplicate live mappings, invalid
ranges and inconsistent primary codes. The 137 descriptor sectors include
a partially occupied final sector. The drawing in the course is less
precise than the descriptor count and the DKUTIL non-padding size.

## mscpd image format V1

One extended image keeps the original blocks, replacement data and recovery
information together. A separate metadata file can be lost during a move,
leaving a perfectly sized file with stale data at replaced LBNs. A raw image
cannot encode the association with that file. Conversion is explicit and
offline. Read the original without modifying it, build a new exclusive
temporary file, verify it, synchronize it, publish without overwriting an
existing name and synchronize the directory. Never convert during startup.
Export walks the current mapping. Refuse a lossless raw export while any
forced errors remain. Existing plain images continue to use `cmdnas-hsc`.

All offsets below count 512-byte sectors of the container, starting at zero.
This layout belongs to mscpd. DEC addresses appear only above.

| Half-open interval | Purpose |
| --- | --- |
| [0, 8) | First format and transaction anchor |
| [8, 891080) | Original user sectors |
| [891080, 893936) | Four RCT copies at the relative offsets above |
| [893936, 911408) | 17,472 replacement sectors |
| [911408, 911664) | Recovery bank A |
| [911664, 911920) | Recovery bank B |
| [911920, 911928) | Second anchor |

The file is 466,907,136 bytes. Only 456,228,864 bytes are user data.
Check magic, version, length, volume identity, generation, state and
checksums before accepting a disk. Keep the existing exclusive backend
lock through recovery and service. The first implementation targets
regular files. A block device would need explicit provisioning and bounds
checks before it could carry this container.

### Clean generation layout

All integers are unsigned little-endian. Offsets in the following tables
are bytes relative to the structure. All unused bytes in a clean header
or active bank are zero. Unknown versions, nonzero reserved fields and
disagreeing anchors prevent opening the image. Import initializes
generation 1 with bank A active. The inactive bank is uncommitted and is
never selected by inspecting its contents.

| Anchor offset | Length | Contents |
| ---: | ---: | --- |
| 0 | 8 | ASCII `MSCPRA81` |
| 8 | 4 | Version 1 |
| 16 | 8 | Volume serial |
| 24 | 8 | Nonzero generation |
| 32 | 4 | Active bank, 0 for A or 1 for B |
| 36 | 4 | CRC-32C of the selected bank, excluding its checksum |
| 4092 | 4 | CRC-32C of bytes 0 through 4091 |

| Bank offset | Length | Contents |
| ---: | ---: | --- |
| 0 | 8 | ASCII `MSCPRCT1` |
| 8 | 8 | Same volume serial |
| 16 | 8 | Same generation |
| 4096 | 111384 | Permanent FE bitmap. LBN n uses bit n modulo 8, least significant bit first, in byte n divided by 8 |
| 118784 | 2224 | CRC-32C of each full 512-byte RCT sector in copy order, 139 per copy |
| 122880 | 4096 | Reserved for eight recovery sectors, zero when clean |
| 131068 | 4 | CRC-32C of bytes 0 through 131067 |

CRC-32C uses the reflected Castagnoli polynomial 0x82F63B78 with initial
and final XOR 0xFFFFFFFF. The ASCII input `123456789` yields 0xE3069283.
A fresh import with serial 0xFEDCBA9876543210 has bank CRC 0xB9CAFC1F
and anchor CRC 0x6223367E. The integration test constructs the same bytes
independently and also checks the rejection of a newer version even when
the header checksum is correct. A future format must use an explicit
offline converter. Never reinterpret an unsupported version in place.

## Replacement and restart

1. Serialize maintenance with the disk's worker. Drain grouped writes on
   this disk at a barrier. Other units continue. Identify a repeatable,
   localized sector failure. A failed sync, full filesystem, lost path,
   permission error or undifferentiated I/O error is insufficient evidence.
   Return a storage error in these cases. Use injected sector failures to
   exercise replacement deterministically.
2. Save the recoverable bytes or a complete incoming sector. Preserve FE
   when valid bytes cannot be recovered. Never return invented data as a
   successful read. Persist a checksummed RP1 intent in the inactive bank,
   synchronize it, publish its generation through the anchors, then update
   RCT sectors 1 and 0. Do not perform destructive tests on user data.
3. Prefer the free primary spare, otherwise select a free alternate. Never
   reuse a failed spare. Persist RP2 and the selected mapping before
   changing descriptors. A failed old RBN becomes unusable. Write,
   synchronize and verify the replacement data before publishing the
   mapping. Bound retries and report exhaustion without aliasing an RBN.
4. Apply the descriptor changes to all four copies, clear the transient
   phase fields, persist the FE bitmap and verify the copies. Synchronize
   the clean generation and both anchors before resuming normal writes.
   Never acknowledge an unsynchronized write. An abort or host detach
   cancels delivery to that request, not required recovery work.
5. On restart, validate both anchors and their referenced banks. Ignore
   unreferenced preparations. Resume a committed intent idempotently.
   Never replay an old sector over a later acknowledged write. A stale
   intent cannot outrank a proven clean successor. Repair a torn copy only
   from a verified generation. Refuse online service for ambiguous state,
   missing recovery data or conflicting mappings. Four copies in one
   file do not protect against loss of the underlying storage.
6. Maintain a per-unit lookup derived from live descriptors. Split I/O
   only at mapping boundaries. Preserve completed byte counts across
   fragments. Clear permanent FE only with a durable full replacement of
   the data. Never put a repair in the ordinary write batch.

## Acceptance sequence

1. Check golden bytes, address boundaries, descriptor 127/128, the last
   spare, invalid codes, duplicated LBNs, padding and truncated copies.
2. Check offline import/export, exclusive ownership, wrong sizes, corrupt
   anchors, wrong volume identity, read-only opens and repeated recovery.
3. Inject failure before and after every write and sync. Cover short or
   torn writes, loss of either anchor, primary, alternate, failed spare,
   exhaustion, permanent FE, clearing FE and loss of every copy of a sector.
4. Exercise two hosts, 16 MiB transfers spanning a remap, compare offsets,
   cancellation, reconnect, controller restart and a busy independent disk.
   Verify the legacy profile and concurrent TMSCP discovery separately.
5. Check both VMS clients in isolation before a shared writable mount.
   Confirm the class driver takes the controller-managed branch and that
   the reported geometry, service reads and data agree. Only then test
   loss and return of a quorum disk and restoration of the prior settings.
