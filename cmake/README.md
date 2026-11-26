<!-- SPDX-License-Identifier: Apache-2.0
     Created by mlevitin & Codex. -->

# CMake build settings

`CompilerWarnings.cmake` applies a common warning and sanitizer policy to
project targets. For cross-compilation, supply a toolchain and sysroot
that match the target ABI. For the Power Mac G4, select 32-bit big-endian
PowerPC and verify the output ELF header. The daemon's worker threads use
`Threads::Threads`. The build has no dependency on `io_uring` or lock-free
atomics.

The [PowerPC toolchain file](powerpc-linux-gnu.cmake) configures the Debian
`powerpc-linux-gnu-gcc` cross-compiler and target sysroot. See the
[README](../README.md#building-and-testing) for native and Docker builds.
