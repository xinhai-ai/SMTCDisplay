// VolumeCap - 轻量级 Windows 主音量硬上限守护托盘工具
// 原理：监听 IAudioEndpointVolumeCallback + IMMNotificationClient，
// 音量 <= 上限时完全不干预（绝不忽大忽小）；一旦超过上限毫秒级拉回上限。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <shellapi.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")

namespace
{
    constexpr wchar_t kAppName[] = L"VolumeCap";
    constexpr wchar_t kWndClass[] = L"VolumeCapHiddenWindowClass";
    constexpr wchar_t kMutexName[] = L"Local\\VolumeCap_SingleInstance_Mutex";
    constexpr wchar_t kRunRegKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

    constexpr UINT kTrayIconId = 1;
    constexpr UINT WM_APP_TRAY = WM_APP + 1;
    constexpr UINT WM_APP_CLAMP = WM_APP + 2;
    constexpr UINT WM_APP_DEVICE_CHANGED = WM_APP + 3;
    constexpr UINT_PTR kWatchdogTimerId = 1001;

    constexpr UINT IDM_TOGGLE = 2001;
    constexpr UINT IDM_CUSTOM = 2002;
    constexpr UINT IDM_AUTOSTART = 2003;
    constexpr UINT IDM_EXIT = 2004;
    constexpr UINT IDM_SET_AS_DEFAULT = 2005;
    constexpr UINT IDM_PRESET_BASE = 2100; // 2100 + percent (20..80)

    // 专属 EventContext GUID，用于在回调中识别“本程序主动回拉”的事件，避免递归
    constexpr GUID kSelfEventContext =
        { 0x8f3a1c2d, 0x4b5e, 0x49a7, { 0x91, 0x62, 0x3e, 0x58, 0x7a, 0x1c, 0x44, 0x09 } };

    template <typename T>
    void SafeRelease(T*& p)
    {
        if (p)
        {
            p->Release();
            p = nullptr;
        }
    }

    int ClampPercent(int pct)
    {
        if (pct < 5) return 5;
        if (pct > 100) return 100;
        return pct;
    }

    std::wstring GetExePath()
    {
        wchar_t buf[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, buf, MAX_PATH);
        return buf;
    }

    std::wstring GetIniPath()
    {
        std::wstring exe = GetExePath();
        size_t dot = exe.find_last_of(L'.');
        if (dot != std::wstring::npos)
            return exe.substr(0, dot) + L".ini";
        return exe + L".ini";
    }

    std::wstring MakeDeviceSection(const std::wstring& device_id)
    {
        std::wstring sec = L"device:";
        sec.reserve(sec.size() + device_id.size());
        for (wchar_t ch : device_id)
        {
            if (ch == L'[' || ch == L']' || ch == L'\r' || ch == L'\n')
                sec.push_back(L'_');
            else
                sec.push_back(ch);
        }
        return sec;
    }

    std::string WideToUtf8(const std::wstring& w)
    {
        if (w.empty())
            return {};
        int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
            nullptr, 0, nullptr, nullptr);
        if (len <= 0)
            return {};
        std::string out(static_cast<size_t>(len), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
            out.data(), len, nullptr, nullptr);
        return out;
    }

    std::wstring DecodeTextToWide(const std::string& raw, bool& out_was_utf8)
    {
        out_was_utf8 = true;
        if (raw.empty())
            return {};

        // UTF-16LE BOM
        if (raw.size() >= 2 &&
            static_cast<unsigned char>(raw[0]) == 0xFF &&
            static_cast<unsigned char>(raw[1]) == 0xFE)
        {
            out_was_utf8 = false;
            const size_t wlen = (raw.size() - 2) / 2;
            std::wstring w(wlen, L'\0');
            if (wlen > 0)
                memcpy(w.data(), raw.data() + 2, wlen * sizeof(wchar_t));
            return w;
        }

        size_t offset = 0;
        if (raw.size() >= 3 &&
            static_cast<unsigned char>(raw[0]) == 0xEF &&
            static_cast<unsigned char>(raw[1]) == 0xBB &&
            static_cast<unsigned char>(raw[2]) == 0xBF)
        {
            offset = 3;
        }

        const char* data = raw.data() + offset;
        const int sz = static_cast<int>(raw.size() - offset);
        if (sz <= 0)
            return {};

        // 优先按严格 UTF-8 解码；若旧配置为系统 ANSI/GBK 则回退 CP_ACP 兼容读取
        int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, sz, nullptr, 0);
        if (len > 0)
        {
            std::wstring out(static_cast<size_t>(len), L'\0');
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, sz, out.data(), len);
            return out;
        }

        out_was_utf8 = false;
        len = MultiByteToWideChar(CP_ACP, 0, data, sz, nullptr, 0);
        if (len <= 0)
            return {};
        std::wstring out(static_cast<size_t>(len), L'\0');
        MultiByteToWideChar(CP_ACP, 0, data, sz, out.data(), len);
        return out;
    }

    std::wstring TrimWide(const std::wstring& s)
    {
        size_t b = 0;
        while (b < s.size() && (s[b] == L' ' || s[b] == L'\t' || s[b] == L'\r' || s[b] == L'\n'))
            ++b;
        size_t e = s.size();
        while (e > b && (s[e - 1] == L' ' || s[e - 1] == L'\t' || s[e - 1] == L'\r' || s[e - 1] == L'\n'))
            --e;
        return s.substr(b, e - b);
    }

    // 轻量 UTF-8 INI 读写器（替代系统 ANSI 的 WritePrivateProfileStringW）
    class Utf8Ini
    {
    public:
        bool Load(const std::wstring& path, bool& out_was_utf8)
        {
            m_sections.clear();
            out_was_utf8 = true;

            HANDLE hFile = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hFile == INVALID_HANDLE_VALUE)
                return false;

            LARGE_INTEGER fileSize{};
            std::string raw;
            if (GetFileSizeEx(hFile, &fileSize) && fileSize.QuadPart > 0 && fileSize.QuadPart <= 4 * 1024 * 1024)
            {
                raw.resize(static_cast<size_t>(fileSize.QuadPart));
                DWORD read = 0;
                if (!ReadFile(hFile, raw.data(), static_cast<DWORD>(raw.size()), &read, nullptr))
                    raw.clear();
                else
                    raw.resize(read);
            }
            CloseHandle(hFile);

            const std::wstring text = DecodeTextToWide(raw, out_was_utf8);
            std::wstring cur_sec;
            size_t pos = 0;
            while (pos < text.size())
            {
                size_t nl = text.find(L'\n', pos);
                std::wstring line = (nl == std::wstring::npos)
                    ? text.substr(pos)
                    : text.substr(pos, nl - pos);
                pos = (nl == std::wstring::npos) ? text.size() : (nl + 1);

                line = TrimWide(line);
                if (line.empty() || line[0] == L';' || line[0] == L'#')
                    continue;

                if (line.front() == L'[' && line.back() == L']' && line.size() >= 2)
                {
                    cur_sec = TrimWide(line.substr(1, line.size() - 2));
                    continue;
                }

                size_t eq = line.find(L'=');
                if (eq == std::wstring::npos || cur_sec.empty())
                    continue;

                std::wstring key = TrimWide(line.substr(0, eq));
                std::wstring val = TrimWide(line.substr(eq + 1));
                if (!key.empty())
                    m_sections[cur_sec][key] = std::move(val);
            }
            return true;
        }

        int GetInt(const std::wstring& sec, const std::wstring& key, int fallback) const
        {
            auto sit = m_sections.find(sec);
            if (sit == m_sections.end())
                return fallback;
            auto kit = sit->second.find(key);
            if (kit == sit->second.end() || kit->second.empty())
                return fallback;
            return _wtoi(kit->second.c_str());
        }

        void SetString(const std::wstring& sec, const std::wstring& key, const std::wstring& val)
        {
            if (sec.empty() || key.empty())
                return;
            m_sections[sec][key] = val;
        }

        void SetInt(const std::wstring& sec, const std::wstring& key, int val)
        {
            SetString(sec, key, std::to_wstring(val));
        }

        bool Save(const std::wstring& path) const
        {
            std::wstring content;
            // 优先输出 [default]，其余按段名排序输出
            auto write_section = [&](const std::wstring& sec_name, const std::map<std::wstring, std::wstring>& kv) {
                content += L"[" + sec_name + L"]\r\n";
                for (auto const& pair : kv)
                    content += pair.first + L"=" + pair.second + L"\r\n";
                content += L"\r\n";
            };

            auto def_it = m_sections.find(L"default");
            if (def_it != m_sections.end())
                write_section(def_it->first, def_it->second);
            for (auto const& sec : m_sections)
            {
                if (sec.first == L"default")
                    continue;
                write_section(sec.first, sec.second);
            }

            const std::string utf8 = WideToUtf8(content);
            const std::wstring tmp_path = path + L".tmp";

            HANDLE hFile = CreateFileW(tmp_path.c_str(), GENERIC_WRITE, 0, nullptr,
                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hFile == INVALID_HANDLE_VALUE)
                return false;

            bool ok = true;
            if (!utf8.empty())
            {
                DWORD written = 0;
                ok = WriteFile(hFile, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr)
                    && (written == utf8.size());
            }
            CloseHandle(hFile);

            if (!ok)
            {
                DeleteFileW(tmp_path.c_str());
                return false;
            }
            return MoveFileExW(tmp_path.c_str(), path.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
        }

    private:
        std::map<std::wstring, std::map<std::wstring, std::wstring>> m_sections;
    };

    bool IsAutoStartEnabled()
    {
        HKEY hKey = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS)
            return false;
        wchar_t val[MAX_PATH * 2] = {};
        DWORD size = sizeof(val);
        DWORD type = 0;
        bool ok = (RegQueryValueExW(hKey, kAppName, nullptr, &type,
            reinterpret_cast<LPBYTE>(val), &size) == ERROR_SUCCESS) && (type == REG_SZ);
        RegCloseKey(hKey);
        return ok;
    }

    bool SetAutoStart(bool enable)
    {
        HKEY hKey = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegKey, 0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS)
            return false;

        LSTATUS st = ERROR_SUCCESS;
        if (enable)
        {
            std::wstring cmd = L"\"" + GetExePath() + L"\"";
            st = RegSetValueExW(hKey, kAppName, 0, REG_SZ,
                reinterpret_cast<const BYTE*>(cmd.c_str()),
                static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
        }
        else
        {
            st = RegDeleteValueW(hKey, kAppName);
            if (st == ERROR_FILE_NOT_FOUND)
                st = ERROR_SUCCESS;
        }
        RegCloseKey(hKey);
        return st == ERROR_SUCCESS;
    }

    // 绘制带当前上限数字的简洁托盘图标（无需外部 .ico 资源）
    HICON CreateBadgeIcon(int max_percent, bool enabled)
    {
        const int sz = GetSystemMetrics(SM_CXSMICON) > 0 ? GetSystemMetrics(SM_CXSMICON) : 16;
        const int size = (sz >= 16 && sz <= 64) ? sz : 16;

        BITMAPV5HEADER bi{};
        bi.bV5Size = sizeof(bi);
        bi.bV5Width = size;
        bi.bV5Height = -size; // top-down
        bi.bV5Planes = 1;
        bi.bV5BitCount = 32;
        bi.bV5Compression = BI_BITFIELDS;
        bi.bV5RedMask = 0x00FF0000;
        bi.bV5GreenMask = 0x0000FF00;
        bi.bV5BlueMask = 0x000000FF;
        bi.bV5AlphaMask = 0xFF000000;

        void* bits = nullptr;
        HDC screen = GetDC(nullptr);
        HBITMAP hColor = CreateDIBSection(screen, reinterpret_cast<BITMAPINFO*>(&bi),
            DIB_RGB_COLORS, &bits, nullptr, 0);
        HBITMAP hMask = CreateBitmap(size, size, 1, 1, nullptr);

        if (!hColor || !hMask || !bits)
        {
            if (hColor) DeleteObject(hColor);
            if (hMask) DeleteObject(hMask);
            if (screen) ReleaseDC(nullptr, screen);
            return LoadIconW(nullptr, IDI_APPLICATION);
        }

        HDC memDC = CreateCompatibleDC(screen);
        HGDIOBJ oldBmp = SelectObject(memDC, hColor);

        // 圆角实心徽章背景：开启为青绿色，暂停为灰色
        const COLORREF bg = enabled ? RGB(16, 137, 110) : RGB(110, 110, 110);
        const COLORREF border = enabled ? RGB(34, 197, 160) : RGB(150, 150, 150);

        HBRUSH hBrush = CreateSolidBrush(bg);
        HPEN hPen = CreatePen(PS_SOLID, 1, border);
        HGDIOBJ oldBrush = SelectObject(memDC, hBrush);
        HGDIOBJ oldPen = SelectObject(memDC, hPen);

        RECT full{ 0, 0, size, size };
        FillRect(memDC, &full, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        RoundRect(memDC, 0, 0, size, size, size / 3, size / 3);

        // 在徽章中绘制数字（如 "40" 或 "99"）
        wchar_t txt[8];
        if (max_percent >= 100)
            wcscpy_s(txt, L"MAX");
        else
            swprintf_s(txt, L"%d", max_percent);

        LOGFONTW lf{};
        lf.lfHeight = -(max_percent >= 100 ? (size * 42 / 100) : (size * 62 / 100));
        lf.lfWeight = FW_BOLD;
        lf.lfQuality = CLEARTYPE_QUALITY;
        wcscpy_s(lf.lfFaceName, L"Segoe UI");
        HFONT hFont = CreateFontIndirectW(&lf);
        HGDIOBJ oldFont = SelectObject(memDC, hFont);

        SetBkMode(memDC, TRANSPARENT);
        SetTextColor(memDC, RGB(255, 255, 255));
        DrawTextW(memDC, txt, -1, &full, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        SelectObject(memDC, oldFont);
        SelectObject(memDC, oldPen);
        SelectObject(memDC, oldBrush);
        DeleteObject(hFont);
        DeleteObject(hPen);
        DeleteObject(hBrush);

        // GDI 绘制后将非纯黑圆角区域 alpha 置为 255，四角保持透明
        DWORD* px = static_cast<DWORD*>(bits);
        for (int y = 0; y < size; ++y)
        {
            for (int x = 0; x < size; ++x)
            {
                DWORD& p = px[y * size + x];
                if ((p & 0x00FFFFFF) != 0)
                    p |= 0xFF000000;
                else
                    p = 0x00000000;
            }
        }

        SelectObject(memDC, oldBmp);
        DeleteDC(memDC);
        if (screen) ReleaseDC(nullptr, screen);

        ICONINFO ii{};
        ii.fIcon = TRUE;
        ii.hbmColor = hColor;
        ii.hbmMask = hMask;
        HICON hIcon = CreateIconIndirect(&ii);

        DeleteObject(hColor);
        DeleteObject(hMask);
        return hIcon ? hIcon : LoadIconW(nullptr, IDI_APPLICATION);
    }

    // COM 回调：监听当前默认设备的主音量变化（运行在 RPC 线程，仅 PostMessage，绝不阻塞）
    class VolumeCallback final : public IAudioEndpointVolumeCallback
    {
    public:
        VolumeCallback(HWND hwnd, std::atomic<int>& max_pct, std::atomic<bool>& enabled)
            : m_hwnd(hwnd), m_max_pct(max_pct), m_enabled(enabled) {}

        ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(++m_ref); }
        ULONG STDMETHODCALLTYPE Release() override
        {
            LONG r = --m_ref;
            if (r == 0)
                delete this;
            return static_cast<ULONG>(r);
        }
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
        {
            if (!ppv) return E_POINTER;
            if (riid == __uuidof(IUnknown) || riid == __uuidof(IAudioEndpointVolumeCallback))
            {
                *ppv = static_cast<IAudioEndpointVolumeCallback*>(this);
                AddRef();
                return S_OK;
            }
            *ppv = nullptr;
            return E_NOINTERFACE;
        }

        HRESULT STDMETHODCALLTYPE OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA pNotify) override
        {
            if (!pNotify || !m_enabled.load(std::memory_order_acquire))
                return S_OK;
            if (IsEqualGUID(pNotify->guidEventContext, kSelfEventContext))
                return S_OK;

            const float limit = static_cast<float>(m_max_pct.load(std::memory_order_acquire)) / 100.0f;
            if (pNotify->fMasterVolume > limit + 0.002f)
            {
                PostMessageW(m_hwnd, WM_APP_CLAMP, 0, 0);
            }
            return S_OK;
        }

    private:
        std::atomic<LONG> m_ref{ 1 };
        HWND m_hwnd;
        std::atomic<int>& m_max_pct;
        std::atomic<bool>& m_enabled;
    };

    // COM 回调：监听默认音频输出设备切换（插拔耳机、切蓝牙自动重绑）
    class DeviceNotificationClient final : public IMMNotificationClient
    {
    public:
        explicit DeviceNotificationClient(HWND hwnd) : m_hwnd(hwnd) {}

        ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(++m_ref); }
        ULONG STDMETHODCALLTYPE Release() override
        {
            LONG r = --m_ref;
            if (r == 0)
                delete this;
            return static_cast<ULONG>(r);
        }
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
        {
            if (!ppv) return E_POINTER;
            if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient))
            {
                *ppv = static_cast<IMMNotificationClient*>(this);
                AddRef();
                return S_OK;
            }
            *ppv = nullptr;
            return E_NOINTERFACE;
        }

        HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override
        {
            if (flow == eRender && (role == eConsole || role == eMultimedia))
                PostMessageW(m_hwnd, WM_APP_DEVICE_CHANGED, 0, 0);
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
        HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
        HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
        HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

    private:
        std::atomic<LONG> m_ref{ 1 };
        HWND m_hwnd;
    };

    // 轻量自定义上限输入弹窗（纯代码 Win32 窗口，不依赖 .rc 资源）
    struct CustomDlgResult
    {
        bool ok = false;
        int value = 40;
    };

    int ShowCustomPercentDialog(HWND parent, int current_pct)
    {
        struct State
        {
            HWND hEdit = nullptr;
            bool done = false;
            bool ok = false;
            int value = 40;
        };
        State st;
        st.value = current_pct;

        static bool registered = false;
        constexpr wchar_t kDlgClass[] = L"VolumeCapCustomInputWnd";
        if (!registered)
        {
            WNDCLASSW wc{};
            wc.lpfnWndProc = [](HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) -> LRESULT {
                State* s = reinterpret_cast<State*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));
                switch (msg)
                {
                case WM_CREATE:
                {
                    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
                    s = reinterpret_cast<State*>(cs->lpCreateParams);
                    SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(s));

                    HFONT hFont = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
                    HWND hLbl = CreateWindowW(L"STATIC", L"输入允许的最大音量百分比 (5 - 100)：",
                        WS_CHILD | WS_VISIBLE, 16, 16, 236, 20, hWnd, nullptr, nullptr, nullptr);
                    SendMessageW(hLbl, WM_SETFONT, reinterpret_cast<WPARAM>(hFont), TRUE);

                    wchar_t initBuf[16];
                    swprintf_s(initBuf, L"%d", s->value);
                    s->hEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", initBuf,
                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_NUMBER | ES_AUTOHSCROLL,
                        16, 42, 100, 24, hWnd, reinterpret_cast<HMENU>(101), nullptr, nullptr);
                    SendMessageW(s->hEdit, WM_SETFONT, reinterpret_cast<WPARAM>(hFont), TRUE);

                    HWND hPct = CreateWindowW(L"STATIC", L"%",
                        WS_CHILD | WS_VISIBLE, 122, 46, 20, 20, hWnd, nullptr, nullptr, nullptr);
                    SendMessageW(hPct, WM_SETFONT, reinterpret_cast<WPARAM>(hFont), TRUE);

                    HWND hOk = CreateWindowW(L"BUTTON", L"确定",
                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                        96, 82, 72, 26, hWnd, reinterpret_cast<HMENU>(IDOK), nullptr, nullptr);
                    SendMessageW(hOk, WM_SETFONT, reinterpret_cast<WPARAM>(hFont), TRUE);

                    HWND hCancel = CreateWindowW(L"BUTTON", L"取消",
                        WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                        178, 82, 72, 26, hWnd, reinterpret_cast<HMENU>(IDCANCEL), nullptr, nullptr);
                    SendMessageW(hCancel, WM_SETFONT, reinterpret_cast<WPARAM>(hFont), TRUE);

                    SetFocus(s->hEdit);
                    SendMessageW(s->hEdit, EM_SETSEL, 0, -1);
                    return 0;
                }
                case WM_COMMAND:
                    if (LOWORD(wParam) == IDOK && s)
                    {
                        wchar_t buf[32] = {};
                        GetWindowTextW(s->hEdit, buf, 32);
                        int v = _wtoi(buf);
                        if (v >= 5 && v <= 100)
                        {
                            s->value = v;
                            s->ok = true;
                            s->done = true;
                            DestroyWindow(hWnd);
                        }
                        else
                        {
                            MessageBoxW(hWnd, L"请输入 5 到 100 之间的整数。", kAppName, MB_ICONWARNING);
                        }
                        return 0;
                    }
                    if (LOWORD(wParam) == IDCANCEL && s)
                    {
                        s->done = true;
                        DestroyWindow(hWnd);
                        return 0;
                    }
                    break;
                case WM_CLOSE:
                    if (s) s->done = true;
                    DestroyWindow(hWnd);
                    return 0;
                }
                return DefWindowProcW(hWnd, msg, wParam, lParam);
            };
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
            wc.lpszClassName = kDlgClass;
            RegisterClassW(&wc);
            registered = true;
        }

        const int w = 280;
        const int h = 152;
        const int sx = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
        const int sy = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;

        HWND hDlg = CreateWindowExW(WS_EX_TOPMOST | WS_EX_DLGMODALFRAME,
            kDlgClass, L"VolumeCap - 自定义音量上限",
            WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
            sx, sy, w, h, parent, nullptr, GetModuleHandleW(nullptr), &st);
        if (!hDlg)
            return -1;

        SetForegroundWindow(hDlg);
        MSG msg{};
        while (!st.done && GetMessageW(&msg, nullptr, 0, 0) > 0)
        {
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN)
            {
                SendMessageW(hDlg, WM_COMMAND, IDOK, 0);
                continue;
            }
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE)
            {
                SendMessageW(hDlg, WM_COMMAND, IDCANCEL, 0);
                continue;
            }
            if (!IsDialogMessageW(hDlg, &msg))
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        return st.ok ? st.value : -1;
    }

    class VolumeCapApp
    {
    public:
        bool Initialize(HINSTANCE hInst)
        {
            m_hInst = hInst;
            LoadConfig();

            m_msg_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");

            WNDCLASSW wc{};
            wc.lpfnWndProc = StaticWndProc;
            wc.hInstance = hInst;
            wc.lpszClassName = kWndClass;
            if (!RegisterClassW(&wc))
                return false;

            m_hwnd = CreateWindowExW(0, kWndClass, kAppName, 0,
                0, 0, 0, 0, nullptr, nullptr, hInst, this);
            if (!m_hwnd)
                return false;

            if (!InitAudio())
            {
                // 即使当前无可用音频设备也正常驻留，等插上设备或看门狗恢复
            }

            AddTrayIcon();
            SetTimer(m_hwnd, kWatchdogTimerId, 1000, nullptr);
            return true;
        }

        void Run()
        {
            MSG msg{};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0)
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }

        void Shutdown()
        {
            if (m_hwnd)
                KillTimer(m_hwnd, kWatchdogTimerId);
            RemoveTrayIcon();
            UnbindEndpoint();
            if (m_enumerator && m_dev_notify)
            {
                m_enumerator->UnregisterEndpointNotificationCallback(m_dev_notify);
            }
            SafeRelease(m_dev_notify);
            SafeRelease(m_enumerator);
            if (m_tray_icon)
            {
                DestroyIcon(m_tray_icon);
                m_tray_icon = nullptr;
            }
        }

    private:
        void LoadDefaultConfig()
        {
            const std::wstring ini_path = GetIniPath();
            bool was_utf8 = true;
            const bool existed = m_ini.Load(ini_path, was_utf8);

            int pct = m_ini.GetInt(L"default", L"max_percent", -1);
            int en = m_ini.GetInt(L"default", L"enabled", -1);
            if (pct < 0)
                pct = m_ini.GetInt(L"config", L"max_percent", 40);
            if (en < 0)
                en = m_ini.GetInt(L"config", L"enabled", 1);

            m_default_percent = ClampPercent(pct);
            m_default_enabled = (en != 0);
            m_max_percent.store(m_default_percent, std::memory_order_release);
            m_enabled.store(m_default_enabled, std::memory_order_release);

            // 若已有旧版非 UTF-8 配置文件，启动时自动无损升级为 UTF-8
            if (existed && !was_utf8)
                m_ini.Save(ini_path);
        }

        void SaveDefaultConfig()
        {
            m_ini.SetInt(L"default", L"max_percent", m_default_percent);
            m_ini.SetInt(L"default", L"enabled", m_default_enabled ? 1 : 0);
            m_ini.Save(GetIniPath());
        }

        void LoadDeviceConfig(const std::wstring& device_id)
        {
            if (device_id.empty())
            {
                m_max_percent.store(m_default_percent, std::memory_order_release);
                m_enabled.store(m_default_enabled, std::memory_order_release);
                m_device_has_custom = false;
                return;
            }

            const std::wstring sec = MakeDeviceSection(device_id);
            const int pct = m_ini.GetInt(sec, L"max_percent", -1);
            const int en = m_ini.GetInt(sec, L"enabled", -1);

            if (pct >= 0)
            {
                m_max_percent.store(ClampPercent(pct), std::memory_order_release);
                m_enabled.store(en != 0, std::memory_order_release);
                m_device_has_custom = true;
            }
            else
            {
                m_max_percent.store(m_default_percent, std::memory_order_release);
                m_enabled.store(m_default_enabled, std::memory_order_release);
                m_device_has_custom = false;
            }
        }

        void SaveCurrentDeviceConfig()
        {
            const int pct = m_max_percent.load(std::memory_order_acquire);
            const bool en = m_enabled.load(std::memory_order_acquire);

            if (!m_device_id.empty())
            {
                const std::wstring sec = MakeDeviceSection(m_device_id);
                if (!m_device_name.empty())
                    m_ini.SetString(sec, L"name", m_device_name);
                m_ini.SetInt(sec, L"max_percent", pct);
                m_ini.SetInt(sec, L"enabled", en ? 1 : 0);
                m_ini.Save(GetIniPath());
                m_device_has_custom = true;
            }
            else
            {
                m_default_percent = pct;
                m_default_enabled = en;
                SaveDefaultConfig();
            }
        }

        void LoadConfig()
        {
            LoadDefaultConfig();
        }

        bool InitAudio()
        {
            HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&m_enumerator));
            if (FAILED(hr) || !m_enumerator)
                return false;

            m_dev_notify = new DeviceNotificationClient(m_hwnd);
            m_enumerator->RegisterEndpointNotificationCallback(m_dev_notify);

            return RebindEndpoint();
        }

        void UnbindEndpoint()
        {
            if (m_endpoint_vol && m_vol_cb)
                m_endpoint_vol->UnregisterControlChangeNotify(m_vol_cb);
            SafeRelease(m_vol_cb);
            SafeRelease(m_endpoint_vol);
            SafeRelease(m_device);
            m_device_id.clear();
            m_device_name.clear();
            m_device_has_custom = false;
        }

        std::wstring ReadDeviceFriendlyName(IMMDevice* dev)
        {
            if (!dev)
                return L"(未知设备)";
            IPropertyStore* store = nullptr;
            std::wstring name = L"(默认设备)";
            if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &store)) && store)
            {
                PROPVARIANT var;
                PropVariantInit(&var);
                if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &var)) && var.vt == VT_LPWSTR && var.pwszVal)
                    name = var.pwszVal;
                PropVariantClear(&var);
                store->Release();
            }
            return name;
        }

        bool RebindEndpoint()
        {
            UnbindEndpoint();
            if (!m_enumerator)
                return false;

            HRESULT hr = m_enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &m_device);
            if (FAILED(hr) || !m_device)
            {
                UpdateTrayIcon();
                return false;
            }

            LPWSTR raw_id = nullptr;
            if (SUCCEEDED(m_device->GetId(&raw_id)) && raw_id)
            {
                m_device_id = raw_id;
                CoTaskMemFree(raw_id);
            }
            m_device_name = ReadDeviceFriendlyName(m_device);
            LoadDeviceConfig(m_device_id);

            hr = m_device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                reinterpret_cast<void**>(&m_endpoint_vol));
            if (FAILED(hr) || !m_endpoint_vol)
            {
                UnbindEndpoint();
                UpdateTrayIcon();
                return false;
            }

            m_vol_cb = new VolumeCallback(m_hwnd, m_max_percent, m_enabled);
            hr = m_endpoint_vol->RegisterControlChangeNotify(m_vol_cb);
            if (FAILED(hr))
            {
                UnbindEndpoint();
                UpdateTrayIcon();
                return false;
            }

            // 绑定新设备（如蓝牙/USB 重连）后立刻检查并钳位，杜绝重连 100% 爆音
            EnforceCap();
            UpdateTrayIcon();
            return true;
        }

        void EnforceCap()
        {
            if (!m_enabled.load(std::memory_order_acquire))
                return;
            if (!m_endpoint_vol)
            {
                RebindEndpoint();
                return;
            }

            float cur = 0.0f;
            HRESULT hr = m_endpoint_vol->GetMasterVolumeLevelScalar(&cur);
            if (FAILED(hr))
            {
                RebindEndpoint();
                return;
            }

            const float limit = static_cast<float>(m_max_percent.load(std::memory_order_acquire)) / 100.0f;
            if (cur > limit + 0.002f)
            {
                m_endpoint_vol->SetMasterVolumeLevelScalar(limit, &kSelfEventContext);
            }
        }

        void FillNotifyIconData(NOTIFYICONDATAW& nid)
        {
            nid = {};
            nid.cbSize = sizeof(nid);
            nid.hWnd = m_hwnd;
            nid.uID = kTrayIconId;
            nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
            nid.uCallbackMessage = WM_APP_TRAY;
            nid.hIcon = m_tray_icon;

            const int pct = m_max_percent.load(std::memory_order_acquire);
            const bool en = m_enabled.load(std::memory_order_acquire);
            std::wstring tip = L"VolumeCap - 上限 " + std::to_wstring(pct) + L"% ("
                + (en ? L"保护中" : L"已暂停") + L")";
            if (!m_device_name.empty())
                tip += L"\n" + m_device_name;
            wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);
        }

        void AddTrayIcon()
        {
            if (m_tray_icon)
                DestroyIcon(m_tray_icon);
            m_tray_icon = CreateBadgeIcon(
                m_max_percent.load(std::memory_order_acquire),
                m_enabled.load(std::memory_order_acquire));

            NOTIFYICONDATAW nid{};
            FillNotifyIconData(nid);
            Shell_NotifyIconW(NIM_ADD, &nid);
            m_tray_added = true;
        }

        void UpdateTrayIcon()
        {
            if (!m_tray_added)
                return;
            HICON newIcon = CreateBadgeIcon(
                m_max_percent.load(std::memory_order_acquire),
                m_enabled.load(std::memory_order_acquire));
            if (m_tray_icon)
                DestroyIcon(m_tray_icon);
            m_tray_icon = newIcon;

            NOTIFYICONDATAW nid{};
            FillNotifyIconData(nid);
            if (!Shell_NotifyIconW(NIM_MODIFY, &nid))
                Shell_NotifyIconW(NIM_ADD, &nid);
        }

        void RemoveTrayIcon()
        {
            if (!m_tray_added)
                return;
            NOTIFYICONDATAW nid{};
            nid.cbSize = sizeof(nid);
            nid.hWnd = m_hwnd;
            nid.uID = kTrayIconId;
            Shell_NotifyIconW(NIM_DELETE, &nid);
            m_tray_added = false;
        }

        void ShowTrayMenu()
        {
            HMENU hMenu = CreatePopupMenu();
            if (!hMenu)
                return;

            const int cur_pct = m_max_percent.load(std::memory_order_acquire);
            const bool en = m_enabled.load(std::memory_order_acquire);

            std::wstring dev_label = m_device_name.empty() ? L"当前设备: (无)" : (L"设备: " + m_device_name);
            if (dev_label.size() > 38)
                dev_label = dev_label.substr(0, 35) + L"...";
            AppendMenuW(hMenu, MF_STRING | MF_DISABLED | MF_GRAYED, 0, dev_label.c_str());

            std::wstring header = L"本设备上限: " + std::to_wstring(cur_pct) + L"% ("
                + (en ? L"保护中" : L"已暂停")
                + (m_device_has_custom ? L" · 独立配置)" : L" · 默认配置)");
            AppendMenuW(hMenu, MF_STRING | MF_DISABLED | MF_GRAYED, 0, header.c_str());
            AppendMenuW(hMenu, MF_STRING | (en ? MF_CHECKED : 0), IDM_TOGGLE, L"启用本设备上限保护");
            AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);

            const int presets[] = { 20, 30, 40, 50, 60, 70, 80 };
            for (int p : presets)
            {
                std::wstring label = L"上限 " + std::to_wstring(p) + L"%";
                UINT flags = MF_STRING | ((cur_pct == p) ? MF_CHECKED : 0);
                AppendMenuW(hMenu, flags, IDM_PRESET_BASE + static_cast<UINT>(p), label.c_str());
            }
            AppendMenuW(hMenu, MF_STRING, IDM_CUSTOM, L"自定义上限...");
            AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);

            std::wstring def_label = L"将当前设置设为新设备默认 (现默认 " + std::to_wstring(m_default_percent) + L"%)";
            AppendMenuW(hMenu, MF_STRING, IDM_SET_AS_DEFAULT, def_label.c_str());
            AppendMenuW(hMenu, MF_STRING | (IsAutoStartEnabled() ? MF_CHECKED : 0),
                IDM_AUTOSTART, L"开机自动启动");
            AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(hMenu, MF_STRING, IDM_EXIT, L"退出 VolumeCap");

            POINT pt{};
            GetCursorPos(&pt);
            SetForegroundWindow(m_hwnd);
            TrackPopupMenu(hMenu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN,
                pt.x, pt.y, 0, m_hwnd, nullptr);
            PostMessageW(m_hwnd, WM_NULL, 0, 0);
            DestroyMenu(hMenu);
        }

        void SetMaxPercent(int pct)
        {
            m_max_percent.store(ClampPercent(pct), std::memory_order_release);
            SaveCurrentDeviceConfig();
            EnforceCap();
            UpdateTrayIcon();
        }

        LRESULT HandleMessage(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
        {
            if (msg == m_msg_taskbar_created && m_msg_taskbar_created != 0)
            {
                AddTrayIcon();
                return 0;
            }

            switch (msg)
            {
            case WM_APP_CLAMP:
                EnforceCap();
                return 0;

            case WM_APP_DEVICE_CHANGED:
                RebindEndpoint();
                return 0;

            case WM_TIMER:
                if (wParam == kWatchdogTimerId)
                    EnforceCap();
                return 0;

            case WM_POWERBROADCAST:
                if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND)
                    RebindEndpoint();
                return TRUE;

            case WM_APP_TRAY:
                if (lParam == WM_RBUTTONUP || lParam == WM_LBUTTONUP || lParam == WM_CONTEXTMENU)
                    ShowTrayMenu();
                return 0;

            case WM_COMMAND:
            {
                const UINT id = LOWORD(wParam);
                if (id == IDM_TOGGLE)
                {
                    bool next = !m_enabled.load(std::memory_order_acquire);
                    m_enabled.store(next, std::memory_order_release);
                    SaveCurrentDeviceConfig();
                    if (next)
                        EnforceCap();
                    UpdateTrayIcon();
                }
                else if (id >= IDM_PRESET_BASE + 5 && id <= IDM_PRESET_BASE + 100)
                {
                    SetMaxPercent(static_cast<int>(id - IDM_PRESET_BASE));
                }
                else if (id == IDM_CUSTOM)
                {
                    int val = ShowCustomPercentDialog(hWnd, m_max_percent.load(std::memory_order_acquire));
                    if (val >= 5 && val <= 100)
                        SetMaxPercent(val);
                }
                else if (id == IDM_SET_AS_DEFAULT)
                {
                    m_default_percent = m_max_percent.load(std::memory_order_acquire);
                    m_default_enabled = m_enabled.load(std::memory_order_acquire);
                    SaveDefaultConfig();
                }
                else if (id == IDM_AUTOSTART)
                {
                    SetAutoStart(!IsAutoStartEnabled());
                }
                else if (id == IDM_EXIT)
                {
                    DestroyWindow(hWnd);
                }
                return 0;
            }

            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;
            }

            return DefWindowProcW(hWnd, msg, wParam, lParam);
        }

        static LRESULT CALLBACK StaticWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
        {
            VolumeCapApp* self = reinterpret_cast<VolumeCapApp*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));
            if (msg == WM_NCCREATE)
            {
                auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
                self = reinterpret_cast<VolumeCapApp*>(cs->lpCreateParams);
                if (self)
                    self->m_hwnd = hWnd;
                SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            }
            if (self)
                return self->HandleMessage(hWnd, msg, wParam, lParam);
            return DefWindowProcW(hWnd, msg, wParam, lParam);
        }

        HINSTANCE m_hInst = nullptr;
        HWND m_hwnd = nullptr;
        HICON m_tray_icon = nullptr;
        bool m_tray_added = false;
        UINT m_msg_taskbar_created = 0;

        IMMDeviceEnumerator* m_enumerator = nullptr;
        IMMDevice* m_device = nullptr;
        IAudioEndpointVolume* m_endpoint_vol = nullptr;
        VolumeCallback* m_vol_cb = nullptr;
        DeviceNotificationClient* m_dev_notify = nullptr;
        std::wstring m_device_id;
        std::wstring m_device_name;
        bool m_device_has_custom = false;

        int m_default_percent = 40;
        bool m_default_enabled = true;
        std::atomic<int> m_max_percent{ 40 };
        std::atomic<bool> m_enabled{ true };
        Utf8Ini m_ini;
    };
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, LPWSTR, int)
{
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS)
    {
        CloseHandle(hMutex);
        return 0;
    }

    const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    VolumeCapApp app;
    if (app.Initialize(hInstance))
    {
        app.Run();
    }
    app.Shutdown();

    if (SUCCEEDED(hrCo))
        CoUninitialize();
    if (hMutex)
        CloseHandle(hMutex);
    return 0;
}
