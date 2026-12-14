<!-- SPDX-License-Identifier: Apache-2.0
     Created by mlevitin & Codex. -->

# Run P01–P08 on two OpenVMS nodes

This is a reconstruction of the two-client file workload. It preserves
the file size, record layout, scenario order and cross-node preparation
of the original measurements. The DCL procedure and launch code are new.
Use two members of the same cluster. A and B are roles, so the same kit can
measure VAX and Alpha, VAX and x86-64, Alpha and x86-64, or two Alphas.

| Trial | A | B |
| --- | --- | --- |
| P01 | Read | Idle |
| P02 | Write | Idle |
| P03 | Idle | Read |
| P04 | Idle | Write |
| P05 | Read | Read |
| P06 | Write | Write |
| P07 | Write | Read |
| P08 | Read | Write |

Both clients stay mounted. They use different files even during P06.
The benchmark measures sequential file I/O through Files-11 and MSCP.
It does not exercise concurrent updates to the same record.

## Prepare the server

Use a dedicated writable test image and an existing Files-11 volume.
A 256 MiB test volume has ample space for a default run. Use one unit
on an otherwise idle controller. Keep both login directories on other
volumes. Only mscpd should open the backing image. See the
[configuration reference](CONFIGURATION.md) and
[NetBSD instructions](OPERATIONS.md#netbsd-file-image-disks).

Run the coordinator on the same Linux or NetBSD host as the daemon.
It needs Python 3.10 or later, the daemon PID, access to process counters
and a regular file containing the daemon's live, line-buffered stdout.
Use the same monotonic clock and PID namespace. Disable log rotation for
the run. A Debug build supplies ACK, retransmission and grouped write
events. Tracing costs CPU and disk space. Compare results from the same
build settings.

From a checkout, build and launch the dedicated instance with the usual
device and network permissions. Substitute the path to your own YAML.
Do not launch a second instance against an active volume.

```sh
cmake -S . -B build-bench -DCMAKE_BUILD_TYPE=Debug
cmake --build build-bench --target mscpd-nisca-active
umask 077
./build-bench/mscpd-nisca-active --config "$PWD/bench.yaml" >bench.log 2>bench.err &
BENCH_PID=$!
```

If using a service manager, supply the actual daemon PID and stdout file.
Keep the shell open if you use the background command above.

## Prepare OpenVMS

1. Transfer [mscp_bench.dcl](../tools/mscp_bench.dcl) as ASCII text to
   `SYS$LOGIN:MSCP_BENCH.COM` on both clients. Preserve one DCL line per
   record. No compiler or additional OpenVMS software is required for
   the procedure itself.
2. Choose a dedicated test directory on the shared volume. For example,
   mount the prepared volume once from an account with the necessary
   privileges, then create the directory once if it does not exist.

```text
$ MOUNT/CLUSTER/NOASSIST $17$DUA1: BENCH
$ CREATE/DIRECTORY $17$DUA1:[BENCH]
```

3. Grant both test accounts read and write access to the directory and
   read access to each other's files. On **each** client check the device
   name, host availability, volume label, free blocks and error count.
   Check that the route is direct to the same controller.

```text
$ SHOW DEVICE/FULL $17$DUA1:
$ @SYS$LOGIN:MSCP_BENCH.COM IDENT $17$DUA1: PROBE A 1876 ID
```

Expected output includes `MB_NODE`, `MB_VOLUME` and
`MB_OK IDENT PROBE A ID`. The volume and directory in this guide are
examples. The coordinator never initializes, mounts or dismounts a disk.

## Run from the server

Use SSH host aliases with existing non-interactive authentication and
verified host keys. Each invocation runs one DCL command. Verify both
aliases with the probe first. The single quotes protect the dollar signs
from the Unix shell.

```sh
ssh -T -oBatchMode=yes client-a '@SYS$LOGIN:MSCP_BENCH.COM IDENT $17$DUA1: PROBE A 1876 ID'
ssh -T -oBatchMode=yes client-b '@SYS$LOGIN:MSCP_BENCH.COM IDENT $17$DUA1: PROBE B 1876 ID'
python3 tools/run_performance.py results-ab --hosts client-a client-b --directory '$17$DUA1:[BENCH]' --unit 1 --pid "$BENCH_PID" --log bench.log
```

`--unit` is the configured mscpd unit number. The output directory must
be new. For another pair, change the two aliases and output directory.
The report uses the actual OpenVMS node names. Record the emulator and
its configuration separately.

**Serial consoles and other transports.** If SSH is unavailable, add
`--adapter /absolute/path/to/adapter`. The executable receives exactly
two arguments, the client alias and one complete DCL command. Send the
second argument verbatim to the already logged-in session, wait for
completion, print the reply with intact lines, and exit zero on transport
success. The coordinator also requires the exact success marker for this
run and operation. The adapter must allow parallel calls on different
clients. It never needs to parse or construct a filename.

| Option | Default | Meaning |
| --- | ---: | --- |
| `--records` | 1876 | Fixed 512-byte records per file, 960,512 bytes by default |
| `--repeats` | 3 | Complete passes, cycling through ascending, descending and mixed order |
| `--timeout` | 300 | Seconds allowed per invocation, including reference generation |

A pass contains eight trials and twelve measured streams. The mixed
order is P03, P06, P01, P08, P04, P05, P02, P07. Each client creates two
local references. Shared data requires at least
`(12 × repeats + 2) × records` free blocks plus allocation rounding,
directory space and filesystem overhead. The default leaves 38 shared
files, including two warm-up files. Use a fresh output directory for
each attempt. A short diagnostic pass can use `--repeats 1`.

## What is measured

* Each node independently generates the two references. Each record
  contains the run ID, producing role and sequence number followed by
  deterministic padding. The procedure sets the fixed record format
  on a new empty file before opening it for append.
* Serial warm-up writes and reads identify each MSCP peer and estimate
  how long each client takes to launch and transfer a file. During paired
  trials the coordinator gives the slower client a head start. It starts
  the second client when it sees the first matching command or the
  estimated lead expires, whichever comes first.
* Before a timed read, the opposite client copies its reference to a
  fresh shared file. The reader uses `COPY` to `NL:`. A timed write copies
  the local reference to a new shared file. Every shared file is compared
  on the other node using `DIFFERENCES` outside the timed intervals.
* The server clock timestamps the first matching command and last storage
  completion. For reads the analyzer includes the first transport ACK
  within 250 ms after completion if present. This is a stream timing
  estimate. The ACK is not uniquely tied to the last byte of the file.
  Files-11 metadata can contribute extra commands. Zeroing newly allocated
  blocks and COMPARE jobs do not count as transferred file bytes.
* Throughput uses the logical file size. Paired throughput uses the sum
  of the two sizes divided by the interval from the earlier start to the
  later finish. A successful report requires positive overlap in **every**
  paired trial and at least the logical byte count at the backend for
  every stream. This detects large cache hits but cannot exclude all
  partial caching in the presence of metadata I/O.
* Storage latency covers submission through completion in the daemon.
  CPU and resident memory belong to the entire server process over the
  outer DCL interval, including launch delays. Linux uses procfs and
  NetBSD uses `ps`. CPU resolution depends on the host. RSS is sampled at
  the boundaries. Do not add process counters across the two stream rows.

## Check and share the result

A complete default run prints `Validated` and produces the following files.

| File | Contents |
| --- | --- |
| `run.json` | Roles, OpenVMS versions, server OS, peers, volume, launch delays and verified file count |
| `boundaries.tsv` | 48 monotonic timestamps with process counters |
| `runtime.log` | Filtered server events for offline replay |
| `streams.tsv` | 36 rows with logical and backend bytes, rates, latency, CPU, RSS and retransmissions |
| `summary.tsv` | 12 stream summaries and four pair summaries including minimum overlap |
| `*.txt` | Per-command replies for diagnosis |

Rebuild the two tables without contacting the clients or server.

```sh
python3 tools/run_performance.py --report-only results-ab
```

The runner leaves link percentages at `NA`. Virtual links have no
universal 10 Mbit/s ceiling. When publishing, review and redact the
results first. Include the commit, build mode, disk type, client versions,
emulation details, server OS, network topology and any non-default options.
Prefer the tables over raw logs and console transcripts.

If the report rejects a run, keep the diagnostics. Check the direct paths,
other activity, log completeness, caching, elapsed times and the reported
byte counts. For very fast clients, increase `--records` on both clients
by changing the single coordinator option and disclose the new size.
Do not combine different sizes or discard individual failed trials.

## Cleanup

The coordinator leaves the generated files for inspection. Use the
eight-character run ID printed at startup. For example, for run
`A1B2C3D4` review the following on the shared volume and in each login
directory. Delete only the listed benchmark files after confirming the
ID and directory. Preserve the procedure for the next run.

```text
$ DIRECTORY/SIZE $17$DUA1:[BENCH]MB_A1B2C3D4_*.DAT;1
$ DIRECTORY/SIZE SYS$LOGIN:MB_A1B2C3D4_*.REF;1
```

When finished, dismount the dedicated volume on all clients before
stopping the controller.
