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
    user = hw.parent / "User"
    app = (user/"fun.c").read_text(encoding="utf8")
    first = app.index("#define APP_HB_FRAME_PERIOD_MS")
    last = app.index("\n}", app.index("static void App_HeartbeatAndRecoveryPoll(",first))
    (tmp/"heartbeat.inc").write_text(app[first:last+2],encoding="utf8")
    exe = tmp / ("boot.exe" if os.name == "nt" else "boot")
    for flags in ([], ["-DSTSPIN_CONFIG_VCC_12V=1"]):
        subprocess.run([os.environ.get("CC","gcc"),"-std=c11","-Wall","-Werror","-O2",*flags,
                        "-I",str(tmp),"-I",str(hw),"-I",str(user),"-I",str(boot/"Inc"),"-I",str(boot/"Src"),
                        str(Path(__file__).with_suffix(".c")),"-o",str(exe)],check=True)
        subprocess.run([str(exe)],timeout=8,check=True)

