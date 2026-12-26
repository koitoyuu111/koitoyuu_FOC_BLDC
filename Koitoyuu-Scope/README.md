# Koitoyuu Scope

用同一套工作台观察波形、配置发送控件和比较实验结果。支持串口、UDP、TCP 和离线 CSV，自带 4310 FOC 电机调试预设。使用其他设备时，可以新建本地通道组并定义自己的字节模板。

**Windows x64**　　**MIT**　　**中文界面**　　**工程格式 .kscope v1**

![Koitoyuu Scope 在模拟速度环数据上展示速度、电流和遥测](docs/正式版工作台.png)

> **配套固件**　App 3.1.0 支持 65 条工作台指令。0x6E 查询运行状态，0x6F 查询硬件，0x62 读取启动明细，0x75 请求停机重初始化。R2 是引导程序版本。调参请使用匹配的 3.1.0 上位机。

组 8 现在用于参数辨识。导入带有 custom_8 的旧版 .kscope 时，自定义组从 9 开始顺延，工作区、控件、活动页及通道显示设置跟随迁移，原文件保持不变。

## 第一次使用

1. 下载 Windows x64 便携包，完整解压到可写目录。双击 `Koitoyuu Scope.exe`。请保留同目录的 `portable_data` 与随包提供的 DLL。运行需要 Microsoft Edge WebView2 Runtime。
2. 无需连接电机。双击包内的「使用手册.html」可离线查阅。回到程序，点击「打开CSV」，选择 [模拟速度环.csv](examples/模拟速度环.csv)，切到第 3 组「速度环」。示例有 12 路、25,001 帧、时长 5 秒。
3. 滚轮缩放，左键拖动时间轴，左键双击两次测量时间差。按 X 清除标记，按 F 适应全图。
4. 右键波形选择显示通道。隐藏期间继续采集。点「工程 → 导出工程」保存自己的工作区，实验波形另存 CSV。

拿到的是源码包？请看下方的「本地构建」。如果只想使用软件，选择文件名带 `windows-x64` 的压缩包。

## 选择调试方式

| 场景 | 从哪里开始 |
| --- | --- |
| 通用串口或网络设备 | **先建本地组**。点「＋ 组」，按帧内顺序设置 1 至 64 路，再进入「连接」选择接口和 JustFloat、FireWater 或原始数据。 |
| 4310 控制器 | 内置组 0 至 8 对应不同的 12 路数据。首次连接默认不查组号。使用配套固件时可在「编辑组」打开自动跟随，再重新连接 JustFloat 串口。 |
| 配置控制面板 | 在工作台添加、复制、拆分和缩放控件。滑块可手动、松手、停顿或限频发送。状态灯、仪表和直方图仅读取信号。 |
| 比较实验 | 取两个游标点，抓取选区。在分析页叠加波形，比较阶跃响应，查看频谱、THD、滤波、X-Y 轨迹和统计。 |
| 迁移工程 | 导入前先停止回放或断开采集。预览后整套替换，可恢复上一次导入前的配置。端口、网络地址、历史记录及板端参数不随工程迁移。 |

**连接真实设备前**，核对协议、发送模板和自动发送策略。在线切换内置组可能发出 4310 命令。请勿对其他设备使用电机模式、标定或烧录操作。冻结波形、断开通信和关闭程序不会代替停机。通用示波、回放和工作区不依赖电机固件。

## 本地构建

项目使用 Tauri 2、Rust 和原生 HTML/CSS/JavaScript。前端直接嵌入程序，无需 npm install 或前端服务器。

Windows 环境准备 Rust stable、配套的 x64 链接工具、WebView2 运行时及 PowerShell 7。MSVC 工具链需要 C++ Build Tools 和 Windows SDK。首次构建需下载 Cargo.lock 中的依赖。

```powershell
# 在上位机目录 Koitoyuu-Scope 下运行，生成完整便携包
pwsh -File ./scripts/build-windows.ps1

# 只编译应用
cargo build --release --locked --features custom-protocol --manifest-path src-tauri/Cargo.toml --bin FluxScope
```

便携包及 SHA-256 写入 `dist/`。内部二进制名沿用 FluxScope，发布脚本会复制并改名。默认 Cargo 输出在 `src-tauri/target/release/`。设置了 CARGO_TARGET_DIR 时，脚本使用 Cargo 报告的实际输出目录。

## 测试与协作

安装 Node.js 22 或更高版本，并确保 rustc 可从终端调用。测试只需要 Node 内置模块和 Rust 工具链。

```powershell
npm test
npm run test:rust
```

[贡献说明](CONTRIBUTING.md) 说明桌面回归和提交前检查。[更新记录](CHANGELOG.md) 列出公开版的默认设置差异。工作流模板供独立上位机仓库使用。在本仓库中请按上面的命令本地构建。

## 本机自动化

默认不启动 HTTP MCP 服务。确实需要由本机客户端读写配置时，使用 `& ".\Koitoyuu Scope.exe" --mcp-http` 启动，地址为 `http://127.0.0.1:18580/mcp`。独立标准输入输出模式使用 `--mcp`。仅与可信客户端配合使用，避免将端口转发到其他网络。上游兼容标识保留 fluxscope。

## 文档

- [使用手册](docs/使用手册.md)　从示例到第一次导出工程
- [使用指南及 108 个通道槽位](使用指南.md)　取点、快捷键、波形和实验记录
- [4310 指令速查](固件指令速查.md)　控制帧和关键参数，仅适用于配套固件
- [工程文档](docs/工程文档.md)　模块职责、工程格式、恢复与后续界面提案

## 来源与许可

由 [koitoyuu](https://koitoyuu111.github.io/) 基于 [ChengJiaAI/FluxScope](https://github.com/ChengJiaAI/FluxScope) 开发。感谢 ChengJia 的原始工作。项目使用 [MIT](LICENSE) 许可，保留上游版权声明。第三方组件及素材说明见 [NOTICE.md](NOTICE.md) 和 [依赖清单](THIRD_PARTY_NOTICES.txt)。
