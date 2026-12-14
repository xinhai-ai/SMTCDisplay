// SmtcDebug - list and watch Windows SMTC (GSMTC) sessions
// Usage:
//   SmtcDebug.exe            watch mode, refresh every 1s
//   SmtcDebug.exe --once     print once and exit
//   SmtcDebug.exe --interval 500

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
#include <unknwn.h>
#include <conio.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>

#include <cstdio>
#include <cmath>
#include <iostream>
#include <iomanip>
#include <string>

#pragma comment(lib, "windowsapp")
#pragma comment(lib, "ole32")

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::Media::Control;

namespace
{
    void EnableUtf8Console()
    {
        SetConsoleOutputCP(CP_UTF8);
        SetConsoleCP(CP_UTF8);
        HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
        if (hOut && hOut != INVALID_HANDLE_VALUE)
        {
            DWORD mode = 0;
            if (GetConsoleMode(hOut, &mode))
                SetConsoleMode(hOut, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
        }
    }

    std::wstring ToWide(hstring const& s)
    {
        return std::wstring(s.c_str());
    }

    std::string WideToUtf8(std::wstring const& w)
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

    void PrintLine(const char* label, const std::wstring& value)
    {
        std::cout << "  " << std::left << std::setw(14) << label
                  << ": " << WideToUtf8(value) << "\n";
    }

    const wchar_t* StatusName(GlobalSystemMediaTransportControlsSessionPlaybackStatus st)
    {
        switch (st)
        {
        case GlobalSystemMediaTransportControlsSessionPlaybackStatus::Closed:   return L"Closed";
        case GlobalSystemMediaTransportControlsSessionPlaybackStatus::Opened:   return L"Opened";
        case GlobalSystemMediaTransportControlsSessionPlaybackStatus::Changing: return L"Changing";
        case GlobalSystemMediaTransportControlsSessionPlaybackStatus::Stopped:  return L"Stopped";
        case GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing:  return L"Playing";
        case GlobalSystemMediaTransportControlsSessionPlaybackStatus::Paused:   return L"Paused";
        default: return L"Unknown";
        }
    }

    std::wstring FormatMs(int64_t ms)
    {
        if (ms < 0)
            return L"--:--";
        int64_t total_sec = ms / 1000;
        int64_t h = total_sec / 3600;
        int64_t m = (total_sec % 3600) / 60;
        int64_t s = total_sec % 60;
        wchar_t buf[32];
        if (h > 0)
            swprintf_s(buf, L"%lld:%02lld:%02lld", static_cast<long long>(h),
                static_cast<long long>(m), static_cast<long long>(s));
        else
            swprintf_s(buf, L"%02lld:%02lld", static_cast<long long>(m),
                static_cast<long long>(s));
        return buf;
    }

    std::wstring FormatMsPrecise(int64_t ms)
    {
        if (ms < 0)
            return L"--:--.---";
        int64_t frac = ms % 1000;
        int64_t total_sec = ms / 1000;
        int64_t h = total_sec / 3600;
        int64_t m = (total_sec % 3600) / 60;
        int64_t s = total_sec % 60;
        wchar_t buf[48];
        if (h > 0)
            swprintf_s(buf, L"%lld:%02lld:%02lld.%03lld", static_cast<long long>(h),
                static_cast<long long>(m), static_cast<long long>(s), static_cast<long long>(frac));
        else
            swprintf_s(buf, L"%02lld:%02lld.%03lld", static_cast<long long>(m),
                static_cast<long long>(s), static_cast<long long>(frac));
        return buf;
    }

    std::wstring FormatDuration(TimeSpan ts)
    {
        return FormatMs(ts.count() / 10000);
    }

    struct SessionSnapshot
    {
        std::wstring app_id;
        std::wstring title;
        std::wstring artist;
        std::wstring album;
        std::wstring album_artist;
        std::wstring genres;          // 流派（可能多个，用 ", " 拼接）
        std::wstring subtitle;
        std::wstring track_number;
        std::wstring status;
        std::wstring playback_rate;
        std::wstring position;
        std::wstring last_updated;
        std::wstring start_time;
        std::wstring end_time;
        std::wstring min_seek;
        std::wstring max_seek;
        bool has_thumbnail = false;
        bool is_current = false;
        bool play_enabled = false;
        bool pause_enabled = false;
        bool next_enabled = false;
        bool prev_enabled = false;
    };

    SessionSnapshot CaptureSession(GlobalSystemMediaTransportControlsSession const& session, bool is_current)
    {
        SessionSnapshot snap;
        snap.is_current = is_current;

        try
        {
            snap.app_id = ToWide(session.SourceAppUserModelId());
        }
        catch (...)
        {
            snap.app_id = L"(error)";
        }

        bool is_playing = false;
        double rate = 1.0;
        try
        {
            auto playback = session.GetPlaybackInfo();
            if (playback)
            {
                auto st = playback.PlaybackStatus();
                is_playing = (st == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing);
                snap.status = StatusName(st);
                try
                {
                    auto rate_ref = playback.PlaybackRate();
                    if (rate_ref)
                    {
                        rate = rate_ref.Value();
                        wchar_t rbuf[32];
                        swprintf_s(rbuf, L"%.2fx", rate);
                        snap.playback_rate = rbuf;
                    }
                    else
                    {
                        snap.playback_rate = L"(default 1.00x)";
                    }
                }
                catch (...)
                {
                    snap.playback_rate = L"(n/a)";
                }
                auto controls = playback.Controls();
                if (controls)
                {
                    snap.play_enabled = controls.IsPlayEnabled();
                    snap.pause_enabled = controls.IsPauseEnabled();
                    snap.next_enabled = controls.IsNextEnabled();
                    snap.prev_enabled = controls.IsPreviousEnabled();
                }
            }
            else
            {
                snap.status = L"(null)";
            }
        }
        catch (...)
        {
            snap.status = L"(error)";
        }

        try
        {
            auto now_100ns = winrt::clock::now().time_since_epoch().count();
            auto timeline = session.GetTimelineProperties();
            if (timeline)
            {
                const int64_t pos_ms = timeline.Position().count() / 10000;
                const int64_t end_ms = timeline.EndTime().count() / 10000;
                const int64_t start_ms = timeline.StartTime().count() / 10000;
                int64_t dur = end_ms - start_ms;
                if (dur < 0)
                    dur = 0;

                int64_t updated_100ns = 0;
                try { updated_100ns = timeline.LastUpdatedTime().time_since_epoch().count(); } catch (...) {}

                int64_t extrap_ms = pos_ms;
                if (updated_100ns > 0)
                {
                    int64_t age_ms = (now_100ns - updated_100ns) / 10000;
                    if (is_playing && age_ms >= 0 && age_ms <= (dur > 0 ? dur + 30000 : 3600000))
                    {
                        extrap_ms = pos_ms + static_cast<int64_t>(std::llround(static_cast<double>(age_ms) * rate));
                        if (dur > 0 && extrap_ms > dur)
                            extrap_ms = dur;
                    }
                    wchar_t ubuf[128];
                    swprintf_s(ubuf, L"age=%lldms  extrap=%s",
                        static_cast<long long>(age_ms), FormatMsPrecise(extrap_ms).c_str());
                    snap.last_updated = ubuf;
                }
                else
                {
                    snap.last_updated = L"(not set)";
                }

                snap.position = FormatMsPrecise(pos_ms) + L" / " + FormatMsPrecise(dur)
                    + L"  (raw=" + std::to_wstring(pos_ms) + L"ms)";
                snap.start_time = FormatDuration(timeline.StartTime());
                snap.end_time = FormatDuration(timeline.EndTime());
                snap.min_seek = FormatDuration(timeline.MinSeekTime());
                snap.max_seek = FormatDuration(timeline.MaxSeekTime());
            }
            else
            {
                snap.position = L"(null timeline)";
            }
        }
        catch (...)
        {
            snap.position = L"(error)";
        }

        try
        {
            auto props = session.TryGetMediaPropertiesAsync().get();
            if (props)
            {
                snap.title = ToWide(props.Title());
                snap.artist = ToWide(props.Artist());
                snap.album = ToWide(props.AlbumTitle());
                snap.album_artist = ToWide(props.AlbumArtist());
                snap.subtitle = ToWide(props.Subtitle());
                if (props.TrackNumber() > 0)
                    snap.track_number = std::to_wstring(props.TrackNumber());

                // Genres: IVectorView<hstring>
                try
                {
                    auto genre_list = props.Genres();
                    if (genre_list)
                    {
                        std::wstring joined;
                        const uint32_t n = genre_list.Size();
                        for (uint32_t gi = 0; gi < n; ++gi)
                        {
                            std::wstring g = ToWide(genre_list.GetAt(gi));
                            if (g.empty())
                                continue;
                            if (!joined.empty())
                                joined += L", ";
                            joined += g;
                        }
                        snap.genres = joined;
                    }
                }
                catch (...)
                {
                    snap.genres.clear();
                }

                try
                {
                    snap.has_thumbnail = (props.Thumbnail() != nullptr);
                }
                catch (...)
                {
                    snap.has_thumbnail = false;
                }
            }
        }
        catch (...)
        {
            snap.title = L"(failed to get media properties)";
        }

        return snap;
    }

    bool LooksLikeCloudMusic(const std::wstring& app_id)
    {
        std::wstring lower = app_id;
        for (auto& ch : lower)
        {
            if (ch >= L'A' && ch <= L'Z')
                ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
        return lower.find(L"cloudmusic") != std::wstring::npos;
    }

    bool HasNcmId(const std::wstring& genres)
    {
        const size_t n = genres.size();
        for (size_t i = 0; i + 4 < n; ++i)
        {
            if ((genres[i] == L'N' || genres[i] == L'n') &&
                (genres[i + 1] == L'C' || genres[i + 1] == L'c') &&
                (genres[i + 2] == L'M' || genres[i + 2] == L'm') &&
                genres[i + 3] == L'-')
            {
                size_t j = i + 4;
                if (j < n && iswdigit(genres[j]))
                    return true;
            }
        }
        return false;
    }

    void PrintSession(int index, SessionSnapshot const& s)
    {
        const bool cloud = LooksLikeCloudMusic(s.app_id);
        const bool ncm_ok = cloud && HasNcmId(s.genres);
        const bool cloud_stub = cloud && !ncm_ok;

        std::cout << "--------------------------------------------------\n";
        std::cout << "Session #" << index
                  << (s.is_current ? "  << CURRENT >>" : "");
        if (ncm_ok)
            std::cout << "  [plugin: usable]";
        if (cloud_stub)
            std::cout << "  [plugin: EXCLUDED stub - empty Genres/NCM-id]";
        std::cout << "\n";
        PrintLine("AppId", s.app_id);
        PrintLine("Status", s.status);
        if (!s.playback_rate.empty())
            PrintLine("PlaybackRate", s.playback_rate);
        PrintLine("Title", s.title.empty() ? L"(empty)" : s.title);
        PrintLine("Artist", s.artist.empty() ? L"(empty)" : s.artist);
        PrintLine("Album", s.album.empty() ? L"(empty)" : s.album);
        if (!s.album_artist.empty())
            PrintLine("AlbumArtist", s.album_artist);
        PrintLine("Genres", s.genres.empty() ? L"(empty)" : s.genres);
        if (!s.subtitle.empty())
            PrintLine("Subtitle", s.subtitle);
        if (!s.track_number.empty())
            PrintLine("Track#", s.track_number);
        PrintLine("Position", s.position);
        if (!s.last_updated.empty())
            PrintLine("LastUpdated", s.last_updated);
        PrintLine("Start/End", s.start_time + L" ~ " + s.end_time);
        PrintLine("SeekRange", s.min_seek + L" ~ " + s.max_seek);
        PrintLine("Thumbnail", s.has_thumbnail ? L"yes" : L"no");

        std::wstring controls;
        if (s.play_enabled) controls += L"Play ";
        if (s.pause_enabled) controls += L"Pause ";
        if (s.prev_enabled) controls += L"Prev ";
        if (s.next_enabled) controls += L"Next ";
        if (controls.empty())
            controls = L"(none)";
        PrintLine("Controls", controls);
    }

    void ClearScreen()
    {
        std::cout << "\x1b[2J\x1b[H";
    }

    void DispatchControl(GlobalSystemMediaTransportControlsSessionManager const& manager, int ch)
    {
        try
        {
            auto session = manager.GetCurrentSession();
            if (!session)
                return;

            if (ch == 'p' || ch == 'P')
            {
                auto info = session.GetPlaybackInfo();
                if (info && info.PlaybackStatus() ==
                    GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing)
                    session.TryPauseAsync().get();
                else
                    session.TryPlayAsync().get();
            }
            else if (ch == 'n' || ch == 'N')
            {
                session.TrySkipNextAsync().get();
            }
            else if (ch == 'b' || ch == 'B')
            {
                session.TrySkipPreviousAsync().get();
            }
        }
        catch (...)
        {
        }
    }

    // Returns: 0 continue wait, 1 force refresh, 2 quit
    int PollKeys(GlobalSystemMediaTransportControlsSessionManager const& manager)
    {
        if (!_kbhit())
            return 0;

        int ch = _getch();
        if (ch == 0 || ch == 0xE0)
        {
            if (_kbhit())
                _getch();
            return 0;
        }

        if (ch == 27 || ch == 'q' || ch == 'Q')
            return 2;
        if (ch == 'r' || ch == 'R')
            return 1;
        if (ch == 'p' || ch == 'P' || ch == 'n' || ch == 'N' || ch == 'b' || ch == 'B')
        {
            DispatchControl(manager, ch);
            return 1;
        }
        return 0;
    }
}

int wmain(int argc, wchar_t* argv[])
{
    EnableUtf8Console();

    bool once = false;
    int interval_ms = 1000;

    for (int i = 1; i < argc; ++i)
    {
        std::wstring arg = argv[i];
        if (arg == L"--once" || arg == L"-1")
            once = true;
        else if ((arg == L"--interval" || arg == L"-i") && i + 1 < argc)
            interval_ms = _wtoi(argv[++i]);
        else if (arg == L"--help" || arg == L"-h" || arg == L"/?")
        {
            std::cout
                << "Usage: SmtcDebug [--once] [--interval ms]\n"
                << "  --once         print sessions once and exit\n"
                << "  --interval ms  refresh interval (default 1000)\n"
                << "Keys in watch mode: Q quit, R refresh, P play/pause, N next, B previous\n";
            return 0;
        }
    }

    if (interval_ms < 100)
        interval_ms = 100;

    try
    {
        init_apartment(apartment_type::multi_threaded);

        auto manager = GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
        if (!manager)
        {
            std::cerr << "Failed to get SessionManager.\n";
            return 1;
        }

        for (;;)
        {
            if (!once)
                ClearScreen();

            SYSTEMTIME st{};
            GetLocalTime(&st);
            std::cout << "SmtcDebug  "
                      << st.wYear << "-"
                      << std::setfill('0') << std::setw(2) << st.wMonth << "-"
                      << std::setw(2) << st.wDay << " "
                      << std::setw(2) << st.wHour << ":"
                      << std::setw(2) << st.wMinute << ":"
                      << std::setw(2) << st.wSecond
                      << std::setfill(' ')
                      << "  interval=" << interval_ms << "ms\n";
            std::cout << "Keys: [Q]uit [R]efresh [P]lay/Pause [N]ext [B]ack\n";

            GlobalSystemMediaTransportControlsSession current{ nullptr };
            try
            {
                current = manager.GetCurrentSession();
            }
            catch (...)
            {
            }

            std::wstring current_id;
            if (current)
            {
                try
                {
                    current_id = ToWide(current.SourceAppUserModelId());
                }
                catch (...)
                {
                }
            }

            auto sessions = manager.GetSessions();
            const uint32_t count = sessions ? sessions.Size() : 0;
            std::cout << "Sessions: " << count
                      << " | Current AppId: "
                      << (current_id.empty() ? "(none)" : WideToUtf8(current_id))
                      << "\n";

            if (count == 0)
            {
                std::cout << "\n(no SMTC sessions — start a media player that supports system media controls)\n";
            }
            else
            {
                for (uint32_t i = 0; i < count; ++i)
                {
                    auto session = sessions.GetAt(i);
                    bool is_cur = false;
                    try
                    {
                        is_cur = current && (ToWide(session.SourceAppUserModelId()) == current_id);
                    }
                    catch (...)
                    {
                    }
                    PrintSession(static_cast<int>(i), CaptureSession(session, is_cur));
                }
            }

            std::cout << "--------------------------------------------------\n";
            if (once)
                break;

            int waited = 0;
            bool quit = false;
            while (waited < interval_ms)
            {
                int action = PollKeys(manager);
                if (action == 2)
                {
                    quit = true;
                    break;
                }
                if (action == 1)
                    break;
                Sleep(50);
                waited += 50;
            }
            if (quit)
                break;
        }
    }
    catch (hresult_error const& ex)
    {
        std::cerr << "WinRT error: 0x" << std::hex << static_cast<uint32_t>(ex.code())
                  << " " << WideToUtf8(std::wstring(ex.message().c_str())) << "\n";
        return 2;
    }
    catch (std::exception const& ex)
    {
        std::cerr << "Error: " << ex.what() << "\n";
        return 3;
    }
    catch (...)
    {
        std::cerr << "Unknown error.\n";
        return 4;
    }

    return 0;
}
