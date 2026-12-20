"""Rebuild the two Keil targets and compose one checked sparse HEX. Never programs hardware."""
from pathlib import Path
import argparse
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
        if kind == 4 and len(body) == 2:
            high = int.from_bytes(body,"big") << 16
        elif kind == 0:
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

if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--uv4", type=Path, default=Path(r"C:\Keil_v5\UV4\UV4.exe"))
    parser.add_argument("--merge-only", action="store_true", help="Use both existing Keil HEX outputs")
    args = parser.parse_args()
    products = []
    for folder, target in TARGETS:
        cwd = ROOT / folder / "MDK-ARM"
        if not args.merge_only:
            subprocess.run([str(args.uv4),"-r",target+".uvprojx","-j0","-o",target+".log"],
                           cwd=cwd,check=True)
        products.append(cwd / target / (target+".hex"))
    compose(*products,ROOT/"4310_SWD.hex")

