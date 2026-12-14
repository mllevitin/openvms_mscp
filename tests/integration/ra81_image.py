# SPDX-License-Identifier: Apache-2.0
# Created by mlevitin & Codex.

"""Exercise the offline utility against independently encoded V1 metadata."""

import fcntl
import os
import resource
import signal
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


PROGRAM = Path(sys.argv[1]).resolve()
SIZE = 466907136
RAW = 456228864
SERIAL = 0xFEDCBA9876543210
BANK = 911408 * 512
SPARES = 893936 * 512
COPIES = [(8 + lbn) * 512 for lbn in (891072, 891837, 892602, 893367)]


def crc32c(data):
    crc = 0xffffffff
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0x82f63b78 if crc & 1 else 0)
    return crc ^ 0xffffffff


def run(*args, error=None):
    p = subprocess.run([PROGRAM, *args], capture_output=True, text=True, timeout=60)
    if error is None:
        if p.returncode or p.stderr:
            raise AssertionError((args, p.returncode, p.stderr))
    elif p.returncode not in (1, 64) or error not in p.stderr:
        raise AssertionError((args, p.returncode, p.stderr, error))
    return p.stdout


def write_at(f, offset, data):
    f.seek(offset)
    if f.write(data) != len(data):
        raise OSError("short fixture write")
    f.flush()


def read_at(f, offset, size):
    f.seek(offset)
    data = f.read(size)
    assert len(data) == size
    return data


def metadata(f, copy, forced=False, generation=1, slot=0, last_copy=None):
    bank = bytearray(131072)
    struct.pack_into('<8sQQ', bank, 0, b'MSCPRCT1', SERIAL, generation)
    if forced:
        bank[4096 + 111383] = 0x80
    checksums = bytearray()
    for offset in range(0, len(copy), 512):
        checksums.extend(struct.pack('<I', crc32c(copy[offset:offset + 512])))
    assert len(checksums) == 556
    bank[118784:121008] = checksums * 4
    if last_copy is not None:
        for i in range(139):
            sector = last_copy[512 * i:512 * (i + 1)]
            struct.pack_into('<I', bank, 118784 + 3 * 556 + 4 * i, crc32c(sector))
    checksum = crc32c(bank[:-4])
    struct.pack_into('<I', bank, len(bank) - 4, checksum)
    anchor = bytearray(4096)
    struct.pack_into('<8sI4xQQII', anchor, 0, b'MSCPRA81', 1, SERIAL, generation, slot, checksum)
    struct.pack_into('<I', anchor, 4092, crc32c(anchor[:-4]))
    write_at(f, BANK + slot * len(bank), bank)
    for offset in COPIES:
        write_at(f, offset, copy)
    if last_copy is not None:
        write_at(f, COPIES[-1], last_copy)
    write_at(f, 0, anchor)
    write_at(f, SIZE - 4096, anchor)


def service_area(f):
    return read_at(f, 0, 4096) + read_at(f, RAW + 4096, SIZE - RAW - 4096)


def recovery(disk, f, copy):
    baseline = service_area(f)
    before = os.fstat(f.fileno()).st_mtime_ns
    assert run('recover', disk) == 'repaired_sectors=0\n'
    assert os.fstat(f.fileno()).st_mtime_ns == before
    with disk.open('rb') as locked:
        fcntl.flock(locked, fcntl.LOCK_EX)
        run('recover', disk, error='lock input')
    for i, offset in enumerate(COPIES):
        for delta in (0, 512, 512 + 17, 139 * 512 - 1):
            write_at(f, offset + delta, b'X')
        bad = service_area(f)
        run('check', disk, error='CRC-32C')
        assert service_area(f) == bad
        assert run('recover', disk) == f'repaired_copy={i + 1} repaired_sectors=3\n'
        assert service_area(f) == baseline
        run('check', disk)

    for offset in COPIES[:2]:
        write_at(f, offset, b'X')
    bad = service_area(f)
    run('recover', disk, error='multiple damaged')
    assert service_area(f) == bad
    metadata(f, copy)

    # A different but valid saved sector cannot be outvoted by three copies.
    other = bytearray(copy)
    other[512] = 1
    metadata(f, copy, last_copy=other)
    for value, error in [(1, 'copies disagree'), (2, 'donor data conflicts')]:
        write_at(f, COPIES[-1] + 512, bytes([value]))
        bad = service_area(f)
        run('recover', disk, error=error)
        assert service_area(f) == bad

    # Both anchors and banks pass their individual checks, but name
    # different generations. Never select the larger number automatically.
    metadata(f, copy)
    old = read_at(f, 0, 4096)
    metadata(f, copy, generation=2, slot=1)
    write_at(f, 0, old)
    write_at(f, COPIES[0], b'X')
    bad = service_area(f)
    run('recover', disk, error='anchors disagree')
    assert service_area(f) == bad
    metadata(f, copy)
    baseline = service_area(f)

    # Interrupt a repair after one sector and part of a second one.
    write_at(f, COPIES[0], bytes([7]) * 1024)

    def limit_output():
        signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
        limit = COPIES[0] + 700
        resource.setrlimit(resource.RLIMIT_FSIZE, (limit, limit))

    result = subprocess.run([PROGRAM, 'recover', disk], capture_output=True,
                            preexec_fn=limit_output, timeout=30)
    assert result.returncode == 1 and b'write' in result.stderr
    assert read_at(f, COPIES[0], 512) == copy[:512]
    run('check', disk, error='CRC-32C')
    assert run('recover', disk) == 'repaired_copy=1 repaired_sectors=1\n'
    assert service_area(f) == baseline


def exercise():
    raw, disk, export = map(Path, ['raw', 'disk', 'out'])
    with raw.open('xb') as f:
        f.truncate(RAW)
        for n in (0, 1, 51, 2047, 2048, 891071):
            write_at(f, n * 512, struct.pack('<I', n + 1) * 128)
        write_at(f, 4096 * 512 + 511, b'X')
    for value in ('', '-1', '+1', '2x', '18446744073709551616'):
        run('import', '--serial', value, raw, disk, error='Usage')
    with raw.open('rb') as f:
        fcntl.flock(f, fcntl.LOCK_EX)
        run('import', raw, disk, error='lock input')
    assert not disk.exists()
    with tempfile.NamedTemporaryFile(dir='.') as wrong:
        for delta in (-512, 512):
            wrong.truncate(RAW + delta)
            run('import', wrong.name, disk, error='exact RA81 size')
    Path('alias').symlink_to(raw)
    run('import', '--serial', str(SERIAL), raw, 'alias', error='existing output')
    assert Path('alias').is_symlink()
    run('import', '--serial', str(SERIAL), raw, disk)
    assert disk.stat().st_size == SIZE
    assert disk.stat().st_mode & 0o077 == 0
    assert run('check', disk) == f'serial={SERIAL} generation=1 mappings=0 forced_errors=0\n'
    run('import', raw, disk, error='existing output')
    run('export', disk, raw, error='existing output')
    run('export', disk, export)
    with raw.open('rb') as a, export.open('rb') as b:
        assert export.stat().st_size == RAW
        while True:
            data = a.read(1048576)
            assert b.read(len(data)) == data
            if not data:
                break
    export.unlink()
    with disk.open('r+b') as f:
        copy = bytearray(139 * 512)
        struct.pack_into('<Q', copy, 0, SERIAL)
        struct.pack_into('<I', copy, 138 * 512 + 256, 0x80000000)
        for offset in COPIES:
            assert read_at(f, offset, len(copy)) == copy
        original = read_at(f, 0, 4096)
        original_bank = read_at(f, BANK, 131072)
        assert struct.unpack_from('<I', original, 4092)[0] == 0x6223367e
        assert struct.unpack_from('<I', original_bank, 131068)[0] == 0xb9cafc1f
        metadata(f, copy)
        assert read_at(f, 0, 4096) == original
        assert read_at(f, BANK, 131072) == original_bank
        recovery(disk, f, copy)
        for offset, error in [(0, 'anchors disagree'), (SIZE - 1, 'anchors disagree'),
                              (BANK + 4096, 'metadata bank'),
                              *((x + 512, 'CRC-32C') for x in COPIES)]:
            before = read_at(f, offset, 1)
            write_at(f, offset, bytes([before[0] ^ 1]))
            run('check', disk, error=error)
            if offset < 4096 or offset >= BANK:
                before_recover = service_area(f)
                run('recover', disk, error=error)
                assert service_area(f) == before_recover
            run('export', disk, export, error=error)
            assert not export.exists()
            write_at(f, offset, before)
        bad = bytearray(original)
        struct.pack_into('<I', bad, 8, 2)
        struct.pack_into('<I', bad, 4092, crc32c(bad[:-4]))
        for pos in (0, SIZE - 4096):
            write_at(f, pos, bad)
        run('check', disk, error='unsupported anchor')

        # All CRCs are correct in these fixtures. Structural checks still matter.
        struct.pack_into('<H', copy, 8, 0x8000)
        metadata(f, copy)
        run('check', disk, error='recovery required')
        run('recover', disk, error='recovery required')
        struct.pack_into('<H', copy, 8, 0)
        struct.pack_into('<II', copy, 1024, 0x20000000, 0x30000000)
        metadata(f, copy)
        run('check', disk, error='inconsistent replacement')
        write_at(f, COPIES[3], b'X')
        bad = service_area(f)
        run('recover', disk, error='inconsistent replacement')
        assert service_area(f) == bad
        # Out of order, adjacent, primary, alternate and final-sector remaps.
        struct.pack_into('<III', copy, 1024, 0x30000033, 0x30000000, 0x30000001)
        struct.pack_into('<I', copy, 1024 + 17471 * 4, 0x200d98bf)
        for rbn, data in [(0, b'A'), (1, b'B'), (2, b'C'), (17471, b'D')]:
            write_at(f, SPARES + rbn * 512, data * 512)
        metadata(f, copy, forced=True)
        write_at(f, COPIES[1], b'X')
        assert run('recover', disk) == 'repaired_copy=2 repaired_sectors=1\n'
        assert 'forced_errors=1' in run('check', disk)
        run('export', disk, export, error='forced errors')
        assert not export.exists()
        metadata(f, copy, generation=2, slot=1)
        assert 'generation=2 mappings=4 forced_errors=0' in run('check', disk)
        write_at(f, COPIES[2] + 1024, b'X')
        assert run('recover', disk) == 'repaired_copy=3 repaired_sectors=1\n'
        run('export', disk, export)
        with export.open('rb') as out:
            for lbn, data in [(0, b'B'), (1, b'C'), (51, b'A'), (891071, b'D')]:
                assert read_at(out, lbn * 512, 512) == data * 512
            assert read_at(out, 2048 * 512, 512) == struct.pack('<I', 2049) * 128
            assert read_at(out, 4096 * 512 + 511, 1) == b'X'
        f.truncate(SIZE - 1)
    run('check', disk, error='exact RA81 size')
    disk.unlink()
    run('import', raw, disk)
    assert 'generation=1 mappings=0' in run('check', disk)
    assert not list(Path('.').glob('.mscpd-ra81-*.tmp'))


if __name__ == '__main__':
    if not __debug__:
        raise RuntimeError("these tests require Python assertions")
    with tempfile.TemporaryDirectory() as tmp:
        previous = Path.cwd()
        try:
            os.chdir(tmp)
            exercise()
        finally:
            os.chdir(previous)
    print('RA81 V1 import, validation, RCT repair, interrupted repair and remapped export passed')
