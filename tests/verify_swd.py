"""Run the actual C boot acceptance checks against a locally built R2 image."""
from pathlib import Path
from firmware_path import PROJECT
from tempfile import TemporaryDirectory
import sys, runpy, os, subprocess

root=Path(__file__).resolve().parents[1]
project=PROJECT
build=runpy.run_path(str(project/"build_swd.py"))
image=build["decode"](Path(sys.argv[1]))
base,app,params=[build[k] for k in ("BASE","APP","PARAM")]
if min(image)!=base or max(image)!=params+31 or any(addr>=0x0801C800 for addr in image):
    raise ValueError("Unexpected SWD image extent")
flash=bytes(image.get(k,255) for k in range(base,params+32))
boot=project/"koitoyuu_FOC_4310_Bootloader/Boot"
code=(boot/"Src/boot_flash.c").read_text(encoding="utf-8")
table=code[code.index("static const uint32_t s_crc_tab16"):code.index("\n};")+3]
crc=code[code.index("uint32_t BootCrc32_Update"):code.index("uint32_t BootCrc32_Calc")]
check=code[code.index("uint8_t BootApp_RejectReason"):code.index("\n}",code.index("int BootApp_IsValid"))+2]
with TemporaryDirectory() as temp:
    work=Path(temp)
    (work/"test.c").write_text(r'''
#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
#include "boot_param.h"
static union {uint32_t align; uint8_t bytes[0x1c020];} storage;
#define APP_BASE_ADDR ((uintptr_t)(storage.bytes+0x6000))
#define APP_MAX_SIZE 0x16000u
#define APP_END_ADDR (APP_BASE_ADDR+APP_MAX_SIZE)
static BootParam_t p;
const BootParam_t *BootParam_Get(void) { return &p; }
''' +table+crc+r'''
static uint32_t BootCrc32_Calc(uintptr_t a,uint32_t n) {return BootCrc32_Update(0xffffffffu,(uint8_t*)a,n)^0xffffffffu;}
''' +check+r'''
int main(void){
    assert(fread(storage.bytes,1,sizeof(storage.bytes),fopen("mock.flash","rb"))==sizeof(storage.bytes));
    memcpy(&p,storage.bytes+0x1c000,sizeof(p));
    assert(p.magic==BOOT_PARAM_MAGIC && p.flags==0 && p.crc==BootCrc32_Calc((uintptr_t)&p,16));
    assert(BootApp_IsValid());
    p.fw_crc ^= 1;
    p.crc=BootCrc32_Calc((uintptr_t)&p,16);
    assert(BootApp_RejectReason()==5);
    p.fw_crc ^= 1;
    storage.bytes[0x6100]^=1;
    assert(BootApp_RejectReason()==5);
    memset(storage.bytes+0x6000,0xff,8);
    assert(BootApp_RejectReason()==1);
    puts("PASS R2 dual image, firmware CRC, stale OTA rejected, corrupt code rejected, empty App rejected");
}''',encoding="utf-8")
    (work/"mock.flash").write_bytes(flash)
    exe=work/("check.exe" if os.name=="nt" else "check")
    # Only the memory access is remapped. Keep vector addresses in the original MCU address space.
    f=work/"test.c"
    f.write_text(f.read_text(encoding="utf-8").replace("pc <  APP_BASE_ADDR","pc <  0x08006000u")
        .replace("pc >= APP_END_ADDR","pc >= 0x0801c000u"),encoding="utf-8")
    subprocess.run([os.environ.get("CC","gcc"),"-std=c11","-Wall","-Werror","-I",str(boot/"Inc"),str(f),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],cwd=work,check=True,timeout=8)

