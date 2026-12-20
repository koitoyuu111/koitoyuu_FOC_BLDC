from pathlib import Path
from tempfile import TemporaryDirectory
import os
import subprocess

root = Path(__file__).resolve().parents[1] / "4310-完整固件工程-R2"
boot = root / "koitoyuu_FOC_4310_Bootloader/Boot"
hw = root / "koitoyuu_FOC_4310/MDK-ARM/Hardware"
with TemporaryDirectory() as name:
    tmp = Path(name)
    for h in ("main.h","stm32g4xx_hal.h","i2c.h"):
        (tmp/h).touch()
    exe = tmp / ("boot.exe" if os.name == "nt" else "boot")
    subprocess.run([os.environ.get("CC","gcc"),"-std=c11","-Wall","-Werror","-O2",
                    "-I",str(tmp),"-I",str(hw),"-I",str(boot/"Inc"),"-I",str(boot/"Src"),
                    str(Path(__file__).with_suffix(".c")),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],timeout=8,check=True)

