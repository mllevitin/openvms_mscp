<!-- SPDX-License-Identifier: Apache-2.0
     Created by mlevitin & Codex. -->

# Daemon source layout

- `config/` parses the YAML configuration.
- `net/` handles Linux AF_PACKET and ties the subsystems together in the
  event loop.
- `wire/` encodes and decodes messages. `nisca/` manages the transport
  channel, `scs/` manages connections to client services, and `transfer/`
  handles data transfer.
- `mscp/` and `tmscp/` handle disk and tape commands, respectively.
- `storage/` and `tape/` perform device I/O. Workers in `daemon/` run
  those operations independently of the network event loop.
