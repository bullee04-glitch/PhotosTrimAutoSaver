// PhotosTrimAutoSaver (native C++ version)
// Watches for Windows Photos' (PickerHost) "Save As" dialog when saving a trimmed video
// and automatically points it at the source video's folder, then clicks Save.
// The trim keeps Photos' own suggested file name (e.g. "<video> - Trim.mp4").
// If a file with that name already exists, the normal overwrite prompt is left to the user.
// When the rendered file is finished, it is copied to the clipboard (like Ctrl+C in
// Explorer) so it can be pasted anywhere with Ctrl+V right away.
// While the trim editor is open, a green overlay shows the estimated size of the
// trimmed output, updating live as the trim sliders are dragged. The estimate
// uses a per-packet bitrate profile of the source (real VBR and audio bytes)
// scaled by what Photos' encoder has actually produced, shown as a range.
// Also brings a newly opened Photos trim window to the foreground.
// Native Win32, no .NET: a few MB of RAM. User-facing text follows the
// Windows display language (English fallback).

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif
#include <windows.h>
#include <psapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlguid.h>
#include <commctrl.h>
#include <knownfolders.h>
#include <appmodel.h>
#include <UIAutomation.h>
#include <taskschd.h>
#include <comdef.h>
#include <objbase.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "taskschd.lib")
#pragma comment(lib, "comsuppw.lib")
#pragma comment(lib, "UIAutomationCore.lib")
// Common Controls v6: themed controls and marquee support for the progress bar.
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

// ---------- Localization ----------
// User-facing text follows the Windows display language. English is the
// fallback for every language without its own table; numbers follow the
// user's regional decimal separator.
enum UiString
{
    UI_OVERLAY_ESTIMATE,      // %s = size range, %s = duration, %ld = percent
    UI_OVERLAY_CALCULATING,
    UI_CHECKING_PHOTOS,
    UI_INSTALLING_PHOTOS,
    UI_FINISHING_UP,
    UI_DONE,
    UI_INSTALL_FAILED,
    UI_SET_DEFAULT_APP,
    UI_TASK_DESCRIPTION,
    UI_STRING_COUNT
};

struct UiLanguage
{
    const wchar_t* Strings[UI_STRING_COUNT];
};

static const UiLanguage kUiEnglish = { {
    L"Trimmed: approx. %s | %s (%ld%%)",
    L"Trimmed: calculating \u2026",
    L"Checking Microsoft Photos...",
    L"Installing Microsoft Photos...",
    L"Finishing up...",
    L"Done.",
    L"Could not install Microsoft Photos. Get it from the Microsoft Store.",
    L"Done. Set Photos as the default app for videos.",
    L"Starts the Photos trim helper at logon (silent).",
} };

static const UiLanguage kUiNorwegian = { {
    L"Trimmet: ca. %s | %s (%ld%%)",
    L"Trimmet: beregner \u2026",
    L"Sjekker Microsoft Photos...",
    L"Installerer Microsoft Photos...",
    L"Fullf\u00f8rer...",
    L"Ferdig.",
    L"Kunne ikke installere Microsoft Photos. Hent det fra Microsoft Store.",
    L"Ferdig. Velg Photos som standardapp for videoer.",
    L"Starter Photos-trimmehjelperen ved p\u00e5logging (stille).",
} };

static const UiLanguage* g_ui = &kUiEnglish;
static wchar_t g_decimalSep[16] = L".";

static void InitLocalization()
{
    LANGID lang = GetUserDefaultUILanguage();
    g_ui = (PRIMARYLANGID(lang) == LANG_NORWEGIAN) ? &kUiNorwegian : &kUiEnglish;

    wchar_t sep[16] = L"";
    if (GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SDECIMAL, sep, ARRAYSIZE(sep)) > 0 && sep[0])
        wcscpy_s(g_decimalSep, sep);
    else
        wcscpy_s(g_decimalSep, PRIMARYLANGID(lang) == LANG_NORWEGIAN ? L"," : L".");
}

static const wchar_t* UiText(UiString id)
{
    return g_ui->Strings[id];
}

static void EnableDpiAwareness()
{
    // Make overlay positioning match Photos/UI Automation coordinates on scaled displays.
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32)
    {
        typedef BOOL (WINAPI *SetProcessDpiAwarenessContextFn)(HANDLE);
        auto fn = (SetProcessDpiAwarenessContextFn)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        if (fn)
        {
            // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = ((HANDLE)-4)
            if (fn((HANDLE)-4)) return;
            // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE = ((HANDLE)-3)
            if (fn((HANDLE)-3)) return;
            // DPI_AWARENESS_CONTEXT_SYSTEM_AWARE = ((HANDLE)-2)
            if (fn((HANDLE)-2)) return;
        }
        typedef BOOL (WINAPI *SetProcessDPIAwareFn)(void);
        auto fnOld = (SetProcessDPIAwareFn)GetProcAddress(user32, "SetProcessDPIAware");
        if (fnOld) { fnOld(); return; }
    }
}
static HWND g_main = NULL;
static HWND g_overlay = NULL;
static HFONT g_overlayFont = NULL;
static HBRUSH g_overlayBrush = NULL;
static std::wstring g_logPath;
static std::wstring g_pausePath;
static bool g_paused = false;
static CRITICAL_SECTION g_logCs;

static const UINT_PTR TIMER_TICK = 1;
static const UINT_PTR TIMER_DONE = 2;
static const UINT_PTR TIMER_DONE_FRONT = 3;

static ULONGLONG g_lastPeriodicTick = 0;
static ULONGLONG g_lastOverlayTick = 0;
static ULONGLONG g_lastTrimWindowTick = 0;
static ULONGLONG g_lastWsTrimTick = 0;

// The final file is produced by Photos' encoder, which can land a few percent
// above or below the source bytes of the range. These bounds are learned from
// actually saved files (per source when possible) and shown as a range.
static double g_minRatio = 0.97;
static double g_maxRatio = 1.03;
static std::map<std::wstring, double> g_sourceRatio; // source video -> last observed ratio

// Video filename index. Rebuilt in the background so a scan never blocks the
// UI thread (cold disks can take several seconds).
static std::map<std::wstring, std::vector<std::wstring>> g_index;
static CRITICAL_SECTION g_indexCs;
static volatile LONG g_indexScanRunning = 0;
static ULONGLONG g_lastScanTick = 0; // guarded by g_indexCs
static std::map<DWORD, std::wstring> g_procNameCache;

static std::set<HWND> g_processedDlgs;
static std::map<HWND, ULONGLONG> g_firstSeen;
static std::map<HWND, std::wstring> g_trimSeen;
static std::set<HWND> g_trimEditors; // Photos windows known to have trim sliders

static std::set<std::wstring> g_videoExts;
static std::vector<std::wstring> g_roots;

static std::wstring ToLower(const std::wstring& s)
{
    std::wstring r = s;
    std::transform(r.begin(), r.end(), r.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
    return r;
}

static std::wstring TrimWs(const std::wstring& s)
{
    size_t a = 0;
    while (a < s.size() && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n' || s[a] == L'"')) a++;
    size_t b = s.size();
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n' || s[b - 1] == L'"')) b--;
    return s.substr(a, b - a);
}

static std::wstring FileNamePart(const std::wstring& path)
{
    size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? path : path.substr(pos + 1);
}

static std::wstring DirPart(const std::wstring& path)
{
    size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? L"" : path.substr(0, pos);
}

static std::wstring ExtPart(const std::wstring& path)
{
    size_t slash = path.find_last_of(L"\\/");
    size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return L"";
    if (slash != std::wstring::npos && dot < slash) return L"";
    return path.substr(dot);
}

static bool IsVideoFile(const std::wstring& name)
{
    if (name.empty()) return false;
    return g_videoExts.find(ToLower(ExtPart(name))) != g_videoExts.end();
}


static void LogLine(const std::wstring& msg)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t stamp[64];
    swprintf_s(stamp, L"%04d-%02d-%02d %02d:%02d:%02d  ",
        (int)st.wYear, (int)st.wMonth, (int)st.wDay, (int)st.wHour, (int)st.wMinute, (int)st.wSecond);
    std::wstring line = std::wstring(stamp) + msg + L"\r\n";

    int utf8Len = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1, NULL, 0, NULL, NULL);
    if (utf8Len <= 0) return;
    std::string bytes((size_t)utf8Len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1, &bytes[0], utf8Len, NULL, NULL);

    // Serialize writes and rotation: the probe and index threads log too.
    EnterCriticalSection(&g_logCs);
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (GetFileAttributesExW(g_logPath.c_str(), GetFileExInfoStandard, &fad))
    {
        ULARGE_INTEGER sz;
        sz.HighPart = fad.nFileSizeHigh;
        sz.LowPart = fad.nFileSizeLow;
        if (sz.QuadPart > 2ull * 1024 * 1024)
        {
            // Keep the log from growing forever: rotate to log.txt.old past 2 MB.
            std::wstring oldLog = g_logPath + L".old";
            MoveFileExW(g_logPath.c_str(), oldLog.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
    }

    HANDLE h = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE)
    {
        DWORD written = 0;
        WriteFile(h, bytes.c_str(), (DWORD)(bytes.size() - 1), &written, NULL);
        CloseHandle(h);
    }
    LeaveCriticalSection(&g_logCs);
}

static std::wstring FormatFixed(double v, int decimals)
{
    wchar_t buf[64];
    swprintf_s(buf, L"%.*f", decimals, v);
    std::wstring s = buf;
    size_t dot = s.find(L'.');
    if (dot != std::wstring::npos) s.replace(dot, 1, g_decimalSep);
    return s;
}

static std::wstring FormatSize(double bytes)
{
    if (bytes >= 1073741824.0) return FormatFixed(bytes / 1073741824.0, 2) + L" GB";
    if (bytes >= 10485760.0) return FormatFixed(bytes / 1048576.0, 1) + L" MB";
    if (bytes >= 1048576.0) return FormatFixed(bytes / 1048576.0, 2) + L" MB";
    if (bytes >= 1024.0) return FormatFixed(bytes / 1024.0, 0) + L" KB";
    wchar_t buf[32];
    swprintf_s(buf, L"%lld B", (long long)bytes);
    return buf;
}

static std::wstring FormatSizeRange(double lo, double hi)
{
    if (lo < 0) lo = 0;
    if (hi < lo) hi = lo;
    if (hi >= 1048576.0)
        return FormatFixed(lo / 1048576.0, 1) + L"\u2013" + FormatFixed(hi / 1048576.0, 1) + L" MB";
    if (hi >= 1024.0)
        return FormatFixed(lo / 1024.0, 0) + L"\u2013" + FormatFixed(hi / 1024.0, 0) + L" KB";
    return FormatSize(lo) + L"\u2013" + FormatSize(hi);
}

static std::wstring FormatDuration(double sec)
{
    long long total = (long long)floor(sec);
    if (total < 0) total = 0;
    long long h = total / 3600;
    long long m = (total % 3600) / 60;
    long long s = total % 60;
    wchar_t buf[32];
    if (h >= 1) swprintf_s(buf, L"%lld:%02lld:%02lld", h, m, s);
    else swprintf_s(buf, L"%lld:%02lld", m, s);
    return buf;
}

static std::wstring GetWindowTitle(HWND h)
{
    wchar_t buf[512];
    buf[0] = L'\0';
    GetWindowTextW(h, buf, 512);
    return buf;
}

static bool WindowHasClass(HWND h, const wchar_t* cls)
{
    wchar_t buf[64];
    if (!GetClassNameW(h, buf, ARRAYSIZE(buf))) return false;
    return wcscmp(buf, cls) == 0;
}

static std::wstring GetExeBaseName(DWORD pid)
{
    auto it = g_procNameCache.find(pid);
    if (it != g_procNameCache.end()) return it->second;
    std::wstring name;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return name; // don't cache failures - retry next tick
    wchar_t buf[1024];
    DWORD len = 1024;
    if (QueryFullProcessImageNameW(proc, 0, buf, &len))
        name = FileNamePart(std::wstring(buf, len));
    CloseHandle(proc);
    if (!name.empty()) g_procNameCache[pid] = name;
    return name;
}

static bool IsPhotosProcess(DWORD pid)
{
    return _wcsicmp(GetExeBaseName(pid).c_str(), L"Photos.exe") == 0;
}

static bool GetFileInfoX(const std::wstring& path, long long& sizeOut, FILETIME& writeOut)
{
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return false;
    ULARGE_INTEGER li;
    li.HighPart = data.nFileSizeHigh;
    li.LowPart = data.nFileSizeLow;
    sizeOut = (long long)li.QuadPart;
    writeOut = data.ftLastWriteTime;
    return true;
}

static BOOL CALLBACK EnumCollectProc(HWND h, LPARAM lParam)
{
    std::vector<HWND>* list = (std::vector<HWND>*)lParam;
    if (IsWindowVisible(h)) list->push_back(h);
    return TRUE;
}

static std::vector<HWND> CollectVisibleWindows()
{
    std::vector<HWND> list;
    EnumWindows(EnumCollectProc, (LPARAM)&list);
    return list;
}

struct DialogControlCtx { HWND Edit; HWND SaveButton; };

static BOOL CALLBACK FindDialogControlsProc(HWND h, LPARAM lParam)
{
    DialogControlCtx* ctx = (DialogControlCtx*)lParam;
    wchar_t cls[32];
    if (!GetClassNameW(h, cls, ARRAYSIZE(cls))) return TRUE;
    int id = GetDlgCtrlID(h);
    if (!ctx->Edit && id == 1001 && wcscmp(cls, L"Edit") == 0) ctx->Edit = h;
    else if (!ctx->SaveButton && id == 1 && wcscmp(cls, L"Button") == 0) ctx->SaveButton = h;
    return (ctx->Edit && ctx->SaveButton) ? FALSE : TRUE;
}

static void FindDialogControls(HWND dlg, HWND& edit, HWND& saveBtn)
{
    DialogControlCtx ctx = { NULL, NULL };
    EnumChildWindows(dlg, FindDialogControlsProc, (LPARAM)&ctx);
    edit = ctx.Edit;
    saveBtn = ctx.SaveButton;
}

static void AddRootIfNew(const std::wstring& path)
{
    if (path.empty()) return;
    std::wstring norm = ToLower(path);
    for (size_t i = 0; i < g_roots.size(); i++)
        if (ToLower(g_roots[i]) == norm) return;
    g_roots.push_back(path);
}

static std::wstring KnownFolderPath(REFKNOWNFOLDERID id)
{
    PWSTR p = NULL;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, NULL, &p)) && p) out = p;
    if (p) CoTaskMemFree(p);
    return out;
}

static void InitRootsAndExts()
{
    // Known folders resolve to the real per-user locations on every Windows
    // display language (e.g. "Bilder"/"Videoer" on Norwegian Windows) and
    // follow OneDrive folder redirection automatically.
    AddRootIfNew(KnownFolderPath(FOLDERID_Videos));
    AddRootIfNew(KnownFolderPath(FOLDERID_Pictures));
    AddRootIfNew(KnownFolderPath(FOLDERID_Downloads));
    AddRootIfNew(KnownFolderPath(FOLDERID_Desktop));
    AddRootIfNew(KnownFolderPath(FOLDERID_Documents));

    // OneDrive roots (personal, work/school) for folders that are not redirected.
    const wchar_t* envNames[] = { L"OneDrive", L"OneDriveConsumer", L"OneDriveCommercial" };
    for (size_t i = 0; i < ARRAYSIZE(envNames); i++)
    {
        wchar_t buf[1024];
        DWORD len = GetEnvironmentVariableW(envNames[i], buf, ARRAYSIZE(buf));
        if (len == 0 || len >= ARRAYSIZE(buf)) continue;
        std::wstring base(buf, len);
        AddRootIfNew(base + L"\\Videos");
        AddRootIfNew(base + L"\\Pictures");
        AddRootIfNew(base + L"\\Videoer"); // Norwegian display language
        AddRootIfNew(base + L"\\Bilder");
    }

    // Extra media folders on this machine (skipped automatically if missing).
    AddRootIfNew(L"D:\\Recordings");
    AddRootIfNew(L"D:\\Media");

    const wchar_t* exts[] = { L".mp4", L".mkv", L".mov", L".avi", L".wmv", L".webm", L".m4v", L".flv",
        L".mpg", L".mpeg", L".ts", L".mts", L".m2ts", L".3gp", L".m2v", L".ogv", L".divx" };
    for (size_t i = 0; i < ARRAYSIZE(exts); i++) g_videoExts.insert(exts[i]);
}

static std::map<std::wstring, std::vector<std::wstring>> BuildIndex()
{
    std::map<std::wstring, std::vector<std::wstring>> index;
    std::vector<std::wstring> stack = g_roots;
    while (!stack.empty())
    {
        std::wstring dir = stack.back();
        stack.pop_back();
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do
        {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            std::wstring full = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
                stack.push_back(full);
            }
            else if (IsVideoFile(fd.cFileName))
            {
                index[ToLower(fd.cFileName)].push_back(full);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return index;
}

static ULONGLONG GetLastScanTick()
{
    EnterCriticalSection(&g_indexCs);
    ULONGLONG t = g_lastScanTick;
    LeaveCriticalSection(&g_indexCs);
    return t;
}

struct IndexThreadArgs { bool logIfChanged; };

static DWORD WINAPI IndexThreadProc(LPVOID param)
{
    bool logIfChanged = ((IndexThreadArgs*)param)->logIfChanged;
    delete (IndexThreadArgs*)param;

    ULONGLONG t0 = GetTickCount64();
    auto index = BuildIndex();
    int oldCount = 0, newCount = 0;
    EnterCriticalSection(&g_indexCs);
    oldCount = (int)g_index.size();
    g_index.swap(index);
    g_lastScanTick = GetTickCount64();
    newCount = (int)g_index.size();
    LeaveCriticalSection(&g_indexCs);
    if (logIfChanged && newCount != oldCount)
    {
        wchar_t buf[160];
        swprintf_s(buf, L"Index refreshed: %d video files (was %d) in %I64u ms",
            newCount, oldCount, GetTickCount64() - t0);
        LogLine(buf);
    }
    InterlockedExchange(&g_indexScanRunning, 0);
    return 0;
}

static void StartIndexRebuild(bool logIfChanged)
{
    if (InterlockedCompareExchange(&g_indexScanRunning, 1, 0) != 0) return;
    IndexThreadArgs* args = new IndexThreadArgs{ logIfChanged };
    HANDLE th = CreateThread(NULL, 0, IndexThreadProc, args, 0, NULL);
    if (th) CloseHandle(th);
    else
    {
        delete args;
        InterlockedExchange(&g_indexScanRunning, 0);
    }
}

// aggressiveRebuild: Save As automation cannot wait for the periodic scan,
// so a miss may trigger a fresh background scan after only 2 s.
static bool LookupIndex(const std::wstring& fileName, std::wstring& outPath, bool aggressiveRebuild = false)
{
    std::wstring key = ToLower(fileName);
    std::vector<std::wstring> candidates;
    EnterCriticalSection(&g_indexCs);
    auto it = g_index.find(key);
    if (it != g_index.end()) candidates = it->second;
    LeaveCriticalSection(&g_indexCs);

    const ULONGLONG rebuildAfter = aggressiveRebuild ? 2000 : 10000;
    // A new recording may not be indexed yet. Refresh in the background,
    // throttled so an unknown window cannot hammer the disk.
    if (candidates.empty())
    {
        if (GetTickCount64() - GetLastScanTick() > rebuildAfter) StartIndexRebuild(true);
        return false;
    }

    std::wstring best;
    FILETIME bestTime;
    bool haveBest = false;
    for (size_t i = 0; i < candidates.size(); i++)
    {
        long long sz;
        FILETIME wt;
        if (!GetFileInfoX(candidates[i], sz, wt)) continue;
        if (!haveBest || CompareFileTime(&wt, &bestTime) > 0)
        {
            best = candidates[i];
            bestTime = wt;
            haveBest = true;
        }
    }
    if (!haveBest)
    {
        // Every indexed copy is gone: refresh in the background.
        if (GetTickCount64() - GetLastScanTick() > rebuildAfter) StartIndexRebuild(true);
        return false;
    }
    outPath = best;
    return true;
}

static bool BringToFront(HWND hwnd)
{
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    if (GetForegroundWindow() == hwnd) return true;

    HWND fg = GetForegroundWindow();
    DWORD fgPid = 0, targetPid = 0;
    DWORD fgThread = GetWindowThreadProcessId(fg, &fgPid);
    DWORD targetThread = GetWindowThreadProcessId(hwnd, &targetPid);
    DWORD curThread = GetCurrentThreadId();

    bool att1 = false, att2 = false;
    if (fgThread != 0 && fgThread != curThread)
        att1 = AttachThreadInput(curThread, fgThread, TRUE) != FALSE;
    if (targetThread != 0 && targetThread != curThread && targetThread != fgThread)
        att2 = AttachThreadInput(curThread, targetThread, TRUE) != FALSE;

    ShowWindow(hwnd, SW_SHOW);
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);
    bool ok = GetForegroundWindow() == hwnd;

    if (att2) AttachThreadInput(curThread, targetThread, FALSE);
    if (att1) AttachThreadInput(curThread, fgThread, FALSE);

    if (!ok)
    {
        keybd_event(VK_MENU, 0, 0, 0);
        keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, 0);
        SetForegroundWindow(hwnd);
        ok = GetForegroundWindow() == hwnd;
    }
    if (!ok)
    {
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SwitchToThisWindow(hwnd, TRUE);
        ok = GetForegroundWindow() == hwnd;
    }
    return ok;
}

// Put a file on the clipboard using the shell's own data object for it: the
// same rich format set Explorer produces (CF_HDROP, FileNameW,
// FileGroupDescriptorW, FileContents, Shell IDList Array, ...), so apps that
// accept an Explorer copy accept this one too. Falls back to the manual
// CF_HDROP variant below.
static bool SetFileClipboardShell(const std::wstring& fullPath)
{
    HRESULT hrInit = OleInitialize(NULL);
    bool needUninit = SUCCEEDED(hrInit);
    bool ok = false;
    IShellItem* item = NULL;
    HRESULT hr = SHCreateItemFromParsingName(fullPath.c_str(), NULL, IID_IShellItem, (void**)&item);
    if (SUCCEEDED(hr) && item)
    {
        IDataObject* dataObj = NULL;
        hr = item->BindToHandler(NULL, BHID_DataObject, IID_IDataObject, (void**)&dataObj);
        if (SUCCEEDED(hr) && dataObj)
        {
            hr = OleSetClipboard(dataObj);
            if (SUCCEEDED(hr))
            {
                hr = OleFlushClipboard();
                ok = SUCCEEDED(hr);
            }
            dataObj->Release();
        }
        item->Release();
    }
    if (!ok)
    {
        wchar_t buf[128];
        swprintf_s(buf, L"Shell clipboard copy failed (hr=0x%08X), using CF_HDROP fallback", (unsigned)hr);
        LogLine(buf);
    }
    if (needUninit) OleUninitialize();
    return ok;
}

// Put a file on the clipboard exactly like Ctrl+C in Explorer does
// (CF_HDROP + Preferred DropEffect=Copy), using raw Win32.
static bool SetFileClipboard(const std::wstring& fullPath)
{
    if (fullPath.empty()) return false;
    if (SetFileClipboardShell(fullPath)) return true;

    const int headerSize = 20;
    int total = headerSize + (int)((fullPath.size() + 2) * sizeof(wchar_t));
    HGLOBAL hDrop = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, (SIZE_T)total);
    if (!hDrop) return false;
    char* p = (char*)GlobalLock(hDrop);
    if (!p) { GlobalFree(hDrop); return false; }
    int* ints = (int*)p;
    ints[0] = headerSize;
    ints[1] = 0;
    ints[2] = 0;
    ints[3] = 0;
    ints[4] = 1;
    memcpy(p + headerSize, fullPath.c_str(), (fullPath.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(hDrop);

    UINT effectFormat = RegisterClipboardFormatW(L"Preferred DropEffect");
    HGLOBAL hEffect = NULL;
    if (effectFormat != 0)
    {
        hEffect = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, 4);
        if (hEffect)
        {
            int* pe = (int*)GlobalLock(hEffect);
            if (pe) { *pe = 1; GlobalUnlock(hEffect); }
        }
    }

    bool opened = false;
    for (int attempt = 0; attempt < 20; attempt++)
    {
        if (OpenClipboard(g_main)) { opened = true; break; }
        Sleep(100);
    }
    if (!opened)
    {
        GlobalFree(hDrop);
        if (hEffect) GlobalFree(hEffect);
        return false;
    }

    bool ok = false;
    EmptyClipboard();
    if (SetClipboardData(CF_HDROP, hDrop))
    {
        ok = true;
        if (effectFormat != 0 && hEffect)
        {
            if (!SetClipboardData(effectFormat, hEffect)) GlobalFree(hEffect);
        }
        else if (hEffect) GlobalFree(hEffect);
    }
    else
    {
        GlobalFree(hDrop);
        if (hEffect) GlobalFree(hEffect);
    }
    CloseClipboard();
    return ok;
}

struct SourceInfo
{
    double Duration;
    long long Size;
    double VideoBitrate;
    double AudioBitrate;
    double BucketSec;
    std::vector<float> VideoBps; // per time bucket, bits per second
    std::vector<float> AudioBps;
    double ProfileBytes;
    SourceInfo() : Duration(0), Size(0), VideoBitrate(0), AudioBitrate(0), BucketSec(0.5), ProfileBytes(0) {}
    bool HasProfile() const { return !VideoBps.empty(); }
};

struct ProbeCacheEntry
{
    std::shared_ptr<const SourceInfo> Info;
    ULONGLONG CompletedAt;
};

static std::map<std::wstring, ProbeCacheEntry> g_sourceCache;
static std::set<std::wstring> g_probing;
static CRITICAL_SECTION g_cacheCs;
static bool g_ffprobeSearched = false;
static std::wstring g_ffprobePath;

static bool FileExistsW(const std::wstring& p)
{
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static std::wstring FindFfprobe()
{
    // Hold the lock for the whole search: a second caller must never see
    // "searched" with an empty path. The search itself is a few ms and runs
    // once (wWinMain pre-resolves before any probe thread can call this).
    EnterCriticalSection(&g_cacheCs);
    if (g_ffprobeSearched)
    {
        std::wstring p = g_ffprobePath;
        LeaveCriticalSection(&g_cacheCs);
        return p;
    }

    std::wstring found;

    wchar_t pathEnv[32768];
    DWORD len = GetEnvironmentVariableW(L"PATH", pathEnv, 32768);
    if (len > 0 && len < 32768)
    {
        std::wstring pathStr(pathEnv, len);
        size_t start = 0;
        while (start <= pathStr.size())
        {
            size_t semi = pathStr.find(L';', start);
            std::wstring part = pathStr.substr(start, semi == std::wstring::npos ? std::wstring::npos : semi - start);
            part = TrimWs(part);
            if (!part.empty())
            {
                std::wstring cand = part + L"\\ffprobe.exe";
                if (FileExistsW(cand)) { found = cand; break; }
            }
            if (semi == std::wstring::npos) break;
            start = semi + 1;
        }
    }

    if (found.empty())
    {
        wchar_t localBuf[1024];
        localBuf[0] = L'\0';
        GetEnvironmentVariableW(L"LOCALAPPDATA", localBuf, 1024);
        std::wstring pkgBase = std::wstring(localBuf) + L"\\Microsoft\\WinGet\\Packages";
        WIN32_FIND_DATAW fdPkg;
        HANDLE hp = FindFirstFileW((pkgBase + L"\\Gyan.FFmpeg*").c_str(), &fdPkg);
        if (hp != INVALID_HANDLE_VALUE)
        {
            do
            {
                if (!(fdPkg.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                std::wstring pkgDir = pkgBase + L"\\" + fdPkg.cFileName;
                WIN32_FIND_DATAW fdFfmpeg;
                HANDLE hf = FindFirstFileW((pkgDir + L"\\ffmpeg-*").c_str(), &fdFfmpeg);
                if (hf != INVALID_HANDLE_VALUE)
                {
                    do
                    {
                        if (!(fdFfmpeg.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                        std::wstring cand = pkgDir + L"\\" + fdFfmpeg.cFileName + L"\\bin\\ffprobe.exe";
                        if (FileExistsW(cand))
                        {
                            found = cand;
                            break;
                        }
                    } while (FindNextFileW(hf, &fdFfmpeg));
                    FindClose(hf);
                }
                if (!found.empty()) break;
            } while (FindNextFileW(hp, &fdPkg));
            FindClose(hp);
        }
    }

    if (found.empty()) found = L"ffprobe.exe";

    g_ffprobePath = found;
    g_ffprobeSearched = true;
    LeaveCriticalSection(&g_cacheCs);
    return found;
}

// Run ffprobe with the given argument tail and capture stdout+stderr.
// The timeout covers the whole run (including a hung child that never closes
// its output pipe); output is drained continuously so the pipe cannot fill.
static bool RunFfprobeCapture(const std::wstring& ffprobeArgs, std::string& outp, DWORD timeoutMs)
{
    std::wstring ff = FindFfprobe();
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = NULL;
    HANDLE hRead = NULL, hWrite = NULL;
    // Generous pipe buffer + short poll: packet profiles for long videos can
    // be tens of MB and must drain far faster than a 4 KB pipe allows.
    if (!CreatePipe(&hRead, &hWrite, &sa, 256 * 1024)) return false;
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);
    // ffprobe should never wait on stdin; give it the NUL device explicitly.
    HANDLE hNul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = (hNul != INVALID_HANDLE_VALUE) ? hNul : NULL;
    si.hStdOutput = hWrite;
    si.hStdError = hWrite;

    std::wstring cmd = L"\"" + ff + L"\" " + ffprobeArgs;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    BOOL created = CreateProcessW(NULL, &cmd[0], NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(hWrite);
    if (hNul != INVALID_HANDLE_VALUE) CloseHandle(hNul);
    if (!created) { CloseHandle(hRead); return false; }

    const size_t kMaxOutput = 128u * 1024u * 1024u;
    ULONGLONG deadline = GetTickCount64() + timeoutMs;
    bool timedOut = false;
    bool overflow = false;
    bool pipeOpen = true;
    char buf[65536];

    auto drain = [&]()
    {
        if (!pipeOpen) return;
        for (;;)
        {
            DWORD avail = 0;
            if (!PeekNamedPipe(hRead, NULL, 0, NULL, &avail, NULL)) { pipeOpen = false; return; }
            if (avail == 0) return;
            DWORD want = avail < sizeof(buf) ? avail : (DWORD)sizeof(buf);
            DWORD got = 0;
            if (!ReadFile(hRead, buf, want, &got, NULL) || got == 0) { pipeOpen = false; return; }
            size_t room = outp.size() < kMaxOutput ? kMaxOutput - outp.size() : 0;
            if (got > room)
            {
                // Too much output to be useful (or a broken ffprobe). Stop
                // instead of truncating a packet profile into a wrong estimate.
                overflow = true;
                return;
            }
            outp.append(buf, got);
        }
    };

    for (;;)
    {
        drain();
        if (overflow) break;
        if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) break;
        ULONGLONG now = GetTickCount64();
        if (now >= deadline)
        {
            timedOut = true;
            break;
        }
        WaitForSingleObject(pi.hProcess, pipeOpen ? 1 : 50);
    }
    if (timedOut || overflow)
    {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 1000);
    }
    else
    {
        drain(); // bytes written just before exit
    }
    CloseHandle(hRead);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return !timedOut && !overflow;
}

static SourceInfo ProbeSource(const std::wstring& path)
{
    SourceInfo info;
    FILETIME wt;
    GetFileInfoX(path, info.Size, wt);

    std::string outp;
    if (!RunFfprobeCapture(L"-v error -show_entries format=duration -show_entries stream=codec_type,bit_rate -of default=noprint_wrappers=1 \"" + path + L"\"", outp, 5000))
        return info;

    std::string curType;
    size_t start = 0;
    while (start <= outp.size())
    {
        size_t nl = outp.find('\n', start);
        std::string line = outp.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        if (!line.empty() && line[line.size() - 1] == '\r') line.erase(line.size() - 1);
        size_t eq = line.find('=');
        if (eq != std::string::npos)
        {
            std::string k = line.substr(0, eq);
            std::string v = line.substr(eq + 1);
            if (k == "duration") info.Duration = strtod(v.c_str(), NULL);
            else if (k == "codec_type") curType = v;
            else if (k == "bit_rate")
            {
                double br = strtod(v.c_str(), NULL);
                if (curType == "video" && info.VideoBitrate == 0) info.VideoBitrate = br;
                else if (curType == "audio" && info.AudioBitrate == 0) info.AudioBitrate = br;
            }
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return info;
}

// Read the real per-packet sizes once and turn them into a per-bucket bitrate
// profile, so the estimate for any trim range is the exact source bytes of
// that range instead of an average bitrate guess (handles VBR recordings and
// uses the real audio bitrate).
static bool LoadPacketProfile(const std::wstring& path, SourceInfo& info)
{
    if (info.Duration <= 0) return false;
    std::string outp;
    if (!RunFfprobeCapture(L"-v error -show_entries stream=index,codec_type -show_entries packet=stream_index,pts_time,size -of csv=p=0 \"" + path + L"\"", outp, 120000))
        return false;
    if (outp.empty()) return false;

    int n = (int)ceil(info.Duration / info.BucketSec);
    if (n <= 0 || n > 200000) return false;
    std::vector<double> vBytes((size_t)n, 0.0), aBytes((size_t)n, 0.0);

    std::map<int, int> streamKind; // stream index -> 0 video, 1 audio, 2 other
    // ffprobe prints the stream section after the packets in csv mode, so map
    // the streams in a first pass before summing packet sizes.
    for (int pass = 0; pass < 2; pass++)
    {
        size_t start = 0;
        while (start <= outp.size())
        {
            size_t nl = outp.find('\n', start);
            std::string line = outp.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
            if (!line.empty() && line[line.size() - 1] == '\r') line.erase(line.size() - 1);
            size_t c1 = line.find(',');
            if (c1 != std::string::npos)
            {
                size_t c2 = line.find(',', c1 + 1);
                if (c2 == std::string::npos)
                {
                    // stream section: index,codec_type
                    if (pass == 0)
                    {
                        int idx = atoi(line.substr(0, c1).c_str());
                        std::string type = line.substr(c1 + 1);
                        streamKind[idx] = (type == "video") ? 0 : (type == "audio") ? 1 : 2;
                    }
                }
                else if (pass == 1)
                {
                    // packet: stream_index,pts_time,size
                    int idx = atoi(line.substr(0, c1).c_str());
                    std::string ptsStr = line.substr(c1 + 1, c2 - c1 - 1);
                    long long sz = atoll(line.substr(c2 + 1).c_str());
                    if (ptsStr != "N/A")
                    {
                        double pts = atof(ptsStr.c_str());
                        if (std::isfinite(pts))
                        {
                            int b = (int)floor(pts / info.BucketSec);
                            if (b >= 0 && b < n)
                            {
                                auto k = streamKind.find(idx);
                                int kind = k == streamKind.end() ? 2 : k->second;
                                if (kind == 0) vBytes[(size_t)b] += (double)sz;
                                else if (kind == 1) aBytes[(size_t)b] += (double)sz;
                            }
                        }
                    }
                }
            }
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
    }

    bool any = false;
    double totalBytes = 0;
    info.VideoBps.assign((size_t)n, 0.0f);
    info.AudioBps.assign((size_t)n, 0.0f);
    for (int i = 0; i < n; i++)
    {
        double bucketLen = info.BucketSec;
        double remaining = info.Duration - i * info.BucketSec;
        if (remaining < bucketLen) bucketLen = remaining;
        if (bucketLen < 0.01) bucketLen = 0.01;
        info.VideoBps[(size_t)i] = (float)(vBytes[(size_t)i] * 8.0 / bucketLen);
        info.AudioBps[(size_t)i] = (float)(aBytes[(size_t)i] * 8.0 / bucketLen);
        if (vBytes[(size_t)i] > 0) any = true;
        totalBytes += vBytes[(size_t)i] + aBytes[(size_t)i];
    }
    info.ProfileBytes = totalBytes;
    return any;
}

struct ProbeThreadArgs
{
    std::wstring path;
};

static DWORD WINAPI ProbeThreadProc(LPVOID param)
{
    ProbeThreadArgs* args = (ProbeThreadArgs*)param;
    // Quick probe first (duration/average bitrates) so the overlay can show a
    // coarse estimate immediately, then load the exact packet profile.
    SourceInfo quick = ProbeSource(args->path);
    EnterCriticalSection(&g_cacheCs);
    g_sourceCache[args->path] = ProbeCacheEntry{ std::make_shared<SourceInfo>(quick), GetTickCount64() };
    LeaveCriticalSection(&g_cacheCs);

    if (quick.Duration > 0)
    {
        SourceInfo full = quick;
        if (LoadPacketProfile(args->path, full))
        {
            wchar_t buf[1024];
            swprintf_s(buf, L"Packet profile for %s: %d buckets, %.2f MB packets / %.2f MB source",
                FileNamePart(args->path).c_str(), (int)full.VideoBps.size(),
                full.ProfileBytes / 1048576.0, (double)full.Size / 1048576.0);
            EnterCriticalSection(&g_cacheCs);
            g_sourceCache[args->path] = ProbeCacheEntry{ std::make_shared<SourceInfo>(std::move(full)), GetTickCount64() };
            LeaveCriticalSection(&g_cacheCs);
            LogLine(buf);
        }
    }

    EnterCriticalSection(&g_cacheCs);
    g_probing.erase(args->path);
    LeaveCriticalSection(&g_cacheCs);
    delete args;
    return 0;
}

enum ProbeState { ProbePending, ProbeReady, ProbeFailed };

// Non-blocking source probe: the first call starts a background thread and
// returns ProbePending; later ticks read the cached result. Failed probes are
// retried after a while (ffprobe may have been installed or the file may have
// been temporarily unavailable).
static ProbeState GetSourceInfo(const std::wstring& path, std::shared_ptr<const SourceInfo>& out)
{
    ULONGLONG now = GetTickCount64();
    EnterCriticalSection(&g_cacheCs);
    auto it = g_sourceCache.find(path);
    if (it != g_sourceCache.end())
    {
        if (it->second.Info && it->second.Info->Duration > 0)
        {
            out = it->second.Info;
            LeaveCriticalSection(&g_cacheCs);
            return ProbeReady;
        }
        if (now - it->second.CompletedAt < 30000)
        {
            LeaveCriticalSection(&g_cacheCs);
            return ProbeFailed;
        }
        g_sourceCache.erase(it);
    }
    if (g_probing.find(path) != g_probing.end())
    {
        LeaveCriticalSection(&g_cacheCs);
        return ProbePending;
    }
    g_probing.insert(path);
    LeaveCriticalSection(&g_cacheCs);

    ProbeThreadArgs* args = new ProbeThreadArgs();
    args->path = path;
    HANDLE th = CreateThread(NULL, 0, ProbeThreadProc, args, 0, NULL);
    if (th)
    {
        CloseHandle(th);
    }
    else
    {
        // Fallback: don't block UI; mark as failed (retried after 30 s).
        EnterCriticalSection(&g_cacheCs);
        g_probing.erase(path);
        g_sourceCache[path] = ProbeCacheEntry{ std::make_shared<SourceInfo>(), now };
        LeaveCriticalSection(&g_cacheCs);
        delete args;
        return ProbeFailed;
    }
    return ProbePending;
}

static double BytesInRange(const SourceInfo& info, double t0, double t1)
{
    if (t0 < 0) t0 = 0;
    if (t1 > info.Duration) t1 = info.Duration;
    if (t1 <= t0 || !info.HasProfile() || info.BucketSec <= 0) return -1;
    double total = 0;
    int n = (int)info.VideoBps.size();
    int b0 = (int)floor(t0 / info.BucketSec);
    int b1 = (int)floor(t1 / info.BucketSec);
    if (b0 < 0) b0 = 0;
    if (b1 >= n) b1 = n - 1;
    for (int b = b0; b <= b1; b++)
    {
        double bs = b * info.BucketSec;
        double be = std::min(bs + info.BucketSec, info.Duration);
        double from = std::max(t0, bs);
        double to = std::min(t1, be);
        if (to <= from) continue;
        double rate = (double)info.VideoBps[(size_t)b];
        if (b < (int)info.AudioBps.size()) rate += (double)info.AudioBps[(size_t)b];
        total += rate * (to - from) / 8.0;
    }
    return total;
}

// Unbiased source bytes for the range (exact packet integral when available).
static double RawEstimateBytes(const SourceInfo& info, double startSec, double endSec)
{
    double trimSec = endSec - startSec;
    if (trimSec <= 0) return 0;
    double exact = BytesInRange(info, startSec, endSec);
    if (exact >= 0) return exact;
    // Fallback when no packet profile is available yet: average bitrate.
    double bps = 0;
    if (info.VideoBitrate > 0)
        bps = info.VideoBitrate + (info.AudioBitrate > 0 ? std::min(info.AudioBitrate, 96500.0) : 0);
    else if (info.Duration > 0 && info.Size > 0)
        bps = (double)info.Size * 8.0 / info.Duration;
    return bps * trimSec / 8.0;
}

// ---------- UI Automation (trim sliders) ----------

static IUIAutomation* g_uia = NULL;
static bool g_comInit = false;

static bool EnsureUIA()
{
    if (g_uia) return true;
    if (!g_comInit)
    {
        // OleInitialize (unlike CoInitializeEx) also sets up OLE, which the
        // clipboard copy needs; it requires a single-threaded apartment.
        HRESULT hr = OleInitialize(NULL);
        if (SUCCEEDED(hr)) g_comInit = true;
    }
    HRESULT hr = CoCreateInstance(CLSID_CUIAutomation, NULL, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation), (void**)&g_uia);
    return SUCCEEDED(hr) && g_uia != NULL;
}

static bool ContainsCI(const std::wstring& hay, const std::wstring& needle)
{
    if (needle.empty()) return true;
    return ToLower(hay).find(ToLower(needle)) != std::wstring::npos;
}

// Cheap: one provider-side search by exact AutomationId ("<token>Slider").
static IUIAutomationElement* FindSliderFast(IUIAutomationElement* root, const std::wstring& token)
{
    if (!root || !g_uia) return NULL;
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocString((token + L"Slider").c_str());
    IUIAutomationCondition* cond = NULL;
    HRESULT hr = g_uia->CreatePropertyCondition(UIA_AutomationIdPropertyId, v, &cond);
    VariantClear(&v);
    if (SUCCEEDED(hr) && cond)
    {
        IUIAutomationElement* el = NULL;
        hr = root->FindFirst(TreeScope_Descendants, cond, &el);
        cond->Release();
        if (SUCCEEDED(hr)) return el;
    }
    return NULL;
}

// Expensive fallback: walk all descendants and fetch AutomationId/Name per element
// (cross-process). Only used if Photos ever changes its AutomationIds.
static IUIAutomationElement* FindSliderSlow(IUIAutomationElement* root, const std::wstring& token)
{
    if (!root || !g_uia) return NULL;
    IUIAutomationCondition* trueCond = NULL;
    if (FAILED(g_uia->CreateTrueCondition(&trueCond)) || !trueCond) return NULL;
    IUIAutomationElementArray* arr = NULL;
    HRESULT hr = root->FindAll(TreeScope_Descendants, trueCond, &arr);
    trueCond->Release();
    if (FAILED(hr) || !arr) return NULL;
    int len = 0;
    arr->get_Length(&len);
    IUIAutomationElement* found = NULL;
    for (int i = 0; i < len; i++)
    {
        IUIAutomationElement* el = NULL;
        if (FAILED(arr->GetElement(i, &el)) || !el) continue;
        BSTR idB = NULL, nameB = NULL;
        el->get_CurrentAutomationId(&idB);
        el->get_CurrentName(&nameB);
        std::wstring id = idB ? idB : L"";
        std::wstring nm = nameB ? nameB : L"";
        if (idB) SysFreeString(idB);
        if (nameB) SysFreeString(nameB);
        if (ContainsCI(id, token) || ContainsCI(nm, token))
        {
            found = el;
            break;
        }
        el->Release();
    }
    arr->Release();
    return found;
}

static bool ParseDoubleFlex(const std::wstring& tIn, double& outVal)
{
    std::wstring t = TrimWs(tIn);
    if (t.empty()) return false;
    if (t.find(L'.') == std::wstring::npos)
    {
        for (size_t i = 0; i < t.size(); i++) if (t[i] == L',') t[i] = L'.';
    }
    wchar_t* end = NULL;
    outVal = wcstod(t.c_str(), &end);
    return end != t.c_str();
}

static bool TryGetFraction(IUIAutomationElement* el, double durationSec, double& fraction, std::wstring& raw)
{
    fraction = 0;
    raw = L"";
    if (!el) return false;

    // RangeValue pattern first
    {
        IUnknown* unk = NULL;
        HRESULT hr = el->GetCurrentPattern(UIA_RangeValuePatternId, &unk);
        if (SUCCEEDED(hr) && unk)
        {
            IUIAutomationRangeValuePattern* rp = NULL;
            hr = unk->QueryInterface(IID_IUIAutomationRangeValuePattern, (void**)&rp);
            unk->Release();
            if (SUCCEEDED(hr) && rp)
            {
                double val = 0, mn = 0, mx = 0;
                rp->get_CurrentValue(&val);
                rp->Release();
                {
                    VARIANT pv;
                    VariantInit(&pv);
                    if (SUCCEEDED(el->GetCurrentPropertyValue(UIA_RangeValueMinimumPropertyId, &pv)) && pv.vt == VT_R8) mn = pv.dblVal;
                    VariantClear(&pv);
                    VariantInit(&pv);
                    if (SUCCEEDED(el->GetCurrentPropertyValue(UIA_RangeValueMaximumPropertyId, &pv)) && pv.vt == VT_R8) mx = pv.dblVal;
                    VariantClear(&pv);
                }
                wchar_t buf[128];
                swprintf_s(buf, L"range min=%g max=%g val=%g", mn, mx, val);
                raw = buf;
                if (mx > mn)
                {
                    fraction = (val - mn) / (mx - mn);
                    return true;
                }
            }
        }
    }

    // Value pattern fallback
    std::wstring s;
    {
        IUnknown* unk = NULL;
        HRESULT hr = el->GetCurrentPattern(UIA_ValuePatternId, &unk);
        if (SUCCEEDED(hr) && unk)
        {
            IUIAutomationValuePattern* vp = NULL;
            hr = unk->QueryInterface(IID_IUIAutomationValuePattern, (void**)&vp);
            unk->Release();
            if (SUCCEEDED(hr) && vp)
            {
                BSTR b = NULL;
                if (SUCCEEDED(vp->get_CurrentValue(&b)) && b)
                {
                    s = b;
                    SysFreeString(b);
                }
                vp->Release();
            }
        }
    }
    if (s.empty()) return false;

    raw = L"value [" + TrimWs(s) + L"]";
    std::wstring t = TrimWs(s);
    if (!t.empty() && t[t.size() - 1] == L'%')
    {
        double pc;
        if (ParseDoubleFlex(t.substr(0, t.size() - 1), pc))
        {
            fraction = pc / 100.0;
            return true;
        }
    }
    if (t.find(L':') != std::wstring::npos && durationSec > 0)
    {
        std::vector<std::wstring> parts;
        size_t start = 0;
        while (start <= t.size())
        {
            size_t colon = t.find(L':', start);
            parts.push_back(t.substr(start, colon == std::wstring::npos ? std::wstring::npos : colon - start));
            if (colon == std::wstring::npos) break;
            start = colon + 1;
        }
        double secs = 0;
        bool ok = true;
        for (size_t i = 0; i < parts.size(); i++)
        {
            double v;
            if (!ParseDoubleFlex(parts[i], v)) { ok = false; break; }
            secs = secs * 60.0 + v;
        }
        if (ok && parts.size() >= 2)
        {
            fraction = secs / durationSec;
            return true;
        }
    }
    {
        double v;
        if (ParseDoubleFlex(t, v))
        {
            if (v >= 0 && v <= 1.0) { fraction = v; return true; }
            if (durationSec > 0 && v >= 0 && v <= durationSec * 1.02) { fraction = v / durationSec; return true; }
            if (v >= 0 && v <= 100.0) { fraction = v / 100.0; return true; }
        }
    }
    return false;
}

// ---------- Overlay ----------

static std::wstring g_overlayText;
static double g_lastRawBytes = 0;
static std::wstring g_lastRawTitle; // trim window title the last estimate belongs to

static void HideOverlayWindow()
{
    if (g_overlay && IsWindowVisible(g_overlay)) ShowWindow(g_overlay, SW_HIDE);
}

static int GetSystemDpi()
{
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32)
    {
        typedef UINT (WINAPI *GetDpiForSystemFn)(void);
        auto fn = (GetDpiForSystemFn)GetProcAddress(user32, "GetDpiForSystem");
        if (fn)
        {
            UINT dpi = fn();
            if (dpi > 0) return (int)dpi;
        }
    }
    HDC dc = GetDC(NULL);
    int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
    if (dc) ReleaseDC(NULL, dc);
    return dpi > 0 ? dpi : 96;
}

static int ScaleDpi(int v, int dpi)
{
    return MulDiv(v, dpi > 0 ? dpi : 96, 96);
}

static void SetOverlayWindow(const std::wstring& text, const RECT& bounds)
{
    if (!g_overlay) return;
    g_overlayText = text;

    SIZE textSize = { 0, 0 };
    HDC dc = GetDC(g_overlay);
    if (dc)
    {
        HFONT old = g_overlayFont ? (HFONT)SelectObject(dc, g_overlayFont) : NULL;
        GetTextExtentPoint32W(dc, text.c_str(), (int)text.size(), &textSize);
        if (old) SelectObject(dc, old);
        ReleaseDC(g_overlay, dc);
    }

    int dpi = GetSystemDpi();
    int w = textSize.cx + ScaleDpi(28, dpi);
    int minW = ScaleDpi(220, dpi);
    if (w < minW) w = minW;
    int hgt = ScaleDpi(36, dpi);
    int bw = bounds.right - bounds.left;
    int bh = bounds.bottom - bounds.top;
    if (bw <= 0 || bh <= 0) return;
    int x = bounds.right - w - ScaleDpi(14, dpi);
    int y = bounds.top + ScaleDpi(56, dpi);
    if (x < bounds.left + 8) x = bounds.left + 8;
    if (y + hgt > bounds.bottom - 8) y = bounds.bottom - hgt - 8;
    SetWindowPos(g_overlay, HWND_TOPMOST, x, y, w, hgt, SWP_NOACTIVATE);
    if (!IsWindowVisible(g_overlay)) ShowWindow(g_overlay, SW_SHOWNOACTIVATE);
    InvalidateRect(g_overlay, NULL, TRUE);
}

struct OverlayState
{
    HWND Hwnd;
    std::wstring SourceName;
    std::wstring SourcePath;
    IUIAutomationElement* Root;
    IUIAutomationElement* Left;
    IUIAutomationElement* Right;
    std::wstring ShownKey;
    bool Logged;
    bool ProbeFailLogged;
    bool DiagLogged;
    ULONGLONG NextScanAt;  // throttle: don't re-walk the UIA tree more often than this
    ULONGLONG NextLookupAt; // throttle: don't hit the disk for an unindexed file every tick
    OverlayState() : Hwnd(NULL), Root(NULL), Left(NULL), Right(NULL), Logged(false), ProbeFailLogged(false),
        DiagLogged(false), NextScanAt(0), NextLookupAt(0) {}
};

static OverlayState g_overlayState;

static void ReleaseElement(IUIAutomationElement*& el)
{
    if (el) { el->Release(); el = NULL; }
}

static std::wstring MakeOverlayKey(const std::wstring& text, const RECT& r)
{
    wchar_t key[512];
    swprintf_s(key, L"%s|%ld,%ld,%ld,%ld", text.c_str(), (long)r.left, (long)r.top,
        (long)(r.right - r.left), (long)(r.bottom - r.top));
    return key;
}

static void HideOverlayIfShown()
{
    if (!g_overlayState.ShownKey.empty())
    {
        g_overlayState.ShownKey.clear();
        HideOverlayWindow();
    }
}

static void HideOverlayState()
{
    g_overlayState.Hwnd = NULL;
    g_overlayState.SourceName.clear();
    g_overlayState.SourcePath.clear();
    ReleaseElement(g_overlayState.Root);
    ReleaseElement(g_overlayState.Left);
    ReleaseElement(g_overlayState.Right);
    g_overlayState.Logged = false;
    g_overlayState.ProbeFailLogged = false;
    g_overlayState.DiagLogged = false;
    g_overlayState.NextScanAt = 0;
    g_overlayState.NextLookupAt = 0;
    HideOverlayIfShown();
}

// Cheap probe used to recognize a newly opened trim editor without disturbing
// the overlay that may already be showing on another Photos window.
static bool ProbeTrimSliders(HWND hwnd)
{
    if (!g_uia || !hwnd) return false;
    IUIAutomationElement* root = NULL;
    if (FAILED(g_uia->ElementFromHandle(hwnd, &root)) || !root) return false;
    IUIAutomationElement* l = FindSliderFast(root, L"LeftTrim");
    IUIAutomationElement* r = FindSliderFast(root, L"RightTrim");
    bool ok = l && r;
    if (l) l->Release();
    if (r) r->Release();
    root->Release();
    return ok;
}

static void UpdateOverlay(const std::vector<std::pair<HWND, std::wstring>>& trimWindows)
{
    if (g_paused || trimWindows.empty())
    {
        HideOverlayState();
        return;
    }
    if (!EnsureUIA())
    {
        HideOverlayState();
        return;
    }

    ULONGLONG nowTick = GetTickCount64();

    // Prefer a foreground trim editor; a plain viewer (no sliders) or the Save
    // As dialog must not steal the overlay from the editor that is open.
    HWND fg = GetAncestor(GetForegroundWindow(), GA_ROOT);
    static HWND lastFgProbeHwnd = NULL;
    static ULONGLONG lastFgProbeTick = 0;
    if (fg && fg != g_overlayState.Hwnd && g_trimEditors.find(fg) == g_trimEditors.end())
    {
        bool isVideoWin = false;
        for (size_t i = 0; i < trimWindows.size(); i++)
        {
            if (trimWindows[i].first == fg) { isVideoWin = true; break; }
        }
        if (isVideoWin && (lastFgProbeHwnd != fg || nowTick - lastFgProbeTick >= 1000))
        {
            lastFgProbeHwnd = fg;
            lastFgProbeTick = nowTick;
            if (ProbeTrimSliders(fg)) g_trimEditors.insert(fg);
        }
    }
    size_t pick = trimWindows.size();
    if (fg && g_trimEditors.find(fg) != g_trimEditors.end())
    {
        for (size_t i = 0; i < trimWindows.size(); i++)
            if (trimWindows[i].first == fg) { pick = i; break; }
    }
    if (pick == trimWindows.size())
    {
        for (size_t i = 0; i < trimWindows.size(); i++)
            if (trimWindows[i].first == g_overlayState.Hwnd) { pick = i; break; }
    }
    if (pick == trimWindows.size())
    {
        for (size_t i = 0; i < trimWindows.size(); i++)
            if (g_trimEditors.find(trimWindows[i].first) != g_trimEditors.end()) { pick = i; break; }
    }
    if (pick == trimWindows.size()) pick = 0;
    HWND hwnd = trimWindows[pick].first;
    const std::wstring& fileName = trimWindows[pick].second;

    if (g_overlayState.Hwnd != hwnd || g_overlayState.SourceName != fileName)
    {
        bool wasShown = !g_overlayState.ShownKey.empty();
        g_overlayState.Hwnd = hwnd;
        g_overlayState.SourceName = fileName;
        g_overlayState.SourcePath.clear();
        g_overlayState.NextLookupAt = 0;
        ReleaseElement(g_overlayState.Root);
        ReleaseElement(g_overlayState.Left);
        ReleaseElement(g_overlayState.Right);
        g_overlayState.ShownKey.clear();
        g_overlayState.Logged = false;
        g_overlayState.ProbeFailLogged = false;
        g_overlayState.DiagLogged = false;
        g_overlayState.NextScanAt = 0;
        if (wasShown) HideOverlayWindow();
        HRESULT hr = g_uia->ElementFromHandle(hwnd, &g_overlayState.Root);
        if (FAILED(hr) || !g_overlayState.Root) return;
    }

    if (!g_overlayState.Root)
    {
        HRESULT hr = g_uia->ElementFromHandle(hwnd, &g_overlayState.Root);
        if (FAILED(hr) || !g_overlayState.Root) { HideOverlayState(); return; }
    }

    // Slider detection: the exact-AutomationId lookup is cheap and runs every
    // tick; the slow full-tree fallback only runs every 2 s so a non-trim
    // window (e.g. the plain viewer) is never hammered cross-process.
    if (!g_overlayState.Left || !g_overlayState.Right)
    {
        if (!g_overlayState.Left) g_overlayState.Left = FindSliderFast(g_overlayState.Root, L"LeftTrim");
        if (!g_overlayState.Right) g_overlayState.Right = FindSliderFast(g_overlayState.Root, L"RightTrim");
        if ((!g_overlayState.Left || !g_overlayState.Right) && nowTick >= g_overlayState.NextScanAt)
        {
            g_overlayState.NextScanAt = nowTick + 2000;
            if (!g_overlayState.Left) g_overlayState.Left = FindSliderSlow(g_overlayState.Root, L"LeftTrim");
            if (!g_overlayState.Right) g_overlayState.Right = FindSliderSlow(g_overlayState.Root, L"RightTrim");
        }
    }
    if (!g_overlayState.Left || !g_overlayState.Right)
    {
        if (!g_overlayState.DiagLogged)
        {
            g_overlayState.DiagLogged = true;
            LogLine(L"Overlay: no trim sliders found yet for " + fileName);
        }
        HideOverlayIfShown();
        return;
    }
    g_trimEditors.insert(hwnd);

    // Resolve the source video once per window instead of hitting the disk on
    // every overlay tick.
    if (g_overlayState.SourcePath.empty() && nowTick >= g_overlayState.NextLookupAt)
    {
        g_overlayState.NextLookupAt = nowTick + 1000;
        std::wstring found;
        if (LookupIndex(fileName, found)) g_overlayState.SourcePath = found;
    }
    if (g_overlayState.SourcePath.empty())
    {
        HideOverlayIfShown();
        return;
    }
    const std::wstring& sourcePath = g_overlayState.SourcePath;

    std::shared_ptr<const SourceInfo> infoPtr;
    ProbeState probe = GetSourceInfo(sourcePath, infoPtr);
    if (probe != ProbeReady || !infoPtr)
    {
        if (probe == ProbeFailed && !g_overlayState.ProbeFailLogged)
        {
            g_overlayState.ProbeFailLogged = true;
            LogLine(L"Overlay: could not probe duration for " + fileName + L" (source: " + sourcePath + L")");
        }
        if (probe == ProbePending)
        {
            // First trim after a reboot can spend a few seconds in ffprobe on a
            // cold disk. Show that the helper is alive right away instead of
            // leaving the trim window without any overlay.
            RECT pb;
            HRESULT phr = g_overlayState.Root->get_CurrentBoundingRectangle(&pb);
            if (SUCCEEDED(phr) && (pb.right - pb.left) > 0 && (pb.bottom - pb.top) > 0)
            {
                std::wstring phText = UiText(UI_OVERLAY_CALCULATING);
                std::wstring phKey = MakeOverlayKey(phText, pb);
                if (g_overlayState.ShownKey != phKey)
                {
                    g_overlayState.ShownKey = phKey;
                    SetOverlayWindow(phText, pb);
                }
                return;
            }
        }
        HideOverlayIfShown();
        return;
    }
    const SourceInfo& info = *infoPtr;

    double leftFrac = 0, rightFrac = 0;
    std::wstring leftRaw, rightRaw;
    if (!TryGetFraction(g_overlayState.Left, info.Duration, leftFrac, leftRaw) ||
        !TryGetFraction(g_overlayState.Right, info.Duration, rightFrac, rightRaw))
    {
        if (!g_overlayState.DiagLogged)
        {
            g_overlayState.DiagLogged = true;
            LogLine(L"Overlay: trim sliders found but values unreadable for " + fileName);
        }
        ReleaseElement(g_overlayState.Left);
        ReleaseElement(g_overlayState.Right);
        HideOverlayIfShown();
        return;
    }

    if (!g_overlayState.Logged)
    {
        g_overlayState.Logged = true;
        wchar_t buf[1024];
        swprintf_s(buf, L"Overlay sliders for %s: left=[%s] right=[%s] duration=%.2fs videoBitrate=%.0f audioBitrate=%.0f profile=%s(%d buckets) ratios=%.3f..%.3f",
            fileName.c_str(), leftRaw.c_str(), rightRaw.c_str(), info.Duration, info.VideoBitrate, info.AudioBitrate,
            info.HasProfile() ? L"packet" : L"average", (int)info.VideoBps.size(), g_minRatio, g_maxRatio);
        LogLine(buf);
    }

    double lf = leftFrac < 0 ? 0 : (leftFrac > 1 ? 1 : leftFrac);
    double rf = rightFrac < 0 ? 0 : (rightFrac > 1 ? 1 : rightFrac);
    if (rf < lf) { double tmp = lf; lf = rf; rf = tmp; }

    double trimSec = (rf - lf) * info.Duration;
    double rawBytes = RawEstimateBytes(info, lf * info.Duration, rf * info.Duration);

    // Show a range: the exact source bytes scaled by what Photos' encoder has
    // actually produced before (per source when known, else global bounds).
    double lo, hi;
    auto rit = g_sourceRatio.find(sourcePath);
    if (rit != g_sourceRatio.end())
    {
        lo = rawBytes * rit->second * 0.99;
        hi = rawBytes * rit->second * 1.01;
    }
    else
    {
        lo = rawBytes * g_minRatio;
        hi = rawBytes * g_maxRatio;
    }
    long pct = lround((rf - lf) * 100.0);
    std::wstring rangeText = FormatSizeRange(lo, hi);
    std::wstring durText = FormatDuration(trimSec);
    wchar_t textBuf[256];
    swprintf_s(textBuf, UiText(UI_OVERLAY_ESTIMATE), rangeText.c_str(), durText.c_str(), pct);
    std::wstring text = textBuf;

    RECT bounds;
    HRESULT hr = g_overlayState.Root->get_CurrentBoundingRectangle(&bounds);
    if (FAILED(hr) || (bounds.right - bounds.left) <= 0 || (bounds.bottom - bounds.top) <= 0)
    {
        // Window minimized/hidden: don't leave a stale overlay floating around.
        HideOverlayIfShown();
        return;
    }

    g_lastRawBytes = rawBytes;
    g_lastRawTitle = fileName;

    std::wstring key = MakeOverlayKey(text, bounds);
    if (g_overlayState.ShownKey != key)
    {
        g_overlayState.ShownKey = key;
        SetOverlayWindow(text, bounds);
    }
}

struct PendingCopy
{
    std::wstring path;
    std::wstring sourcePath;
    FILETIME clickTime;
    long long lastSize;
    ULONGLONG lastChange;
    ULONGLONG start;
    ULONGLONG lastCheck;
    bool seenUpdate;
    double predictedRaw;
    PendingCopy() : lastSize(-1), lastChange(0), start(0), lastCheck(0), seenUpdate(false), predictedRaw(0) {}
};

static std::vector<PendingCopy> g_pending;

static FILETIME FileTimeAdd(FILETIME ft, long long delta100ns)
{
    ULARGE_INTEGER li;
    li.LowPart = ft.dwLowDateTime;
    li.HighPart = ft.dwHighDateTime;
    li.QuadPart += (ULONGLONG)delta100ns;
    FILETIME outFt;
    outFt.dwLowDateTime = li.LowPart;
    outFt.dwHighDateTime = li.HighPart;
    return outFt;
}

static void ProcessPendingCopies()
{
    ULONGLONG now = GetTickCount64();
    for (size_t i = 0; i < g_pending.size(); )
    {
        PendingCopy& pc = g_pending[i];
        if (now - pc.lastCheck < 400) { i++; continue; }
        pc.lastCheck = now;

        bool erase = false;
        long long size = 0;
        FILETIME wt;
        if (!GetFileInfoX(pc.path, size, wt))
        {
            // The file was never created (dialog cancelled or save failed).
            pc.lastSize = -1;
            if (now - pc.start > 120000)
            {
                LogLine(L"Not copied (file was never written): " + pc.path);
                erase = true;
            }
            if (erase) g_pending.erase(g_pending.begin() + (ptrdiff_t)i);
            else i++;
            continue;
        }

        FILETIME threshold = FileTimeAdd(pc.clickTime, -20000000LL);
        if (CompareFileTime(&wt, &threshold) >= 0) pc.seenUpdate = true;

        if (size != pc.lastSize)
        {
            pc.lastSize = size;
            pc.lastChange = now;
        }
        else if (!pc.seenUpdate)
        {
            // Existing file not overwritten yet: leave time to answer the
            // overwrite prompt before giving up.
            if (now - pc.start > 120000)
            {
                LogLine(L"Not copied (file was not written, overwrite cancelled?): " + pc.path);
                erase = true;
            }
        }
        else
        {
            double stableSec = (double)(now - pc.lastChange) / 1000.0;
            if (stableSec >= 1.2)
            {
                bool exclusive = false;
                HANDLE hf = CreateFileW(pc.path.c_str(), GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                if (hf != INVALID_HANDLE_VALUE) { exclusive = true; CloseHandle(hf); }
                if (exclusive || stableSec >= 6.0)
                {
                    if (SetFileClipboard(pc.path))
                    {
                        LogLine(L"Copied to clipboard (ready to paste): " + pc.path);
                        // Learn from the real file: tighten the shown range with
                        // what Photos' encoder actually produced.
                        if (pc.predictedRaw > 0 && size > 0)
                        {
                            double ratio = (double)size / pc.predictedRaw;
                            if (ratio > 0.2 && ratio < 2.0)
                            {
                                if (ratio < g_minRatio) g_minRatio = std::max(0.90, ratio * 0.995);
                                if (ratio > g_maxRatio) g_maxRatio = std::min(1.10, ratio * 1.005);
                                if (!pc.sourcePath.empty()) g_sourceRatio[pc.sourcePath] = ratio;
                                wchar_t buf[200];
                                swprintf_s(buf, L"Estimate calibration: actual %.2f MB vs source %.2f MB -> ratio %.3f (bounds %.3f..%.3f)",
                                    (double)size / 1048576.0, pc.predictedRaw / 1048576.0, ratio, g_minRatio, g_maxRatio);
                                LogLine(buf);
                            }
                        }
                    }
                    else
                    {
                        LogLine(L"Failed to copy to clipboard: " + pc.path);
                    }
                    erase = true;
                }
            }
        }

        // Hard cap for a render that never settles. Never copy a file that is
        // still being written just because it is taking long.
        if (!erase && now - pc.start >= 1800000)
        {
            LogLine(L"Gave up waiting for rendered file to copy: " + pc.path);
            erase = true;
        }

        if (erase) g_pending.erase(g_pending.begin() + (ptrdiff_t)i);
        else i++;
    }
}

static void WorkerTick()
{
    ULONGLONG now = GetTickCount64();

    if (now - g_lastPeriodicTick > 60000)
    {
        g_lastPeriodicTick = now;
        g_procNameCache.clear(); // PIDs can be reused by other processes
        if (now - GetLastScanTick() >= 120000) StartIndexRebuild(false);
    }

    // Pause control without any UI: presence of the "paused" file in the log folder.
    {
        bool wantPaused = FileExistsW(g_pausePath);
        if (wantPaused != g_paused)
        {
            g_paused = wantPaused;
            LogLine(g_paused ? L"Paused (paused file present)" : L"Resumed (paused file removed)");
            if (g_paused) HideOverlayState();
        }
    }

    // Keep RAM tiny while idle: release unused working-set pages only when no
    // Photos window has been seen for a while (never mid-trim).
    if (now - g_lastTrimWindowTick > 10000 && now - g_lastWsTrimTick > 10000)
    {
        g_lastWsTrimTick = now;
        EmptyWorkingSet(GetCurrentProcess());
    }

    // Prune stale handles
    for (auto it = g_processedDlgs.begin(); it != g_processedDlgs.end(); )
    {
        if (!IsWindow(*it)) it = g_processedDlgs.erase(it);
        else ++it;
    }
    for (auto it = g_firstSeen.begin(); it != g_firstSeen.end(); )
    {
        if (!IsWindow(it->first)) it = g_firstSeen.erase(it);
        else ++it;
    }

    if (g_paused)
    {
        HideOverlayState();
        ProcessPendingCopies();
        return;
    }

    // Collect visible Photos windows showing a video (trim editor or viewer)
    std::vector<std::pair<HWND, std::wstring>> trimWindows;
    std::vector<HWND> visible = CollectVisibleWindows();
    for (size_t i = 0; i < visible.size(); i++)
    {
        HWND h = visible[i];
        if (!WindowHasClass(h, L"WinUIDesktopWin32WindowClass")) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == 0 || !IsPhotosProcess(pid)) continue;
        std::wstring title = GetWindowTitle(h);
        if (!IsVideoFile(title)) continue;
        trimWindows.push_back(std::make_pair(h, title));
    }
    if (!trimWindows.empty()) g_lastTrimWindowTick = now;

    // Keep g_trimSeen in sync with the visible video windows, so a reused HWND
    // or a window that was hidden and shown again counts as newly opened.
    for (auto it = g_trimSeen.begin(); it != g_trimSeen.end(); )
    {
        bool stillOpen = false;
        for (size_t i = 0; i < trimWindows.size(); i++)
        {
            if (trimWindows[i].first == it->first) { stillOpen = true; break; }
        }
        if (!stillOpen) it = g_trimSeen.erase(it);
        else ++it;
    }
    for (auto it = g_trimEditors.begin(); it != g_trimEditors.end(); )
    {
        bool stillOpen = false;
        for (size_t i = 0; i < trimWindows.size(); i++)
        {
            if (trimWindows[i].first == *it) { stillOpen = true; break; }
        }
        if (!stillOpen) it = g_trimEditors.erase(it);
        else ++it;
    }

    // Bring newly opened trim windows to the front
    for (size_t i = 0; i < trimWindows.size(); i++)
    {
        HWND h = trimWindows[i].first;
        const std::wstring& t = trimWindows[i].second;
        auto it = g_trimSeen.find(h);
        if (it == g_trimSeen.end() || it->second != t)
        {
            g_trimSeen[h] = t;
            bool ok = BringToFront(h);
            LogLine(L"Brought Photos trim window to front: " + t + (ok ? L" (ok=True)" : L" (ok=False)"));
        }
    }

    // Save-As dialog handling
    for (size_t di = 0; di < visible.size(); di++)
    {
        HWND dlg = visible[di];
        if (!WindowHasClass(dlg, L"#32770")) continue;
        if (g_processedDlgs.find(dlg) != g_processedDlgs.end()) continue;

        HWND owner = GetWindow(dlg, GW_OWNER);
        if (!owner) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(owner, &pid);
        if (pid == 0 || !IsPhotosProcess(pid)) continue;
        std::wstring title = GetWindowTitle(owner);
        if (!IsVideoFile(title)) continue;

        HWND edit = NULL, saveBtn = NULL;
        FindDialogControls(dlg, edit, saveBtn);

        if (!edit || !saveBtn)
        {
            auto fit = g_firstSeen.find(dlg);
            if (fit == g_firstSeen.end()) g_firstSeen[dlg] = now;
            else if (now - fit->second > 5000)
            {
                g_processedDlgs.insert(dlg);
                g_firstSeen.erase(fit);
            }
            continue;
        }

        wchar_t buf[1024];
        buf[0] = L'\0';
        SendMessageW(edit, WM_GETTEXT, 1024, (LPARAM)buf);
        std::wstring suggested = TrimWs(buf);

        if (suggested.empty())
        {
            auto fit = g_firstSeen.find(dlg);
            if (fit == g_firstSeen.end()) g_firstSeen[dlg] = now;
            else if (now - fit->second > 4000)
            {
                g_processedDlgs.insert(dlg);
                g_firstSeen.erase(fit);
                LogLine(L"Gave up (empty filename field) for: " + title);
            }
            continue;
        }

        std::wstring source;
        if (!LookupIndex(title, source, true))
        {
            // A just-recorded video may need a background index refresh; keep
            // the dialog open and retry instead of giving up on the first miss.
            auto fit = g_firstSeen.find(dlg);
            if (fit == g_firstSeen.end()) g_firstSeen[dlg] = now;
            else if (now - fit->second > 20000)
            {
                g_processedDlgs.insert(dlg);
                g_firstSeen.erase(fit);
                LogLine(L"Source not found in index, left dialog alone: " + title);
            }
            continue;
        }

        std::wstring nameOnly = FileNamePart(suggested);
        if (nameOnly.empty()) nameOnly = suggested;
        if (ExtPart(nameOnly).empty()) nameOnly += ExtPart(source);
        std::wstring sourceDir = DirPart(source);
        std::wstring fullPath = sourceDir + L"\\" + nameOnly;

        FILETIME clickTime;
        GetSystemTimeAsFileTime(&clickTime);
        SendMessageW(edit, WM_SETTEXT, 0, (LPARAM)fullPath.c_str());
        PostMessageW(dlg, WM_COMMAND, IDOK, (LPARAM)saveBtn);

        g_processedDlgs.insert(dlg);
        g_firstSeen.erase(dlg);
        LogLine(L"Save started \"" + nameOnly + L"\" -> " + sourceDir + L"  (source: " + source + L")");

        PendingCopy pc;
        pc.path = fullPath;
        pc.sourcePath = source;
        pc.clickTime = clickTime;
        pc.lastSize = -1;
        pc.lastChange = now;
        pc.start = now;
        pc.lastCheck = 0;
        pc.seenUpdate = false;
        pc.predictedRaw = (g_lastRawTitle == title) ? g_lastRawBytes : 0;
        // A second save to the same path replaces the earlier pending entry.
        for (size_t pi = 0; pi < g_pending.size(); )
        {
            if (_wcsicmp(g_pending[pi].path.c_str(), fullPath.c_str()) == 0) g_pending.erase(g_pending.begin() + (ptrdiff_t)pi);
            else pi++;
        }
        g_pending.push_back(pc);
    }

    ProcessPendingCopies();

    // Live overlay size last: UIA calls into Photos can occasionally block for
    // seconds, and must never delay save-dialog automation or clipboard copies.
    if (now - g_lastOverlayTick >= 150)
    {
        g_lastOverlayTick = now;
        UpdateOverlay(trimWindows);
    }
}

// No tray icon by design (fully background). Control via the "paused" file
// in the log folder (see WorkerTick) and Task Scheduler / Task Manager to stop.

static LRESULT CALLBACK MainWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_TIMER:
        if (wp == TIMER_TICK) WorkerTick();
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        break;
    default:
        return DefWindowProcW(h, msg, wp, lp);
    }
    return 0;
}

static LRESULT CALLBACK OverlayWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT rc;
            GetClientRect(h, &rc);
            if (g_overlayBrush) FillRect(dc, &rc, g_overlayBrush);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(255, 255, 255));
            HFONT oldFont = NULL;
            if (g_overlayFont) oldFont = (HFONT)SelectObject(dc, g_overlayFont);
            DrawTextW(dc, g_overlayText.c_str(), -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            if (oldFont) SelectObject(dc, oldFont);
            EndPaint(h, &ps);
        }
        return 0;
    default:
        return DefWindowProcW(h, msg, wp, lp);
    }
}

// ---------- "Done." popup (shown when started manually, not with --silent) ----------
// Before declaring "Done.", it checks that Microsoft Photos (the trimming app)
// is installed; if not, it installs it with winget while a progress bar runs,
// then points the user at the Default apps page (Windows does not allow apps to
// change the default video handler programmatically).

static HWND g_done = NULL;
static HWND g_doneText = NULL;
static HWND g_doneProgress = NULL;
static HFONT g_doneFont = NULL;
static bool g_doneStandalone = false;
static int g_doneFrontTries = 0;

static const UINT WM_SETUP_PHASE = WM_APP + 0x201;
static const UINT WM_SETUP_DONE = WM_APP + 0x202;

static bool IsPhotosInstalled()
{
    const wchar_t* family = L"Microsoft.Windows.Photos_8wekyb3d8bbwe";
    UINT32 count = 0, bufferLength = 0;
    LONG rc = FindPackagesByPackageFamily(family, PACKAGE_FILTER_HEAD, &count, NULL, &bufferLength, NULL, NULL);
    if (rc == ERROR_SUCCESS) return count > 0;
    if (rc != ERROR_INSUFFICIENT_BUFFER || count == 0 || bufferLength == 0) return false;
    std::vector<PWSTR> names(count);
    std::vector<wchar_t> buffer(bufferLength);
    UINT32 count2 = count, len2 = bufferLength;
    rc = FindPackagesByPackageFamily(family, PACKAGE_FILTER_HEAD, &count2, names.data(), &len2, buffer.data(), NULL);
    return rc == ERROR_SUCCESS && count2 > 0;
}

static bool RunWingetPhotos()
{
    std::wstring cmd = L"winget.exe install --id XP8LJCZP4RXVM2 --source msstore "
        L"--accept-source-agreements --accept-package-agreements --disable-interactivity";
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(NULL, &cmd[0], NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi))
        return false;
    DWORD wait = WaitForSingleObject(pi.hProcess, 5 * 60 * 1000);
    if (wait != WAIT_OBJECT_0)
    {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 1000);
    }
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code == 0;
}

struct SetupArgs { HWND hwnd; };

static DWORD WINAPI SetupThreadProc(LPVOID param)
{
    SetupArgs* a = (SetupArgs*)param;
    bool installed = IsPhotosInstalled();
    bool justInstalled = false;
#ifdef PTAS_TEST_FORCE_SETUP
    installed = false;
#endif
    if (!installed)
    {
        PostMessageW(a->hwnd, WM_SETUP_PHASE, 1, 0);
#ifdef PTAS_TEST_FORCE_SETUP
        Sleep(3000);
        installed = true;
#else
        RunWingetPhotos();
        installed = IsPhotosInstalled();
#endif
        justInstalled = installed;
        PostMessageW(a->hwnd, WM_SETUP_PHASE, 2, 0);
    }
    PostMessageW(a->hwnd, WM_SETUP_DONE, installed ? (justInstalled ? 2 : 1) : 0, 0);
    delete a;
    return 0;
}

static void DoneSetText(const std::wstring& text)
{
    if (g_doneText) SetWindowTextW(g_doneText, text.c_str());
}

// Once the progress bar is hidden, shrink to just the text area so "Done."
// does not sit above a large empty gap. Keeps the window centered.
static void ShrinkDoneWindow(HWND h)
{
    int dpi = GetSystemDpi();
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    RECT wr = { 0, 0, ScaleDpi(320, dpi), ScaleDpi(64, dpi) };
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    int nw = wr.right - wr.left;
    int nh = wr.bottom - wr.top;
    RECT cur;
    if (!GetWindowRect(h, &cur)) return;
    int cw = cur.right - cur.left;
    int ch = cur.bottom - cur.top;
    if (cw == nw && ch == nh) return;
    int nx = cur.left + (cw - nw) / 2;
    int ny = cur.top + (ch - nh) / 2;
    SetWindowPos(h, NULL, nx, ny, nw, nh, SWP_NOZORDER | SWP_NOACTIVATE);
}

static LRESULT CALLBACK DoneWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_CREATE:
        {
            int dpi = GetSystemDpi();
            // 292x44 px holds two wrapped lines at 14 px: the failure and
            // default-app messages are longer than one line.
            g_doneText = CreateWindowExW(0, L"STATIC", UiText(UI_CHECKING_PHOTOS),
                WS_CHILD | WS_VISIBLE | SS_LEFT,
                ScaleDpi(14, dpi), ScaleDpi(10, dpi), ScaleDpi(292, dpi), ScaleDpi(44, dpi),
                h, (HMENU)100, NULL, NULL);
            g_doneProgress = CreateWindowExW(0, PROGRESS_CLASSW, NULL,
                WS_CHILD, ScaleDpi(14, dpi), ScaleDpi(58, dpi), ScaleDpi(292, dpi), ScaleDpi(16, dpi),
                h, (HMENU)101, NULL, NULL);
            if (g_doneFont)
            {
                if (g_doneText) SendMessageW(g_doneText, WM_SETFONT, (WPARAM)g_doneFont, TRUE);
                if (g_doneProgress) SendMessageW(g_doneProgress, WM_SETFONT, (WPARAM)g_doneFont, TRUE);
            }
            SetTimer(h, TIMER_DONE_FRONT, 250, NULL);
            SetupArgs* args = new SetupArgs();
            args->hwnd = h;
            HANDLE th = CreateThread(NULL, 0, SetupThreadProc, args, 0, NULL);
            if (th) CloseHandle(th);
            else
            {
                delete args;
                LogLine(L"Could not start the setup check thread");
                PostMessageW(h, WM_SETUP_DONE, 0, 0);
            }
        }
        return 0;
    case WM_SETUP_PHASE:
        if (wp == 1)
        {
            LogLine(L"Photos not found: installing Microsoft Photos with winget");
            DoneSetText(UiText(UI_INSTALLING_PHOTOS));
            ShowWindow(g_doneProgress, SW_SHOW);
            SendMessageW(g_doneProgress, PBM_SETMARQUEE, TRUE, 30);
        }
        else if (wp == 2)
        {
            DoneSetText(UiText(UI_FINISHING_UP));
        }
        return 0;
    case WM_SETUP_DONE:
        {
            SendMessageW(g_doneProgress, PBM_SETMARQUEE, FALSE, 0);
            ShowWindow(g_doneProgress, SW_HIDE);
            ShrinkDoneWindow(h);
            if (wp == 0)
            {
                LogLine(L"Could not install Microsoft Photos automatically");
                DoneSetText(UiText(UI_INSTALL_FAILED));
                SetTimer(h, TIMER_DONE, 12000, NULL);
            }
            else if (wp == 1)
            {
                DoneSetText(UiText(UI_DONE));
                SetTimer(h, TIMER_DONE, 5000, NULL);
            }
            else
            {
                LogLine(L"Microsoft Photos installed - opening Default apps");
                DoneSetText(UiText(UI_SET_DEFAULT_APP));
                SetTimer(h, TIMER_DONE, 8000, NULL);
                ShellExecuteW(NULL, L"open", L"ms-settings:defaultapps", NULL, NULL, SW_SHOWNORMAL);
            }
        }
        return 0;
    case WM_TIMER:
        if (wp == TIMER_DONE)
        {
            KillTimer(h, TIMER_DONE);
            DestroyWindow(h);
        }
        else if (wp == TIMER_DONE_FRONT)
        {
            // Retry bringing it to the front for ~2 s: the first attempt can
            // lose the foreground race right after process start.
            if (GetForegroundWindow() == h || ++g_doneFrontTries > 8)
                KillTimer(h, TIMER_DONE_FRONT);
            else
                BringToFront(h);
        }
        return 0;
    case WM_CTLCOLORSTATIC:
        SetBkColor((HDC)wp, GetSysColor(COLOR_WINDOW));
        SetBkMode((HDC)wp, TRANSPARENT);
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        g_done = NULL;
        g_doneText = NULL;
        g_doneProgress = NULL;
        if (g_doneStandalone) PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void RegisterDoneClass(HINSTANCE hInst)
{
    static bool registered = false;
    if (registered) return;
    registered = true;
    WNDCLASSEXW dc;
    ZeroMemory(&dc, sizeof(dc));
    dc.cbSize = sizeof(dc);
    dc.lpfnWndProc = DoneWndProc;
    dc.hInstance = hInst;
    dc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    dc.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    dc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    dc.lpszClassName = L"PhotosTrimAutoSaverDone";
    RegisterClassExW(&dc);
}

// Small topmost window titled like the program: checks/installs Microsoft
// Photos, then shows "Done." and closes itself.
// standalone=true runs it as the only window (second instance), otherwise it
// lives alongside the helper until it auto-closes.
static HWND CreateDonePopup(HINSTANCE hInst, bool standalone)
{
    g_doneStandalone = standalone;
    int dpi = GetSystemDpi();
    if (!g_doneFont)
        g_doneFont = CreateFontW(-ScaleDpi(14, dpi), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    RECT wr = { 0, 0, ScaleDpi(320, dpi), ScaleDpi(96, dpi) }; // 14 px margins around 292 px controls
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    int w = wr.right - wr.left;
    int hgt = wr.bottom - wr.top;
    // Center on the work area of the monitor under the cursor (multi-monitor safe).
    POINT pt;
    GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    RECT work;
    if (mon && GetMonitorInfoW(mon, &mi))
    {
        work = mi.rcWork;
    }
    else
    {
        work.left = 0; work.top = 0;
        work.right = GetSystemMetrics(SM_CXSCREEN);
        work.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    int x = work.left + (work.right - work.left - w) / 2;
    int y = work.top + (work.bottom - work.top - hgt) / 2;
    g_doneFrontTries = 0;
    g_done = CreateWindowExW(WS_EX_TOPMOST, L"PhotosTrimAutoSaverDone", L"PhotosTrimAutoSaver",
        style, x, y, w, hgt, NULL, NULL, hInst, NULL);
    if (!g_done) return NULL;
    ShowWindow(g_done, SW_SHOW);
    BringToFront(g_done);
    return g_done;
}

static bool HasSilentArg()
{
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool silent = false;
    for (int i = 1; i < argc; i++)
        if (_wcsicmp(argv[i], L"--silent") == 0) silent = true;
    if (argv) LocalFree(argv);
    return silent;
}

// Manual launch: make it "install and forget". Copies itself to a stable
// per-user location and (re)registers the logon task, so the helper is already
// running after every reboot without the user doing anything.
static std::wstring CurrentUserAccount()
{
    wchar_t domain[256] = L"";
    wchar_t user[256] = L"";
    GetEnvironmentVariableW(L"USERDOMAIN", domain, 256);
    GetEnvironmentVariableW(L"USERNAME", user, 256);
    if (!domain[0] || !user[0]) return L"";
    return std::wstring(domain) + L"\\" + user;
}

static bool RegisterLogonTask(const std::wstring& exePath)
{
    bool ok = false;
    HRESULT hrInit = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    bool needUninit = SUCCEEDED(hrInit);

    ITaskService* service = NULL;
    HRESULT hr = CoCreateInstance(__uuidof(TaskScheduler), NULL, CLSCTX_INPROC_SERVER,
        __uuidof(ITaskService), (void**)&service);
    if (SUCCEEDED(hr) && service)
    {
        VARIANT empty;
        VariantInit(&empty);
        hr = service->Connect(empty, empty, empty, empty);
        if (SUCCEEDED(hr))
        {
            ITaskFolder* root = NULL;
            hr = service->GetFolder(_bstr_t(L"\\"), &root);
            if (SUCCEEDED(hr) && root)
            {
                root->DeleteTask(_bstr_t(L"PhotosTrimAutoSaver"), 0);

                ITaskDefinition* task = NULL;
                hr = service->NewTask(0, &task);
                if (SUCCEEDED(hr) && task)
                {
                    IRegistrationInfo* regInfo = NULL;
                    if (SUCCEEDED(task->get_RegistrationInfo(&regInfo)) && regInfo)
                    {
                        regInfo->put_Author(_bstr_t(L"PhotosTrimAutoSaver"));
                        regInfo->put_Description(_bstr_t(UiText(UI_TASK_DESCRIPTION)));
                        regInfo->Release();
                    }
                    IPrincipal* principal = NULL;
                    if (SUCCEEDED(task->get_Principal(&principal)) && principal)
                    {
                        principal->put_LogonType(TASK_LOGON_INTERACTIVE_TOKEN);
                        principal->put_RunLevel(TASK_RUNLEVEL_LUA);
                        principal->Release();
                    }
                    ITaskSettings* settings = NULL;
                    if (SUCCEEDED(task->get_Settings(&settings)) && settings)
                    {
                        settings->put_MultipleInstances(TASK_INSTANCES_IGNORE_NEW);
                        settings->put_ExecutionTimeLimit(_bstr_t(L"PT0S"));
                        settings->put_StartWhenAvailable(VARIANT_TRUE);
                        settings->put_DisallowStartIfOnBatteries(VARIANT_FALSE);
                        settings->put_StopIfGoingOnBatteries(VARIANT_FALSE);
                        settings->put_RestartCount(3);
                        settings->put_RestartInterval(_bstr_t(L"PT1M"));
                        settings->Release();
                    }
                    ITriggerCollection* triggers = NULL;
                    if (SUCCEEDED(task->get_Triggers(&triggers)) && triggers)
                    {
                        ITrigger* trigger = NULL;
                        if (SUCCEEDED(triggers->Create(TASK_TRIGGER_LOGON, &trigger)) && trigger)
                        {
                            ILogonTrigger* logon = NULL;
                            if (SUCCEEDED(trigger->QueryInterface(__uuidof(ILogonTrigger), (void**)&logon)) && logon)
                            {
                                std::wstring acct = CurrentUserAccount();
                                if (!acct.empty()) logon->put_UserId(_bstr_t(acct.c_str()));
                                logon->Release();
                            }
                            trigger->Release();
                        }
                        triggers->Release();
                    }
                    IActionCollection* actions = NULL;
                    if (SUCCEEDED(task->get_Actions(&actions)) && actions)
                    {
                        IAction* action = NULL;
                        if (SUCCEEDED(actions->Create(TASK_ACTION_EXEC, &action)) && action)
                        {
                            IExecAction* exec = NULL;
                            if (SUCCEEDED(action->QueryInterface(__uuidof(IExecAction), (void**)&exec)) && exec)
                            {
                                exec->put_Path(_bstr_t(exePath.c_str()));
                                exec->put_Arguments(_bstr_t(L"--silent"));
                                exec->Release();
                            }
                            action->Release();
                        }
                        actions->Release();
                    }
                    IRegisteredTask* registered = NULL;
                    VARIANT empty2;
                    VariantInit(&empty2);
                    hr = root->RegisterTaskDefinition(_bstr_t(L"PhotosTrimAutoSaver"), task,
                        TASK_CREATE_OR_UPDATE, empty2, empty2, TASK_LOGON_INTERACTIVE_TOKEN, empty2, &registered);
                    ok = SUCCEEDED(hr);
                    if (registered) registered->Release();
                    task->Release();
                }
                root->Release();
            }
        }
        service->Release();
    }
    if (needUninit) CoUninitialize();
    return ok;
}

static void SelfInstall()
{
    wchar_t selfPath[1024] = L"";
    if (!GetModuleFileNameW(NULL, selfPath, 1024)) return;
    wchar_t localBuf[1024] = L"";
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", localBuf, 1024)) return;

    std::wstring dir = std::wstring(localBuf) + L"\\PhotosTrimAutoSaver";
    std::wstring installed = dir + L"\\PhotosTrimAutoSaver.exe";
    CreateDirectoryW(dir.c_str(), NULL);
    if (_wcsicmp(selfPath, installed.c_str()) != 0)
    {
        // Copy can fail if the installed copy is already running (image locked);
        // keep pointing the task at the installed copy in that case.
        if (!CopyFileW(selfPath, installed.c_str(), FALSE) && !FileExistsW(installed))
            installed = selfPath;
    }

    bool ok = RegisterLogonTask(installed);
    LogLine(std::wstring(L"Self-install: logon task -> ") + installed + (ok ? L" (ok)" : L" (FAILED)"));
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int)
{
    EnableDpiAwareness();
    InitLocalization();
    // Common Controls v6 (manifest dependency): themed controls and marquee.
    INITCOMMONCONTROLSEX icc;
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icc);
    bool silent = HasSilentArg();

    // Paths first: both the helper and a manual launch may write to the log.
    wchar_t localBuf[1024];
    localBuf[0] = L'\0';
    GetEnvironmentVariableW(L"LOCALAPPDATA", localBuf, 1024);
    std::wstring logDir = std::wstring(localBuf) + L"\\PhotosTrimAutoSaver";
    CreateDirectoryW(logDir.c_str(), NULL);
    g_logPath = logDir + L"\\log.txt";
    g_pausePath = logDir + L"\\paused";

    InitializeCriticalSection(&g_logCs);
    InitializeCriticalSection(&g_indexCs);
    InitializeCriticalSection(&g_cacheCs);

    HANDLE mutex = CreateMutexW(NULL, TRUE, L"PhotosTrimAutoSaver_SingleInstance_v1");
    bool alreadyRunning = mutex && GetLastError() == ERROR_ALREADY_EXISTS;

    if (!silent)
    {
        // Manual launch (e.g. freshly downloaded): install for this user,
        // register the logon task, then show "Done." in front of everything.
#ifndef PTAS_TEST_FORCE_SETUP
        SelfInstall();
#endif
        RegisterDoneClass(hInst);
    }

    if (alreadyRunning)
    {
        CloseHandle(mutex);
        if (!silent && CreateDonePopup(hInst, true))
        {
            MSG msg;
            while (GetMessageW(&msg, NULL, 0, 0))
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        return 0;
    }

    LogLine(L"Started");

    InitRootsAndExts();
    FindFfprobe(); // resolve once (thread-safe after this)
    ULONGLONG t0 = GetTickCount64();
    {
        auto index = BuildIndex();
        EnterCriticalSection(&g_indexCs);
        g_index.swap(index);
        g_lastScanTick = GetTickCount64();
        int count = (int)g_index.size();
        LeaveCriticalSection(&g_indexCs);
        wchar_t buf[128];
        swprintf_s(buf, L"Indexed %d video files in %I64u ms", count, GetTickCount64() - t0);
        LogLine(buf);
    }

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"PhotosTrimAutoSaverMain";
    RegisterClassExW(&wc);

    g_main = CreateWindowExW(0, wc.lpszClassName, L"PhotosTrimAutoSaver", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, hInst, NULL);
    if (!g_main)
    {
        if (mutex) CloseHandle(mutex);
        return 1;
    }

    WNDCLASSEXW oc;
    ZeroMemory(&oc, sizeof(oc));
    oc.cbSize = sizeof(oc);
    oc.lpfnWndProc = OverlayWndProc;
    oc.hInstance = hInst;
    oc.lpszClassName = L"PhotosTrimAutoSaverOverlay";
    RegisterClassExW(&oc);

    int dpi = GetSystemDpi();
    g_overlayFont = CreateFontW(-ScaleDpi(15, dpi), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_overlayBrush = CreateSolidBrush(RGB(0, 150, 0));
    g_overlay = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        oc.lpszClassName, L"", WS_POPUP, 0, 0, ScaleDpi(260, dpi), ScaleDpi(36, dpi), NULL, NULL, hInst, NULL);
    if (g_overlay) SetLayeredWindowAttributes(g_overlay, 0, 224, LWA_ALPHA);

    g_lastPeriodicTick = GetTickCount64();
    SetTimer(g_main, TIMER_TICK, 50, NULL);
    if (!silent) CreateDonePopup(hInst, false);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0))
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    KillTimer(g_main, TIMER_TICK);
    if (g_overlay) DestroyWindow(g_overlay);
    if (g_overlayFont) DeleteObject(g_overlayFont);
    if (g_overlayBrush) DeleteObject(g_overlayBrush);
    if (g_doneFont) DeleteObject(g_doneFont);
    ReleaseElement(g_overlayState.Root);
    ReleaseElement(g_overlayState.Left);
    ReleaseElement(g_overlayState.Right);
    if (g_uia) { g_uia->Release(); g_uia = NULL; }
    if (g_comInit) OleUninitialize();
    if (mutex) CloseHandle(mutex);
    // Background probe/index threads may still be running. ExitProcess stops
    // them without running static destructors they could race with; the
    // critical sections are intentionally never deleted.
    ExitProcess((UINT)msg.wParam);
}


