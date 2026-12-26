"""Test the actual 10 kHz speed PI against a simplified mechanical model, offline."""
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
        def run(extra):
            exe=tmp/"brake.exe"
            subprocess.run([os.environ.get("CC","gcc"),"-std=c11","-O2","-Wall","-Werror",*extra,
                "-I",str(tmp),"-I",str(HW),str(Path(__file__).with_suffix(".c")),"-lm","-o",str(exe)],check=True)
            text=subprocess.check_output([str(exe)],text=True,timeout=8)
            return {tuple(row.split()[:3]):list(map(float,row.split()[3:])) for row in text.splitlines()}
        old=run(["-DSPD_ZERO_BRAKE_AW=0.25f"])
        new=run([])
        for key,b in new.items():
            a=old[key]
            if key[0]=="guard":
                if key[2]=="0": assert abs(b[0])<abs(a[0])
                else: assert a==b
            else:
                assert b[1]<a[1]
                if int(key[2])>=60000: assert b[0]<a[0] and b[2]<1
                if key[1]=="1": print(key[2], "old/new [ms, A, reverse rpm]", a,b)
        print("PASS speed PI brake, positive and negative, other modes unchanged")
if __name__=="__main__": main()
