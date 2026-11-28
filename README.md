# 🎮 SEMOD 免费版 · SEMOD Free

[简体中文](#简体中文) | [English](#english)

## 简体中文

SEMOD 免费版是《Escape the Backrooms》的 Windows 模组，提供房间保护、游戏工具和可编程插件。桌面界面基于 Rust、Tauri 和 WebView2，C++ DLL 与 Unreal Engine 4.27.2 游戏运行时交互。[Steam 商店页面](https://store.steampowered.com/app/1943950/)

**版本 5.23** · Windows x64 · 构建 ID `SEMODFREE-20261127-5.23` · [GPLv3](LICENSE)

### 🛡️ 防作弊与房间保护

打开 **玩家 → 防止玩家作弊**，按需启用各项保护。

- **物品与改名** · 支持防玩刀、反手持非法物品和防改名。「禁止背心灯使用」会清理当前关卡中的手持背心灯，并拦截新生成的同类物品。
- **入房控制** · 房主可设置 SteamID 黑名单和房间人数限制。黑名单与满房检查在新玩家入房阶段执行，房主本人享有豁免。
- **稳定性保护** · 防卡房和游戏崩溃防护可独立开启。防护范围取决于游戏版本和故障类型。
- **违规日志** · 支持在界面查看和清理玩家违规记录。反作弊开关会保存，并在切换关卡后恢复。

### ✨ 主要功能

- **游戏工具** · 玩家、地图和 Actor 操作，包括切换关卡、整图变换和 `.amse` 导入导出。涉及联机或关卡状态的动作会检查适用的房主、关卡和目标玩家条件。
- **资源列表** · 连接游戏后可扫描可用物品、实体、Actor 类和静态网格体。地图列表可使用动态扫描或原有静态顺序。
- **SECOMMAND** · 同时打开多个 `.secmd` 文件，在文本与蓝图式积木之间切换。支持代码补全、拖放积木、手动接线和纯函数数据引线。当前启动中完成的游戏类扫描可供多个窗口复用。
- **SEPLUG** · 在插件设计器中编排控件、绑定函数和变量，并在独立窗口模拟交互。可加载本地 `.seplug`，也可手动填写绝对路径。模拟预览与实际游戏执行分开。
- **AI 编程与 OpenClaw** · SECOMMAND 每个文件有独立对话，支持粘贴图片、编辑脚本和插件界面，以及运行、调试和检查结果。AI 编程提供 PTC 批量工具调用、长任务和快速模式，支持托管服务及兼容 OpenAI 或 Anthropic 的自定义 API。OpenClaw 提供独立的 AI 助手页面。

本地功能免费使用。界面支持中文和英文，默认跟随系统语言。插件市场、托管 AI 服务和自定义模型按各自要求使用账号或 API Key。

<details>
<summary>免费版移除的功能</summary>

独立地图编辑器、「禁止 Archon 用户进入」、清理别人房间全图物品，以及 Actor 操作中包含手持物品生成、删除和电死的整行控件。

</details>

### 🚀 快速开始

1. **准备环境** · Windows x64、Microsoft Edge WebView2 Runtime 和 Microsoft Visual C++ x64 运行库。[WebView2](https://developer.microsoft.com/microsoft-edge/webview2/) · [Visual C++ 运行库](https://learn.microsoft.com/cpp/windows/latest-supported-vc-redist)
2. **解压运行包** · 解压 `SEMOD_Free_5.23_payload.zip`，把 `SEMOD免费版.exe`、`SEMOD4.dll` 和 `SEMOD_EOSSDK-Win64-Shipping.dll` 保持在同一目录。校验值见包内 `SHA256SUMS.txt`。
3. **安装游戏资源** · 获取单独提供的 `SEMODV4_Assets_50001_P.pak`。在 Steam 库中右键游戏，选择 **管理 → 浏览本地文件**。游戏关闭时，将 PAK 复制到游戏安装目录下的 `EscapeTheBackrooms\Content\Paks`，保留原文件名。
4. **启动与连接** · 从 Steam 启动游戏，再打开 `SEMOD免费版.exe`。界面显示 DLL 未连接时，点击 **手动注入**。DLL 已加载时可用 **重试连接**。

资源文件的完整路径为 `游戏目录\EscapeTheBackrooms\Content\Paks\SEMODV4_Assets_50001_P.pak`。

<details>
<summary>数据位置与常见问题</summary>

- **换版本** · 先退出游戏和 SEMOD，再将同一发行包中的 EXE 与 DLL 一起替换。
- **连接失败** · 确认游戏实际运行、三个程序文件来自同一发行包，并核对视窗顶部提示。若已加载旧 DLL，请完全退出游戏再打开。
- **设置和插件** · 界面配置和用户插件由应用标识 `top.sedet.semod.free` 分开存放。DLL 的设置和崩溃报告位于 DLL 同级的 `SEMOD_Free_Data`。
- **反馈问题** · 附上游戏版本、SEMOD 构建 ID、复现步骤、错误信息及相关日志。崩溃报告位于 `SEMOD_Free_Data\CrashLogs`。分享前移除账号、API Key 和其他私密信息。

</details>

### 🛠️ 从源码构建

准备 Visual Studio 2022 C++ 桌面开发工具（MSVC v143、Windows SDK），以及 Rust stable MSVC 工具链和 Python 3。当前游戏 SDK 源码随包提供，位于 `dll/ThirdParty/SDK_20261102`。

构建前，按下表补齐与项目兼容的 Windows x64 依赖。

<details>
<summary>第三方依赖与放置路径</summary>

| 依赖 | 路径 |
| --- | --- |
| MinHook | `dll/ThirdParty/MinHook/libMinHook.x64.lib` |
| Steamworks SDK | `dll/ThirdParty/Steam/steam_api64.lib` |
| Opus | `dll/ThirdParty/Opus/lib/libopus.lib` |
| Epic Online Services SDK | `dll/ThirdParty/EOS/SEMOD_EOSSDK-Win64-Shipping.dll` |
| ripgrep 15.2.0 | `src-tauri/resources/coding-sdk/rg.exe` |

</details>

在 **x64 Native Tools Command Prompt for VS 2022** 中进入仓库根目录并运行。

```bat
scripts\build_v5.bat
```

构建脚本先检查项目，再编译 DLL 和桌面客户端。两个 DLL 输出到仓库根目录。使用 Cargo 默认输出目录时，桌面客户端位于 `src-tauri/target/release/semod-free.exe`。运行自建版本时，将这三个文件放在同一目录。

EOS 房间服务需要部署对应的客户端凭据。在本地创建 `dll/SEMOD4/EosClient.local.h` 并定义 `kClientId` 和 `kClientSecret`。该文件已加入 Git 忽略规则。

### 📚 文档与项目结构

- [SECOMMAND 中文开发指南](ui/docs/SECOMMAND.md)
- [SECOMMAND 中文语言手册](ui/docs/SECOMMAND_LANGUAGE.md)
- [第三方软件声明](src-tauri/resources/coding-sdk/THIRD_PARTY_NOTICES.txt)

<details>
<summary>源码目录</summary>

| 目录 | 内容 |
| --- | --- |
| `ui/` | 主界面、SECOMMAND 编辑器、插件设计器、AI 面板和文档 |
| `src-tauri/` | Rust 桌面端、游戏通信、插件宿主和本地设置 |
| `dll/SEMOD4/` | C++ 游戏运行时、房间保护和游戏命令 |
| `scripts/` | Windows 构建脚本和项目检查 |

</details>

### ⚖️ 开源许可证

SEMOD 免费版的项目自有代码采用 **GNU General Public License v3.0**（SPDX `GPL-3.0-only`）。第三方组件、游戏 SDK 和游戏资源适用各自的许可条款。[完整许可证](LICENSE)

## English

SEMOD Free is a Windows mod for Escape the Backrooms with lobby protection, gameplay tools, and programmable plugins. The desktop interface uses Rust, Tauri, and WebView2, and a C++ DLL connects to the game's Unreal Engine 4.27.2 runtime. [Steam store page](https://store.steampowered.com/app/1943950/)

**Version 5.23** · Windows x64 · Build ID `SEMODFREE-20261127-5.23` · [GPLv3](LICENSE)

### 🛡️ Anti-cheat and lobby protection

Open **Players → Anti-Cheat** to turn on individual protections.

- **Items and name changes** · Protect the lobby against knife abuse, illegal held items, and name changes. The Vest Light option clears held Vest Lights from the current level and intercepts new ones as they spawn.
- **Lobby admission** · Hosts can configure a SteamID blacklist and a player limit. Blacklist and capacity checks take place during admission. The host is exempt from these checks.
- **Stability** · Lobby freeze and game crash protections can be enabled independently. Coverage depends on the game version and the type of fault.
- **Violation logs** · View and clear player violation records in the interface. Anti-cheat settings are saved and restored after level changes.

### ✨ Features

- **Gameplay tools** · Player, map, and Actor operations, including map travel, whole-map transforms, and `.amse` import and export. Actions that affect multiplayer or level state check the applicable host, level, and target-player conditions.
- **Resource lists** · Once connected, scan the game for available items, entities, Actor classes, and static meshes. The map list supports both dynamic discovery and the original static order.
- **SECOMMAND** · Open multiple `.secmd` files and switch between text and Blueprint-style blocks. The editor supports code completion, drag-and-drop blocks, manual wiring, and data connections for pure functions. Windows can reuse a completed game-class scan from the current session.
- **SEPLUG** · Arrange controls, bind functions and variables, and simulate interactions in a separate preview window. Load a local `.seplug` or enter its absolute path. Simulation and live game execution run separately.
- **AI coding and OpenClaw** · SECOMMAND keeps conversations per file, accepts pasted images, and supports editing, running, and debugging scripts and plugin layouts. AI coding offers PTC tool batching, long task mode, and fast mode, with a hosted service or custom OpenAI- or Anthropic-compatible API. OpenClaw has a separate assistant page.

Local features are free. The interface supports Chinese and English and follows the system language by default. The plugin marketplace, hosted AI service, and custom model providers use their own account or API key requirements.

<details>
<summary>Features removed in the Free edition</summary>

The standalone Map Editor, Archon user blocking, item cleanup in lobbies hosted by other players, and the row of Actor controls for spawning items in hand, deleting, and electrocuting.

</details>

### 🚀 Quick start

1. **Install the prerequisites** · Windows x64, the Microsoft Edge WebView2 Runtime, and the Microsoft Visual C++ x64 Redistributable. [WebView2](https://developer.microsoft.com/microsoft-edge/webview2/) · [Visual C++ Redistributable](https://learn.microsoft.com/cpp/windows/latest-supported-vc-redist)
2. **Extract the release** · Unzip `SEMOD_Free_5.23_payload.zip`. Keep `SEMOD免费版.exe`, `SEMOD4.dll`, and `SEMOD_EOSSDK-Win64-Shipping.dll` together in the same folder. SHA-256 checksums are in `SHA256SUMS.txt`.
3. **Install the game assets** · Get the separately supplied `SEMODV4_Assets_50001_P.pak`. Right-click the game in your Steam library and choose **Manage → Browse local files**. With the game closed, copy the PAK into `EscapeTheBackrooms\Content\Paks` under the game installation folder. Keep the original filename.
4. **Launch and connect** · Start the game through Steam, then open `SEMOD免费版.exe`. If the DLL is disconnected, choose **Inject Manually**. If it is already loaded, choose **Retry Connection**.

The full asset path is `<game directory>\EscapeTheBackrooms\Content\Paks\SEMODV4_Assets_50001_P.pak`.

<details>
<summary>Data locations and troubleshooting</summary>

- **Updating** · Exit the game and SEMOD, then replace the EXE and both DLLs together using the same release.
- **Connection issues** · Verify that the game is running and all three files come from the same release. Check the status at the top of the app. If an older DLL is loaded, fully exit and restart the game.
- **Settings and plugins** · The app stores UI settings and user plugins separately under the application ID `top.sedet.semod.free`. DLL settings and crash reports are in `SEMOD_Free_Data` next to the DLL.
- **Reporting an issue** · Include the game version, SEMOD build ID, steps to reproduce, the error message, and relevant logs. Crash reports are in `SEMOD_Free_Data\CrashLogs`. Remove account details, API keys, and other private data before sharing.

</details>

### 🛠️ Building from source

Install the Visual Studio 2022 Desktop development with C++ workload (MSVC v143 and a Windows SDK), Rust stable with the MSVC toolchain, and Python 3. The source archive includes the current game SDK at `dll/ThirdParty/SDK_20261102`.

Before building, place compatible Windows x64 dependencies at the paths below.

<details>
<summary>Third-party dependencies and paths</summary>

| Dependency | Path |
| --- | --- |
| MinHook | `dll/ThirdParty/MinHook/libMinHook.x64.lib` |
| Steamworks SDK | `dll/ThirdParty/Steam/steam_api64.lib` |
| Opus | `dll/ThirdParty/Opus/lib/libopus.lib` |
| Epic Online Services SDK | `dll/ThirdParty/EOS/SEMOD_EOSSDK-Win64-Shipping.dll` |
| ripgrep 15.2.0 | `src-tauri/resources/coding-sdk/rg.exe` |

</details>

Open the **x64 Native Tools Command Prompt for VS 2022**, go to the repository root, and run the build script.

```bat
scripts\build_v5.bat
```

The script checks the project, then builds the DLL and the desktop application. Both DLLs are placed in the repository root. With Cargo's default target directory, the application is at `src-tauri/target/release/semod-free.exe`. Place all three files together before running your build.

EOS lobby services require client credentials for the deployment. Create a local `dll/SEMOD4/EosClient.local.h` that defines `kClientId` and `kClientSecret`. Git ignores this file.

### 📚 Documentation and project structure

- [SECOMMAND developer guide in English](ui/docs/SECOMMAND.en.md)
- [SECOMMAND language reference in English](ui/docs/SECOMMAND_LANGUAGE.en.md)
- [Third-party notices](src-tauri/resources/coding-sdk/THIRD_PARTY_NOTICES.txt)

<details>
<summary>Source directories</summary>

| Directory | Contents |
| --- | --- |
| `ui/` | Main interface, SECOMMAND editor, plugin designer, AI panel, and docs |
| `src-tauri/` | Rust desktop app, game communication, plugin host, and local settings |
| `dll/SEMOD4/` | C++ game runtime, lobby protection, and game commands |
| `scripts/` | Windows build scripts and project checks |

</details>

### ⚖️ Open-source license

The original SEMOD Free project code is licensed under the **GNU General Public License v3.0** (SPDX `GPL-3.0-only`). Third-party components, the game SDK, and game assets are subject to their respective license terms. [Full license text](LICENSE)
