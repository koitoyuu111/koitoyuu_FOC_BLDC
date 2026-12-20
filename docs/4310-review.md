# 4310 工程复核与实验档案

对应 v4.0 硬件、App 3.0.0、Bootloader R2 和 FluxScope 3.0.0 的 4310 定制版。固件目录沿用 R2 命名。最新变化集中在上位机，已经运行 App 3.0.0 的设备无需为布局和档案功能重新烧录。

[项目文章](https://koitoyuu111.github.io/posts/2026-foc-4310-bldc/) · [完整固件说明](../4310-完整固件工程-R2/README.md) · [上位机指南](../FluxScope/使用指南.md) · [协议与参数](../FluxScope/固件指令速查.md)

## 硬件与固件如何对应

[硬件工程](../ProPrj_foc_4310_stspin32g4_4.0_2026-11-24.epro2) 中的 PCB 启用了四个铜层。Top、Inner1、Inner2、Bottom 分别对应 1、15、16、2 号层。两个内层分别有 108 和 10 个 LINE 图元，并各有两个 POUR 图元。请以 PCB 工程为准，早期资料里的两层描述已更正。

| 信号 | 元件与网络 | 固件入口 |
| --- | --- | --- |
| 相电流 A | R29、U3 经 R10 到 OPAMP3_OUT，U5 第 24 脚 | PB1 / ADC1 JDR1 |
| 相电流 B | R9、U2 经 R6 到 OPAMP2_OUT，U5 第 19 脚 | PA6 / ADC2 JDR1 |
| 相电流 C | R3、U11 | 当前控制链由 A、B 相重构 |
| 24 V 母线 | R16、R19 分压，U5 第 13 脚 | PA0 / ADC1 JDR2，按 21 倍换算 |
| 磁编码器 | U4 与 U5 的 53–56 脚相连 | SPI1 / DMA1 通道 3、4 |

主循环与中断分工可从 [Moto.c](../4310-完整固件工程-R2/koitoyuu_FOC_4310/MDK-ARM/Hardware/Moto.c) 和 [Moto_Task.c](../4310-完整固件工程-R2/koitoyuu_FOC_4310/MDK-ARM/Hardware/Moto_Task.c) 读起。20 kHz 是控制节拍，四分频后是 5 kHz 上报机会。USB 忙时可能跳帧。八组映射每次上报一组，共 12 路。普通帧不带组号，分析时同时核对板端和主机的组号。

## 这轮上位机有什么变化

![工作台编辑状态，使用演示数据](images/4310-free.png)

- 点击「布局已锁」解除锁定。拖标题栏移动，拖四边或四角缩放。Alt 暂停吸附，Shift 网格对齐，Esc 取消本次调整。
- 双击曲线取两点测量，双击空白保留当前视图。F 自适应。Ctrl + Delete 在工作台清波形，在终端清文本。
- 「设备 → 实验档案」保存最近一次读到的 40 项板端数据。比较时按单精度处理，差值为所选档案减去基准。回填只生成 29 项草稿，写 RAM 和保存 Flash 各自需要确认。

![模拟回读的两轮速度环参数差异](images/4310-journal.png)

故障黑匣子通过约 500 ms 一次的状态查询检测变化。尽量保留检测前 1500 ms 和检测后 500 ms 的 12 通道原始数据。没有波形时仍可记录诊断和最近一次参数快照。轮询有延迟，短暂的未锁存异常可能漏掉。

![模拟驱动异常，无波形时的故障记录](images/4310-fault.png)

## 离线复测与目录兼容

本次复测使用独立工作副本，不需要串口、下载器或电机。需要 Python、GCC、Node.js 和能编译本机程序的 rustc。仓库中的 `tests/mapping.test.cjs` 仍从根目录旧路径读取三个文件。为了和其他回归使用同一版固件，在独立副本里补齐路径后运行下列命令。已有旧版同名工程时请另取干净副本，避免覆盖旧文件。

```powershell
$source = '4310-完整固件工程-R2/koitoyuu_FOC_4310/MDK-ARM/Hardware'
$target = 'koitoyuu_FOC_4310/MDK-ARM/Hardware'
if (Test-Path -LiteralPath 'koitoyuu_FOC_4310') { throw '请在干净副本中运行' }
New-Item -ItemType Directory -Path $target -Force | Out-Null
foreach ($file in 'Moto.h','Moto.c','Calib.h') {
  Copy-Item -LiteralPath (Join-Path $source $file) -Destination $target
}
python -B tests/run.py
```

| 证据来源 | 结果 |
| --- | --- |
| 本次复跑 | 4 组 C 回归通过，54 项 Node 测试通过。覆盖引导等待、模拟 Flash、命令分包、控制与反馈、组映射、参数快照及故障去重 |
| 工程随附的 App 与 Bootloader 编译日志 | Keil 两个目标均为 0 错误、0 警告。本次没有执行烧录或重新编译 Keil |
| 实验档案版验收日志 | Rust 库测试通过 11 项、忽略 1 项。桌面验收使用模拟设备和本机回环，含无波形存档和 12 通道记录回读 |

本次同步保留源码包随附的两份 RTE 配置头、两份调试配置和 EventRecorder 描述文件，内容与交付包相同。未打包个人实验数据、历史备份、Keil 构建输出或 Windows 可执行文件。
