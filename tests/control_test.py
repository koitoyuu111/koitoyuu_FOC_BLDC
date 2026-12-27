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
    # 与板上使用相同的原码、方向、极对数和零点换算，不能用预设角代替。
    encoder = (HW / "encoder.c").read_text(encoding="utf-8")
    functions.extend(line for line in encoder.splitlines()
                     if line.startswith(("#define ENC_2PI ", "#define ENC_INV_2PI ")))
    start = encoder.index("float Enc_Theta(")
    functions.append(encoder[start:encoder.index("\n}", start) + 2])
    # 直接引用生产组帧分支，独立检查接管前后的槽位、单位和故障占位。
    start = motor.index("static uint8_t Moto_SmoStage(")
    functions.append(motor[start:motor.index("\n}", start) + 2])
    start = motor.index("case VOFA_GRP_SL:")
    functions.append("static void read_smo(float *ch){ float rpm_dir=g_enc.rpm*M0_Param.enc_dir; "
                     "switch (VOFA_GRP_SL) {" + motor[start:motor.index("break;", start)] + "break; }}}")
    start = motor.index("case VOFA_GRP_HANDOFF:")
    functions.append("static void read_handoff(float *ch){ float rpm_dir=g_enc.rpm*M0_Param.enc_dir; "
                     "switch (VOFA_GRP_HANDOFF) {" + motor[start:motor.index("break;", start)] + "break; }}")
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
