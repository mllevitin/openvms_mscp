<!-- SPDX-License-Identifier: Apache-2.0
     Created by mlevitin & Codex. -->

# Configuration reference

The packaged service reads `/etc/mscpd/mscpd.yaml`. A direct launch can
select another file with `mscpd-nisca-active --config /absolute/path.yaml`.
The daemon reads the file at launch. To apply changes, stop and start the
service using the [operations guide](OPERATIONS.md).

## YAML format

Version 1 accepts one YAML document up to 64 KiB. Use a mapping with
`version`, `network`, `authorization`, `controller`, and `devices`.
All five keys are required. Unknown or duplicate keys, anchors, aliases,
explicit tags, and directives are rejected. Write numbers as decimal digits.
String values are case-sensitive unless noted below. Required fields have no
default. The file paths in this document are examples.

### Network and controller settings

| Key | Required | Accepted values and effect |
| --- | --- | --- |
| `version` | Yes | `1` selects the only supported configuration schema. |
| `network.interface` | Yes | Name of the Linux interface carrying cluster Ethernet traffic. The parser accepts up to 63 bytes and the OS applies its own interface name limit. The daemon binds to the selected interface and reads its Ethernet MAC. |
| `network.group` | Yes | NISCA cluster group number, 1–65279. It must match the target cluster. |
| `network.accept_cluster_peers` | Yes | Size of the dynamic peer pool, 1–8. Reserve room for every expected member identity. A reconnection of a known node reuses its slot. The current process retains slots for departed identities. |
| `network.scs_system_id` | No | Six hexadecimal octets in wire order, separated by colons. At least one of the first two octets must be nonzero. By default the last two octets of the interface MAC are used as the first two SCS octets and the remaining four are zero. For example, a MAC ending in `34:12` gives `34:12:00:00:00:00`. Use an override when the default would collide, is invalid, or must remain stable across adapter changes. |
| `controller.profile` | Yes | Use `cmdnas-hsc` for the existing EMULA disk service or `hsc50` for native HSC disk addresses. See [Disk profiles](#disk-profiles). |
| `controller.node_name` | Yes | PPD controller name, 1–7 uppercase ASCII letters, digits, dollar signs, or underscores. Choose a unique name within the cluster. |
| `controller.hardware_type` | No | Four characters, `HS` followed by two decimal digits. Default `HS50`. |
| `controller.software_version` | No | Four characters, `Vddd` or `Vd.d` with decimal digits. Default `V1.0`. |
| `controller.hardware_version` | No | Exactly 24 hexadecimal digits in [SHOW CLUSTER order](#controller-display-fields), case insensitive. Omission preserves the original twelve space bytes. |
| `controller.allocation_class` | Yes | Allocation class, 1–255. It contributes to the cluster-wide device name. For example, class 17 and disk unit 1 give `$17$DUA1:`. Check names for collisions before starting the service. |
| `controller.mscp_credits` | No | Initial SCS credits granted to each `MSCP$DISK` connection. Range 2–128, default 8. Each credit allows one disk command awaiting a reply. The server grants credits when a client connects and returns them as it replies. Clients sharing a disk can contribute to the same group of up to 16 ready writes. A group can also contain a single write. |
| `controller.console` | No | `true` serves the HSC console that VMS reaches with `SET HOST/HSC`, over the `MSCP$DUP` service. Default `false`. Enabling it grants console users both `SHOW` and [`REFRESH DUn`](OPERATIONS.md#changing-an-optical-disc) on idle optical units. |

The Ethernet source MAC comes from `network.interface`. An explicit SCS ID
changes the controller's logical identity, while the NIC retains its MAC. YAML
uses dynamic peer discovery. Static remote address triplets are available only
in the direct diagnostic CLI.

### Controller display fields

Set the following optional fields inside the existing `controller` mapping.
Both disk profiles accept them. The example shows how to read the positions.
The byte values are illustrative.

```yaml
  hardware_type: "HS70"
  software_version: "V394"
  hardware_version: "000000000000000012345678"
```

| SHOW CLUSTER field | Example display |
| --- | --- |
| HW_TYPE | `HS70` |
| SOFTWARE | `HSC V394` |
| HW_VERS | `000000000000000012345678` |

Read the 24 digits as six groups of four, from requestor 7 at the left to
requestor 2 at the right. In each group the first two digits are the type
byte and the next two are the microcode revision. In this example positions
7 through 4 are absent, position 3 contains `12 34` and position 2 contains
`56 78`. Copy the displayed value directly. The parser reverses the twelve
octets for PPD START and STACK, preserving the digits within each byte.
Omitting the field sends twelve spaces (`202020202020202020202020`).
An explicit string of 24 zeros advertises six absent requestors.

The controller still announces software type `HSC`. These labels leave
the NISCA hardware code, SCS system ID, allocation class, unit addressing,
MSCP model and Unix cluster membership unchanged. They do not instantiate
physical requestor modules. With `console: true`, `SHOW SYSTEM` under
`SET HOST/HSC` repeats the hardware type and software version.
`SHOW REQUESTORS` still lists no physical modules.

To inspect the labels, use `SHOW CLUSTER/CONTINUOUS` and enter
`ADD HW_TYPE` and `ADD HW_VERS`. Widen the terminal if necessary.
OpenVMS VAX 7.3 and Alpha 8.3 displayed the supplied values in testing.
The [original report](https://github.com/mllevitin/openvms_mscp/issues/7)
describes viewers on Alpha 8.4-2L2 and x86-64 9.2-3 showing their own
software version. Check the console before assuming that a displayed
version is the value sent by the controller.

### Authorization

`authorization.password_file` is required and takes one absolute path.
Use a regular file owned by the daemon account with mode `0600`. The daemon
rejects a symbolic link at the password path and any group or other permission
bits. Use the cluster password as plain text, 1–31 characters from
`A–Z`, `a–z`, `0–9`, `$`, and `_`. Lowercase ASCII is normalized
to uppercase. A final LF or CRLF is removed. Store the value only in this
file and ensure the account running the daemon can traverse its parent
directories. For the installed unit, use `/etc/mscpd/cluster-password`.

### Devices and backends

`devices` contains 1–8 entries total. Every entry has these required fields:

| Key | Accepted values and effect |
| --- | --- |
| `service` | `mscp` for random-access disk or optical storage, `tmscp` for sequential tape. A peer can connect to a service when the configuration includes at least one device for that service. |
| `unit` | 1–255 for MSCP. 0–255 for TMSCP. Each `service` and `unit` pair must be unique. |
| `access` | `read-only` or `read-write`. Optical devices require `read-only`. Write permission also depends on the Linux file or device, the service sandbox, and any physical write protection. |
| `backend.type` | The explicit backend type from the table below. The daemon selects a backend using this field. |
| `backend.path` | Absolute path to the image or device. The parser accepts a path of up to 4095 bytes. Back each unit with a separate storage object. Two names for the same underlying object do not represent independent devices. |

For MSCP file images and block devices, an optional
[`drive_profile`](#drive-profiles) selects the disk model. Omit this
field on optical and tape units.

| Type | Service | Path and prerequisites |
| --- | --- | --- |
| `file-image` | MSCP | An existing regular file with positive size aligned to 512 bytes. The daemon presents the file as an opaque disk image. |
| `block-device` | MSCP | A Linux block device with fixed media, including a disk or an FC LUN exposed by Linux. Use an administrator-selected stable path such as a `/dev/disk/by-id/` alias. The daemon checks device identity and claims the device at open. |
| `optical-device` | MSCP | A Linux optical block device, for example `/dev/sr0`. The drive may start empty or with its tray open. It must be present and respond to status requests. The backend uses Linux CD-ROM status and media-change interfaces. After insertion or replacement, explicitly run `REFRESH DUn` from the enabled HSC console or restart the daemon. The drive remains read-only. |
| `tape-device` | TMSCP | A non-rewinding Linux tape character device, for example `/dev/nst0` or a stable `-nst` alias. The drive may start empty if its driver can open it and report the media status. Tape position is shared by the hardware, so only one client owns a tape unit at a time. |

For writable disk images under systemd, install the opt-in drop-in described
in [enabling writes](OPERATIONS.md#enabling-writes). The same on-wire access
rules apply when launching the daemon directly.

## Disk profiles

Select the profile once per controller. Keep the node name, system ID
and allocation class unique. Here is the controller section of a
configuration for native disk addressing.

```yaml
controller:
  profile: hsc50
  node_name: HSC001
  allocation_class: 1
```

| Behavior | `cmdnas-hsc` | `hsc50` |
| --- | --- | --- |
| MSCP controller model | EMULA | HSC50 |
| Disk unit 1 in MSCP packets | Server-local unit 0x4001 | Native unit 1 |
| Disk media | Generic DU (DUX00) | Generic DU by default, optional RA81, RA82, RA90 or RA92 |
| Tape service | EMULA / MKX00 | EMULA / MKX00 |

The storage role runs outside cluster membership in both profiles.
A direct HSC path lets OpenVMS consider the disk for local quorum
watching. Selecting the profile alone gives the host no vote. Configure
the quorum disk on OpenVMS separately and verify the active path.

Keep existing installations on their current profile until a planned
outage. Dismount all affected volumes on all clients, stop the controller,
and inventory existing paths before switching. A profile change alters
the unit identity visible to OpenVMS. Do not present a volume through
both profiles or give two writers access to the same backing store.

The disk size comes from the opened backend. No model, geometry or capacity
setting is needed. For an FC LUN or SCSI disk, use `block-device` and the
stable path of the Linux block device. A 146,000,000,000-byte device
provides 285,156,250 logical blocks of 512 bytes. An actual drive sold as
146 GB may have a different block count. Check the count on each client
with `SHOW DEVICE/FULL`. Some OpenVMS versions print
`(type not yet identified)` for generic DU media. Check the host name,
availability, geometry and error count as well.

The [geometry limits](ARCHITECTURE.md#generic-mscp-disks) apply during
preflight and at startup. The controller does not create or resize
partitions, rewrite labels or reserve part of the disk for a replacement
table. Use an ordinary raw image for `file-image`. Extended RA81 images
belong to the separate offline tool.

### Drive profiles

Set `drive_profile` next to `unit` on each fixed disk. The default
`generic` always uses generic geometry, even for an exact RA-sized disk.
An RA model requires `controller.profile: hsc50`. With `cmdnas-hsc`, the
same identifier byte carries addressing information, so an explicit RA
model is a configuration error.

| YAML value | 512-byte blocks | Sectors/track | Tracks/cylinder | User cylinders | Media ID | Model byte (decimal) |
| --- | ---: | ---: | ---: | ---: | --- | ---: |
| `ra81` | 891072 | 51 | 14 | 1248 | `0x25641051` | 5 |
| `ra82` | 1216665 | 57 | 15 | 1423 | `0x25641052` | 11 |
| `ra90` | 2376153 | 69 | 13 | 2649 | `0x2564105A` | 19 |
| `ra92` | 2940951 | 73 | 13 | 3099 | `0x2564105C` | 29 |

The table counts only user cylinders. Physical drive specifications
also count service areas. Each RA geometry has one track per group.
A profile changes identification and geometry only. Storage remains
responsible for bad blocks. No RCT or spare cylinders are required.

For example, with `controller.profile: hsc50`, use this device entry
for an existing raw RA92 image.

```yaml
devices:
  - service: mscp
    unit: 4
    drive_profile: ra92
    access: read-only
    backend: {type: file-image, path: /var/lib/mscpd/ra92.img}
```

`--validate-config-only` checks the spelling and controller type without
opening the disk. Both `--preflight-config` and normal startup compare
the requested model with the opened disk. Even a one-block difference
in either direction produces a warning and selects generic media, model
and geometry for that unit. All addressable blocks remain available.
Normal disk size and alignment limits still apply. No image is created,
resized or formatted. Check the warning log each time you replace a disk.

To repeat the check on an isolated controller, use a spare allocation
class and dismount existing volumes before changing the configuration.
On OpenVMS, substitute the actual device name below.

```text
$ MOUNT/FOREIGN/NOWRITE/NOASSIST $1$DUA4:
$ SHOW DEVICE/FULL $1$DUA4:
$ DISMOUNT/NOUNLOAD $1$DUA4:
```

Expect RA92, 2940951 blocks, 73 sectors per track, 13 tracks per
cylinder and 3099 cylinders. Repeat with an independent 2940952-block
image to check the warning and the full generic capacity. Never change
the size of an image in service.

## Complete examples

- [Read-only systemd profile with two file images](../configs/mscpd-service.yaml.example)
- [Mixed disk, optical, and tape template](../configs/mscpd.yaml.example)

Start from the read-only profile. Remove an entire device entry if its
backend is absent. In the mixed template, replace placeholder paths with
actual local paths. Uncomment the optical entry when the drive is available. On Linux, confirm the exact identity and type of each
storage device before serving it to a client.

## Validation and diagnostic CLI

| Invocation | Effect |
| --- | --- |
| `--config FILE --validate-config-only` | Loads YAML and validates the schema and runtime settings. It leaves the network, password file, and storage backends unopened. |
| `--config FILE --preflight-config` | Checks the password file and opens, checks, and releases the configured backends. It leaves the network unopened. |
| `--config FILE --preflight-config --preflight-wait-ms N` | Retries eligible readiness failures for up to 1–60,000 ms. Without this flag, preflight makes one attempt. The packaged unit requests 15,000 ms. |
| `--config FILE` | Starts the controller with dynamic peer discovery and runs until stopped. |

Validation and preflight are mutually exclusive. The YAML form accepts only
the extra flags listed above. Use the direct diagnostic CLI separately when
you need a bounded run, a probe, or static peers.

| Controller CLI setting | Arguments |
| --- | --- |
| Interface and identity | `--interface IFACE`, `--group N`, `--node-name NAME`, `--controller-profile cmdnas-hsc` or `--controller-profile hsc50`, `--cluster-password-file /PATH`. Use `--scs-system-id ID` for an explicit SCS identity. |
| Peer selection | Use `--accept-cluster-peers N` for dynamic discovery, or supply the full static triplet `--remote-mac`, `--remote-system`, `--remote-scs-system`. For a second peer, supply the corresponding `--remote2-*` triplet. MAC, NISCA system ID, and SCS system ID are distinct fields. |
| Lifetime | Use `--run-forever` or `--duration-ms N` with 1–3,600,000 ms. Active diagnostics require `--active-confirmed`. |
| Probes | `--scs-probe` checks SCS. `--tmscp-probe` advertises the tape service for connection diagnostics. Use YAML to attach a tape backend. |
| Disk exports | Select `--mscp-read-only` or `--mscp-read-write` with `--allocation-class N`. The single-image flags are `--read-only-image` and `--writable-image`. The numbered flags take `UNIT:/ABS/PATH` and include `--read-only-unit`, `--writable-unit`, `--read-only-block-unit`, `--writable-block-unit`, and `--read-only-optical-unit`. Use one of the two forms. A read-write profile requires at least one writable unit. |
| Non-network diagnostics | `--validate-config-only`, `--preflight-config`, and `--preflight-wait-ms N` apply as described above. |

## Native cluster member options

On NetBSD/amd64 or Linux x86-64 select `--node-profile unix-x86-64` on
the direct command line. Supply the interface, group, node name, absolute
password file path, peer selection, lifetime and `--active-confirmed`.
Use a unique identity for every active process. These options are separate
from the storage service YAML. Choose one operation.

| Operation | Behavior |
| --- | --- |
| `--lookup-process NAME` | Query the SCS directory for a counted process name of 1–16 bytes. |
| `--cluster-connect` | Exchange and validate the initial connection data, then disconnect. |
| `--cluster-status` | Also read the peer's membership and vote information. |
| `--cluster-prepare` | Participate in admission up to the preparation stage. |
| `--cluster-join` | Join an existing cluster and complete recovery. Use `--run-forever` for continuing membership without a lock probe. |

Use explicit peers and a finite duration for the first four operations.
JOIN also supports dynamic discovery with `--accept-cluster-peers N`.
Plan for every existing member. The settings below apply to JOIN.

| Option | Range and default | Purpose |
| --- | --- | --- |
| `--node-votes N` | 0–127, default 0 | Contribute votes for this node. A zero-vote member can still hold locks. |
| `--expected-votes N` | 1–127, default 1 | Advertise the expected cluster total. Use the cluster's intended vote configuration. |
| `--lock-directory-weight N` | 0–255, default 0 | Weight this member's directory share. All-zero weights divide responsibility equally. |
| `--reconnect-seconds N` | 1–65535, default 20 | Set the local short-break interval. The peer's larger advertised timeout takes precedence. |

For a direct quorum disk path, specify `--quorum-disk`, `--quorum-name`
and `--quorum-lbn` together. Review the [watcher settings and write
behavior](CLUSTER_LOCKING.md#unix-as-a-quorum-disk-watcher) before use.

Choose at most one lock probe. Each name is 1–31 bytes.

| Probe | Input behavior |
| --- | --- |
| `--cluster-wait-ex NAME` | Wait for EX at a remote master. By default the probe releases the grant immediately. Add `--release-on-input` to hold it. |
| `--cluster-master-ex NAME --release-on-input` | Master a root locally and hold EX until input. Optional `--release-value HEX32` supplies 16 bytes as 32 hexadecimal digits. |
| `--cluster-convert-ex NAME --release-on-input` | Request PR, use the first input to convert to EX and the next to release the held mode. |
