"""Build and run the firmware command path with simulated peripherals."""
import os
import zlib
import struct
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

HW = Path(__file__).resolve().parents[1] / "4310-完整固件工程-R2" / "koitoyuu_FOC_4310" / "MDK-ARM" / "Hardware"


def main():
    with TemporaryDirectory() as tmpdir:
        tmp = Path(tmpdir)
        for header in ("main.h", "tim.h", "adc.h", "i2c.h", "usart.h"):
            (tmp / header).touch()
        exe = tmp / ("commands.exe" if os.name == "nt" else "commands")
        subprocess.run([os.environ.get("CC", "gcc"), "-std=c11", "-Wall", "-Werror", "-O2",
                        "-I", str(tmp), "-I", str(HW), str(Path(__file__).with_suffix(".c")),
                        str(HW / "vofa_proto.c"), "-lm", "-o", str(exe)], check=True)
        out = subprocess.check_output([str(exe)], timeout=10, text=True)
        print(out, end="")
        line = next(x for x in out.splitlines() if x.startswith("@4310,1,254,"))
        words = list(map(int, line.split(",")[1:]))
        assert words[:7] == [1, 254, 0, 30300, 1, 0, 45]
        assert zlib.crc32(struct.pack("<12I", *words[:-1])) == words[-1]
        assert words[7] == 0x40a00000
        trace = [list(map(int,l.split(",")[1:])) for l in out.splitlines() if l.startswith("@4310,1,253,")]
        assert len(trace)==3 and trace[0][4:9]==[3,192,32,20000,2]
        for packet in trace:
            assert zlib.crc32(struct.pack("<12I", *packet[:-1])) == packet[-1]
        assert [struct.unpack("<f",struct.pack("<I",p[6]))[0] for p in trace[1:]]==[368,559]


if __name__ == "__main__":
    main()
