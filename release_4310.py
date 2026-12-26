"""Local release from a committed firmware/4310 tree. No device access or network."""
import argparse
import hashlib
import io
from pathlib import Path
import re
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory, NamedTemporaryFile
from zipfile import ZipFile, ZIP_DEFLATED

ROOT = Path(__file__).resolve().parent
FW = "4310-完整固件工程-R2"
OUT = ROOT / "dist" / "4310"
IMAGES = ("4310_SWD.hex", "4310_APP_OTA.hex", "4310_Bootloader.hex")
PACKAGE = "4310-完整工程.zip"


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT)


def check_tree():
    if git("branch", "--show-current").strip() != b"firmware/4310":
        sys.exit("Check out firmware/4310 first.")
    if git("status", "--porcelain", "--", FW, "tests", "release_4310.py", "release_4310.cmd"):
        sys.exit("Commit firmware, scripts and tests before packaging.")
    return git("rev-parse", "HEAD").decode().strip()


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    cli = argparse.ArgumentParser()
    cli.add_argument("--uv4", type=Path)
    args = cli.parse_args()
    commit = check_tree()
    print("Building firmware/4310", commit, flush=True)
    archive = git("archive", "--format=zip", commit, FW, "tests")
    OUT.mkdir(exist_ok=True, parents=True)
    with TemporaryDirectory(prefix="f4310-") as work, TemporaryDirectory(dir=OUT.parent) as staging:
        work, stage = Path(work), Path(staging)
        project = work / FW
        with ZipFile(io.BytesIO(archive)) as source:
            files = [n for n in source.namelist() if not n.endswith("/") and
                     (n.startswith(FW+"/") or (n.endswith((".c", ".h", ".py"))
                      and n != "tests/verify_desktop.py"))]
            source.extractall(work, files)
        build = [sys.executable, "-X", "utf8", str(project/"build_swd.py")]
        if args.uv4:
            build.extend(["--uv4", str(args.uv4.resolve())])
        subprocess.run(build, cwd=work, check=True)
        subprocess.run([sys.executable, "-X", "utf8", "tests/verify_swd.py",
                        str(project/IMAGES[0])], cwd=work, check=True)
        for name in IMAGES:
            (stage/name).write_bytes((project/name).read_bytes())
        sys.path.insert(0, str(project))
        from build_swd import decode, PARAM, BASE, APP
        joint, app, boot = [decode(stage/n) for n in IMAGES]
        if not (min(boot)==BASE and max(boot)<APP and min(app)==APP and max(app)<PARAM and
                joint == {**boot, **app, **{i: joint[i] for i in range(PARAM, PARAM+32)}}):
            raise ValueError("Inconsistent image set")
        _, size, crc = struct.unpack("<III", bytes(joint[i] for i in range(PARAM, PARAM+12)))
        tune = project/"koitoyuu_FOC_4310/MDK-ARM/Hardware/tune.inc"
        version = int(re.search(r"f\[3\]\s*=\s*(\d+)u", tune.read_text("utf8"))[1])
        summary = (f"4310 App {version//10000}.{version//100%100}.{version%100} / Bootloader R2\n"
                   f"Git firmware/4310  {commit}\nApp {size} bytes  CRC32 {crc:08X}\n"
                   "4310_SWD.hex          DAP / SWD (Bootloader + App + OTA parameters)\n"
                   "4310_APP_OTA.hex      Koitoyuu Scope USB OTA (App only)\n"
                   "4310_Bootloader.hex   Bootloader only, not for USB OTA\n"
                   f"Rebuild: {FW}/build_ota_app.cmd\n")
        (stage/"VERSION.txt").write_text(summary, encoding="utf8")
        with ZipFile(stage/PACKAGE, "w", ZIP_DEFLATED) as package, ZipFile(io.BytesIO(archive)) as source:
            for name in files:
                package.writestr(name, source.read(name))
            for name in (*IMAGES, "HEX-SHA256.txt"):
                package.write(project/name, FW+"/"+name)
            package.write(stage/"VERSION.txt", "VERSION.txt")
        with ZipFile(stage/PACKAGE) as package:
            if package.testzip() or any(package.read(FW+"/"+n) != (stage/n).read_bytes() for n in IMAGES):
                raise ValueError("Release archive verification failed")
        names = (*IMAGES, PACKAGE, "VERSION.txt")
        (stage/"SHA256SUMS.txt").write_text("".join(f"{digest(stage/n)}  {n}\n" for n in names), encoding="utf8")
        if check_tree() != commit:
            sys.exit("Branch changed during build. Release cancelled.")
        for name in (*names, "SHA256SUMS.txt"):
            # Write beside the destination to inherit its normal Windows ACL.
            with NamedTemporaryFile(dir=OUT, delete=False) as out:
                pending = Path(out.name)
                out.write((stage/name).read_bytes())
            try:
                pending.replace(OUT/name)
            finally:
                pending.unlink(missing_ok=True)
        print(summary, OUT)


if __name__ == "__main__":
    main()
