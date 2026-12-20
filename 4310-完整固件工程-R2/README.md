# 4310 固件工程 · App 3.0.0 / Bootloader R2

## 关键参数

上位机连接 JustFloat USB 串口后，进入「设备 → 算法参数 → 读取版本与参数」。App 3.0.0 读出 40 个关键值。前 29 个支持停机修改，后 11 个只读。设置 RAM 需确认，长期保留另点「永久写入 Flash」。修改后应先核对读数和调试效果。

- Hardware/tune.def 定义字段、顺序和限制。tune.inc 在主循环中处理事务。0x70 读取快照，0x71 和 0x72 管理 RAM 事务，0x80 至 0x9C 写暂存值，0x73 和 0x74 分两步持久化。暂存超时为 3 秒。
- 调参记录轮换使用第 61、62 页，起始地址分别为 0x0801E800 和 0x0801F000。使用版本、序号、CRC32 和提交标记。上电加载最近一份有效记录。没有有效记录时保持原初始化流程。第 63 页保留给原标定记录，第 56 页为 OTA 记录。
- 只保存 29 项整定参数。运动目标、使能状态、编码器零点及齿槽表不写入调参页。避免全片擦除。
- 使用 CMSIS-DAP 时，完成下方构建后，可直接打开同目录的 4310_DAP_Download.uvprojx 执行 Download，或在上位机「设备 → 固件烧录 → DAP / Keil」选择本机 UV4.exe 和新生成的 4310_SWD.hex。不要分开下载 App 和引导程序。


## 串口存在但没有波形

用配套上位机连接 JustFloat 串口，进入「工作台 → 4310 硬件调试 → 读取硬件」。该操作只读，既不切换上报组也不解除急停。R2 支持扩展查询，上代 App 可使用「基础状态」。旧 Bootloader 不应答这两个查询，超时不能单独确定原因。

- 显示 Bootloader 时 App 尚未运行。原因 0 表示在等升级，1 是栈指针不在 RAM 内或 App 为空，2 是复位地址不在 App 区，3 是复位向量格式不正确，4 是长度超出分区，5 是记录的 CRC 与实际 App 不符。R2 在没有收到升级首帧时等待 15 秒，之后复查 App。无效 App 继续等待更新。
- 显示 App 时检查「启动」「驱动配置」「WAKE」「READY」「nFAULT」「TIM1 / MOE」「ADC1 / 2」。连续两次反馈可计算每秒完成的 ADC 序列数。正常设计目标约 20 kHz，四分频上报约 5 kHz。启动 STATUS 与 POWMNG 是初始化读回值，VCC 只代表设定档位。母线电压由 PA0 采样估算。
- 显示急停锁存时，查明原因后再决定是否手动选择 IDLE。解除锁存不会自动启动。急停本身不会关闭正常的波形上报。

## 建议的 SWD 构建流程

把工程完整解压到短英文路径。保留已有板上校准数据备份，断开驱动负载并确认设备处于可维护状态后再下载。工程只提供源码与构建工具，不附带镜像。

1. 在本目录执行 `python build_swd.py`。脚本使用 Python 3 和本机 Keil 重新编译两个目标。可加参数 `--uv4 "D:\Keil_v5\UV4\UV4.exe"` 指定 IDE。若已手动全量编译两项目，可用 `python build_swd.py --merge-only`。核对控制台本次校验成功后再用输出文件。
2. 构建工具仅在本地生成 `4310_SWD.hex`，不会访问硬件。文件包含 Bootloader、App 和与本次 App 匹配的长度及 CRC32，采用稀疏地址，最后一个字节位于 0x0801C01F。请勿将其用作 USB OTA 数据。
3. 用支持 Intel HEX 的 SWD 工具按文件地址一次下载，选择仅擦除涉及的页并校验。避免全片擦除，以免丢失末页校准数据。联合文件会更新引导区与 OTA 参数页。下载结束后复位，重新选择枚举出的 App 串口。USB 产品字符串分别是「4310 Bootloader R2」和「4310 App R3」。系统可能仅显示通用 COM 名称。
4. 以后通过 SWD 更新 App 也要同步匹配的参数记录。只用 Keil 的 App 下载按钮更新代码时，参数页可能仍保存旧 OTA 校验值。R2 保留 Bootloader 的 CRC 校验。

## 打开与编译

将整个目录解压到较短的英文路径，例如 `C:\FOC4310`。保持两个工程目录与 `STM32CubeG4` 同级。在 Keil µVision 5 中分别打开下列工程，执行 **Project → Rebuild all target files**。

| 工程 | Keil 入口 | 链接起始地址 | 分配空间 |
| --- | --- | --- | --- |
| App | `koitoyuu_FOC_4310/MDK-ARM/koitoyuu_FOC_4310.uvprojx` | 0x08006000 | 88 KiB |
| Bootloader | `koitoyuu_FOC_4310_Bootloader/MDK-ARM/4310_Bootloader.uvprojx` | 0x08000000 | 24 KiB |

目标器件为 STM32G431VBTx。使用 Arm Compiler 5.06 update 6 (build 750)，工程引用 Keil.STM32G4xx_DFP 1.2.0 和 ARM.CMSIS 4.5.0。编译器与 Keil 设备包需在本机安装。

工程内已包含 STM32CubeG4 V1.6.3 的 HAL、CMSIS、USB Device CDC 所需源码和头文件，可直接编译。保留两个 CubeMX 的 `.ioc` 配置。使用 CubeMX 重新生成可能覆盖 Keil 配置和自定义代码，请先备份。App 已关闭构建后的 BIN 导出。源代码包不含固件镜像、编译缓存或个人配置。

## 上位机联调

App 的 `MDK-ARM/Hardware` 下，`vofa.h` 定义命令，`vofa_cmd.c` 处理命令，`vofa_proto.c` 和 `vofa_proto.h` 定义帧格式。用命令 0x31 选择板端当前上报组。查看各组的 12 路变量时，在 `Moto.c` 中搜索 `switch (M0_Param.vofa_grp)`。

| 组号 | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 数据组 | VF | IF | 电流 | 速度 | 位置 | 无感 | 校准 | 齿槽 |

板端同一时刻只上报一组。每帧包含 12 个 float32 和 4 字节帧尾，共 52 字节。图表内隐藏通道只改变上位机的显示。

## 构建验证

使用 Keil 全量重编译。下表各段大小单位为字节。

| 目标 | Code | RO-data | RW-data | ZI-data | 错误 | 警告 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| koitoyuu_FOC_4310 | 59100 | 5124 | 968 | 21704 | 0 | 0 |
| 4310_Bootloader | 17222 | 610 | 488 | 11344 | 0 | 0 |

核验范围包括两个工程的源文件路径、头文件目录、编译和链接。未连接设备，未进行烧录和实机运行验证。

第三方组件保留原始版权声明。HAL 和 CMSIS 的许可见对应目录的 LICENSE.txt。USB Device Library 的许可见源码头部所列 [ST SLA0044](https://www.st.com/SLA0044)。
