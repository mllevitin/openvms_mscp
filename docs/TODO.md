<!-- SPDX-License-Identifier: Apache-2.0
     Created by mlevitin & Codex. -->

# TODO

## Memory use and data transfers

The baseline is commit `db90ee1`, built with GCC at `-O3` on Linux x86-64.
The counts below come from local handlers and the release executable. Cluster
throughput, peak resident memory and the effect of the proposed changes still
need measurement.

| Priority | Open item | Baseline and intended change |
| --- | --- | --- |
| High | DLM resource and lock lookup | Creating 256, 512 and 1,024 distinct four-byte child names under one parent took 32,640, 130,816 and 523,776 calls to `memcmp`. Index children by parent and binary name, and master lock copies by member and process lock ID. Preserve grant and conversion order. In the 1,024-child case the handler made 2,048 allocations for 352,256 bytes. Re-evaluate allocator cost after indexing. |
| High | Disk and tape READ | The payload passes through three userspace copies on its way from the storage buffer to the NISCA transmit cache. Use the original immutable buffer for both first transmission and retransmission as described below. |
| High | Transfer packet initialization | The release build clears 2,080 bytes for each outgoing segment and for a 29-byte request-data message. Initialize the metadata and every transmitted byte, including reserved wire fields. Leave unused capacity untouched. |
| Medium | Disk and tape I/O buffers | Normal data commands allocate a buffer and clear the full buffer before freeing it. Evaluate reuse within a total memory budget. A buffer can return to the pool only after the worker and transport release it. Track the actual data length, including short tape records. Preserve zero-filled ERASE data. |
| Medium | Connection Manager replay queue | After 16,385 sends followed by a cumulative acknowledgement, the empty queue retained 32,768 slots (4,325,376 bytes). Reclaim excess capacity after a burst while keeping a small reserve for normal traffic. Preserve outstanding messages across reconnects. |
| Medium | DLM directory allocation | An empty directory reserves 512 KiB of bucket pointers on x86-64. During rebuild the old and new tables coexist, and destruction scans all 65,536 buckets. Grow the bucket array with occupancy, keep the entry limit independent, and retain the old table if allocation fails. |
| Low | NISCA channel reset | Creation uses `calloc` and then explicitly clears the 128,464 bytes of transmit and receive slots. Opening the channel clears them again. Invalidate slot metadata on reset and ensure old payloads cannot be observed after reconnect. |
| Low | Queued disk responses | Under backpressure each deferred response allocates a 208-byte node and copies a 200-byte action twice. Detach the node before dispatch, keep it alive through callbacks and release it afterwards. |
| Low | Multicast HELLO | Discovery clears a 9,640-byte temporary peer every three seconds. Give the multicast sender the runtime context directly. |

### Zero-copy READ and retransmission

- [ ] Represent a transmit entry with owned protocol metadata and a retained,
  immutable slice of the storage buffer. Record its offset, length, sequence
  and owning reference. Bound both the entry count and the total storage
  memory retained by outstanding frames. An outstanding slice can keep an
  entire I/O buffer alive.
- [ ] Submit the encoded headers and payload as one Ethernet frame. Use
  `sendmsg()` with `iovec` on Linux. Verify one-frame `writev()` on the target
  NetBSD BPF device for file-image READ. Keep explicit wire byte order on both
  platforms. The target is zero payload copies in userspace after the backend
  read. Kernel and device copies are outside this count.
- [ ] On retransmission, retain the original sequence and payload and update
  the transport acknowledgement and flags. Use the same tape record already
  read. Release each frame's reference exactly once on acknowledgement or
  channel teardown. Cover send failure, command cancellation and reconnect.
- [ ] For in-order receive, pass a borrowed frame through synchronous decoding.
  On NetBSD, evaluate decoding directly from the BPF batch while it remains
  valid. Keep an owned copy for reordered frames that outlive their receive
  buffer. For WRITE, retain the copy into the command buffer used by the
  asynchronous storage worker. Preserve duplicate-content checks and storage
  COMPARE and write verification.
- [ ] Exercise single-frame and segmented READ, partial and lost acknowledgements,
  cancellation followed by retransmission, send failure, channel reset, short
  tape records, and concurrent reads and writes. Check transmitted wire bytes,
  repeated payload identity, reference release and peak retained bytes. Compare
  CPU cost, throughput and peak memory against the baseline with the same
  workloads. Exercise Linux and NetBSD on their supported backends.

To repeat the DLM comparison count, create the parent first, then submit NL
locks on distinct four-byte child names through the same request handler as
`tests/unit/test_dlm_master.c`. Count `memcmp` and `calloc` around child
creation only. Memcheck reported zero errors and zero live heap bytes after
master destruction in the baseline run.
