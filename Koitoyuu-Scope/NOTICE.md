# 来源与再分发说明

## 上游与本版

原项目为 [ChengJiaAI/FluxScope](https://github.com/ChengJiaAI/FluxScope)，本地分支基于提交 d6b0522895c40900520199178fa4884f62673f39。原作者 ChengJia 的 MIT 许可和版权声明见 LICENSE。反馈 Koitoyuu Scope 的问题时请使用本项目的 Issue 区。

koitoyuu 维护的改动包括 4310 设备支持、可编辑工作台、示波交互、分组与工程迁移、记录与故障档案、个人主题及使用文档。头像和据此生成的应用图标由 koitoyuu 提供，koitoyuu 已确认可公开分发和复用。保留原作者和本版署名。

## 运行依赖

THIRD_PARTY_NOTICES.txt 记录 Windows 构建依赖、许可证文本及对应代码发布页，含只在编译时使用的包。Cargo.lock 固定版本。各依赖沿用自身许可。MPL 组件使用原版 crates.io 源码，清单内逐包列出获取地址。

Windows 便携包中的 WebView2Loader.dll 如存在，来自 webview2-com-sys 附带的 Microsoft WebView2 加载器。参阅 [Microsoft.Web.WebView2 1.0.3800.47](https://www.nuget.org/packages/Microsoft.Web.WebView2/1.0.3800.47) 的 License Info。WebView2 Runtime 由用户环境提供。

Keil µVision、芯片设备包、驱动软件和电机固件均未随包分发。两个 4310_DAP_Download 工程文件是下载功能编译时使用的配置模板。使用 DAP 烧录需要自行准备相应工具和匹配的固件镜像。

## 数据

examples 仅提供模拟 CSV。工程导入预览和手册截图使用离线测试数据。便携包不会携带开发者的真实采集、历史工程、校准或调参文件。
