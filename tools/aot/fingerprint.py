#!/usr/bin/env python3
"""Print the build fingerprint shared by the VM and the offline compiler."""
from hashlib import sha256
from pathlib import Path

root = Path(__file__).resolve().parents[2]
files = list((root / "core").glob("*.[ch]"))
files += [root / "host" / name for name in ("enter.S", "jit_region.c", "jit_region.h")]
digest = sha256()
for path in sorted(files):
    digest.update(path.relative_to(root).as_posix().encode("ascii") + b"\0")
    digest.update(sha256(path.read_bytes()).digest())
print("0x" + digest.hexdigest()[:16])
