"""Test the actual 20 kHz current controller against a delayed RL model, offline."""
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


HW = Path(__file__).resolve().parents[1] / "4310-完整固件工程-R2" / "koitoyuu_FOC_4310" / "MDK-ARM" / "Hardware"


def main():
    with TemporaryDirectory() as tmpdir:
        tmp = Path(tmpdir)
        for header in ("main.h", "tim.h", "adc.h", "usart.h"):
            (tmp / header).touch()
        exe = tmp / ("damping.exe" if os.name == "nt" else "damping")
        subprocess.run([os.environ.get("CC", "gcc"), "-std=c11", "-Wall", "-Werror", "-O2",
                        "-I", str(tmp), "-I", str(HW), str(Path(__file__).with_suffix(".c")),
                        "-lm", "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=10)


if __name__ == "__main__":
    main()
