"""Local release from a committed firmware/4310 tree. No device access or network."""
from manual import publish_docs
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
ARCHIVE_NAME = re.compile(r"(?:4310-完整工程|koitoyuu_24V_4310_[0-9]+\.[0-9]+\.[0-9]+(?:\+[0-9]+)?)\.zip")


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT)


def local_keil_view(entry):
    # 仅容许未暂存的换行、工程树展开和本机 CPU 显示选项。发布仍使用提交内容。
    prefix = f"{FW}/koitoyuu_FOC_4310/MDK-ARM/koitoyuu_FOC_4310."
    for suffix in ("uvprojx", "uvoptx"):
        path = prefix + suffix
        if entry == b" M " + path.encode():
            def normalize(content):
                content = content.replace(b"\r\n", b"\n")
                if suffix == "uvoptx":
                    content = content.replace(b"<tvExp>1</tvExp>", b"<tvExp>0</tvExp>")
                    content = content.replace(b"<CpuCode>18</CpuCode>", b"<CpuCode>0</CpuCode>")
                return content
            return normalize((ROOT/path).read_bytes()) == normalize(git("show", "HEAD:"+path))
    return False


def check_tree(allow_view=False):
    if git("branch", "--show-current").strip() != b"firmware/4310":
        sys.exit("Check out firmware/4310 first.")
    entries = git("status", "--porcelain", "-z", "--", FW, "tests",
                  "release_4310.py", "release_4310.cmd", "manual.py").split(b"\0")
    if any(e and not (allow_view and local_keil_view(e)) for e in entries):
        sys.exit("Commit firmware, scripts and tests before packaging.")
    return git("rev-parse", "HEAD").decode().strip()


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def previous_packages(out, current):
    """Retire only our last published ZIPs, never unrelated files or modified copies."""
    manifest = out / "SHA256SUMS.txt"
    if not manifest.is_file():
        return []
    stale = []
    for line in manifest.read_text("utf8").splitlines():
        checksum, _, name = line.partition("  ")
        if name in current or not ARCHIVE_NAME.fullmatch(name):
            continue
        path = out / name
        if path.is_file() and not path.is_symlink() and digest(path) == checksum:
            stale.append((path, checksum))
    return stale


def retire(stale):
    for path, checksum in stale:
        if path.is_file() and not path.is_symlink() and digest(path) == checksum:
            path.unlink()


def main():
    cli = argparse.ArgumentParser()
    cli.add_argument("--uv4", type=Path)
    cli.add_argument("--local-keil-view", action="store_true", help="Use committed Keil files despite local view preferences")
    args = cli.parse_args()
    commit = check_tree(args.local_keil_view)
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
        protocol = project/"koitoyuu_FOC_4310/MDK-ARM/Hardware/vofa.h"
        version = int(re.search(r"#define\s+KOITOYUU_APP_VERSION\s+(\d+)u", protocol.read_text("utf8"))[1])
        release = f"{version//10000}.{version//100%100}.{version%100}"
        # 兼容性重构不改变上位机读取的 5 位版本码，交付用构建号区分。
        build_number = re.search(r"#define\s+KOITOYUU_APP_BUILD\s+(\d+)u", protocol.read_text("utf8"))
        if build_number:
            release += "+" + build_number[1]
        guides = publish_docs(project, stage, release, {
            "固件使用手册": "README.md", "固件代码结构": "固件代码结构.md", "固件更新记录": "固件更新记录.md",
        })
        folder = "koitoyuu_24V_4310_" + release
        filename = folder + ".zip"
        stale = previous_packages(OUT, {filename})
        summary = (f"4310 App {release} / Bootloader R2\n"
                   f"Git firmware/4310  {commit}\nApp {size} bytes  CRC32 {crc:08X}\n"
                   "4310_SWD.hex          DAP / SWD (Bootloader + App + OTA parameters)\n"
                   "4310_APP_OTA.hex      Koitoyuu Scope USB OTA (App only)\n"
                   "4310_Bootloader.hex   Bootloader only, not for USB OTA\n"
                   f"Project: {filename}\nRebuild: {folder}/build_ota_app.cmd\n")
        (stage/"VERSION.txt").write_text(summary, encoding="utf8")
        with ZipFile(stage/filename, "w", ZIP_DEFLATED) as package, ZipFile(io.BytesIO(archive)) as source:
            for name in files:
                package.writestr(folder + "/" + name.removeprefix(FW + "/"), source.read(name))
            for name in (*IMAGES, "HEX-SHA256.txt"):
                package.write(project/name, folder+"/"+name)
            for name in ("VERSION.txt", *guides):
                package.write(stage/name, folder+"/"+name)
        with ZipFile(stage/filename) as package:
            if package.testzip() or any(package.read(folder+"/"+n) != (stage/n).read_bytes() for n in IMAGES):
                raise ValueError("Release archive verification failed")
            package.extractall(work / "verify")
        extracted = work / "verify" / folder
        subprocess.run([sys.executable, "-X", "utf8", "tests/run.py", "--firmware-only"],
                       cwd=extracted, check=True)
        names = (*IMAGES, filename, "VERSION.txt", *guides)
        (stage/"SHA256SUMS.txt").write_text("".join(f"{digest(stage/n)}  {n}\n" for n in names), encoding="utf8")
        if check_tree(args.local_keil_view) != commit:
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
        retire(stale)
        print(summary, OUT)


if __name__ == "__main__":
    main()
