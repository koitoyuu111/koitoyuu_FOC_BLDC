# koitoyuu 24V 4310 FOC BLDC 全栈驱动系统（App 3.0.0 + Bootloader R2 + FluxScope 3.0 + v4.0 硬件）

> **面向 24V / 4310 关节与云台无刷电机的全栈开源驱动方案**
>
> - **硬件平台**：STSPIN32G4（STM32G431VB 170 MHz + 三相半桥栅驱 + 内部 Buck）· 4 层自制 PCB v4.0 · 6× AO4266 · 3× INA240A1 + 50 mΩ 相线采样 · 板载 21 位 MT6835 磁编码器 · FDCAN1 + Type-C USB CDC
> - **固件架构（App 3.0.0 + Bootloader R2）**：20 kHz 电流环 / 4 kHz 速度环 / 1 kHz 梯形位置环 + 1024 点齿槽转矩前馈 + 精确指数离散 SMO+PLL 无感闭环 + 40 项快照、29 项双页保存 + USB CDC OTA 校验
> - **配套上位机（FluxScope 3.0 · 4310）**：Rust + Tauri v2 原生桌面示波与分析工作台 · 8 组映射，每次上报 12 路 · 63 条固件指令库 · 40 项参数 RAM/Flash 事务调参 · 内置 16 个 AI MCP 工具 · 双材质视觉主题
>
> 📖 **深度技术复盘文章**：[koitoyuu 嵌入式档案库 · 24V 4310 FOC 全栈系统设计](https://koitoyuu111.github.io/posts/2026-foc-4310-bldc/) · **交互式 FOC 原理学习站**：[koitoyuu FOC Lab](https://koitoyuu111.github.io/foc/)

---

[查看本版工程复核、实验档案与离线测试说明](docs/4310-review.md)

## 一、硬件设计与上位机预览

### 1. FluxScope 3.0 · 4310 桌面测控工作台（实体纸壳 / 孤星玻璃双主题）

| 实体纸壳主题（日间工作台 + 双游标测量） | 孤星玻璃主题（夜间工作台 + 8 组通道映射） |
| --- | --- |
| ![FluxScope Paper Theme](docs/images/fluxscope-paper.png) | ![FluxScope Glass Theme](docs/images/fluxscope-glass.png) |

<details>
<summary>展开查看：4310 R2 硬件启动诊断面板</summary>

![FluxScope Hardware Diagnostics](docs/images/fluxscope-hardware.png)

</details>

### 2. STSPIN32G4 v4.0 原理图与 4 层 PCB 版图

| 完整原理图（`foc_4310_stspin32g4_4.0`） | 4 层自制 PCB 版图（独立 PGND/GND 分区 + 板载 MT6835） |
| --- | --- |
| ![Schematic v4.0](docs/images/schematic-v4.0.webp) | ![PCB v4.0](docs/images/pcb-v4.0.webp) |

---

## 二、仓库目录结构（最新版全套归档）

```text
koitoyuu_FOC_BLDC/
├── 4310-完整固件工程-R2/                        # 最新版固件全套（App 3.0.0 + Bootloader R2）
│   ├── koitoyuu_FOC_4310/                      # App 主固件（0x08006000, 88 KB, Keil MDK + .ioc）
│   ├── koitoyuu_FOC_4310_Bootloader/           # USB CDC Bootloader R2（0x08000000, 24 KB）
│   ├── STM32CubeG4/                            # 自包含 STM32CubeG4 V1.6.3 HAL/CMSIS/USB 库
│   ├── 4310_DAP_Download.uvprojx               # CMSIS-DAP 联合下载专用 Keil 工程
│   ├── build_swd.py                            # 双工程编译 + 匹配 CRC32 联合 HEX 生成脚本
│   └── README.md                               # 固件编译、调参分区与 R2 启动排查手册
├── FluxScope/                                  # 最新版定制上位机源码（Rust + Tauri v2 + Canvas2D）
│   ├── src-tauri/                              # Rust 高速串口/UDP/TCP 引擎 + FFT + 16 MCP Tools
│   ├── ui/                                     # 8 组工作台、63 条指令库、40 项设备参数与双主题 UI
│   ├── 使用指南.md                              # 3.0 完整操作指南与 96 路通道映射表
│   ├── 固件指令速查.md                          # 63 条应用指令、字节模板与工作区参数表
│   └── LICENSE                                 # 原始 MIT 许可与作者署名
├── ProPrj_foc_4310_stspin32g4_4.0_2026-11-24.epro2  # 嘉立创 EDA 专业版 v4.0 原理图与 PCB 工程
├── tests/                                      # 自动化回归测试套件（4 组 C + 54 项 Node + GUI/SWD 校验）
├── docs/                                       # 原理图/PCB/上位机高清截图与 R2 验收记录
├── 项目说明.md                                  # 完整项目技术规格、指令表与调试手册
└── README.md
```

---

## 三、硬件架构详解（`foc_4310_stspin32g4_4.0`）

适配 **4310 无刷电机**（24N28P，极对数 `14`，相电阻 `5.35 Ω`，相电感 `5.32 mH`，磁链 `10.33 mWb`，额定 `1.0 A` / 堵转 `1.83 A`），板卡采用高集成 4 层设计：

| 硬件子系统 | 核心器件与参数设计 | 工程要点 |
| --- | --- | --- |
| **主控与三相栅驱** | **`STSPIN32G4`**（内置 `STM32G431VB` 170 MHz Cortex-M4F + 三相半桥栅驱 + 内部 Buck/LDO） | 128 KB Flash / 32 KB SRAM；I2C3 (`PC8/PC9`, `0x47`) 上电配置 `VCC = 12 V` 并监控 `WAKE(PE7)`、`READY(PE14)`、`nFAULT(PE15)` |
| **电源与采样** | STSPIN Buck 经 L2 接到 12 V，U1 与 L1 产生 5 V，U10 由 5 V 产生 3.3 V | U7 连接 GND 和 AGND，U8 连接 GND 和 PGND。R16、R19 将母线电压按 1/21 分压至 PA0。VCC 配置回读与实际测量需区分。 |
| **三相逆变功率级** | `6× AO4266` N-MOSFET（`Q2~Q7`），`20 Ω` 驱动电阻 + `1N5819` 加速关断二极管 + `10 kΩ` 栅极下拉 | TIM1 `PE8~PE13` 20 kHz 中央对齐互补 PWM，`DTG=40 (~471 ns)` 死区；`KF128-5.08-3P` 电机输出 |
| **相线电流采样** | `3× INA240A1PWR`（20 V/V 高共模 PWM 抑制）+ `3× JER2512F3R050`（50 mΩ 2512 合金电阻） | 灵敏度 `1.0 V/A`，中点 `1.65 V`，量程 `±1.65 A`（`0.81 mA/LSB`）；双 ADC 同步注入直采 A/B 两相（16× 硬件过采样），$I_c = -(I_a + I_b)$ |
| **21 位磁编码器** | 板载 **`MT6835`**（2,097,152 码/圈），位于 PCB 中心轴线正对电机背磁 | SPI1 Mode 3（10.625 MHz，6B Burst Read 仅 4.5 µs），`DMA1_Ch3/Ch4` 无中断硬件流水线 |
| **通信与调试接口** | **Type-C USB CDC**（`PESD5V0U1BA` + `SMF6.0A`）、**FDCAN1**（`SN65HVD1050DR` + 120 Ω 终端，1 Mbps 预留）、SWD + USART1 (2 Mbps) + OLED I2C | 默认 USB CDC 12 Mbps 跑 VOFA+ JustFloat（5 kHz 12 路浮点上行）与 USB OTA |

---

## 四、最新版固件架构（App 3.0.0 + Bootloader R2）

### 1. 控制节拍与实时任务链

```mermaid
flowchart TD
    TIM1["TIM1 20kHz 中央对齐 PWM (CH4 TRGO 于 V0 顶中点触发)"]
    ADC["ADC1/ADC2 同步注入采样 (16x 硬件过采样: Ia, Ib, Vbus)"]
    ENC["SPI1 DMA 无中断流水线收取 MT6835 21位角度 + 双重野值剔除 + 6点对称差分测速"]
    ISR["ADC1_2_IRQHandler (Priority 0 · 20 kHz)"]
    CUR["20 kHz 电流环 PI + 解耦/反电势前馈 + 电压圆限幅 + 1024点齿槽前馈"]
    SPD["4 kHz (÷5) 速度环 PI + 低速分段增益 (<10rpm ×5, 10~30rpm ×4) + 角度环"]
    POS["1 kHz (÷20) 梯形加减速轨迹规划 + 位置环"]
    SMO["20 kHz 精确指数离散 SMO + 归一化鉴相 PLL + 反转重捕获 (I/F ↔ 无感)"]
    VOFA["VOFA 按需组帧 (÷4 → 5 kHz, 8组×12路=96通道, 52B JustFloat)"]
    MAIN["主循环: USB CDC 16帧FIFO命令派发 / 40项调参双页事务 / 标定 / 辨识 / OTA跳转"]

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
- **App 3.0.0 40 项参数双页掉电安全事务（`tune.def` / `tune.inc`）**：
  - `0x70` 一键读取 40 项快照（29 项可调 + 11 项只读），`0x71/0x72` + `0x80~0x9C` 管理 3 秒超时 RAM 事务，`0x73/0x74` 分两步提交至 **第 61/62 轮换 Flash 页**（版本号 + 递增序号 + CRC32 + 提交标记），启动时读取有效记录，第 63 页另存校准数据。
- **R2 启动诊断与Flash 分区（STM32G431 128 KB，2 KB/页）**：

| Flash 地址范围 | 大小 | 页号 | 用途与校验机制 |
| --- | --- | --- | --- |
| `0x08000000 ~ 0x08005FFF` | 24 KB | 0 ~ 11 | **Bootloader R2**（独立 USB 产品名 `4310 Bootloader R2`，15s 首帧超时自动复查 App） |
| `0x08006000 ~ 0x0801BFFF` | 88 KB | 12 ~ 55 | **App 3.0.0 主固件**（`4310 App R3`，`Code=59,100 B`，Keil 0 Error / 0 Warning） |
| `0x0801C000 ~ 0x0801C7FF` | 2 KB | 56 | **OTA 参数页**（`OTAG` 标志 + `fw_len` + `fw_crc` + CRC32；按有效记录检查应用镜像） |
| `0x0801C800 ~ 0x0801E7FF` | 8 KB | 57 ~ 60 | 分区间保留空间 |
| `0x0801E800 ~ 0x0801F7FF` | 4 KB | 61 ~ 62 | **App 3.0.0 调参轮换双页**（29 项整定参数 + 序号 + CRC32 掉电安全持久化） |
| `0x0801F800 ~ 0x0801FFFF` | 2 KB | 63 | **校准与齿槽表专用页**（电角度零点 32B + 1024 点齿槽表 1048B，OTA 与调参均不擦除） |

---

## 五、最新版上位机（`FluxScope 3.0 · 4310`）

基于 [ChengJia/FluxScope](https://github.com/ChengJiaAI/FluxScope)（MIT License）针对 4310 FOC 深度定制演进，采用 **Rust + Tauri v2 + 原生 HiDPI Canvas2D**：

- **实验档案**支持对比 40 项回读值、回填 29 项参数草稿。故障黑匣子尽量保留检测前 1.5 秒和检测后 0.5 秒的波形。约 500 ms 的状态轮询仅用于事后分析。
- **双材质主题与统一工作台**：内置 koitoyuu 博客同款「实体纸壳」与「孤星玻璃」主题，支持 **8 组调试工作区 × 12 路通道（96 路映射）** 自动联动、多级 Min/Max 峰值保真缩放（最高支持千万级帧缓冲回放）、双游标 `T1/T2` 测量、触发、冻结、独立显示增益与全通道 CSV 导出。
- **63 条指令库 + 40 项参数管理 + 硬件启动诊断**：
  - 覆盖 63 条定长 7B 应用指令（`FF FE <cmd> <float32 LE>`）与 `0x6E / 0x6F` 实时状态/硬件诊断查询（直观展示 Bootloader/App 态、`WAKE/READY/nFAULT`、`TIM1/MOE`、ADC 采样频率、母线估算与急停锁存）；
  - 设备页一键读取 40 项参数，将「应用到 RAM」与「永久写入 Flash」双步分离确认，并集成 CMSIS-DAP / Keil 一键烧录入口。
- **六合一静态精析工作台**：多维叠图与 $\Delta$ 残差量化、多轮阶跃整定 PK 表（$t_r / t_p / \sigma\% / t_s / \text{RMSE}$）、加窗 FFT/THD 与 $1f_e/2f_e/5f_e/6f_e/7f_e$ 谐波成因标注、离线数字滤波器沙盒（一键生成 MCU C 代码）、X-Y 空间矢量圆包络与全通道统计总表。
- **AI 原生双向 MCP 直连（16 Tools）**：单文件内置 Stdio（`FluxScope.exe --mcp`）与 HTTP JSON-RPC（`127.0.0.1:18580/mcp`），支持智能体直接读波、调通配、跑阶跃评分与设计滤波器。

---

## 六、编译、烧录与自动化验收

### 1. 固件联合构建与烧录（推荐 `build_swd.py`）
```powershell
cd 4310-完整固件工程-R2
python build_swd.py
```
- 脚本调用本机 Keil µVision 5（ARMCC V5.06）全量编译 App（`Code=59,100 B`）与 Bootloader（`Code=17,222 B`），均为 **0 Error / 0 Warning**；
- 自动校验向量表与地址并生成包含匹配 CRC32 OTA 参数页的稀疏联合镜像 `4310_SWD.hex`（最高地址 `0x0801C01F`，**不覆盖第 63 页校准数据**），可用 `4310_DAP_Download.uvprojx` 或上位机「设备 → 固件烧录」一次烧录。

### 2. 上位机源码编译
环境要求：Rust 1.78+、Node.js 18+（Windows 需 MSVC Build Tools）：
```powershell
cd FluxScope/src-tauri
cargo build --release --locked --features custom-protocol --bin FluxScope
```

### 3. 回归测试套件（`tests/`）
[本版离线复测](docs/4310-review.md)已通过 4 组 C 回归和 54 项 Node 测试。通道映射测试仍依赖旧目录，请先按复测说明在临时副本中准备路径。早期的加速记录、模拟 Flash 和桌面测试见[历史验收](docs/验收记录.md)。

---

## 致谢与许可

- 固件第三方 HAL/CMSIS 与 USB Device Library 遵循 ST 原厂许可（[ST SLA0044](https://www.st.com/SLA0044)）；
- `FluxScope/` 上位机基于 [ChengJiaAI/FluxScope](https://github.com/ChengJiaAI/FluxScope) 进行 4310 深度定制，保留原始 [MIT License](FluxScope/LICENSE) 与作者署名。
