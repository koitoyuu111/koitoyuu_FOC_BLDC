"""Run a simulated closed-loop speed sweep without touching a board."""
import os, sys
from pathlib import Path
from firmware_path import PROJECT
import subprocess
from tempfile import TemporaryDirectory


def main():
    tests = Path(__file__).resolve().parent / "feedback"
    app = PROJECT / "koitoyuu_FOC_4310"
    with TemporaryDirectory() as tmpdir:
        exe = Path(tmpdir) / ("feedback.exe" if os.name == "nt" else "feedback")
        # ARM DMA stores 32-bit addresses. Our stub never dereferences those fields.
        subprocess.run([
            os.environ.get("CC", "gcc"), "-std=c11", "-O2", "-Wall", "-Wextra",
            "-Werror", "-Wno-pointer-to-int-cast", "-I", str(tests),
            "-I", str(app / "Core/Inc"), "-I", str(app / "MDK-ARM/Hardware"),
            str(tests.parent / "sweep_test.c"), "-lm", "-o", str(exe),
        ], check=True)
        subprocess.run([str(exe),*sys.argv[1:]], check=True, timeout=60)


if __name__ == "__main__":
    main()
