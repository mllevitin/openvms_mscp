<!-- SPDX-License-Identifier: Apache-2.0
     Created by mlevitin & Codex. -->

# Internal C interfaces

Headers under `mscpd/wire/` define codecs and byte-field operations.
The other interfaces separate protocol state, configuration, backend
access, and I/O workers. The daemon reads and writes protocol fields
explicitly, independent of host byte order. Each configured device has
its own operation queue.
