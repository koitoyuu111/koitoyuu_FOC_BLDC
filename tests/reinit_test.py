"""Failure injection using the current production startup and offset code."""
from pathlib import Path
from firmware_path import PROJECT
import os, subprocess, tempfile

here = Path(__file__).resolve().parent
hw = PROJECT / "koitoyuu_FOC_4310/MDK-ARM/Hardware"
motor = (hw/"Moto.c").read_text(encoding="utf8")
current = (hw/"moto_current.c").read_text(encoding="utf8")

def function(code, signature):
    start = code.index(signature)
    return code[start:code.index("\n}", start)+2] + "\n"

production = "".join(function(current, fn) for fn in (
    "uint8_t Moto_CurrentOffsetReady(", "static uint8_t OffsetInRange(",
    "void Moto_Current_Offset_Calib(", "void Moto_InvalidateCurrentOffset(", "void Moto_Calib_Restart("))
production += "".join(function(motor, fn) for fn in (
    "static void Moto_StopHardwareChain(", "static uint8_t Moto_StartHardwareChain(",
    "uint8_t Moto_ControlledReinit("))
with tempfile.TemporaryDirectory() as tmp:
    # 直接复用被测代码的变量类型和条件编译，避免在桩中维护同名副本。
    state = current[current.index("static uint32_t s_offset_sum_a"):current.index("static float s_id_feedback_a")]
    (Path(tmp)/"offset_state.inc").write_text(state, encoding="utf8")
    (Path(tmp)/"startup.inc").write_text(production,encoding="utf8")
    exe=Path(tmp)/"reinit.exe"
    subprocess.run([os.environ.get("CC","gcc"),"-I",tmp,"-std=c11","-O2","-Wall","-Werror",
                    str(here/"reinit_test.c"),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],check=True,timeout=6)
