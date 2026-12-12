// PrivacyHelper.cpp
// Version: v0.3.0 (cursormode=magnify is the default)
//   - Watchdog survives sleep/resume; single instance; safe log truncation.
//   - Re-hides the cursor after theme / pointer scheme changes and resume.
//   - Background image is copied to memory, so the file is not locked.
//   - cursormode=replace|magnify ; Ctrl+Alt+F8 toggles cursor hiding.
//
// Build (the uiAccess manifest MUST be given on the linker command line):
//   cl /utf-8 /EHsc /O2 /std:c++17 /DUNICODE /D_UNICODE PrivacyHelper_en.cpp /Fe:PrivacyHelper.exe
//      /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED "/MANIFESTUAC:level='asInvoker' uiAccess='true'"
//
// Remote desktop privacy screen:
//   - Creates a black, always-on-top window covering all physical monitors.
//   - Uses SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE) to prevent
//     remote screen capture from capturing this window.
//   - Uses DwmSetWindowAttribute(DWMWA_EXCLUDED_FROM_PEEK) to prevent
//     Aero Peek / taskbar thumbnail preview from hiding the overlay.
//   - Relies on an embedded manifest with uiAccess="true" (signed binary
//     installed under a trusted directory such as C:\Program Files\)
//     so the window enters ZBID_UIACCESS and covers the Start menu,
//     taskbar, and taskbar thumbnails.
//
// Command-line arguments:
//   (no arguments)   Normal startup: displays the overlay indefinitely.
//                    Press Ctrl+Alt+F12 to exit.
//   -r run           Optional explicit run flag (same behavior as no args).
//   -r test          Displays the overlay for 10 seconds, then closes.
//   -r mousetest     20s diagnostic log for mouse INJECTED flags.
//   -r keyboardtest  20s diagnostic log for keyboard INJECTED flags.
//   -r restorecursor Restores default system cursors.
//
// Requirements for uiAccess="true" to take effect:
//   1. Binary must be digitally signed by a certificate trusted in
//      LocalMachine\Root (Trusted Root Certification Authorities).
//   2. Binary must be launched from a secure path (e.g., C:\Program Files\PrivacyHelper\).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX // Prevent min/max macros from windows.h from conflicting with GDI+ and std.
#define OEMRESOURCE // Required for system cursor constants such as OCR_NORMAL.
#include <windows.h>
#include <objidl.h> // GDI+ requires IStream and related types, which WIN32_LEAN_AND_MEAN excludes.
#include <gdiplus.h>
#include <dwmapi.h>
#include <magnification.h>
#include <string>
#include <vector>
#include <fstream>
#include <cstdio>
#include <atomic>
#include <mutex>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "magnification.lib")

// ---------------------------------------------------------------------
// Logging: Writes to %TEMP%\PrivacyHelper.log.
// ---------------------------------------------------------------------
static std::mutex g_logMutex;

static void Log(const wchar_t* fmt, ...)
{
    wchar_t buf[1024];
    va_list args;
    va_start(args, fmt);
    _vsnwprintf_s(buf, _countof(buf), _TRUNCATE, fmt, args);
    va_end(args);

    wchar_t path[MAX_PATH];
    GetTempPathW(MAX_PATH, path);
    wcscat_s(path, L"PrivacyHelper.log");

    std::lock_guard<std::mutex> lock(g_logMutex);
    FILE* f = nullptr;
    if (_wfopen_s(&f, path, L"a, ccs=UTF-8") == 0 && f)
    {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fwprintf(f, L"[%02d:%02d:%02d] %s\n", st.wHour, st.wMinute, st.wSecond, buf);
        fclose(f);
    }
}

static bool HasUIAccess()
{
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken))
        return false;

    DWORD uiAccess = 0, len = 0;
    bool ok = GetTokenInformation(hToken, TokenUIAccess, &uiAccess, sizeof(uiAccess), &len)
        && uiAccess != 0;

    CloseHandle(hToken);
    return ok;
}

// ---------------------------------------------------------------------
// Overlay window
// ---------------------------------------------------------------------

static HWND g_hwnd = nullptr;
static HWINEVENTHOOK g_hookForeground = nullptr;
static std::atomic<ULONGLONG> g_lastHeartbeat{ 0 };
static bool g_testMode = false;

// ---- Mouse & keyboard input blocking ----
static HHOOK g_mouseHook = nullptr;
static std::atomic<bool> g_blockLocalMouse{ true };
static std::atomic<bool> g_mouseTestLogging{ false };

static HHOOK g_keyboardHook = nullptr;
static std::atomic<bool> g_blockLocalKeyboard{ true };
static std::atomic<bool> g_keyboardTestLogging{ false };

// ---- Background image ----
static std::wstring g_configImagePath;
static Gdiplus::Bitmap* g_bgImage = nullptr;
static ULONG_PTR g_gdiplusToken = 0;

// ---- Cursor hiding (enabled by default; set hidecursor=0 in .cfg to disable) ----
static bool g_hideCursorEnabled = true;
static bool g_useMagnifier = true;           // Default; cursormode=replace for the old method.
static std::atomic<int> g_cursorApplied{ 0 }; // 0=none, 1=replaced, 2=magnifier

constexpr UINT HOTKEY_ID = 1;
constexpr UINT HOTKEY_ID_TOGGLE_MOUSE = 2;    // Ctrl+Alt+F11: Toggle mouse blocking without exiting.
constexpr UINT HOTKEY_ID_TOGGLE_KEYBOARD = 3; // Ctrl+Alt+F10: Toggle keyboard blocking without exiting.
constexpr UINT HOTKEY_ID_TOGGLE_CURSOR = 4;   // Ctrl+Alt+F8: Toggle cursor hiding.
constexpr UINT TIMER_TOPMOST = 1001;
constexpr UINT TIMER_MONITOR = 1002;
constexpr UINT TIMER_AUTOCLOSE = 1003;
constexpr UINT WM_RESTORE_TOPMOST = WM_APP + 1;

const wchar_t CLASS_NAME[] = L"PrivacyHelperOverlayWnd";

typedef BOOL(WINAPI* PFN_GetWindowBand)(HWND, PDWORD);

static void LogWindowBand()
{
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;

    auto pGetWindowBand = (PFN_GetWindowBand)GetProcAddress(user32, "GetWindowBand");
    if (!pGetWindowBand)
    {
        Log(L"GetWindowBand not found in user32.dll");
        return;
    }

    DWORD band = 0;
    if (pGetWindowBand(g_hwnd, &band))
        Log(L"Overlay window band = %lu (1=DESKTOP, 2=UIACCESS)", band);
    else
        Log(L"GetWindowBand failed, err=%lu", GetLastError());
}

// ---------------------------------------------------------------------
// Config loading: PrivacyHelper.cfg in the same directory as the exe.
// ---------------------------------------------------------------------

static std::wstring Utf8ToWide(const std::string& s)
{
    if (s.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (len <= 0) return L"";
    std::wstring w(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], len);
    return w;
}

static std::wstring TrimWide(std::wstring s)
{
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}

static bool g_cfgTracked = false;
static bool g_cfgExisted = false;
static FILETIME g_cfgLastWrite{};
static bool g_imgExisted = false;
static FILETIME g_imgLastWrite{};

static std::wstring GetConfigPath()
{
    wchar_t exePath[MAX_PATH];
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring dir = exePath;
    size_t pos = dir.find_last_of(L"\\/");
    if (pos != std::wstring::npos)
        dir = dir.substr(0, pos + 1);
    return dir + L"PrivacyHelper.cfg";
}

static void LoadConfig(bool isReload = false)
{
    g_configImagePath.clear();
    g_hideCursorEnabled = true;
    g_useMagnifier = true;

    std::wstring cfgPath = GetConfigPath();

    std::ifstream f(cfgPath, std::ios::binary);
    if (!f)
    {
        if (!isReload)
        {
            Log(L"No config file at %s, using defaults (black background, cursor hide on).",
                cfgPath.c_str());
        }
        return;
    }

    std::string line;
    bool firstContentLine = true;

    while (std::getline(f, line))
    {
        if (firstContentLine && line.size() >= 3 &&
            (unsigned char)line[0] == 0xEF &&
            (unsigned char)line[1] == 0xBB &&
            (unsigned char)line[2] == 0xBF)
        {
            line = line.substr(3); // Remove a possible UTF-8 BOM.
        }

        std::wstring wline = TrimWide(Utf8ToWide(line));
        if (wline.empty() || wline[0] == L'#' || wline[0] == L';')
            continue;

        size_t eq = wline.find(L'=');
        if (eq != std::wstring::npos)
        {
            std::wstring key = TrimWide(wline.substr(0, eq));
            std::wstring val = TrimWide(wline.substr(eq + 1));

            // Allow trailing comments on non-path values, and quoted paths.
            if (_wcsicmp(key.c_str(), L"image") != 0)
                val = TrimWide(val.substr(0, val.find_first_of(L"#;")));
            else if (val.size() >= 2 && val.front() == L'"' && val.back() == L'"')
                val = val.substr(1, val.size() - 2);

            if (_wcsicmp(key.c_str(), L"image") == 0)
            {
                g_configImagePath = val;
                Log(L"Config: image = %s", val.c_str());
            }
            else if (_wcsicmp(key.c_str(), L"hidecursor") == 0)
            {
                g_hideCursorEnabled = (val == L"1" || _wcsicmp(val.c_str(), L"true") == 0);
                Log(L"Config: hidecursor = %d", g_hideCursorEnabled ? 1 : 0);
            }
            else if (_wcsicmp(key.c_str(), L"cursormode") == 0)
            {
                g_useMagnifier = (_wcsicmp(val.c_str(), L"replace") != 0);
                Log(L"Config: cursormode = %s", g_useMagnifier ? L"magnify" : L"replace");
            }
            else
            {
                Log(L"Config: unknown key '%s', ignored", key.c_str());
            }
        }
        else if (firstContentLine)
        {
            g_configImagePath = wline;
            Log(L"Config (legacy format, direct path): image = %s", g_configImagePath.c_str());
        }

        firstContentLine = false;
    }
}

static void LoadBackgroundImage()
{
    if (g_bgImage)
    {
        delete g_bgImage;
        g_bgImage = nullptr;
    }

    if (g_configImagePath.empty())
        return;

    DWORD attrs = GetFileAttributesW(g_configImagePath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES)
    {
        Log(L"Background image path does not exist: %s, falling back to black.",
            g_configImagePath.c_str());
        return;
    }

    // Decode, copy into a memory bitmap, then release the source so the file is not locked.
    Gdiplus::Bitmap source(g_configImagePath.c_str());
    if (source.GetLastStatus() != Gdiplus::Ok)
    {
        Log(L"Failed to load image, GDI+ status=%d, falling back to black.",
            (int)source.GetLastStatus());
        return;
    }

    UINT w = source.GetWidth(), h = source.GetHeight();
    g_bgImage = new Gdiplus::Bitmap(w, h, PixelFormat32bppPARGB);
    Gdiplus::Status status = g_bgImage->GetLastStatus();
    if (status == Gdiplus::Ok)
    {
        Gdiplus::Graphics g(g_bgImage);
        status = g.DrawImage(&source, 0, 0, w, h);
    }
    if (status != Gdiplus::Ok)
    {
        Log(L"Failed to copy image, GDI+ status=%d, falling back to black.", (int)status);
        delete g_bgImage;
        g_bgImage = nullptr;
        return;
    }

    Log(L"Background image loaded: %u x %u", w, h);
}

// ---------------------------------------------------------------------
// System cursor hiding
// ---------------------------------------------------------------------

static const UINT kSystemCursorIds[] = {
    OCR_NORMAL, OCR_IBEAM, OCR_WAIT, OCR_CROSS, OCR_UP,
    OCR_SIZENWSE, OCR_SIZENESW, OCR_SIZEWE, OCR_SIZENS, OCR_SIZEALL,
    OCR_NO, OCR_HAND, OCR_APPSTARTING
};

static HCURSOR CreateBlankCursor()
{
    const int w = 32, h = 32;
    const int maskBytes = (w / 8) * h;
    std::vector<BYTE> andMask(maskBytes, 0xFF);
    std::vector<BYTE> xorMask(maskBytes, 0x00);
    return CreateCursor(GetModuleHandle(nullptr), 0, 0, w, h, andMask.data(), xorMask.data());
}

static void HideSystemCursor()
{
    for (UINT id : kSystemCursorIds)
    {
        HCURSOR h = CreateBlankCursor();
        if (!h)
        {
            Log(L"CreateBlankCursor failed for id=%u, err=%lu", id, GetLastError());
            continue;
        }
        if (!SetSystemCursor(h, id))
        {
            Log(L"SetSystemCursor failed for id=%u, err=%lu", id, GetLastError());
            DestroyCursor(h);
        }
    }
    Log(L"System cursor hidden.");
}

static void RestoreSystemCursor()
{
    SystemParametersInfoW(SPI_SETCURSORS, 0, nullptr, 0);
    Log(L"System cursor restored to default.");
}

// Brings the cursor state in line with the current settings. UI thread only.
static void ApplyCursorState()
{
    int want = !g_hideCursorEnabled ? 0 : (g_useMagnifier ? 2 : 1);
    int have = g_cursorApplied.load();

    if (have == 1 && want != 1)
        RestoreSystemCursor();
    if (have == 2 && want != 2)
    {
        MagShowSystemCursor(TRUE);
        MagUninitialize();
    }

    if (want == 1)
    {
        HideSystemCursor(); // Re-applied even if already active (theme change, resume).
    }
    else if (want == 2)
    {
        if (have != 2 && !MagInitialize())
        {
            Log(L"MagInitialize failed, err=%lu", GetLastError());
            want = 0;
        }
        else if (!MagShowSystemCursor(FALSE))
        {
            Log(L"MagShowSystemCursor failed, err=%lu", GetLastError());
            MagUninitialize();
            want = 0;
        }
    }
    g_cursorApplied.store(want);
}

static bool FileTimeEquals(const FILETIME& a, const FILETIME& b)
{
    return a.dwLowDateTime == b.dwLowDateTime && a.dwHighDateTime == b.dwHighDateTime;
}

static void SnapshotConfigAndImageTimes()
{
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    std::wstring cfgPath = GetConfigPath();
    if (GetFileAttributesExW(cfgPath.c_str(), GetFileExInfoStandard, &fad))
    {
        g_cfgExisted = true;
        g_cfgLastWrite = fad.ftLastWriteTime;
    }
    else
    {
        g_cfgExisted = false;
        g_cfgLastWrite = {};
    }

    if (!g_configImagePath.empty() &&
        GetFileAttributesExW(g_configImagePath.c_str(), GetFileExInfoStandard, &fad))
    {
        g_imgExisted = true;
        g_imgLastWrite = fad.ftLastWriteTime;
    }
    else
    {
        g_imgExisted = false;
        g_imgLastWrite = {};
    }
    g_cfgTracked = true;
}

static void CheckConfigHotReload()
{
    if (!g_cfgTracked)
    {
        SnapshotConfigAndImageTimes();
        return;
    }

    WIN32_FILE_ATTRIBUTE_DATA fad{};
    std::wstring cfgPath = GetConfigPath();
    bool cfgNowExists = GetFileAttributesExW(cfgPath.c_str(), GetFileExInfoStandard, &fad) != FALSE;
    bool cfgChanged = (cfgNowExists != g_cfgExisted) ||
        (cfgNowExists && !FileTimeEquals(fad.ftLastWriteTime, g_cfgLastWrite));

    bool imgChanged = false;
    if (!cfgChanged && !g_configImagePath.empty())
    {
        bool imgNowExists = GetFileAttributesExW(g_configImagePath.c_str(), GetFileExInfoStandard, &fad) != FALSE;
        imgChanged = (imgNowExists != g_imgExisted) ||
            (imgNowExists && !FileTimeEquals(fad.ftLastWriteTime, g_imgLastWrite));
    }

    if (!cfgChanged && !imgChanged)
        return;

    std::wstring prevImg = g_configImagePath;
    bool prevHideCursor = g_hideCursorEnabled;
    bool prevMagnifier = g_useMagnifier;

    if (cfgChanged)
    {
        Log(L"Config file change detected, hot-reloading PrivacyHelper.cfg...");
        LoadConfig(true);
    }

    if (cfgChanged || imgChanged || prevImg != g_configImagePath)
    {
        LoadBackgroundImage();
        if (g_hwnd && IsWindow(g_hwnd))
            InvalidateRect(g_hwnd, nullptr, TRUE);
    }

    if (prevHideCursor != g_hideCursorEnabled || prevMagnifier != g_useMagnifier)
        ApplyCursorState();

    SnapshotConfigAndImageTimes();
}

static void KeepTopmost()
{
    if (!g_hwnd || !IsWindow(g_hwnd))
        return;

    SetWindowPos(g_hwnd, HWND_TOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

static void ResizeOverlayToVirtualScreen()
{
    if (!g_hwnd || !IsWindow(g_hwnd))
        return;

    int x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int h = GetSystemMetrics(SM_CYVIRTUALSCREEN);

    SetWindowPos(g_hwnd, HWND_TOPMOST, x, y, w, h,
        SWP_NOACTIVATE | SWP_SHOWWINDOW);

    InvalidateRect(g_hwnd, nullptr, TRUE);
}

static void CALLBACK WinEventProc(HWINEVENTHOOK, DWORD, HWND hwnd, LONG, LONG, DWORD, DWORD)
{
    if (!g_hwnd || !IsWindow(g_hwnd) || hwnd == g_hwnd)
        return;
    PostMessage(g_hwnd, WM_RESTORE_TOPMOST, 0, 0);
}

static void InstallHooks()
{
    g_hookForeground = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
        nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT);
}

static void RemoveHooks()
{
    if (g_hookForeground) UnhookWinEvent(g_hookForeground);
    g_hookForeground = nullptr;
}

// ---------------------------------------------------------------------
// Low-level mouse hook
// ---------------------------------------------------------------------

static LRESULT CALLBACK LowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode == HC_ACTION)
    {
        MSLLHOOKSTRUCT* info = (MSLLHOOKSTRUCT*)lParam;
        bool injected = (info->flags & LLMHF_INJECTED) != 0;

        if (g_mouseTestLogging.load())
        {
            Log(L"mouse evt=%zu x=%ld y=%ld injected=%d",
                (size_t)wParam, (long)info->pt.x, (long)info->pt.y, injected ? 1 : 0);
        }
        else if (g_blockLocalMouse.load() && !injected)
        {
            return 1;
        }
    }
    return CallNextHookEx(g_mouseHook, nCode, wParam, lParam);
}

static void InstallMouseHook()
{
    g_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, LowLevelMouseProc, nullptr, 0);
    if (!g_mouseHook)
        Log(L"SetWindowsHookExW(WH_MOUSE_LL) failed, err=%lu", GetLastError());
}

static void RemoveMouseHook()
{
    if (g_mouseHook)
    {
        UnhookWindowsHookEx(g_mouseHook);
        g_mouseHook = nullptr;
    }
}

static int RunMouseTestMode()
{
    g_mouseTestLogging.store(true);
    InstallMouseHook();
    Log(L"=== Mouse diagnostic mode started (20s) ===");
    Log(L"Move the local physical mouse first, then move/click via the remote client to compare injected flags.");

    UINT_PTR timerId = SetTimer(nullptr, 0, 20000, nullptr);

    MSG msg{};
    while (GetMessage(&msg, nullptr, 0, 0) > 0)
    {
        if (msg.hwnd == nullptr && msg.message == WM_TIMER && msg.wParam == timerId)
            break;
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    KillTimer(nullptr, timerId);
    RemoveMouseHook();
    Log(L"=== Mouse diagnostic mode ended ===");
    return 0;
}

// ---------------------------------------------------------------------
// Low-level keyboard hook
// ---------------------------------------------------------------------

static bool IsExemptKey(DWORD vkCode)
{
    switch (vkCode)
    {
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
    case VK_MENU:    case VK_LMENU:    case VK_RMENU:
    case VK_F8:
    case VK_F10:
    case VK_F11:
    case VK_F12:
        return true;
    default:
        return false;
    }
}

static LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode == HC_ACTION)
    {
        KBDLLHOOKSTRUCT* info = (KBDLLHOOKSTRUCT*)lParam;
        bool injected = (info->flags & LLKHF_INJECTED) != 0;

        if (g_keyboardTestLogging.load())
        {
            Log(L"key evt=%zu vk=%lu scan=%lu injected=%d",
                (size_t)wParam, info->vkCode, info->scanCode, injected ? 1 : 0);
        }
        else if (g_blockLocalKeyboard.load() && !injected && !IsExemptKey(info->vkCode))
        {
            return 1;
        }
    }
    return CallNextHookEx(g_keyboardHook, nCode, wParam, lParam);
}

static void InstallKeyboardHook()
{
    g_keyboardHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, nullptr, 0);
    if (!g_keyboardHook)
        Log(L"SetWindowsHookExW(WH_KEYBOARD_LL) failed, err=%lu", GetLastError());
}

static void RemoveKeyboardHook()
{
    if (g_keyboardHook)
    {
        UnhookWindowsHookEx(g_keyboardHook);
        g_keyboardHook = nullptr;
    }
}

static int RunKeyboardTestMode()
{
    g_keyboardTestLogging.store(true);
    InstallKeyboardHook();
    Log(L"=== Keyboard diagnostic mode started (20s) ===");
    Log(L"Press a few local physical keys first, then press keys via the remote client to compare injected flags.");

    UINT_PTR timerId = SetTimer(nullptr, 0, 20000, nullptr);

    MSG msg{};
    while (GetMessage(&msg, nullptr, 0, 0) > 0)
    {
        if (msg.hwnd == nullptr && msg.message == WM_TIMER && msg.wParam == timerId)
            break;
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    KillTimer(nullptr, timerId);
    RemoveKeyboardHook();
    Log(L"=== Keyboard diagnostic mode ended ===");
    return 0;
}

static DWORD WINAPI WatchdogThread(LPVOID)
{
    ULONGLONG prevTick = GetTickCount64();
    for (;;)
    {
        Sleep(1000);
        ULONGLONG now = GetTickCount64();

        // GetTickCount64 includes time spent asleep. A large gap between our own
        // iterations means the machine was suspended, not that the UI hung.
        if (now - prevTick > 3000)
            g_lastHeartbeat.store(now);
        prevTick = now;

        ULONGLONG last = g_lastHeartbeat.load();
        if (last != 0 && now > last && now - last > 5000)
        {
            Log(L"Watchdog: no heartbeat for 5s, force exiting.");
            if (g_cursorApplied.load() == 1)
                RestoreSystemCursor();
            TerminateProcess(GetCurrentProcess(), 1);
        }
    }
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
    case WM_CREATE:
        SetTimer(hwnd, TIMER_TOPMOST, 50, nullptr);
        SetTimer(hwnd, TIMER_MONITOR, 1000, nullptr);
        if (g_testMode)
            SetTimer(hwnd, TIMER_AUTOCLOSE, 10000, nullptr);
        return 0;

    case WM_PAINT:
    {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);

        FillRect(hdc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));

        if (g_bgImage)
        {
            Gdiplus::Graphics g(hdc);
            g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);

            double imgW = (double)g_bgImage->GetWidth();
            double imgH = (double)g_bgImage->GetHeight();
            double areaW = (double)(rc.right - rc.left);
            double areaH = (double)(rc.bottom - rc.top);

            if (imgW > 0 && imgH > 0 && areaW > 0 && areaH > 0)
            {
                double scaleW = areaW / imgW;
                double scaleH = areaH / imgH;
                double scale = (scaleW < scaleH) ? scaleW : scaleH;

                double drawW = imgW * scale;
                double drawH = imgH * scale;
                double x = (areaW - drawW) / 2.0;
                double y = (areaH - drawH) / 2.0;

                g.DrawImage(g_bgImage,
                    (Gdiplus::REAL)x, (Gdiplus::REAL)y,
                    (Gdiplus::REAL)drawW, (Gdiplus::REAL)drawH);
            }
        }

        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_TIMER:
        if (wParam == TIMER_TOPMOST)
        {
            KeepTopmost();
            g_lastHeartbeat.store(GetTickCount64());
        }
        else if (wParam == TIMER_MONITOR)
        {
            static int oldW = -1, oldH = -1;
            int w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
            int h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
            if (w != oldW || h != oldH)
            {
                oldW = w; oldH = h;
                ResizeOverlayToVirtualScreen();
            }
            CheckConfigHotReload();
        }
        else if (wParam == TIMER_AUTOCLOSE)
        {
            Log(L"Test mode: 10s elapsed, auto closing.");
            DestroyWindow(hwnd);
        }
        return 0;

    case WM_DISPLAYCHANGE:
        ResizeOverlayToVirtualScreen();
        return 0;

    case WM_SETTINGCHANGE:
        if (wParam == SPI_SETCURSORS && g_cursorApplied.load() != 0)
            ApplyCursorState();
        return 0;

    case WM_THEMECHANGED:
        if (g_cursorApplied.load() != 0)
            ApplyCursorState();
        return 0;

    case WM_POWERBROADCAST:
        if (wParam == PBT_APMRESUMEAUTOMATIC)
        {
            g_lastHeartbeat.store(GetTickCount64());
            ResizeOverlayToVirtualScreen();
            ApplyCursorState();
        }
        return TRUE;

    case WM_RESTORE_TOPMOST:
        KeepTopmost();
        return 0;

    case WM_HOTKEY:
        if (wParam == HOTKEY_ID)
        {
            DestroyWindow(hwnd);
        }
        else if (wParam == HOTKEY_ID_TOGGLE_MOUSE)
        {
            bool newState = !g_blockLocalMouse.load();
            g_blockLocalMouse.store(newState);
            Log(L"Mouse block toggled to %d via Ctrl+Alt+F11", newState ? 1 : 0);
        }
        else if (wParam == HOTKEY_ID_TOGGLE_KEYBOARD)
        {
            bool newState = !g_blockLocalKeyboard.load();
            g_blockLocalKeyboard.store(newState);
            Log(L"Keyboard block toggled to %d via Ctrl+Alt+F10", newState ? 1 : 0);
        }
        else if (wParam == HOTKEY_ID_TOGGLE_CURSOR)
        {
            g_hideCursorEnabled = !g_hideCursorEnabled;
            ApplyCursorState();
            Log(L"Cursor hiding toggled to %d via Ctrl+Alt+F8", g_hideCursorEnabled ? 1 : 0);
        }
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, TIMER_TOPMOST);
        KillTimer(hwnd, TIMER_MONITOR);
        KillTimer(hwnd, TIMER_AUTOCLOSE);
        RemoveHooks();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hwnd, msg, wParam, lParam);
}

static int RunOverlay(HINSTANCE hInstance)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    Gdiplus::GdiplusStartupInput gdiplusStartupInput;
    if (Gdiplus::GdiplusStartup(&g_gdiplusToken, &gdiplusStartupInput, nullptr) != Gdiplus::Ok)
        Log(L"GdiplusStartup failed, background image feature will be unavailable.");

    LoadConfig(false);
    LoadBackgroundImage();
    SnapshotConfigAndImageTimes();

    WNDCLASS wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = CLASS_NAME;
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    if (!RegisterClass(&wc))
    {
        Log(L"RegisterClass failed, err=%lu", GetLastError());
        return 1;
    }

    DWORD dwStyle = WS_POPUP | WS_VISIBLE | WS_CLIPSIBLINGS;
    DWORD dwExStyle = WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE;

    int x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int h = GetSystemMetrics(SM_CYVIRTUALSCREEN);

    g_hwnd = CreateWindowEx(dwExStyle, CLASS_NAME, nullptr, dwStyle,
        x, y, w, h, nullptr, nullptr, hInstance, nullptr);

    if (!g_hwnd)
    {
        Log(L"CreateWindowEx failed, err=%lu", GetLastError());
        return 1;
    }

    if (!SetLayeredWindowAttributes(g_hwnd, 0, 255, LWA_ALPHA))
        Log(L"SetLayeredWindowAttributes failed, err=%lu", GetLastError());

    if (!SetWindowDisplayAffinity(g_hwnd, WDA_EXCLUDEFROMCAPTURE))
    {
        Log(L"SetWindowDisplayAffinity failed, err=%lu (requires Windows 10 2004+)", GetLastError());
        DestroyWindow(g_hwnd);
        return 1;
    }

    BOOL excludeFromPeek = TRUE;
    HRESULT hrPeek = DwmSetWindowAttribute(
        g_hwnd, DWMWA_EXCLUDED_FROM_PEEK, &excludeFromPeek, sizeof(excludeFromPeek));
    if (FAILED(hrPeek))
        Log(L"DwmSetWindowAttribute(DWMWA_EXCLUDED_FROM_PEEK) failed, hr=0x%08lX", hrPeek);

    if (!RegisterHotKey(g_hwnd, HOTKEY_ID, MOD_CONTROL | MOD_ALT, VK_F12))
        Log(L"RegisterHotKey(Ctrl+Alt+F12) failed, err=%lu", GetLastError());
    if (!RegisterHotKey(g_hwnd, HOTKEY_ID_TOGGLE_MOUSE, MOD_CONTROL | MOD_ALT, VK_F11))
        Log(L"RegisterHotKey(Ctrl+Alt+F11) failed, err=%lu", GetLastError());
    if (!RegisterHotKey(g_hwnd, HOTKEY_ID_TOGGLE_KEYBOARD, MOD_CONTROL | MOD_ALT, VK_F10))
        Log(L"RegisterHotKey(Ctrl+Alt+F10) failed, err=%lu", GetLastError());

    if (!RegisterHotKey(g_hwnd, HOTKEY_ID_TOGGLE_CURSOR, MOD_CONTROL | MOD_ALT, VK_F8))
        Log(L"RegisterHotKey(Ctrl+Alt+F8) failed, err=%lu", GetLastError());

    ShowWindow(g_hwnd, SW_SHOW);
    KeepTopmost();
    LogWindowBand();
    InstallHooks();
    InstallMouseHook();
    InstallKeyboardHook();
    ApplyCursorState();
    Log(L"Mouse/keyboard blocking active by default. Ctrl+Alt+F11 toggles mouse, "
        L"Ctrl+Alt+F10 toggles keyboard, Ctrl+Alt+F12 exits overlay.");

    g_lastHeartbeat.store(GetTickCount64());
    HANDLE hWatchdog = CreateThread(nullptr, 0, WatchdogThread, nullptr, 0, nullptr);
    if (hWatchdog)
        CloseHandle(hWatchdog);
    else
        Log(L"CreateThread(WatchdogThread) failed, err=%lu", GetLastError());

    MSG msg{};
    while (GetMessage(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    UnregisterHotKey(g_hwnd, HOTKEY_ID);
    UnregisterHotKey(g_hwnd, HOTKEY_ID_TOGGLE_MOUSE);
    UnregisterHotKey(g_hwnd, HOTKEY_ID_TOGGLE_KEYBOARD);
    UnregisterHotKey(g_hwnd, HOTKEY_ID_TOGGLE_CURSOR);
    RemoveMouseHook();
    RemoveKeyboardHook();
    g_hideCursorEnabled = false;
    ApplyCursorState();

    if (g_bgImage)
    {
        delete g_bgImage;
        g_bgImage = nullptr;
    }
    if (g_gdiplusToken)
    {
        Gdiplus::GdiplusShutdown(g_gdiplusToken);
        g_gdiplusToken = 0;
    }

    return 0;
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int)
{
    std::wstring cmdLine = GetCommandLineW();

    if (cmdLine.find(L"-r mousetest") != std::wstring::npos)
        return RunMouseTestMode();

    if (cmdLine.find(L"-r keyboardtest") != std::wstring::npos)
        return RunKeyboardTestMode();

    if (cmdLine.find(L"-r restorecursor") != std::wstring::npos)
    {
        RestoreSystemCursor();
        return 0;
    }

    g_testMode = cmdLine.find(L"-r test") != std::wstring::npos;
    bool uiAccess = HasUIAccess();
    Log(L"Started with manifest UIAccess=%d, testMode=%d", (int)uiAccess, (int)g_testMode);
    if (!uiAccess)
    {
        Log(L"Warning: UIAccess is 0. Ensure binary is signed with a trusted cert "
            L"and launched from a secure directory (e.g., C:\\Program Files\\).");
    }

    // Single instance: a second copy would clash on hotkeys and restore the cursor on exit.
    HANDLE hMutex = CreateMutexW(nullptr, FALSE, L"Local\\PrivacyHelperSingleInstance");
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS)
    {
        Log(L"Another instance is already running, exiting.");
        CloseHandle(hMutex);
        return 0;
    }

    return RunOverlay(hInstance);
}