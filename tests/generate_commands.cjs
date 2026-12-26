// Regenerate the reference from the same metadata used by the R2 workbench.
const fs=require("node:fs"), path=require("node:path");
global.window={};
require("../Koitoyuu-Scope/ui/foc4310.js");
require("../Koitoyuu-Scope/ui/workbench-commands.js");
require("../Koitoyuu-Scope/ui/tune-list.js");
const c=window.WorkbenchCommands;
const tick=s=>String.fromCharCode(96)+s+String.fromCharCode(96);
let lines=[
  "# 4310 App 3.1.0 固件指令速查",
  "",
  "## 工作台发送方式",
  "",
  "在工作台打开「指令库」，按命令号、宏名或中文名称搜索，选中指令后可调整控件类型与初值。点击「添加到工作区」只创建控件。若没有可用空位，程序会另建一页。用控件标题栏的 ⋮ 可编辑、复制或删除。滑条和开关只修改待发值，点击发送才写入通信端口。",
  "",
  "工作台保留了 "+c.catalog.length+" 条 VOFA 指令。下行格式是 "+tick("FF FE <命令号> <4 字节 float32 小端>")+"，共 7 字节。数值采用十进制输入，表中示例仅用于核对编码。上位机对部分参数采用比固件更窄的推荐输入范围。固定动作仍发 4 字节参数。下发成功仅表示写入端口，固件可根据模式、校准和急停状态拒绝执行。",
  "",
  "## 自定义占位符",
  "",
  "使用「＋ 自定义控件」。固定字节按十六进制写，可连续输入或用空格、逗号分隔。参数写成 "+tick("{名称:类型}")+"，重复名称共享同一输入。省略类型默认为 f32le。支持 i8、u8、i16、u16、i32、u32、f32、f64，后缀 le、be 指定小端或大端。单帧最多 1024 字节，最多 12 个不同参数。名称以中英文或下划线起始，其后可带数字，最长 32 个字符。",
  "",
  "| 用途 | 模板 | 示例输入 | 实际字节 |",
  "|---|---|---|---|",
  ...[["位置目标（弧度）","FF FE 57 {value}",{value:1}],["多字段示例","A5 {id:u8} {x:i16be} {x:f32le} 5A",{id:12,x:258}],["固定字节示例","AA 01 0D 0A",{}]].map(([name,t,v])=>
    "| "+name+" | "+tick(t)+" | "+(Object.entries(v).map(([k,x])=>k+"="+x).join("，")||"无")+" | "+tick(c.fmt(c.encode(c.parse(t),v)))+" |"),
  "",
  "后两条用于演示编码。R2 电机控制使用上面的 7 字节格式。标准帧会按其真实命令校验并发送，0x31 走分组与记录分段流程。其余字节按原样写入，不自动附加换行、校验或帧尾。0x6E、0x6F 从库中添加时由软件自动分配查询号。仅在设备可接受指令时使用发送控件。",
  "",
  "## 8 套工作区",
  "",
  "「工作区」和顶部 0～8 组联动。在线切组会发 0x31，离线切换只改布局。切组不自动切换控制模式、使能或下发控件初值。自定义页面、控件和通道选择分组保存，请单独选择需要的控制模式。",
  "",
  "| 组号 | 工作区 | 常用控件 |",
  "|---|---|---|",
  ...window.Foc4310.GROUPS.map(g=>"| "+g.id+" | "+g.shortName+" | "+c.panels[g.id].map(([id,label])=>label+" "+tick("0x"+id.toString(16).toUpperCase().padStart(2,"0"))).join("、")+" |"),
  "",
  "位置环工作区可选度或弧度，发送前转换为单圈弧度。例如 1° 编为约 0.0174533 rad，负角按单圈折回。0x57 在其他模式下可能切入位置模式。0x58 取 1 选择位置模式，取 0 返回速度模式。0x09 或 0x58 切换时会停止并重新锚定，启动使用 0x01。0x34～0x36 是速度模式的角度辅助控制，位置环专用增益和限速是 0x59、0x5A。",
];
for(const kind of new Set(c.catalog.map(i=>i.category))){
  lines.push("","## "+kind,"","| 编号 | 固件宏 | 功能 | 控件范围或动作 | 示例值 | 说明 |","|---|---|---|---|---|---|");
  for(const i of c.catalog.filter(i=>i.category===kind)){
    lines.push("| "+[tick(i.hex),tick(i.symbol),i.name,i.unit,i.query?"自动":i.defVal,i.hint||"—"].join(" | ")+" |");
  }
}
lines.push("","## 设备页管理协议","",
"管理指令由设备页自动组合，独立于 65 条工作台指令。0x70 读取版本和快照，页码 0 至 8 每页返回 5 项，127 用于核对事务状态。0x71 开始暂存，0x80 至 0x9E 对应 31 个暂存位置，其中 25 和 26 保留原值，29 项可调，0x72 校验并提交至 RAM。0x73 和 0x74 只在单独确认永久保存后执行。固件拒绝过期、参数已变、校验失败或未停机的提交。详见 Hardware/tune.inc。","",
"| 编号 | 分组 | 参数 | 字段 | 单位 | 可调范围 |","|---|---|---|---|---|---|");
window.TuneList.forEach((p,i)=>lines.push("| "+[i,p.group,p.name,tick(p.key),p.unit||"—",p.reserved?"只读（兼容保留）":p.min==null?"只读":p.key.endsWith("_en")?"0 或 1":p.min+" ～ "+p.max].join(" | ")+" |"));
lines.push("","## 独立的 USB OTA 协议","","升级入口在「设备 → 固件烧录 → USB OTA」。下面这些帧不属于 VOFA 指令库。普通工作区不要发送升级帧。","","| 阶段 | 字节或格式 | 作用 |","|---|---|---|",
"| App 请求 | 4F 54 41 01 | 触发停机和进入 Bootloader |",
"| Bootloader 开始帧 | 4F 54 41 01 + 长度 u32le + CRC32 u32le | 开始升级并擦除涉及的 App 页 |",
"| 数据帧 | AA 55 + 序号 u16le + 长度 u16le + 数据 + CRC16 u16le | 每块最多 1024 字节，CRC16 覆盖序号、长度和数据 |",
"| 结束帧 | 4F 54 41 02 | 回读校验、提交参数、重启 |",
"| 应答 | 06 / 15 | ACK / NAK |",
"| 启动查询 | FF FE 6F + 查询号 f32le | R2 引导程序在未传输时返回启动拒绝原因 |",
"","按 App 3.1.0 和 Bootloader R2 的 vofa.h、vofa_cmd.c、vofa_proto.h、usbd_cdc_if.c 与 boot_proto.c 核对。0x62 只读详细启动诊断。未采样时 [4310-HB] 保活，0x75 重新初始化后仍停机。","");
fs.writeFileSync(path.join(__dirname,"../Koitoyuu-Scope/固件指令速查.md"),lines.join("\n"),"utf8");

