# koitoyuu FOC BLDC · 24 V 4310 电机驱动与调试

从 STSPIN32G4 驱动板到 **[Koitoyuu Scope](Koitoyuu-Scope/)** 桌面上位机，这个仓库收录了我为 4310 无刷电机制作的四层 PCB、FOC 固件、USB 升级程序和调试工具。

**[上位机源码](Koitoyuu-Scope/) · [使用手册](Koitoyuu-Scope/docs/使用手册.md) · [固件工程](4310-完整固件工程-R2/) · [原理图与 PCB](ProPrj_foc_4310_stspin32g4_4.0_2026-11-24.epro2) · [调试笔记](docs/4310-review.md)**

| 模块 | 当前版本 | 主要功能 |
| --- | --- | --- |
| 驱动板 | v4.0 | STSPIN32G4、MT6835 磁编码器、三相电流采样、USB CDC 和 FDCAN |
| 电机固件 | App 3.3.0 · Bootloader R2 | 电流、速度与位置闭环，有感与无感控制，齿槽补偿和 USB OTA |
| Windows 上位机 | Koitoyuu Scope 3.1.0 | 实时示波、自定义控件、参数读写、实验对比和工程导入导出 |

## 本地固件交付

本地只更新 firmware/4310 分支，保留 main。上位机目录仍是 main 的 3.1.0 版，编码器诊断和扫频配合单独交付的 Scope 3.3.0。固件请在本仓库的 4310-完整固件工程-R2 目录中修改。

1. 提交固件与测试后，在本仓库根目录执行 **release_4310.cmd**。需要 Git、Python 3.10+、Keil 5 与 GCC。可设置 KEIL_UV4 和 CC。只构建本地已提交的源码，不拉取、推送或烧录。
2. 发布脚本从当前提交导出临时工程，全量重编译并运行 Bootloader 接受性测试。交付目录固定为 **dist/4310**，只滚动更新一份按 App 版本命名的完整工程 ZIP（例如 koitoyuu_24V_4310_3.3.0.zip）、三个 HEX、版本记录和 SHA-256 清单。源码版本用 Git 提交号追溯。完整包解压后进入同名目录，双击 build_ota_app.cmd 即可重编译。发布前会解压验证固件测试。更新后只清理上一份校验值匹配的旧包。
3. 选择 4310_SWD.hex 用于 DAP 联合下载，4310_APP_OTA.hex 用于 USB OTA。详见[构建说明](4310-完整固件工程-R2/README.md)。版本号和 App CRC32 见 VERSION.txt。

## 一、Koitoyuu Scope 与硬件预览

![Koitoyuu Scope 使用模拟速度环数据展示转速、电流与工作区控件](Koitoyuu-Scope/docs/正式版工作台.png)

**手边没有电机也可以试用。** 按下方说明编译上位机，点击「打开 CSV」，选择 [模拟速度环.csv](Koitoyuu-Scope/examples/模拟速度环.csv)，切到第 3 组「速度环」。左键双击曲线取两点测量，按 F 适应全图，右键选择每张图需要显示的通道。

[项目设计文章](https://koitoyuu111.github.io/posts/2026-foc-4310-bldc/) · [koitoyuu FOC Lab](https://koitoyuu111.github.io/foc/)

### STSPIN32G4 v4.0 原理图与 4 层 PCB 版图

| 完整原理图（`foc_4310_stspin32g4_4.0`） | 4 层自制 PCB 版图（独立 PGND/GND 分区 + 板载 MT6835） |
| --- | --- |
| ![Schematic v4.0](docs/images/schematic-v4.0.webp) | ![PCB v4.0](docs/images/pcb-v4.0.webp) |

---

## 二、仓库目录结构（最新版全套归档）

```text
koitoyuu_FOC_BLDC/
├── 4310-完整固件工程-R2/                        # 最新版固件全套（App 3.3.0 + Bootloader R2）
│   ├── koitoyuu_FOC_4310/                      # App 主固件（0x08006000, 88 KB, Keil MDK + .ioc）
│   ├── koitoyuu_FOC_4310_Bootloader/           # USB CDC Bootloader R2（0x08000000, 24 KB）
│   ├── STM32CubeG4/                            # 自包含 STM32CubeG4 V1.6.3 HAL/CMSIS/USB 库
│   ├── 4310_DAP_Download.uvprojx               # CMSIS-DAP 联合下载专用 Keil 工程
│   ├── build_swd.py                            # 双工程编译 + 匹配 CRC32 联合 HEX 生成脚本
│   └── README.md                               # 固件编译、调参分区与 R2 启动排查手册
├── Koitoyuu-Scope/                             # Windows 上位机标准源码
│   ├── src-tauri/                              # Rust 后端与 Tauri 2 桌面入口
│   ├── ui/                                     # 示波器、控件、调参与分析界面
│   ├── scripts/                                # Windows 便携包构建
│   ├── docs/                                   # 工程文档与使用手册
│   ├── examples/                               # 离线模拟数据
│   └── tests/                                  # 上位机回归测试
├── ProPrj_foc_4310_stspin32g4_4.0_2026-11-24.epro2  # 嘉立创 EDA 专业版 v4.0 原理图与 PCB 工程
├── tests/                                      # 自动化回归测试套件（5 组 C + 69 项 Node + GUI/SWD 校验）
├── docs/                                       # 原理图/PCB/上位机高清截图与 R2 验收记录
├── 项目说明.md                                  # 完整项目技术规格、指令表与调试手册
└── README.md
```

---

## 三、硬件架构详解（`foc_4310_stspin32g4_4.0`）

适配 **4310 无刷电机**（24N28P，极对数 `14`，相电阻 `5.23 Ω`，相电感 `2.08 mH`，磁链 `10.33 mWb`，额定 `1.0 A` / 堵转 `1.83 A`），板卡采用高集成 4 层设计：

| 硬件子系统 | 核心器件与参数设计 | 工程要点 |
| --- | --- | --- |
| **主控与三相栅驱** | **`STSPIN32G4`**（内置 `STM32G431VB` 170 MHz Cortex-M4F + 三相半桥栅驱 + 内部 Buck/LDO） | 128 KB Flash / 32 KB SRAM；I2C3 (`PC8/PC9`, `0x47`) 上电配置 `VCC = 12 V` 并监控 `WAKE(PE7)`、`READY(PE14)`、`nFAULT(PE15)` |
| **电源与采样** | STSPIN Buck 经 L2 接到 12 V，U1 与 L1 产生 5 V，U10 由 5 V 产生 3.3 V | U7 连接 GND 和 AGND，U8 连接 GND 和 PGND。R16、R19 将母线电压按 1/21 分压至 PA0。VCC 配置回读与实际测量需区分。 |
| **三相逆变功率级** | `6× AO4266` N-MOSFET（`Q2~Q7`），`20 Ω` 驱动电阻 + `1N5819` 加速关断二极管 + `10 kΩ` 栅极下拉 | TIM1 `PE8~PE13` 20 kHz 中央对齐互补 PWM，`DTG=40 (~471 ns)` 死区；`KF128-5.08-3P` 电机输出 |
| **相线电流采样** | `3× INA240A1PWR`（20 V/V 高共模 PWM 抑制）+ `3× JER2512F3R050`（50 mΩ 2512 合金电阻） | 灵敏度 `1.0 V/A`，中点 `1.65 V`，量程 `±1.65 A`（`0.81 mA/LSB`）；双 ADC 同步注入直采 A/B 两相（16× 硬件过采样），$I_c = -(I_a + I_b)$ |
| **21 位磁编码器** | 板载 **`MT6835`**（2,097,152 码/圈），位于 PCB 中心轴线正对电机背磁 | SPI1 Mode 3（10.625 MHz，6B Burst Read 仅 4.5 µs），`DMA1_Ch3/Ch4` 无中断硬件流水线 |
| **通信与调试接口** | **Type-C USB CDC**（`PESD5V0U1BA` + `SMF6.0A`）、**FDCAN1**（`SN65HVD1050DR` + 120 Ω 终端，1 Mbps 预留）、SWD + USART1 (2 Mbps) + OLED I2C | 默认 USB CDC 12 Mbps 跑 VOFA+ JustFloat（5 kHz 12 路浮点上行）与 USB OTA |

---

## 四、最新版固件架构（App 3.3.0 + Bootloader R2）

### 1. 控制节拍与实时任务链

```mermaid
flowchart TD
    TIM1["TIM1 20kHz 中央对齐 PWM (CH4 TRGO 于 V0 顶中点触发)"]
    ADC["ADC1/ADC2 同步注入采样 (16x 硬件过采样: Ia, Ib, Vbus)"]
    ENC["SPI1 DMA 无中断流水线收取 MT6835 21位角度 + 双重野值剔除 + 6点对称差分测速"]
    ISR["ADC1_2_IRQHandler (Priority 0 · 20 kHz)"]
    CUR["20 kHz 电流环 PI + 解耦/反电势前馈 + 电压圆限幅 + 1024点齿槽前馈"]
    SPD["10 kHz (÷2) 速度环 · 有感速度模式使用两自由度 PI"]
    POS["1 kHz (÷20) 梯形加减速轨迹规划 + 位置环"]
    SMO["20 kHz 精确指数离散 SMO + 归一化鉴相 PLL + 反转重捕获 (I/F ↔ 无感)"]
    VOFA["VOFA 按需组帧 (÷4 → 5 kHz, 9组×12路=108个映射位置, 52B JustFloat)"]
    MAIN["主循环: USB CDC 16帧FIFO命令派发 / 45项调参双页事务 / 标定 / 辨识 / OTA跳转"]

    TIM1 --> ADC --> ISR
    ENC --> ISR
    ISR --> CUR
    ISR --> SPD --> CUR
    ISR --> POS --> SPD
    ISR --> SMO --> CUR
    ISR --> VOFA --> MAIN
```

### 2. 核心算法与工程亮点
- **磁编 DMA 流水线（`encoder.c`）**：SPI1 DMA 无中断收发（4.5 µs），角度单拍增量上限 3500 码防野值，连续丢帧最多外推 3 拍、第 4 拍触发反馈保护停机；6 点最小二乘测速在整数域做对称差分，消除多圈累计浮点精度损失。
- **精确指数离散 SMO + 全速域归一化 PLL（`SMO.c`）**：采用 $F = e^{-R_s T_s/L_s}$、$G = (1-F)/R_s$ 精确离散状态方程，内环反馈未滤波原始滑模项并按 $G$ 动态保底边界层；鉴相误差按标称反电势 `3.0 V / max(|E|, 0.30 V)` 归一化，减小 PLL 增益随反电势幅值的变化；20 kHz 内零 `fmodf`/`atan2f`。
- **在线辨识与高精度标定**：
  - `0x54` 电角度零点 `sin/cos` 单位向量圆周均值标定 + 编码器方向自检；
  - `0x38` 1024 点正反连续扫描齿槽转矩前馈标定（全表校验，硬钳 `±0.50 A`）；
  - `0x5D` $R_s / L_s$ 与零点在线参数辨识（全角度过流保护 $\sqrt{I_\alpha^2+I_\beta^2}$）。
- **App 3.3.0 45 项参数双页掉电安全事务（`tune.def` / `tune.inc`）**：
  - `0x70` 一键读取 45 项快照（29 项可调，16 项只读，其中索引 25、26 为兼容字段），`0x71/0x72` + `0x80~0x9E` 管理 3 秒超时 RAM 事务，`0x73/0x74` 分两步提交至 **第 61/62 轮换 Flash 页**（版本号 + 递增序号 + CRC32 + 提交标记），启动时读取有效记录，第 63 页另存校准数据。
- **R2 启动诊断与Flash 分区（STM32G431 128 KB，2 KB/页）**：

| Flash 地址范围 | 大小 | 页号 | 用途与校验机制 |
| --- | --- | --- | --- |
| `0x08000000 ~ 0x08005FFF` | 24 KB | 0 ~ 11 | **Bootloader R2**（独立 USB 产品名 `4310 Bootloader R2`，15s 首帧超时自动复查 App） |
| `0x08006000 ~ 0x0801BFFF` | 88 KB | 12 ~ 55 | **App 3.3.0 主固件**（`4310 App R3`，`Code=69,792 B`，Keil 0 Error / 0 Warning） |
| `0x0801C000 ~ 0x0801C7FF` | 2 KB | 56 | **OTA 参数页**（`OTAG` 标志 + `fw_len` + `fw_crc` + CRC32；按有效记录检查应用镜像） |
| `0x0801C800 ~ 0x0801D7FF` | 4 KB | 57 ~ 58 | 分区间保留空间 |
| `0x0801D800 ~ 0x0801E7FF` | 4 KB | 59 ~ 60 | 编码器测速补偿双页 |
| `0x0801E800 ~ 0x0801F7FF` | 4 KB | 61 ~ 62 | **App 3.3.0 调参轮换双页**（29 项有效整定参数 + 2 个兼容字段 + 序号 + CRC32 掉电安全持久化） |
| `0x0801F800 ~ 0x0801FFFF` | 2 KB | 63 | **校准与齿槽表专用页**（电角度零点 32B + 1024 点齿槽表 1048B，OTA 与调参均不擦除） |

---

## 五、Koitoyuu Scope 3.1.0

[工程文档](Koitoyuu-Scope/docs/工程文档.md) · [使用指南与通道映射](Koitoyuu-Scope/使用指南.md) · [固件指令速查](Koitoyuu-Scope/固件指令速查.md) · [更新记录](Koitoyuu-Scope/CHANGELOG.md)

- **通用设备**支持串口、UDP 和 TCP。可建立 1 至 64 路本地通道组，给按钮、开关、滑块配置字节模板，按需选择手动、松手或限频发送。
- **4310 电机**内置 9 组映射，固件每次上报一组 12 路数据。普通波形帧不含组号，首次连接请核对两端组号。自动跟随默认关闭。
- **调参与记录**支持回读 45 项参数，其中 29 项可调。应用到 RAM 与永久写入 Flash 分开确认。可保存实验档案、对比波形、分析阶跃响应和频谱。
- **工作区共享**使用 `.kscope` 导出控件和布局，波形另存为 CSV。旧版用户请先导出工程，再在新程序里导入。HTTP MCP 默认关闭。

> **版本配套**　App 3.3.0 支持 65 条工作台指令。0x6E 查询运行状态，0x6F 查询硬件，0x62 读取启动明细，0x75 请求停机重初始化。R2 是引导程序版本。调参请使用匹配的 3.1.0 上位机。

3.1.0 可读取旧版有效调参页。启动只迁移到 RAM，沿用原 Kp、Ki，根据 Kp 和相电感推算带宽，速度设定值权重 β 取 1。无旧记录时使用固件默认值（800 Hz，β 为 0.85）。核对回读后，只有单独确认「永久写入 Flash」才会保存到另一页。

组 8 现在用于参数辨识。导入带有 custom_8 的旧版 .kscope 时，自定义组从 9 开始顺延，工作区、控件、活动页及通道显示设置跟随迁移，原文件保持不变。

---

## 六、编译、烧录与自动化验收

### 1. 固件联合构建与烧录（推荐 `build_swd.py`）
```powershell
cd 4310-完整固件工程-R2
python build_swd.py
```
- 脚本调用本机 Keil µVision 5（ARMCC V5.06）全量编译 App（`Code=69,792 B`）与 Bootloader（`Code=17,326 B`），均为 **0 Error / 0 Warning**；
- 自动校验向量表与地址并生成包含匹配 CRC32 OTA 参数页的稀疏联合镜像 `4310_SWD.hex`（最高地址 `0x0801C01F`，**不覆盖第 63 页校准数据**），可用 `4310_DAP_Download.uvprojx` 或上位机「设备 → 固件烧录」一次烧录。

### 2. 编译 Koitoyuu Scope

标准源码直接放在 [Koitoyuu-Scope/](Koitoyuu-Scope/) 中。准备 Windows x64、Rust stable、配套链接工具、PowerShell 7 和 WebView2 Runtime。首次编译由 Cargo 联网下载锁定版本的依赖。使用 GNU 工具链时建议选择纯英文路径。

从仓库根目录运行以下命令。

```powershell
cd Koitoyuu-Scope
pwsh -File ./scripts/build-windows.ps1
```

解压 `dist/Koitoyuu-Scope-3.1.0-windows-x64.zip`，运行 `Koitoyuu Scope.exe`。包内含使用手册和示例 CSV。上位机可独立编译，使用 Keil 下载功能时才需要安装 µVision。

### 3. 离线回归

在仓库根目录运行 `python -B tests/run.py` 核对固件、通道映射和指令。在 `Koitoyuu-Scope/` 内运行 `npm test` 及 `npm run test:rust` 测试独立上位机。详见[测试环境](docs/4310-review.md)和[历史验收](docs/验收记录.md)。

---

## 致谢与许可

- 固件第三方 HAL/CMSIS 与 USB Device Library 遵循 ST 原厂许可（[ST SLA0044](https://www.st.com/SLA0044)）；
- [Koitoyuu Scope](Koitoyuu-Scope/) 上位机基于 [ChengJiaAI/FluxScope](https://github.com/ChengJiaAI/FluxScope) 进行 4310 深度定制，保留原始 [MIT License](Koitoyuu-Scope/LICENSE) 与作者署名。另见[来源与再分发说明](Koitoyuu-Scope/NOTICE.md)。
