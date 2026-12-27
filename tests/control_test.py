"""Run the production scheduler and current loop against fake ADC / timer registers."""
import os
from pathlib import Path
from firmware_path import PROJECT
import subprocess
from tempfile import TemporaryDirectory


APP = PROJECT / "koitoyuu_FOC_4310"
HW = APP / "MDK-ARM" / "Hardware"


def main():
    adc = (APP / "Core" / "Src" / "adc.c").read_text(encoding="utf-8")
    assert "hadc1.Init.EOCSelection = ADC_EOC_SEQ_CONV;" in adc
    assert "ADC1.EOCSelection=ADC_EOC_SEQ_CONV" in (APP / "koitoyuu_FOC_4310.ioc").read_text(encoding="utf-8")
    motor = (HW / "Moto.c").read_text(encoding="utf-8")
    # Extract the real scheduler, stop path and sine LUT without linking HAL startup.
    lut = motor.index("static const float s_sin_tab")
    functions = [motor[lut:motor.index("};", lut) + 2]]
    for name in ("ADC1_2_IRQHandler", "Moto_Set_State", "Moto_Set_Mode"):
        start = motor.index("void " + name + "(")
        functions.append(motor[start:motor.index("\n}", start) + 2])
    for name in ("_my_sinf", "_my_cosf"):
        start = motor.index("float " + name + "(")
        functions.append(motor[start:motor.index("\n}", start) + 2])
    with TemporaryDirectory() as tmpdir:
        tmp = Path(tmpdir)
        for name in ("main.h", "adc.h", "tim.h", "usart.h"):
            (tmp / name).touch()
        (tmp / "control_functions.inc").write_text("\n".join(functions), encoding="utf-8")
        exe = tmp / ("control.exe" if os.name == "nt" else "control")
        subprocess.run([os.environ.get("CC", "gcc"), "-std=c11", "-O2", "-Wall", "-Werror",
                        "-I", str(tmp), "-I", str(HW), str(Path(__file__).with_suffix(".c")),
                        "-lm", "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=10)


if __name__ == "__main__":
    main()
