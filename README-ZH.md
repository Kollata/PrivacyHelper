# PrivacyHelper

[English](README.md) | 简体中文

**轻量级 Windows 隐私屏工具：让电脑继续运行，同时保护本地物理屏幕上的隐私。**

PrivacyHelper 是一个基于 Win32 C++ 的 Windows 隐私屏工具，适用于远程桌面控制、无人值守运行，以及用户暂时离开电脑但希望系统和任务继续运行的场景。

程序会在所有物理显示器上显示全屏遮罩（默认纯黑，也可使用自定义图片），阻止本地物理键盘和鼠标输入、隐藏本地系统光标，并尽可能避免开始菜单、任务栏、任务栏缩略图和 Aero Peek 预览使真实桌面内容暴露。与此同时，遮罩窗口会尝试从受支持的屏幕捕获路径中排除，使兼容的远程桌面软件仍能查看和操作底层桌面。

> **定位说明：** PrivacyHelper 不绑定某一种远程桌面软件。项目最初是在 RustDesk 使用场景中产生并完成验证，但设计目标是通用的 Windows 本地隐私屏。它也可以在没有远程连接时使用，让电脑保持运行而本地屏幕处于隐私状态。

## 功能特性

- **全屏物理屏幕遮罩：** 覆盖 Windows 虚拟桌面范围内的所有显示器。默认显示纯黑背景，也支持自定义背景图片。
- **屏幕捕获排除：** 使用 `SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE)`，请求 DWM 在受支持的捕获路径中排除遮罩窗口，让远程端采集底层桌面内容。
- **覆盖 Windows Shell 界面：** 使用 `uiAccess="true"` Manifest、受信任的代码签名和受保护的安装目录，使遮罩窗口能够进入 `ZBID_UIACCESS` 窗口层级，覆盖普通桌面窗口之上的部分系统 Shell 界面。
- **Aero Peek 防穿透：** 使用 `DwmSetWindowAttribute(DWMWA_EXCLUDED_FROM_PEEK)`，避免任务栏悬停预览/Aero Peek 使遮罩窗口被淡化或隐藏。该行为已在项目作者的 Windows 环境中实际验证。
- **本地输入隔离：** 通过 `WH_MOUSE_LL` 和 `WH_KEYBOARD_LL` 低级钩子拦截不带 `INJECTED` 标志的输入，并放行带相应注入标志的事件。远程输入能否正常通过，取决于远控软件的输入实现。
- **本地光标隐藏：** 默认使用 Windows 放大镜接口（Magnification API）在本地物理屏幕上隐藏光标，不替换光标图案；旧的透明光标方式仍可选用（`cursormode=replace`）。
- **配置热重载：** 修改 `PrivacyHelper.cfg` 或背景图片后约 1 秒生效，无需重启。
- **多显示器与高 DPI：** 使用 `DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2` 和 `SM_*VIRTUALSCREEN` 指标适配多显示器布局，并响应显示器变化。
- **自定义背景：** 支持从 `PrivacyHelper.cfg` 读取图片路径，按比例缩放并居中显示，不裁切图片。
- **安全退出与诊断：** 提供热键、单实例保护、短时测试模式、输入注入诊断模式、光标紧急恢复参数，以及兼容睡眠唤醒的 UI 线程心跳看门狗。

## 工作原理

### 1. 全屏遮罩与屏幕捕获排除

程序通过 `CreateWindowEx` 创建覆盖虚拟桌面的置顶窗口，并调用：

```cpp
SetWindowDisplayAffinity(g_hwnd, WDA_EXCLUDEFROMCAPTURE);
```

本地物理显示器正常显示遮罩；在 Windows 支持的屏幕捕获机制中，遮罩窗口会被请求排除，因此兼容的远程控制端可以继续捕获底层桌面。

`WDA_EXCLUDEFROMCAPTURE` 需要 Windows 10 版本 2004 或更新版本。它不是 DRM，也不是对所有驱动级、硬件级或第三方自定义采集方式的绝对防护保证；不同远程桌面软件应分别测试。

### 2. UIAccess 与窗口层级

普通 `HWND_TOPMOST` 窗口无法可靠覆盖所有 Windows Shell 界面。PrivacyHelper 使用嵌入式 UAC Manifest 请求 `uiAccess="true"`，并通过安装脚本完成本机代码签名和受保护目录部署。

Manifest 必须在编译时通过链接器命令行参数嵌入（见[编译](#编译)）：

```powershell
cl /utf-8 /EHsc /O2 /std:c++17 /DUNICODE /D_UNICODE PrivacyHelper_en.cpp /Fe:PrivacyHelper.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED "/MANIFESTUAC:level='asInvoker' uiAccess='true'"
```

Windows 的 UIAccess 安全检查要求程序具有受信任的数字签名，并从安全位置运行，例如：

```text
C:\Program Files\PrivacyHelper\
```

程序启动后可通过日志中的 `HasUIAccess` 和 `GetWindowBand` 结果验证是否成功进入 UIAccess 层级。预期日志为：

```text
Started with manifest UIAccess=1
Overlay window band = 2 (1=DESKTOP, 2=UIACCESS)
```

如果显示 `UIAccess=0` 或 `band = 1`，说明 UIAccess 没有生效；应先检查签名状态、安装路径和系统策略，而不是单纯反复调整 `HWND_TOPMOST`。

### 3. Aero Peek 与任务栏缩略图

程序调用：

```cpp
DwmSetWindowAttribute(
    g_hwnd,
    DWMWA_EXCLUDED_FROM_PEEK,
    &excludeFromPeek,
    sizeof(excludeFromPeek));
```

该属性用于请求 DWM 在 Peek 预览过程中排除指定窗口。项目作者的实际测试中，启用 UIAccess 后，开始菜单、任务栏以及任务栏缩略图触发的桌面预览不再使物理屏幕上的遮罩消失。

### 4. 光标隐藏

鼠标指针绘制在普通窗口内容之上，提高窗口层级也遮不住。PrivacyHelper 提供两种方式：

- **`magnify`（默认）：** 调用放大镜接口的 `MagShowSystemCursor(FALSE)`，不修改光标图案。项目作者用 RustDesk 测试时，本地物理屏幕看不到光标，远程端可见，文本框内和断开重连后也正常。
- **`replace`：** 用 `SetSystemCursor` 替换为透明系统光标。同样的测试中，重连后远程端光标消失。

其他远程桌面软件的表现可能不同，请自行测试。

### 5. 本地与远程输入隔离

程序安装两个低级输入钩子：

- 鼠标：检查 `MSLLHOOKSTRUCT.flags` 中的 `LLMHF_INJECTED`。
- 键盘：检查 `KBDLLHOOKSTRUCT.flags` 中的 `LLKHF_INJECTED`。

默认情况下，不带对应 `INJECTED` 标志的输入会被拦截；带标志的输入会继续传递。`Ctrl`、`Alt`、`F8`、`F10`、`F11` 和 `F12` 属于豁免键，以保留退出和切换热键。这是有意设计：在本机键盘前的人同样可以使用这些热键，包括退出隐私屏。

不同远程桌面软件可能采用不同的输入注入方式，并不保证所有远控软件的事件都会带有 `INJECTED` 标志。若远程键鼠无法操作，请先运行 `-r mousetest` 或 `-r keyboardtest` 检查日志，再判断是否与输入注入方式有关。

### 6. 多显示器与高 DPI

程序启用 `DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2`，并使用以下系统指标获取虚拟桌面范围：

- `SM_XVIRTUALSCREEN`
- `SM_YVIRTUALSCREEN`
- `SM_CXVIRTUALSCREEN`
- `SM_CYVIRTUALSCREEN`

遮罩会响应 `WM_DISPLAYCHANGE`，并定期检查虚拟桌面尺寸，以适配显示器分辨率或连接状态变化。

## 系统要求

- Windows 10 版本 2004（Build 19041）或更新版本，或 Windows 11。
- MSVC C++ 编译工具和 Windows SDK（仅源码编译时需要）。
- UIAccess 模式需要有效的代码签名，并从受保护目录运行。
- 安装/签名脚本需要管理员权限，以便创建或安装本机证书并写入 `Program Files`。

## 编译

在已配置 x64 MSVC 环境的 **Developer Command Prompt** 或 **Developer PowerShell** 中，进入源码目录执行：

```powershell
cl /utf-8 /EHsc /O2 /std:c++17 /DUNICODE /D_UNICODE PrivacyHelper_en.cpp /Fe:PrivacyHelper.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED "/MANIFESTUAC:level='asInvoker' uiAccess='true'"
```

源码通过 `#pragma comment(lib, ...)` 链接所需的 Windows 库。`uiAccess="true"` Manifest 由上面的 `/MANIFESTUAC` 参数嵌入，请勿省略。

编译完成后，不要直接从 `Downloads`、桌面等普通用户可写目录运行 UIAccess 程序；请先执行安装和签名步骤。

## 安装与签名

将以下文件放在同一个目录：

```text
PrivacyHelper.exe
install_privacyhelper.ps1
PrivacyHelper.cfg    （可选）
```

如果 PrivacyHelper 正在运行，请先按 `Ctrl + Alt + F12` 退出。安装脚本不会覆盖已安装的 `PrivacyHelper.cfg`。

在该目录打开 PowerShell，执行：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File ".\install_privacyhelper.ps1"
```

安装脚本会请求管理员权限，并按脚本实现完成本机证书创建/复用、证书信任、程序部署、EXE 签名和桌面快捷方式创建。默认安装位置为：

```text
C:\Program Files\PrivacyHelper\
```

安装后建议先检查签名：

```powershell
Get-AuthenticodeSignature "C:\Program Files\PrivacyHelper\PrivacyHelper.exe" |
    Format-List Status, StatusMessage, SignerCertificate
```

再启动程序并检查 `%TEMP%\PrivacyHelper.log`，确认 `HasUIAccess=1` 和 `Overlay window band = 2`。

**证书安全说明：** 安装脚本创建的自签名证书只用于在当前电脑建立本机信任，不是公开受信任的商业代码签名证书。不要从不可信来源导入根证书，也不要分享或上传证书私钥/PFX。公开分发时，建议使用适当的组织或商业代码签名证书，并让用户在充分了解信任范围后安装。

## 配置

配置文件名为 `PrivacyHelper.cfg`，放在 `PrivacyHelper.exe` 同一目录。文件使用 UTF-8 编码。支持以下配置项：

```ini
image=D:\Wallpapers\privacy.png
hidecursor=1
cursormode=magnify
```

以 `#` 或 `;` 开头的行是注释。程序运行时修改即可生效。

| 配置项 | 默认值 | 说明 |
| --- | --- | --- |
| `image` | 不设置 | 背景图片路径；不设置时使用纯黑背景。图片等比例缩放、居中显示，不裁切。 |
| `hidecursor` | `1` | `1` / `true` 隐藏本地光标；`0` / `false` 显示。 |
| `cursormode` | `magnify` | `magnify`：通过放大镜接口隐藏。`replace`：替换为透明系统光标。 |

为兼容旧配置，若文件第一条有效内容不是 `key=value` 格式，程序会将该行作为图片路径处理。

## 热键与命令行参数

| 热键 / 参数 | 功能 |
| --- | --- |
| `Ctrl + Alt + F12` | 退出隐私屏，并执行正常清理与光标恢复。 |
| `Ctrl + Alt + F11` | 开启/关闭本地鼠标输入阻断。 |
| `Ctrl + Alt + F10` | 开启/关闭本地键盘输入阻断。 |
| `Ctrl + Alt + F8` | 切换本地光标隐藏。 |
| `-r test` | 显示遮罩 10 秒后自动退出，用于首次安全测试。 |
| `-r mousetest` | 运行 20 秒鼠标输入诊断，记录 `INJECTED` 标志。 |
| `-r keyboardtest` | 运行 20 秒键盘输入诊断，记录 `INJECTED` 标志。 |
| `-r restorecursor` | 不创建遮罩，直接恢复系统默认光标。 |

示例：

```powershell
# 安全测试：10 秒后自动退出
& "C:\Program Files\PrivacyHelper\PrivacyHelper.exe" -r test

# 紧急恢复系统光标
& "C:\Program Files\PrivacyHelper\PrivacyHelper.exe" -r restorecursor
```

## 日志与故障排查

日志写入：

```text
%TEMP%\PrivacyHelper.log
```

常见检查项：

- **`HasUIAccess=0` 或 `band = 1`：** 检查 EXE 是否签名有效、是否位于 `Program Files` 等受保护目录，以及系统策略是否允许 UIAccess。
- **远程键盘或鼠标无法操作：** 分别运行 `-r keyboardtest` / `-r mousetest`，检查远控软件输入事件的 `injected` 值。不要假定所有远控软件都采用相同的输入注入机制。
- **本地光标没有恢复（`replace` 模式）：** 运行 `-r restorecursor`。若仍未恢复，可在 Windows 鼠标指针设置中重新应用当前指针方案。
- **重连后远程端看不到光标：** 确认 `cursormode` 没有设置为 `replace`。
- **启动时提示“从服务器返回了一个参照”：** 程序没有受信任的签名。请运行安装脚本，并从桌面快捷方式启动。
- **任务栏预览时遮罩仍有泄露：** 检查 UIAccess Band 是否为 2，并查看日志中 `DwmSetWindowAttribute(DWMWA_EXCLUDED_FROM_PEEK)` 是否失败。

程序包含 UI 线程心跳看门狗：若主窗口消息循环超过设定时间未更新心跳，看门狗会尝试恢复系统光标并强制结束进程，以降低遮罩卡死后无法退出的风险。强制结束属于最后一道保护，不等同于完整的正常清理流程。

## 已知限制与安全提示

- `WDA_EXCLUDEFROMCAPTURE` 依赖 Windows 的受支持捕获机制，不能保证对所有第三方驱动、硬件采集或自定义捕获路径都有效。请在实际使用的远程桌面软件中验证。
- UIAccess 不能覆盖安全桌面上的 `Ctrl + Alt + Delete`（SAS）、Windows 登录/锁屏界面等受保护界面。
- 不保证支持独占全屏 DirectX 游戏。
- 本地输入阻断依赖 `INJECTED` 标志判断；不带该标志的远程输入可能被误判为本地输入并拦截。
- `cursormode=replace` 会修改整个 Windows 会话的光标，可能导致某些远控软件的远程光标不可见。
- 本程序主要用于提升本地物理屏幕隐私，不是防止恶意软件、具备管理员权限的攻击者或所有形式屏幕采集的安全边界。
- 启用后本地物理键鼠默认受到阻断。请先使用 `-r test` 测试退出热键，并确保自己知道如何使用 `-r restorecursor` 恢复光标，再用于无人值守场景。

## 项目文件

```text
PrivacyHelper/
├── docs/release-notes/        # 发行说明（中英文）
├── PrivacyHelper_en.cpp       # C++ 主程序源码
├── PrivacyHelper.cfg          # 示例配置
├── install_privacyhelper.ps1  # 本机证书、签名与安装脚本
├── LICENSE
├── README.md                  # English documentation
└── README-ZH.md               # 中文说明
```

## 反馈与贡献

欢迎提交 Issue，反馈 Windows 版本、显示器布局、远程桌面软件、复现步骤和相关日志。提交日志前请先检查并删除用户名、目录、设备信息等个人数据。

请优先提供可复现的测试结果，尤其是 UIAccess Band、Peek 行为和远程输入 `INJECTED` 标志；这有助于区分 Windows Shell、DWM、窗口层级和远控输入实现方面的问题。


## 许可证

版权所有 (C) 2026 Kollata

本项目采用 GNU 通用公共许可证第 3 版或更高版本（GNU General Public License v3.0 or later）授权。

有关详细信息，请参阅 [LICENSE](LICENSE) 文件。