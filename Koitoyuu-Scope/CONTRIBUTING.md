# 参与开发

## 提交问题

说明操作系统、软件版本、数据协议和最短复现步骤。优先使用 examples 中的模拟 CSV。反馈通道异常时说明组号、槽位和单位。请先移除实际串口号、网络地址、工程模板中的私密字节及截图中的个人信息。涉及安全风险时请私下联系维护者，避免在公开 Issue 中放入敏感细节。

## 开发检查

1. 在仓库根目录运行 npm test 和 npm run test:rust。界面改动请附带浅色或深色截图。
2. 涉及发包时，用本机 UDP 回环检查帧内容。创建控件、加载工程和切换工作页不能自动下发控件值。
3. 更改工程格式时要写损坏文件、取消导入和恢复测试。保留旧版本的明确处理方式。
4. 新依赖需更新 Cargo.lock 并复核许可文件。执行 python scripts/notices.py x86_64-pc-windows-gnu 可从 Cargo 元数据重建当前发布目标的第三方清单。新依赖缺少随附声明时脚本会报错，需要人工核对。

## 可选桌面测试

需要 Windows、WebView2 及 Node.js。安装 playwright-core 时无需另装浏览器，脚本连接独立启动的 WebView2 副本。将下面的路径替换为脚本输出的程序目录。测试不会打开实际串口，不传入 KS_TEST_HEX 时跳过可选的固件预检。

```powershell
npm install --no-save --package-lock=false playwright-core
$bin = '程序目录'
node tests/project_gui.cjs $bin ./artifacts/project
node tests/ko_gui.cjs $bin ./artifacts/controls
node tests/studio_gui.cjs $bin ./artifacts/studio
```

长时测试按批次模拟一小时 12 路 5 kHz 采集，需预留足够临时磁盘和内存。

```powershell
cargo test --release --locked --lib --manifest-path src-tauri/Cargo.toml -- hour_12ch_5khz --ignored
```

## 分发前

重新运行 scripts/build-windows.ps1，在新目录解压检查示例和工程导入。只分发脚本生成的 ZIP。不要将日常工作目录、portable_data、实际 .kscope 文件或烧录镜像打包。发布仓库前执行 git status 和 git diff --cached 核对文件。
