# TrashJetSaveKit

《ALL PASSENGERS BUCKLE UP Demo》的本地存档工具 Mod（UE4SS C++ Mod）。

游戏本身没有存档功能，本工具为它加上可存档、可读档、可多人共享进度的本地存档系统，并提供可选的「无限复活」开关。

## 功能

- **8 个手动存档位 + 8 个自动存档位**，手动档支持自定义备注名（最多 24 个字符）
- **「继续游戏」**：一键读取最近一次有效存档
- **多人联机**：以游戏自身的房主标记（`TJPlayerState.bHost`）为准，只有房主可以存/读档；房主读档后把大厅进度写入游戏状态，再由游戏网络同步给房间里的其他玩家
- **自动存档**：每次从航班/结算返回航站楼大厅时自动保存到 8 个自动档位
- **自动读取**：可在设置中开启「进入大厅自动读取最近存档」（默认关闭）
- **无限复活（默认开启）**：始终保留 3 条救援绳，掉下飞机可无限次被救援绳拉回；同时同步游戏界面显示的 `TJGameState.RescueLines` 和游戏内部计数 `ATJGameMode + 0x39C`，读档时也会把存档中的救援绳数量同步回内部计数
- **备份与回收站**：覆盖已有手动档前自动备份旧档（保留最近 20 份）；删除存档先进入回收站，可还原或永久删除
- **界面**：Apple 风格磨砂玻璃 UI，默认浅色，可切换深色；放大字体并适配不同分辨率/DPI；支持鼠标滚轮和滚动条
- **界面快捷键**：进入游戏后按 `F5` 打开/关闭面板，面板打开时按 `Esc` 关闭

## 安装（玩家）

1. 先退出游戏。
2. 从本仓库的 [Releases](https://github.com/TACITURNTYZ/TrashJetSaveKit/releases) 页面下载绿色包 `TrashJetSaveKit.zip`（包含预编译的 `main.dll`、UE4SS v4.0.0 和安装脚本）。
3. 把整个 `TrashJetSaveKit` 文件夹放到任意位置，双击 `安装.bat`，按提示选择游戏根目录（例如 `E:\steam\steamapps\common\ALL PASSENGERS BUCKLE UP Demo`）。
4. 启动游戏，进入航站楼大厅后按 `F5` 打开存档面板。

所有存档与设置都在绿色包的 `TrashJetSaveKit\saves` 下，整个文件夹复制走即可迁移到别的电脑或分享给别人。详细图文说明见 [`package/使用说明.txt`](package/使用说明.txt)。

## 目录结构

```
TrashJetSaveKit/
├─ src/                 Mod 源码（C++20 / MSVC x64）
│  ├─ main.cpp          UE4SS Mod 入口（CppUserModBase）
│  ├─ api.*             解析 UE4SS 导出符号 + 引擎 tick 回调
│  ├─ game.*            游戏对象定位、快照读写、自动存档状态机、无限复活
│  ├─ storage.*         存档文件 / 设置 / 日志
│  ├─ overlay.*         D3D11/D3D12 ImGui 覆盖层与界面
│  ├─ abi.hpp           最小化的 UE4SS 4.0.0 C++ Mod ABI 声明
│  ├─ enterlobby_sig.hpp EnterLobby 的特征码
│  └─ shim/             Windows SDK 缺失头文件的最小 shim
└─ package/             绿色包脚本与文档（二进制见分发的 TrashJetSaveKit.zip）
   ├─ 安装.bat / 卸载.bat
   ├─ tools/install.ps1 / uninstall.ps1
   ├─ 使用说明.txt
   └─ payload/...       UE4SS 配置与 mods.txt（不含 dll）
```

## 构建（开发者）

环境：Visual Studio 2022 Build Tools（MSVC 14.44，x64）、Windows SDK 10.0.26100。

依赖（需自行下载并准备好 include/lib）：

- [Dear ImGui](https://github.com/ocornut/imgui)（docking 分支，包含 `imgui.cpp`、`imgui_draw.cpp`、`imgui_tables.cpp`、`imgui_widgets.cpp` 及 `backends/imgui_impl_win32.cpp`、`imgui_impl_dx11.cpp`、`imgui_impl_dx12.cpp`）
- [MinHook](https://github.com/TsudaKageyu/minhook)（`buffer.c`、`hook.c`、`trampoline.c`、`hde/hde32.c`、`hde64.c`）
- [nlohmann/json](https://github.com/nlohmann/json) 3.11.3（single_include）
- UE4SS v4.0.0（仅运行期加载 `main.dll` 用，编译时不依赖其私有头文件；`src/abi.hpp` 已包含所需 ABI 声明）

编译选项：`/std:c++latest /O2 /MD /EHsc /utf-8 /DUNICODE /D_UNICODE /DNOMINMAX /DIMGUI_IMPL_WIN32_DISABLE_GAMEPAD`

链接为 DLL，输出 `main.dll`，链接库：`kernel32 user32 gdi32 dwmapi d3d11 d3d12 dxgi ole32 advapi32 shell32`。

构建产物放置路径：`TrashJet\Binaries\Win64\ue4ss\Mods\TrashJetSaveKit\dlls\main.dll`。

## 技术说明

- **面板渲染**：通过 MinHook Hook `IDXGISwapChain::Present` / `ResizeBuffers`，在 D3D11 与 D3D12 下用 ImGui 绘制；WndProc 子类化处理 `F5` / `Esc`。
- **存档内容**：对游戏大厅内的 `TJGameState`、`TJPlane`、`TJPlayerState` 及场上物品做快照，保存为 `.tjsave`（JSON）。
- **存读档时机**：只在航站楼大厅且登机口未打开时允许；飞行中、登机口打开后、结算界面按钮禁用。
- **房主判定**：读取本机玩家自己的 `TJPlayerState.bHost`；读不到时按非房主处理。
- **无限复活**：游戏判断能否被救援绳拉回时读取 `ATJGameMode + 0x39C`（int32）。开关开启时每帧把该计数和 `GameState.RescueLines` 补满到 3；救援绳被消耗后日志会记录 `[revive] RescueLines GameState 2 -> 3 | GameMode 2 -> 3`。
- **兼容性**：对象偏移和特征码适配 Demo 当前版本（UE 5.8）。游戏更新后可能需要更新 `game.cpp` / `enterlobby_sig.hpp` 中的偏移或特征码。
- **不修改**游戏原始 exe / pak 文件；安装即在游戏目录放入 UE4SS 与 Mod 文件，卸载脚本可移除。

## 已验证

- 单人：8 手动 / 8 自动档存读、备注、覆盖备份、回收站、自动存档、主题切换、滚轮与设置弹窗。
- 无限复活：2026-12-30 实测飞行中连续 4 次掉下飞机，日志记录 4 次 `RescueLines GameState 2 -> 3 | GameMode 2 -> 3`，均被救援绳拉回。
- 双人联机：采用「房主读档后由游戏同步进度」的方案，需要由两名玩家在真实联机环境中验证客户端同步效果。

## 免责声明

本项目为非官方社区工具，与游戏开发商/发行商无关。请自行备份存档；因游戏更新或使用第三方 Mod 导致的异常，请先查看 `savekit.log`。