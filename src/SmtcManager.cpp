#include "pch.h"
#include "SmtcManager.h"
#include "NcmLyrics.h"

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>

#include <vector>

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::Media::Control;

struct SmtcImpl
{
    GlobalSystemMediaTransportControlsSessionManager manager{ nullptr };
    std::wstring last_session_key;
    std::wstring last_title;
    std::wstring last_artist;
    std::wstring last_album;
    std::wstring last_genres;
    ULONGLONG last_props_tick = 0;
};

static SmtcImpl* AsImpl(void* p)
{
    return static_cast<SmtcImpl*>(p);
}

CSmtcManager::CSmtcManager() = default;

CSmtcManager::~CSmtcManager()
{
    Shutdown();
}

bool CSmtcManager::Initialize()
{
    EnsureInitialized();
    return m_initialized.load();
}

void CSmtcManager::EnsureInitialized()
{
    if (m_initialized.load() || m_init_failed.load())
        return;

    try
    {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);

        auto* impl = new SmtcImpl();
        impl->manager = GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
        m_impl = impl;
        m_initialized.store(true);
    }
    catch (...)
    {
        if (m_impl)
        {
            delete AsImpl(m_impl);
            m_impl = nullptr;
        }
        m_init_failed.store(true);
    }
}

void CSmtcManager::Shutdown()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_impl)
    {
        try
        {
            AsImpl(m_impl)->manager = nullptr;
        }
        catch (...)
        {
        }
        delete AsImpl(m_impl);
        m_impl = nullptr;
    }
    m_initialized.store(false);
}

int64_t CSmtcManager::TimeSpanToMs(int64_t duration100ns) const
{
    return duration100ns / 10000;
}

namespace
{
    std::wstring JoinGenres(GlobalSystemMediaTransportControlsSessionMediaProperties const& props)
    {
        try
        {
            auto genre_list = props.Genres();
            if (!genre_list)
                return {};
            std::wstring joined;
            const uint32_t n = genre_list.Size();
            for (uint32_t gi = 0; gi < n; ++gi)
            {
                std::wstring g = genre_list.GetAt(gi).c_str();
                if (g.empty())
                    continue;
                if (!joined.empty())
                    joined += L", ";
                joined += g;
            }
            return joined;
        }
        catch (...)
        {
            return {};
        }
    }

    CSmtcManager::PlaybackStatus MapStatus(GlobalSystemMediaTransportControlsSessionPlaybackStatus st)
    {
        using PS = CSmtcManager::PlaybackStatus;
        using WPS = GlobalSystemMediaTransportControlsSessionPlaybackStatus;
        if (st == WPS::Opened) return PS::Opened;
        if (st == WPS::Changing) return PS::Changing;
        if (st == WPS::Stopped) return PS::Stopped;
        if (st == WPS::Playing) return PS::Playing;
        if (st == WPS::Paused) return PS::Paused;
        return PS::Closed;
    }

    // 网易云残缺会话：无 NCM-id（常见于本体错误推送，Album/Genres 为空）
    bool IsBrokenCloudMusicSession(const CSmtcManager::MediaInfo& info)
    {
        if (!NcmLyrics::IsCloudMusicApp(info.app_id))
            return false;
        return NcmLyrics::ParseSongIdFromGenres(info.genres) == 0;
    }

    // 评分：越高越优先。残缺网易云为 -1，永不选用。
    int ScoreSession(const CSmtcManager::MediaInfo& info)
    {
        if (IsBrokenCloudMusicSession(info))
            return -1;

        int score = 0;
        const bool is_ncm = NcmLyrics::IsCloudMusicApp(info.app_id);
        if (is_ncm)
            score += 10000; // 本插件只关心网易云

        if (NcmLyrics::ParseSongIdFromGenres(info.genres) != 0)
            score += 1000;
        if (!info.genres.empty())
            score += 100;
        if (!info.title.empty())
            score += 50;
        if (!info.artist.empty())
            score += 20;
        if (!info.album.empty())
            score += 10;
        if (info.duration_ms > 0)
            score += 40;
        if (info.position_ms > 0)
            score += 15;
        if (info.status == CSmtcManager::PlaybackStatus::Playing)
            score += 30;
        else if (info.status == CSmtcManager::PlaybackStatus::Paused)
            score += 10;

        return score;
    }

    std::wstring SessionCacheKey(const CSmtcManager::MediaInfo& info)
    {
        return info.app_id + L"|" + info.title + L"|" + info.genres;
    }
}

void CSmtcManager::Refresh()
{
    EnsureInitialized();
    auto* impl = AsImpl(m_impl);
    if (!m_initialized.load() || !impl || !impl->manager)
        return;

    MediaInfo best_info;
    int best_score = -1;

    try
    {
        auto sessions = impl->manager.GetSessions();
        const uint32_t count = sessions ? sessions.Size() : 0;

        // 同时看 GetCurrentSession，有时列表与当前标记不完全一致
        std::vector<GlobalSystemMediaTransportControlsSession> list;
        list.reserve(count + 1);
        if (sessions)
        {
            for (uint32_t i = 0; i < count; ++i)
            {
                try
                {
                    list.push_back(sessions.GetAt(i));
                }
                catch (...)
                {
                }
            }
        }
        try
        {
            auto cur = impl->manager.GetCurrentSession();
            if (cur)
            {
                bool found = false;
                std::wstring cur_id;
                try { cur_id = cur.SourceAppUserModelId().c_str(); } catch (...) {}
                for (auto const& s : list)
                {
                    try
                    {
                        if (std::wstring(s.SourceAppUserModelId().c_str()) == cur_id)
                        {
                            found = true;
                            break;
                        }
                    }
                    catch (...)
                    {
                    }
                }
                if (!found)
                    list.push_back(cur);
            }
        }
        catch (...)
        {
        }

        for (auto const& session : list)
        {
            MediaInfo info;
            try
            {
                info.app_id = session.SourceAppUserModelId().c_str();
            }
            catch (...)
            {
                continue;
            }

            // 非网易云：本插件不用，跳过（避免错误会话抢占）
            if (!NcmLyrics::IsCloudMusicApp(info.app_id))
                continue;

            try
            {
                auto playback = session.GetPlaybackInfo();
                if (playback)
                    info.status = MapStatus(playback.PlaybackStatus());
            }
            catch (...)
            {
            }

            try
            {
                auto timeline = session.GetTimelineProperties();
                if (timeline)
                {
                    info.position_ms = TimeSpanToMs(timeline.Position().count());
                    info.duration_ms = TimeSpanToMs(
                        timeline.EndTime().count() - timeline.StartTime().count());
                    if (info.duration_ms < 0)
                        info.duration_ms = 0;
                }
            }
            catch (...)
            {
            }

            // 每个候选都拉一次媒体属性，才能区分残缺会话与有效会话
            try
            {
                auto props = session.TryGetMediaPropertiesAsync().get();
                if (props)
                {
                    info.title = props.Title().c_str();
                    info.artist = props.Artist().c_str();
                    info.album = props.AlbumTitle().c_str();
                    info.genres = JoinGenres(props);
                }
            }
            catch (...)
            {
            }

            // 主动排除网易云本体错误推送（Genres/NCM-id 为空等）
            if (IsBrokenCloudMusicSession(info))
                continue;

            info.valid = !info.title.empty() || !info.artist.empty() ||
                info.status == PlaybackStatus::Playing || info.status == PlaybackStatus::Paused;

            const int score = ScoreSession(info);
            if (score > best_score)
            {
                best_score = score;
                best_info = std::move(info);
            }
        }
    }
    catch (...)
    {
        best_info = MediaInfo{};
        best_score = -1;
    }

    if (best_score < 0)
        best_info = MediaInfo{};

    // 缓存选中会话的属性，供节流场景参考
    if (best_info.valid)
    {
        const std::wstring key = SessionCacheKey(best_info);
        impl->last_session_key = key;
        impl->last_title = best_info.title;
        impl->last_artist = best_info.artist;
        impl->last_album = best_info.album;
        impl->last_genres = best_info.genres;
        impl->last_props_tick = GetTickCount64();
    }
    else
    {
        impl->last_session_key.clear();
        impl->last_title.clear();
        impl->last_artist.clear();
        impl->last_album.clear();
        impl->last_genres.clear();
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    m_info = std::move(best_info);
}

CSmtcManager::MediaInfo CSmtcManager::GetSnapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_info;
}
