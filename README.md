# PrivacyHelper

English | [简体中文](README-ZH.md)

**A lightweight Windows privacy screen that keeps your PC running while protecting the privacy of its physical displays.**

PrivacyHelper is a Win32 C++ privacy screen utility for Windows. It is designed for remote desktop sessions, unattended operation, and situations where you step away from your computer but want Windows and its running tasks to remain active.

The program displays a full-screen overlay across all physical monitors (solid black by default, with optional custom background imagery), blocks local physical keyboard and mouse input, hides the local system cursor, and helps prevent the Start menu, taskbar, taskbar thumbnails, and Aero Peek previews from exposing the desktop. At the same time, the overlay requests exclusion from supported screen-capture paths so compatible remote desktop software can continue to view and control the underlying desktop.

> **Project scope:** PrivacyHelper is not tied to a specific remote desktop application. The project originated from a RustDesk use case, where its behavior was tested, but its goal is to provide a general-purpose Windows privacy screen. It can also be used without any remote connection, keeping the computer running while the physical displays remain in a privacy state.

## Features

- **Full-screen physical display overlay:** Covers the Windows virtual desktop across all connected monitors. The default background is solid black; a custom background image is also supported.
- **Screen-capture exclusion:** Uses `SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE)` to request that DWM exclude the overlay from supported capture paths, allowing compatible remote desktop software to capture the desktop underneath it.
- **Coverage of Windows Shell interfaces:** Uses a `uiAccess="true"` manifest, trusted code signing, and installation in a protected directory to allow the overlay to enter the `ZBID_UIACCESS` window band and cover certain Windows Shell interfaces that appear above ordinary desktop windows.
- **Aero Peek protection:** Uses `DwmSetWindowAttribute(DWMWA_EXCLUDED_FROM_PEEK)` to help prevent taskbar hover previews and Aero Peek from fading or hiding the overlay. This behavior has been tested in the project author's Windows environment.
- **Local input isolation:** Uses `WH_MOUSE_LL` and `WH_KEYBOARD_LL` low-level hooks to block input events without the corresponding `INJECTED` flag while allowing events that carry the injection flag. Whether remote input continues to work depends on how the remote desktop software injects input.
- **Local cursor hiding:** By default, uses the Windows Magnification API to hide the cursor on the physical displays without replacing cursor images. The older transparent-cursor method remains available (`cursormode=replace`).
- **Live configuration reload:** Changes to `PrivacyHelper.cfg` and the background image are applied within about a second, without restarting.
- **Multi-monitor and high-DPI support:** Uses `DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2` and `SM_*VIRTUALSCREEN` metrics to handle multi-monitor layouts and responds to display changes.
- **Custom background:** Reads an image path from `PrivacyHelper.cfg`, then scales the image proportionally and centers it without cropping.
- **Safe exit and diagnostics:** Provides hotkeys, a single-instance guard, a short test mode, input-injection diagnostic modes, an emergency cursor-recovery option, and a UI-thread heartbeat watchdog that tolerates sleep/resume.

## How It Works

### 1. Full-screen overlay and screen-capture exclusion

The program uses `CreateWindowEx` to create a topmost window covering the virtual desktop, then calls:

```cpp
SetWindowDisplayAffinity(g_hwnd, WDA_EXCLUDEFROMCAPTURE);
```

The physical displays show the overlay normally. On supported Windows screen-capture paths, the overlay is requested to be excluded, allowing compatible remote-control software to capture the desktop underneath it.

`WDA_EXCLUDEFROMCAPTURE` requires Windows 10 version 2004 or later. It is not DRM and does not provide an absolute guarantee against every driver-level, hardware-level, or third-party custom capture method. Test it with the remote desktop software you actually use.

### 2. UIAccess and window bands

An ordinary `HWND_TOPMOST` window cannot reliably cover every Windows Shell interface. PrivacyHelper uses an embedded UAC manifest requesting `uiAccess="true"`, together with local code signing and installation in a protected directory.

The manifest must be embedded at build time with linker command-line options (see [Build](#build)):

```powershell
cl /utf-8 /EHsc /O2 /std:c++17 /DUNICODE /D_UNICODE PrivacyHelper_en.cpp /Fe:PrivacyHelper.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED "/MANIFESTUAC:level='asInvoker' uiAccess='true'"
```

Windows UIAccess security checks require a trusted digital signature and that the application run from a secure location, such as:

```text
C:\Program Files\PrivacyHelper\
```

After startup, check the `HasUIAccess` and `GetWindowBand` results in the log to verify whether UIAccess is active. The expected log entries are:

```text
Started with manifest UIAccess=1
Overlay window band = 2 (1=DESKTOP, 2=UIACCESS)
```

If the log shows `UIAccess=0` or `band = 1`, UIAccess has not taken effect. Check the signature status, installation path, and system policy rather than repeatedly adjusting `HWND_TOPMOST`.

### 3. Aero Peek and taskbar thumbnails

The program calls:

```cpp
DwmSetWindowAttribute(
    g_hwnd,
    DWMWA_EXCLUDED_FROM_PEEK,
    &excludeFromPeek,
    sizeof(excludeFromPeek));
```

This attribute asks DWM to exclude the specified window during Peek previews. In the project author's tests, after UIAccess was enabled, opening the Start menu, interacting with the taskbar, and triggering desktop previews through taskbar thumbnails no longer caused the privacy overlay to disappear from the physical displays.

### 4. Cursor hiding

The mouse pointer is drawn above ordinary window content, so a higher window band does not hide it. PrivacyHelper offers two methods:

- **`magnify` (default):** Calls `MagShowSystemCursor(FALSE)` from the Magnification API. Cursor images are not modified. In the project author's RustDesk tests, the cursor stayed hidden on the physical displays and visible remotely, including in text fields and after reconnecting.
- **`replace`:** Uses `SetSystemCursor` to swap in transparent system cursors. In the same tests the remote cursor disappeared after reconnecting.

Other remote desktop applications may behave differently and should be tested.

### 5. Local and remote input isolation

The program installs two low-level input hooks:

- **Mouse:** Checks `LLMHF_INJECTED` in `MSLLHOOKSTRUCT.flags`.
- **Keyboard:** Checks `LLKHF_INJECTED` in `KBDLLHOOKSTRUCT.flags`.

By default, input events without the corresponding `INJECTED` flag are blocked, while events carrying the flag are passed through. `Ctrl`, `Alt`, `F8`, `F10`, `F11`, and `F12` are exempt keys so the exit and toggle hotkeys remain available. This is intentional: someone at the physical keyboard can also use these hotkeys, including exiting the privacy screen.

Different remote desktop applications may inject input in different ways. There is no guarantee that every remote application's events will carry the `INJECTED` flag. If remote keyboard or mouse input does not work, run `-r mousetest` or `-r keyboardtest` and inspect the log before concluding that the issue is caused by the application's input-injection method.

### 6. Multi-monitor and high-DPI support

The program enables `DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2` and uses the following system metrics to obtain the virtual desktop bounds:

- `SM_XVIRTUALSCREEN`
- `SM_YVIRTUALSCREEN`
- `SM_CXVIRTUALSCREEN`
- `SM_CYVIRTUALSCREEN`

The overlay responds to `WM_DISPLAYCHANGE` and periodically checks the virtual desktop dimensions to adapt to monitor resolution changes and display connection changes.

## System Requirements

- Windows 10 version 2004 (Build 19041) or later, or Windows 11.
- MSVC C++ build tools and the Windows SDK (required only when building from source).
- UIAccess mode requires a valid code signature and execution from a protected directory.
- The installation/signing script requires administrator privileges to create or install a local certificate and copy files into `Program Files`.

## Build

Open a **Developer Command Prompt** or **Developer PowerShell** with the x64 MSVC environment configured. Change to the source directory and run:

```powershell
cl /utf-8 /EHsc /O2 /std:c++17 /DUNICODE /D_UNICODE PrivacyHelper_en.cpp /Fe:PrivacyHelper.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED "/MANIFESTUAC:level='asInvoker' uiAccess='true'"
```

The source uses `#pragma comment(lib, ...)` to link the required libraries. The `uiAccess="true"` manifest comes from the `/MANIFESTUAC` option above, so do not omit it.

After building, do not run the UIAccess executable directly from an ordinary user-writable location such as `Downloads` or the Desktop. Complete the installation and signing steps first.

## Installation and Signing

Place the following files in the same directory:

```text
PrivacyHelper.exe
install_privacyhelper.ps1
PrivacyHelper.cfg    (optional)
```

If PrivacyHelper is running, exit it with `Ctrl + Alt + F12` first. The installer keeps an existing installed `PrivacyHelper.cfg`.

Open PowerShell in that directory and run:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File ".\install_privacyhelper.ps1"
```

The installation script requests administrator privileges and performs the certificate creation/reuse, certificate trust configuration, application deployment, executable signing, and Desktop shortcut creation implemented by the script. The default installation directory is:

```text
C:\Program Files\PrivacyHelper\
```

After installation, check the signature:

```powershell
Get-AuthenticodeSignature "C:\Program Files\PrivacyHelper\PrivacyHelper.exe" |
    Format-List Status, StatusMessage, SignerCertificate
```

Then start the program and inspect `%TEMP%\PrivacyHelper.log` to confirm `HasUIAccess=1` and `Overlay window band = 2`.

**Certificate security:** The self-signed certificate created by the installation script is intended to establish trust on the current computer. It is not a publicly trusted commercial code-signing certificate. Do not import root certificates from untrusted sources, and do not share or upload the certificate's private key or a PFX file. For public distribution, consider using an appropriate organizational or commercial code-signing certificate, and make sure users understand the scope of the trust they are granting before installing it.

## Configuration

The configuration file is named `PrivacyHelper.cfg` and must be placed in the same directory as `PrivacyHelper.exe`. The file should use UTF-8 encoding. Supported options:

```ini
image=D:\Wallpapers\privacy.png
hidecursor=1
cursormode=magnify
```

Lines starting with `#` or `;` are comments. Changes are applied while the program is running.

| Option | Default | Description |
| --- | --- | --- |
| `image` | Not set | Background image path. If omitted, the overlay uses a solid black background. The image is scaled proportionally and centered without cropping. |
| `hidecursor` | `1` | `1` / `true` hides the local cursor; `0` / `false` shows it. |
| `cursormode` | `magnify` | `magnify`: hide through the Magnification API. `replace`: swap in transparent system cursors. |

For backward compatibility, if the first non-empty line in the file is not in `key=value` format, the program treats that line as the image path.

## Hotkeys and Command-Line Options

| Hotkey / Option | Action |
| --- | --- |
| `Ctrl + Alt + F12` | Exit the privacy screen, perform normal cleanup, and restore the system cursors. |
| `Ctrl + Alt + F11` | Toggle local mouse input blocking. |
| `Ctrl + Alt + F10` | Toggle local keyboard input blocking. |
| `Ctrl + Alt + F8` | Toggle local cursor hiding. |
| `-r test` | Display the overlay for 10 seconds and then exit. Use this for an initial safety test. |
| `-r mousetest` | Run a 20-second mouse input diagnostic and log the `INJECTED` flag. |
| `-r keyboardtest` | Run a 20-second keyboard input diagnostic and log the `INJECTED` flag. |
| `-r restorecursor` | Do not create the overlay; restore the default system cursors directly. |

Examples:

```powershell
# Safety test: automatically exits after 10 seconds
& "C:\Program Files\PrivacyHelper\PrivacyHelper.exe" -r test

# Emergency system cursor recovery
& "C:\Program Files\PrivacyHelper\PrivacyHelper.exe" -r restorecursor
```

## Logging and Troubleshooting

The log file is written to:

```text
%TEMP%\PrivacyHelper.log
```

Common checks:

- **`HasUIAccess=0` or `band = 1`:** Check whether the executable has a valid signature, whether it is located in a protected directory such as `Program Files`, and whether system policy allows UIAccess.
- **Remote keyboard or mouse input does not work:** Run `-r keyboardtest` or `-r mousetest` and inspect the `injected` values for events from the remote desktop application. Do not assume all remote desktop applications use the same input-injection method.
- **The local cursor was not restored (`replace` mode):** Run `-r restorecursor`. If it is still not restored, reapply the current pointer scheme in Windows mouse pointer settings.
- **The remote cursor disappears after reconnecting:** Make sure `cursormode` is not set to `replace`.
- **"A referral was returned from the server" on launch:** The executable is not signed by a trusted certificate. Run the installer and start it from the Desktop shortcut.
- **The overlay leaks during taskbar previews:** Check whether the UIAccess band is 2 and whether the log reports a failure from `DwmSetWindowAttribute(DWMWA_EXCLUDED_FROM_PEEK)`.

The program includes a UI-thread heartbeat watchdog. If the main window message loop stops updating its heartbeat for longer than the configured interval, the watchdog attempts to restore the system cursors and forcibly terminates the process to reduce the risk of the overlay remaining stuck. This forced termination is a last-resort safeguard; it is not a substitute for normal cleanup.

## Known Limitations and Security Notes

- `WDA_EXCLUDEFROMCAPTURE` depends on supported Windows capture mechanisms. It cannot guarantee exclusion from every third-party driver, hardware capture device, or custom capture path. Test it with the software and hardware used in your environment.
- UIAccess cannot cover protected security-desktop interfaces such as the `Ctrl + Alt + Delete` Secure Attention Sequence (SAS), the Windows sign-in screen, or the lock screen.
- Exclusive full-screen DirectX games are not guaranteed to be supported.
- Local input blocking relies on the `INJECTED` flags. Remote input that does not carry the expected flag may be misidentified as local input and blocked.
- `cursormode=replace` changes the cursors of the whole Windows session and can hide the remote cursor in some remote desktop applications.
- This program is intended to improve privacy on local physical displays. It is not a security boundary against malware, attackers with administrator privileges, or every form of screen capture.
- Local physical keyboard and mouse input are blocked by default. Before using the program unattended, test the exit hotkey with `-r test` and make sure you know how to restore the cursor with `-r restorecursor`.

## Project Files

```text
PrivacyHelper/
├── docs/release-notes/        # Release notes (English and Chinese)
├── PrivacyHelper_en.cpp       # Main C++ source
├── PrivacyHelper.cfg          # Sample configuration
├── install_privacyhelper.ps1  # Local certificate, signing, and installation script
├── LICENSE
├── README.md                  # English documentation
└── README-ZH.md               # Chinese documentation
```

## Feedback and Contributions

Issues and reports are welcome. When reporting a problem, include the Windows version, monitor layout, remote desktop application, reproduction steps, and relevant log entries. Before sharing logs, remove personal information such as usernames, directory paths, and device details.

Please prioritize reproducible test results, especially the UIAccess band, Aero Peek behavior, and the `INJECTED` flags for remote input. These details help distinguish issues involving Windows Shell, DWM, window bands, and remote input implementation.

## License

Copyright (C) 2026 Kollata

This project is licensed under the GNU General Public License v3.0 or later.

See the [LICENSE](LICENSE) file for details.