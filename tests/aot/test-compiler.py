#!/usr/bin/env python3
"""Check the portable format, deterministic workers, and budgeted cache output."""
from hashlib import sha256
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zlib
sys.dont_write_bytecode = True

root = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root / "tools" / "aot"))
from benchmark import write_fixture

MAGIC = b"HENGEAOT"


def unpack(raw):
    if raw.startswith(b"HENGEZ01"):
        length, = struct.unpack_from("<Q", raw, 8)
        raw = zlib.decompress(raw[16:])
        assert len(raw) == length
    assert raw[:8] == MAGIC
    version, abi, target, config, count, reserved, build = struct.unpack_from("<6IQ", raw, 8)
    assert (version, abi, target, config, reserved) == (2, 1, 1, 1, 0) and build
    calculated = 14695981039346656037
    for byte in raw[:-8]:
        calculated = ((calculated ^ byte) * 1099511628211) & ((1 << 64) - 1)
    assert calculated == int.from_bytes(raw[-8:], "little")
    at = 40
    entries = []
    for _ in range(count):
        va, fingerprint, flags, insns, hot, cold, relocs = struct.unpack_from("<2Q5I", raw, at)
        at += 36
        source = struct.unpack_from(f"<{insns}I", raw, at)
        at += insns * 4
        native = struct.unpack_from(f"<{hot + cold}I", raw, at)
        at += (hot + cold) * 4
        fixes = [struct.unpack_from("<3I", raw, at + i * 12) for i in range(relocs)]
        at += relocs * 12
        entries.append((va, fingerprint, flags, source, native, fixes))
    assert at + 8 == len(raw)
    return entries


def main(compiler, print_digest=False):
    with tempfile.TemporaryDirectory(prefix="henge-fixture-") as directory:
        path = Path(directory)
        fixture = path / "fixture.hengeprofile"
        write_fixture(fixture, 2048)
        original = fixture.read_text()
        fixture.write_text(original + original.splitlines()[1] + "\n")  # duplicate

        def run(*args, passed=True):
            result = subprocess.run([compiler, *args], capture_output=True, text=True)
            assert (result.returncode == 0) == passed, result.stderr

        base, parallel = path / "base.cache", path / "parallel.cache"
        run("profile", fixture, base, "--jobs", "1")
        run("profile", fixture, parallel, "--jobs", "4")
        raw = base.read_bytes()
        assert raw == parallel.read_bytes()
        entries = unpack(raw)
        assert len(entries) == 2048
        assert len({(record[0], record[1], record[2]) for record in entries}) == len(entries)
        assert {kind for _, kind, _ in entries[0][-1]} == {1, 2, 3}

        compressed = path / "packed.cache"
        run("profile", fixture, compressed, "--compress")
        packed = compressed.read_bytes()
        assert packed.startswith(b"HENGEZ01") and len(packed) < len(raw)
        assert unpack(packed) == entries

        write_fixture(fixture, 8192)
        bounded = path / "bounded.cache"
        run("profile", fixture, bounded, "--jobs", "4", "--max-mib", "1")
        assert bounded.stat().st_size <= 1 << 20
        bounded_entries = unpack(bounded.read_bytes())
        assert 512 < len(bounded_entries) < 8192 and bounded_entries[0] == entries[0]
        assert bounded_entries[-1][0] < 0x100000 + 8191 * 0x4000

        fixture.write_text("HENGEPROFILE 1 1 1 1\n10000 0 0 18446744073709551616 1 7 1 d503201f\n")
        run("profile", fixture, bounded, passed=False)
        assert unpack(bounded.read_bytes()) == bounded_entries
        run("block", base, "0x10000", "7", "0xc8dffc20", passed=False)  # LDAR
        run("block", base, "0x10000", "7", "0xd5033fdf", passed=False)  # ISB

        digest = sha256(raw[:32] + raw[40:-8]).hexdigest()  # omit source fingerprint and dependent checksum
        if print_digest:
            print(digest)
        else:
            assert digest == "a431ae6538356ff1ec00df3967e37b9c03bd99950cf95c5cb1fc5f69b758b1b0", digest
            print("Portable cache passed format, compression, deduplication, budget and determinism tests.")


if __name__ == "__main__":
    main(sys.argv[1], "--print-digest" in sys.argv[2:])
