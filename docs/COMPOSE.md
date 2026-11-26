<!-- SPDX-License-Identifier: Apache-2.0
     Created by mlevitin & Codex. -->

# Docker Compose

Use a Linux Docker Engine with the Compose and Buildx plugins. There are two
independent Compose projects. Select one with `-f` from the repository root.

## Build a package for Power Mac G4

[compose.powerpc.yaml](../compose.powerpc.yaml) runs the PPC32 cross-toolchain
on the Docker host and exports a package for the Power Mac. It uses the
Dockerfile's `powerpc-package` stage.

```sh
mkdir -p dist/powerpc
docker compose -f compose.powerpc.yaml run --rm --build --user "$(id -u):$(id -g)" package
```

The output is `dist/powerpc/mscpd-0.1.0-powerpc.tar.gz`. The build verifies
the daemon's ELF32, big-endian PowerPC ABI. Check the target's glibc
compatibility, then install and validate the package on the Power Mac.
For a native build directly on the Power Mac, use
`sh tools/test_native_cc.sh build/native-cc`.

## Build a native Linux x64 package

[compose.x64.yaml](../compose.x64.yaml) uses `linux/amd64`.
The `package` service builds and runs CTest and the Python tests before
exporting its CPack TGZ.

```sh
mkdir -p dist/native
docker compose -f compose.x64.yaml run --rm --build --user "$(id -u):$(id -g)" package
```

The output is `dist/native/mscpd-0.1.0-x86_64.tar.gz`. Both export jobs run
with no container network and copy the archive to the indicated directory.

## Run mscpd on Linux x64

Use a rootful Linux Docker Engine with host networking. The runtime image
starts the daemon directly. Host networking exposes the configured Ethernet
interface to AF_PACKET. The container retains `NET_RAW` and uses a read-only
root filesystem. The following bind mounts supply configuration and storage:

| Host path or override | Container path | Access |
| --- | --- | --- |
| `/etc/mscpd` or `MSCPD_CONFIG_DIR` | `/etc/mscpd` | Read-only |
| `/var/lib/mscpd` or `MSCPD_DATA_DIR` | `/var/lib/mscpd` | Read and write, subject to YAML access and Linux permissions |

Create both host directories before starting. Put `mscpd.yaml` and the
cluster password file in the configuration directory. The default container
process runs as UID 0. Give the password file mode `0600` and ownership
corresponding to container UID 0. Use container paths in the YAML file.
For example, map an image under the mounted data directory and point the
YAML backend path at `/var/lib/mscpd/unit1.img`. Follow the
[configuration reference](CONFIGURATION.md) for the schema and password
requirements. Start with a dedicated read-only image and confirm that no
other service is using it.

Before advertising the controller, build and run preflight. The preflight
invocation validates the password file and opens and releases the backends
before exiting. It sends no cluster traffic.

```sh
docker compose -f compose.x64.yaml build mscpd
docker compose -f compose.x64.yaml run --rm mscpd --config /etc/mscpd/mscpd.yaml --preflight-config
docker compose -f compose.x64.yaml up -d mscpd
docker compose -f compose.x64.yaml logs -f mscpd
```

For physical backends, add only the required Linux device nodes through a
site-local Compose override. Point the YAML at the corresponding container
path. For example, an explicitly selected read-only optical device can be
passed with:

```yaml
services:
  mscpd:
    devices:
      - /dev/sr0:/dev/sr0:r
```

Supply the override as a second `-f` file when running Compose. Check the
device path and ordinary Linux permissions in preflight. Never serve a device
that another process has mounted or opened for writes.

Quiesce clients and dismount their units before
`docker compose -f compose.x64.yaml stop mscpd`. Use
`docker compose -f compose.x64.yaml ps -a` and the service logs to confirm
shutdown and backend release.
