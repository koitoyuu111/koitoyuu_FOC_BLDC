"""Rebuild the two Keil targets and compose one checked sparse HEX. Never programs hardware."""
from pathlib import Path
import argparse
import hashlib
import os
from tempfile import TemporaryDirectory, NamedTemporaryFile
import subprocess
import struct
import zlib

ROOT = Path(__file__).resolve().parent
BASE, APP, PARAM = 0x08000000, 0x08006000, 0x0801C000
TARGETS = (("koitoyuu_FOC_4310_Bootloader", "4310_Bootloader"),
           ("koitoyuu_FOC_4310", "koitoyuu_FOC_4310"))

def require(ok, message):
    if not ok:
        raise ValueError(message)

def decode(file):
    data, high, ended = {}, 0, False
    for line in file.read_text("ascii").splitlines():
        require(line.startswith(":") and not ended, "Invalid HEX record")
        row = bytes.fromhex(line[1:])
        require(len(row) >= 5 and len(row) == 5+row[0] and not (sum(row)&255), "Bad record checksum")
        addr, kind, body = int.from_bytes(row[1:3],"big"), row[3], row[4:-1]
        require(kind == 0 or addr == 0, "Invalid control record address")
        if kind == 4 and len(body) == 2:
            high = int.from_bytes(body,"big") << 16
        elif kind == 0:
            require(addr+len(body)<=65536, "HEX address rollover")
            for i,v in enumerate(body,high+addr):
                require(i not in data, "Overlapping data")
                data[i] = v
        elif kind == 1 and not body:
            ended = True
        else:
            require(kind == 5 and len(body) == 4, "Unsupported record type")
    require(ended and data, "No end record or empty file")
    return data

def block(data, base, limit):
    require(min(data)==base and max(data)<limit, "Incorrect linker region")
    end = max(data)+1
    require(len(data)==end-base, "Unexpected hole in executable")
    result = bytes(data[x] for x in range(base,end))
    require(len(result)>=8, "Missing vector table")
    sp, pc = struct.unpack_from("<II",result)
    require(0x20000000 < sp <= 0x20008000 and sp%8==0, "Invalid stack pointer")
    require(base <= pc < end and (pc&1), "Invalid reset vector")
    return result

def record(addr,kind,body):
    b = struct.pack(">BHB",len(body),addr,kind)+body
    return ":"+(b+bytes([-sum(b)&255])).hex().upper()

def compose(boot_file,app_file,output):
    boot = block(decode(boot_file),BASE,APP)
    app = block(decode(app_file),APP,PARAM)
    params = struct.pack("<IIII",0x4F544147,len(app),zlib.crc32(app),0)
    params += struct.pack("<I12x",zlib.crc32(params))
    lines, high = [], None
    for base,image in [(BASE,boot),(APP,app),(PARAM,params)]:
        for off in range(0,len(image),16):
            addr = base+off
            if addr>>16 != high:
                high = addr>>16
                lines.append(record(0,4,high.to_bytes(2,"big")))
            lines.append(record(addr&65535,0,image[off:off+16]))
    lines.append(record(0,1,b""))
    tmp = output.with_suffix(".tmp")
    tmp.write_text("\n".join(lines)+"\n",encoding="ascii")
    out = decode(tmp)
    require(len(out)==len(boot)+len(app)+32 and max(out)==PARAM+31,"Unexpected output range")
    for base,image in [(BASE,boot),(APP,app),(PARAM,params)]:
        require(bytes(out[i] for i in range(base,base+len(image)))==image,"Round-trip failed")
    tmp.replace(output)
    print(f"Boot {len(boot)} bytes, App {len(app)} bytes, CRC32={zlib.crc32(app):08X}")
    print(f"{output} verified. Last byte 0x{max(out):08X}. No flash operation.")

IMAGES = ("4310_Bootloader.hex", "4310_APP_OTA.hex", "4310_SWD.hex")


def build(uv4, merge_only=False):
    products = []
    for folder, target in TARGETS:
        cwd = ROOT / folder / "MDK-ARM"
        output = cwd / target / (target+".hex")
        if not merge_only:
            require(uv4.is_file(), f"Keil not found: {uv4}. Set KEIL_UV4 or use --uv4.")
            print(f"Rebuilding {target} ...", flush=True)
            log = cwd / (target+".log")
            before = output.stat().st_mtime_ns if output.exists() else None
            rc = subprocess.run([str(uv4), "-r", target+".uvprojx", "-j0", "-o", log.name],
                                cwd=cwd).returncode
            # 发布脚本会自动清理临时工程，失败时先把诊断行保留到控制台。
            if rc and log.is_file():
                for line in log.read_bytes().splitlines():
                    if b"warning" in line.lower() or b"error" in line.lower():
                        print(line.decode("utf8", errors="replace"), flush=True)
            require(rc == 0 and log.is_file(), f"Keil returned {rc}. See {log}")
            report = log.read_bytes()
            require(b"0 Error(s), 0 Warning(s)" in report and output.is_file() and
                    output.stat().st_mtime_ns != before, f"No clean, fresh HEX. See {log}")
        products.append(output)
    # Publish only after checking both freshly built images and the combined file.
    with TemporaryDirectory(dir=ROOT) as tmp:
        stage = Path(tmp)
        for name, product in zip(IMAGES, products):
            (stage/name).write_bytes(product.read_bytes())
        compose(*(stage/name for name in IMAGES))
        sums = "".join(hashlib.sha256((stage/n).read_bytes()).hexdigest()+"  "+n+"\n" for n in IMAGES)
        (stage/"HEX-SHA256.txt").write_text(sums, encoding="ascii")
        for name in (*IMAGES, "HEX-SHA256.txt"):
            # Write beside the destination to inherit its normal Windows ACL.
            with NamedTemporaryFile(dir=ROOT, delete=False) as out:
                pending = Path(out.name)
                out.write((stage/name).read_bytes())
            try:
                pending.replace(ROOT/name)
            finally:
                pending.unlink(missing_ok=True)
    print(f"Verified output in {ROOT}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--uv4", type=Path, default=Path(os.environ.get("KEIL_UV4", r"C:\Keil_v5\UV4\UV4.exe")))
    parser.add_argument("--merge-only", action="store_true", help="Use both existing Keil HEX outputs")
    args = parser.parse_args()
    build(args.uv4.resolve(), args.merge_only)
