"""无 HAL 的 C99 编译、时基换算及非法分频检查。"""
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from firmware_path import PROJECT

hardware = PROJECT / "koitoyuu_FOC_4310/MDK-ARM/Hardware"
source = Path(__file__).with_suffix(".c")
with TemporaryDirectory() as scratch:
    exe = Path(scratch) / ("axis.exe" if os.name == "nt" else "axis")
    cc = [os.environ.get("CC", "gcc"), "-std=c99", "-O2", "-Wall", "-Werror",
          "-I", str(hardware), str(source), "-lm", "-o", str(exe)]
    for config in ([], ["-DMOTO_CURRENT_HZ=16000u", "-DPOS_LOOP_DIV=32u"],
                   ["-DMOTO_CURRENT_HZ=24000u", "-DPOS_LOOP_DIV=12u"]):
        subprocess.run(cc + config, check=True)
        subprocess.run([str(exe)], check=True, timeout=8)
    for invalid in ("-DSPD_LOOP_DIV=0u", "-DPOS_LOOP_DIV=3u", "-DMOTO_CURRENT_HZ=40000u"):
        result = subprocess.run(cc + [invalid], capture_output=True)
        assert result.returncode and b"moto_timing.h" in result.stderr, invalid
print("PASS invalid timing configurations rejected")
