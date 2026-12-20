"""Compare Keil HEX and BIN, including address ranges, initial SP and reset vector."""
from pathlib import Path
import hashlib
import struct
import sys


APP = "koitoyuu_FOC_4310"
BASE, END = 0x08006000, 0x0801C000


def require(test, message):
    if not test:
        raise ValueError(message)


def verify(directory):
    stem = Path(directory) / APP
    image = stem.with_suffix(".bin").read_bytes()
    require(8 <= len(image) <= END - BASE, "App length outside partition")
    sp, pc = struct.unpack_from("<II", image)
    require(0x20000000 < sp <= 0x20008000 and sp % 8 == 0, "invalid stack pointer")
    require(pc & 1 and BASE <= pc < BASE + len(image), "invalid reset vector")

    seen = set()
    high, eof = 0, False
    for num, line in enumerate(stem.with_suffix(".hex").read_text("ascii").splitlines(), 1):
        error = f"invalid Intel HEX at line {num}"
        require(not eof and line.startswith(":"), error)
        rec = bytes.fromhex(line[1:])
        require(len(rec) >= 5 and len(rec) == rec[0] + 5 and sum(rec) % 256 == 0, error)
        addr, kind = struct.unpack_from(">HB", rec, 1)
        block = rec[4:-1]
        if kind == 4:
            require(len(block) == 2 and addr == 0, error)
            high = int.from_bytes(block, "big") << 16
        elif kind == 0:
            for i, byte in enumerate(block):
                offset = high + addr + i - BASE
                require(offset not in seen and 0 <= offset < len(image), error)
                require(image[offset] == byte, f"BIN and HEX differ at {BASE+offset:#010x}")
                seen.add(offset)
        elif kind == 1:
            require(addr == 0 and not block, error)
            eof = True
        else:
            require(kind in (3, 5) and len(block) == 4, error)
    require(eof and len(seen) == len(image), "incomplete HEX")
    print(f"PASS {len(image)} bytes, base {BASE:#010x}, SP {sp:#010x}, PC {pc:#010x}")
    print("BIN SHA-256", hashlib.sha256(image).hexdigest())


if __name__ == "__main__":
    verify(sys.argv[1] if len(sys.argv) > 1 else Path(__file__).resolve().parents[1] / "验证构建-20261215")
