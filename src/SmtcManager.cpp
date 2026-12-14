#include "pch.h"
#include "SmtcManager.h"
#include "NcmLyrics.h"

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>

#include <vector>
#include <cmath>
#include <algorithm>

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::Media::Control;

namespace
{
    int64_t SafeTimeSpanToMs(int64_t duration100ns)
    {
        return duration100ns / 10000;
    }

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
        if (info.position_ms > 0 || info.raw_position_ms > 0)
            score += 15;
        if (info.status == CSmtcManager::PlaybackStatus::Playing)
            score += 30;
        else if (info.status == CSmtcManager::PlaybackStatus::Paused)
            score += 10;

        return score;
    }

    struct RawPlaybackSample
    {
        bool has_playback = false;
        CSmtcManager::PlaybackStatus status = CSmtcManager::PlaybackStatus::Closed;
        double playback_rate = 1.0;

        bool has_timeline = false;
        int64_t raw_position_ms = 0;
        int64_t duration_ms = 0;
        int64_t last_updated_100ns = 0;

        int64_t now_100ns = 0;
        int64_t steady_ms = 0;
    };

    RawPlaybackSample ReadPlaybackAndTimeline(GlobalSystemMediaTransportControlsSession const& session)
    {
        RawPlaybackSample s;
        // 尽量在读取时间轴的同一瞬间采集单调时钟与系统时间，避免 IPC 延迟渗入锚点
        s.steady_ms = CSmtcManager::SteadyMs();
        s.now_100ns = winrt::clock::now().time_since_epoch().count();

        try
        {
            auto playback = session.GetPlaybackInfo();
            if (playback)
            {
                s.has_playback = true;
                s.status = MapStatus(playback.PlaybackStatus());
                try
                {
                    auto rate_ref = playback.PlaybackRate();
                    if (rate_ref)
                    {
                        double r = rate_ref.Value();
                        if (r > 0.05 && r <= 8.0)
                            s.playback_rate = r;
                    }
                }
                catch (...)
                {
                }
            }
        }
        catch (...)
        {
        }

        try
        {
            auto timeline = session.GetTimelineProperties();
            if (timeline)
            {
                s.has_timeline = true;
                s.raw_position_ms = SafeTimeSpanToMs(timeline.Position().count());
                if (s.raw_position_ms < 0)
                    s.raw_position_ms = 0;

                int64_t dur = SafeTimeSpanToMs(
                    timeline.EndTime().count() - timeline.StartTime().count());
                s.duration_ms = (dur > 0) ? dur : 0;

                try
                {
                    s.last_updated_100ns = timeline.LastUpdatedTime().time_since_epoch().count();
                }
                catch (...)
                {
                    s.last_updated_100ns = 0;
                }
            }
        }
        catch (...)
        {
        }

        // 读取后再取一次中点时间或维持当前时刻（本地同步调用耗时通常 <0.2ms）
        return s;
    }

    struct RawMediaProps
    {
        bool ok = false;
        std::wstring title;
        std::wstring artist;
        std::wstring album;
        std::wstring genres;
    };

    RawMediaProps ExtractMediaProps(GlobalSystemMediaTransportControlsSessionMediaProperties const& props)
    {
        RawMediaProps out;
        if (!props)
            return out;
        out.ok = true;
        try { out.title = props.Title().c_str(); } catch (...) {}
        try { out.artist = props.Artist().c_str(); } catch (...) {}
        try { out.album = props.AlbumTitle().c_str(); } catch (...) {}
        out.genres = JoinGenres(props);
        return out;
    }

    struct TrackedSession
    {
        GlobalSystemMediaTransportControlsSession session{ nullptr };
        std::wstring app_id;

        std::wstring title;
        std::wstring artist;
        std::wstring album;
        std::wstring genres;
        bool props_loaded = false;

        CSmtcManager::PlaybackStatus status = CSmtcManager::PlaybackStatus::Closed;
        bool has_status_history = false;
        int64_t playing_since_100ns = 0; // 最近一次由非 Playing 切到 Playing 的系统时刻

        double playback_rate = 1.0;
        int64_t raw_position_ms = 0;
        int64_t extrapolated_position_ms = 0;
        int64_t duration_ms = 0;
        int64_t last_updated_100ns = 0;
        int64_t sample_steady_ms = 0;
        int64_t timeline_age_ms = 0;
        uint64_t timeline_seq = 0;
        bool has_last_updated = false;
        bool has_timeline_history = false;

        winrt::event_token tok_timeline{};
        winrt::event_token tok_playback{};
        winrt::event_token tok_media{};
        bool subscribed = false;
    };

    struct RevokeEntry
    {
        GlobalSystemMediaTransportControlsSession session{ nullptr };
        winrt::event_token tok_timeline{};
        winrt::event_token tok_playback{};
        winrt::event_token tok_media{};
    };
}

struct SmtcImpl : public std::enable_shared_from_this<SmtcImpl>
{
    std::atomic<bool> shutdown{ false };
    std::atomic<bool> ready{ false };
    std::atomic<bool> init_pending{ false };

    mutable std::mutex state_mutex;
    GlobalSystemMediaTransportControlsSessionManager manager{ nullptr };
    winrt::event_token tok_sessions_changed{};
    winrt::event_token tok_current_changed{};
    bool manager_subscribed = false;

    std::vector<TrackedSession> tracked;
    uint64_t global_timeline_seq = 0;
    int64_t last_rescan_steady_ms = 0;
    bool sessions_dirty = true;

    mutable std::mutex snapshot_mutex;
    CSmtcManager::MediaInfo snapshot;

    mutable std::mutex cb_mutex;
    CSmtcManager::UpdateCallback callback;

    // 结合 LastUpdatedTime 与 playing_since_100ns 计算外推位置
    void ApplySampleLocked(TrackedSession& ts, const RawPlaybackSample& s, bool from_timeline_event)
    {
        const CSmtcManager::PlaybackStatus prev_status = ts.status;
        if (s.has_playback)
        {
            ts.status = s.status;
            ts.playback_rate = s.playback_rate;

            if (ts.has_status_history)
            {
                if (prev_status != CSmtcManager::PlaybackStatus::Playing &&
                    ts.status == CSmtcManager::PlaybackStatus::Playing)
                {
                    // 从暂停/停止恢复播放：防止旧 LastUpdatedTime 把暂停时长误外推
                    ts.playing_since_100ns = s.now_100ns;
                }
                else if (ts.status != CSmtcManager::PlaybackStatus::Playing)
                {
                    ts.playing_since_100ns = 0;
                }
            }
            ts.has_status_history = true;
        }

        if (s.has_timeline)
        {
            const bool changed = !ts.has_timeline_history
                || (s.last_updated_100ns != ts.last_updated_100ns)
                || (s.raw_position_ms != ts.raw_position_ms)
                || (s.duration_ms != ts.duration_ms);

            ts.raw_position_ms = s.raw_position_ms;
            ts.duration_ms = s.duration_ms;
            ts.last_updated_100ns = s.last_updated_100ns;
            ts.sample_steady_ms = s.steady_ms;
            ts.has_timeline_history = true;

            if (from_timeline_event || changed)
            {
                ++global_timeline_seq;
                ts.timeline_seq = global_timeline_seq;
            }

            // 计算 LastUpdatedTime 有效性并外推
            bool valid_updated = false;
            int64_t age_ms = 0;
            if (s.last_updated_100ns > 0)
            {
                int64_t ref_100ns = s.last_updated_100ns;
                if (ts.status == CSmtcManager::PlaybackStatus::Playing &&
                    ts.playing_since_100ns > ref_100ns)
                {
                    // 恢复播放后尚未收到新的时间轴推送，以恢复时刻为外推起点
                    ref_100ns = ts.playing_since_100ns;
                }

                const int64_t raw_age_ms = SafeTimeSpanToMs(s.now_100ns - ref_100ns);
                const int64_t max_age_ms = (ts.duration_ms > 0)
                    ? (std::max)(ts.duration_ms + 30000, static_cast<int64_t>(3600000))
                    : static_cast<int64_t>(3600000);

                if (raw_age_ms >= -500 && raw_age_ms <= max_age_ms)
                {
                    valid_updated = true;
                    age_ms = (raw_age_ms < 0) ? 0 : raw_age_ms;
                }
            }

            ts.has_last_updated = valid_updated;
            ts.timeline_age_ms = age_ms;

            int64_t pos = ts.raw_position_ms;
            if (ts.status == CSmtcManager::PlaybackStatus::Playing && valid_updated)
            {
                pos += static_cast<int64_t>(std::llround(static_cast<double>(age_ms) * ts.playback_rate));
                if (ts.duration_ms > 0 && pos > ts.duration_ms)
                    pos = ts.duration_ms;
            }
            if (pos < 0)
                pos = 0;
            ts.extrapolated_position_ms = pos;
        }
        else
        {
            ts.sample_steady_ms = s.steady_ms;
        }
    }

    CSmtcManager::MediaInfo BuildBestInfoLocked() const
    {
        CSmtcManager::MediaInfo best_info;
        int best_score = -1;

        for (auto const& ts : tracked)
        {
            CSmtcManager::MediaInfo info;
            info.app_id = ts.app_id;
            info.title = ts.title;
            info.artist = ts.artist;
            info.album = ts.album;
            info.genres = ts.genres;
            info.status = ts.status;
            info.raw_position_ms = ts.raw_position_ms;
            info.position_ms = ts.extrapolated_position_ms;
            info.duration_ms = ts.duration_ms;
            info.playback_rate = ts.playback_rate;
            info.last_updated_100ns = ts.last_updated_100ns;
            info.sample_steady_ms = ts.sample_steady_ms;
            info.timeline_age_ms = ts.timeline_age_ms;
            info.timeline_seq = ts.timeline_seq;
            info.has_last_updated = ts.has_last_updated;

            if (IsBrokenCloudMusicSession(info))
                continue;

            info.valid = !info.title.empty() || !info.artist.empty() ||
                info.status == CSmtcManager::PlaybackStatus::Playing ||
                info.status == CSmtcManager::PlaybackStatus::Paused;

            const int score = ScoreSession(info);
            if (score > best_score)
            {
                best_score = score;
                best_info = std::move(info);
            }
        }

        if (best_score < 0)
            return CSmtcManager::MediaInfo{};
        return best_info;
    }

    void PublishAndNotify(const CSmtcManager::MediaInfo& info, bool notify)
    {
        {
            std::lock_guard<std::mutex> lock(snapshot_mutex);
            snapshot = info;
        }

        if (!notify || shutdown.load())
            return;

        CSmtcManager::UpdateCallback cb;
        {
            std::lock_guard<std::mutex> lock(cb_mutex);
            cb = callback;
        }
        if (cb)
        {
            try
            {
                cb(info);
            }
            catch (...)
            {
            }
        }
    }

    void RequestMediaPropsAsync(GlobalSystemMediaTransportControlsSession const& session, bool notify_on_complete)
    {
        if (shutdown.load() || !session)
            return;

        std::weak_ptr<SmtcImpl> weak = shared_from_this();
        try
        {
            auto op = session.TryGetMediaPropertiesAsync();
            op.Completed([weak, session, notify_on_complete](
                IAsyncOperation<GlobalSystemMediaTransportControlsSessionMediaProperties> const& async_op,
                AsyncStatus status)
            {
                auto self = weak.lock();
                if (!self || self->shutdown.load())
                    return;
                if (status != AsyncStatus::Completed)
                    return;

                RawMediaProps raw_props;
                try
                {
                    raw_props = ExtractMediaProps(async_op.GetResults());
                }
                catch (...)
                {
                    return;
                }
                if (!raw_props.ok)
                    return;

                // 同时抓一份最新时间轴，避免切歌时拿到旧进度
                RawPlaybackSample sample = ReadPlaybackAndTimeline(session);

                CSmtcManager::MediaInfo best;
                bool matched = false;
                {
                    std::lock_guard<std::mutex> lock(self->state_mutex);
                    if (self->shutdown.load())
                        return;
                    for (auto& ts : self->tracked)
                    {
                        if (ts.session == session)
                        {
                            ts.title = std::move(raw_props.title);
                            ts.artist = std::move(raw_props.artist);
                            ts.album = std::move(raw_props.album);
                            ts.genres = std::move(raw_props.genres);
                            ts.props_loaded = true;
                            self->ApplySampleLocked(ts, sample, false);
                            matched = true;
                            break;
                        }
                    }
                    if (matched)
                        best = self->BuildBestInfoLocked();
                }

                if (matched)
                    self->PublishAndNotify(best, notify_on_complete);
            });
        }
        catch (...)
        {
        }
    }

    void SubscribeSessionEvents(TrackedSession& ts)
    {
        if (shutdown.load() || !ts.session || ts.subscribed)
            return;

        std::weak_ptr<SmtcImpl> weak = shared_from_this();
        auto session = ts.session;

        try
        {
            ts.tok_timeline = session.TimelinePropertiesChanged(
                [weak](GlobalSystemMediaTransportControlsSession const& sender,
                    TimelinePropertiesChangedEventArgs const&)
                {
                    auto self = weak.lock();
                    if (!self || self->shutdown.load())
                        return;

                    RawPlaybackSample sample = ReadPlaybackAndTimeline(sender);
                    CSmtcManager::MediaInfo best;
                    bool matched = false;
                    {
                        std::lock_guard<std::mutex> lock(self->state_mutex);
                        if (self->shutdown.load())
                            return;
                        for (auto& item : self->tracked)
                        {
                            if (item.session == sender)
                            {
                                self->ApplySampleLocked(item, sample, true);
                                matched = true;
                                break;
                            }
                        }
                        if (matched)
                            best = self->BuildBestInfoLocked();
                    }
                    if (matched)
                        self->PublishAndNotify(best, true);
                });

            ts.tok_playback = session.PlaybackInfoChanged(
                [weak](GlobalSystemMediaTransportControlsSession const& sender,
                    PlaybackInfoChangedEventArgs const&)
                {
                    auto self = weak.lock();
                    if (!self || self->shutdown.load())
                        return;

                    RawPlaybackSample sample = ReadPlaybackAndTimeline(sender);
                    CSmtcManager::MediaInfo best;
                    bool matched = false;
                    {
                        std::lock_guard<std::mutex> lock(self->state_mutex);
                        if (self->shutdown.load())
                            return;
                        for (auto& item : self->tracked)
                        {
                            if (item.session == sender)
                            {
                                self->ApplySampleLocked(item, sample, false);
                                matched = true;
                                break;
                            }
                        }
                        if (matched)
                            best = self->BuildBestInfoLocked();
                    }
                    if (matched)
                        self->PublishAndNotify(best, true);
                });

            ts.tok_media = session.MediaPropertiesChanged(
                [weak](GlobalSystemMediaTransportControlsSession const& sender,
                    MediaPropertiesChangedEventArgs const&)
                {
                    auto self = weak.lock();
                    if (!self || self->shutdown.load())
                        return;
                    self->RequestMediaPropsAsync(sender, true);
                });

            ts.subscribed = true;
        }
        catch (...)
        {
            // 若部分订阅失败，尽量撤销已注册的 token
            try { if (ts.tok_timeline) session.TimelinePropertiesChanged(ts.tok_timeline); } catch (...) {}
            try { if (ts.tok_playback) session.PlaybackInfoChanged(ts.tok_playback); } catch (...) {}
            try { if (ts.tok_media) session.MediaPropertiesChanged(ts.tok_media); } catch (...) {}
            ts.tok_timeline = {};
            ts.tok_playback = {};
            ts.tok_media = {};
            ts.subscribed = false;
        }
    }

    void RescanSessions(bool notify, bool allow_sync_props)
    {
        if (shutdown.load())
            return;

        GlobalSystemMediaTransportControlsSessionManager mgr{ nullptr };
        {
            std::lock_guard<std::mutex> lock(state_mutex);
            mgr = manager;
        }
        if (!mgr)
            return;

        // 在锁外收集全部网易云会话，用 COM 对象身份去重（支持 cloudmusic 双会话）
        std::vector<std::pair<GlobalSystemMediaTransportControlsSession, std::wstring>> live_ncm;
        try
        {
            auto sessions = mgr.GetSessions();
            const uint32_t count = sessions ? sessions.Size() : 0;
            std::vector<GlobalSystemMediaTransportControlsSession> list;
            list.reserve(count + 1);

            if (sessions)
            {
                for (uint32_t i = 0; i < count; ++i)
                {
                    try { list.push_back(sessions.GetAt(i)); } catch (...) {}
                }
            }
            for (auto const& s : list)
            {
                std::wstring app_id;
                try { app_id = s.SourceAppUserModelId().c_str(); } catch (...) { continue; }
                if (!NcmLyrics::IsCloudMusicApp(app_id))
                    continue;
                live_ncm.emplace_back(s, std::move(app_id));
            }

            // 仅当 GetSessions() 未枚举到网易云会话时，才回退看 GetCurrentSession()；
            // 避免 GetCurrentSession() 返回不同 COM 代理指针导致与 GetSessions() 重复追踪
            if (live_ncm.empty())
            {
                try
                {
                    auto cur = mgr.GetCurrentSession();
                    if (cur)
                    {
                        std::wstring app_id = cur.SourceAppUserModelId().c_str();
                        if (NcmLyrics::IsCloudMusicApp(app_id))
                            live_ncm.emplace_back(cur, std::move(app_id));
                    }
                }
                catch (...)
                {
                }
            }
        }
        catch (...)
        {
            return;
        }

        // 先为每个新增会话在锁外读取初始状态（必要时同步拉媒体属性，否则异步拉）
        std::vector<GlobalSystemMediaTransportControlsSession> need_async_props;
        std::vector<RevokeEntry> to_revoke;
        CSmtcManager::MediaInfo best;

        // 找出哪些会话还不在 tracked 中
        std::vector<std::pair<GlobalSystemMediaTransportControlsSession, std::wstring>> to_add;
        {
            std::lock_guard<std::mutex> lock(state_mutex);
            for (auto const& pair : live_ncm)
            {
                bool exists = false;
                for (auto const& ts : tracked)
                {
                    if (ts.session == pair.first)
                    {
                        exists = true;
                        break;
                    }
                }
                if (!exists)
                    to_add.push_back(pair);
            }
        }

        std::vector<TrackedSession> prepared;
        prepared.reserve(to_add.size());
        for (auto const& pair : to_add)
        {
            TrackedSession ts;
            ts.session = pair.first;
            ts.app_id = pair.second;
            SubscribeSessionEvents(ts);

            if (allow_sync_props)
            {
                try
                {
                    auto props = ts.session.TryGetMediaPropertiesAsync().get();
                    auto raw_props = ExtractMediaProps(props);
                    if (raw_props.ok)
                    {
                        ts.title = std::move(raw_props.title);
                        ts.artist = std::move(raw_props.artist);
                        ts.album = std::move(raw_props.album);
                        ts.genres = std::move(raw_props.genres);
                        ts.props_loaded = true;
                    }
                }
                catch (...)
                {
                    need_async_props.push_back(ts.session);
                }
            }
            else
            {
                need_async_props.push_back(ts.session);
            }

            // 注意：时间轴采样放在 TryGetMediaPropertiesAsync 之后，防止 IPC 延迟污染样本
            RawPlaybackSample sample = ReadPlaybackAndTimeline(ts.session);
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                ApplySampleLocked(ts, sample, false);
            }
            prepared.push_back(std::move(ts));
        }

        {
            std::lock_guard<std::mutex> lock(state_mutex);
            if (shutdown.load())
                return;

            // 移除已消失的会话
            for (auto it = tracked.begin(); it != tracked.end(); )
            {
                bool still_alive = false;
                for (auto const& pair : live_ncm)
                {
                    if (it->session == pair.first)
                    {
                        still_alive = true;
                        break;
                    }
                }
                if (!still_alive)
                {
                    if (it->subscribed)
                    {
                        to_revoke.push_back({ it->session, it->tok_timeline, it->tok_playback, it->tok_media });
                    }
                    it = tracked.erase(it);
                }
                else
                {
                    ++it;
                }
            }

            // 加入新会话（防并发重复添加）
            for (auto& p : prepared)
            {
                bool dup = false;
                for (auto const& existing : tracked)
                {
                    if (existing.session == p.session)
                    {
                        dup = true;
                        break;
                    }
                }
                if (dup)
                {
                    if (p.subscribed)
                        to_revoke.push_back({ p.session, p.tok_timeline, p.tok_playback, p.tok_media });
                }
                else
                {
                    tracked.push_back(std::move(p));
                }
            }

            last_rescan_steady_ms = CSmtcManager::SteadyMs();
            sessions_dirty = false;
            best = BuildBestInfoLocked();
        }

        // 锁外撤销旧会话的事件监听
        for (auto const& r : to_revoke)
        {
            try { if (r.tok_timeline) r.session.TimelinePropertiesChanged(r.tok_timeline); } catch (...) {}
            try { if (r.tok_playback) r.session.PlaybackInfoChanged(r.tok_playback); } catch (...) {}
            try { if (r.tok_media) r.session.MediaPropertiesChanged(r.tok_media); } catch (...) {}
        }

        PublishAndNotify(best, notify);

        for (auto const& s : need_async_props)
            RequestMediaPropsAsync(s, true);
    }

    void AttachManager(GlobalSystemMediaTransportControlsSessionManager const& mgr, bool allow_sync_props)
    {
        if (shutdown.load() || !mgr)
            return;

        std::weak_ptr<SmtcImpl> weak = shared_from_this();
        winrt::event_token tok_sc{};
        winrt::event_token tok_cc{};
        bool sub = false;

        try
        {
            tok_sc = mgr.SessionsChanged(
                [weak](GlobalSystemMediaTransportControlsSessionManager const&,
                    SessionsChangedEventArgs const&)
                {
                    auto self = weak.lock();
                    if (!self || self->shutdown.load())
                        return;
                    {
                        std::lock_guard<std::mutex> lock(self->state_mutex);
                        self->sessions_dirty = true;
                    }
                    self->RescanSessions(true, false);
                });

            tok_cc = mgr.CurrentSessionChanged(
                [weak](GlobalSystemMediaTransportControlsSessionManager const&,
                    CurrentSessionChangedEventArgs const&)
                {
                    auto self = weak.lock();
                    if (!self || self->shutdown.load())
                        return;
                    {
                        std::lock_guard<std::mutex> lock(self->state_mutex);
                        self->sessions_dirty = true;
                    }
                    self->RescanSessions(true, false);
                });
            sub = true;
        }
        catch (...)
        {
            try { if (tok_sc) mgr.SessionsChanged(tok_sc); } catch (...) {}
            try { if (tok_cc) mgr.CurrentSessionChanged(tok_cc); } catch (...) {}
        }

        {
            std::lock_guard<std::mutex> lock(state_mutex);
            if (shutdown.load())
            {
                if (sub)
                {
                    try { mgr.SessionsChanged(tok_sc); } catch (...) {}
                    try { mgr.CurrentSessionChanged(tok_cc); } catch (...) {}
                }
                return;
            }
            manager = mgr;
            tok_sessions_changed = tok_sc;
            tok_current_changed = tok_cc;
            manager_subscribed = sub;
            sessions_dirty = true;
        }

        ready.store(true);
        RescanSessions(true, allow_sync_props);
    }
};

static std::shared_ptr<SmtcImpl> AsImpl(const std::shared_ptr<void>& p)
{
    return std::static_pointer_cast<SmtcImpl>(p);
}

int64_t CSmtcManager::SteadyMs()
{
    static const int64_t freq = []() -> int64_t {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart;
    }();

    if (freq <= 0)
        return static_cast<int64_t>(GetTickCount64());

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const int64_t sec = now.QuadPart / freq;
    const int64_t rem = now.QuadPart % freq;
    return sec * 1000 + (rem * 1000) / freq;
}

int64_t CSmtcManager::TimeSpanToMs(int64_t duration100ns)
{
    return SafeTimeSpanToMs(duration100ns);
}

CSmtcManager::CSmtcManager() = default;

CSmtcManager::~CSmtcManager()
{
    Shutdown();
}

void CSmtcManager::SetUpdateCallback(UpdateCallback cb)
{
    {
        std::lock_guard<std::mutex> lock(m_cb_mutex);
        m_callback = cb;
    }

    std::shared_ptr<SmtcImpl> impl;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        impl = AsImpl(m_impl);
    }
    if (impl)
    {
        std::lock_guard<std::mutex> lock(impl->cb_mutex);
        impl->callback = std::move(cb);
    }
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

    std::shared_ptr<SmtcImpl> impl;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_initialized.load() || m_init_failed.load())
            return;
        if (!m_impl)
        {
            auto created = std::make_shared<SmtcImpl>();
            {
                std::lock_guard<std::mutex> cblock(m_cb_mutex);
                created->callback = m_callback;
            }
            m_impl = created;
        }
        impl = AsImpl(m_impl);
    }

    if (!impl || impl->shutdown.load())
        return;
    if (impl->ready.load())
    {
        m_initialized.store(true);
        return;
    }

    bool expected = false;
    if (!impl->init_pending.compare_exchange_strong(expected, true))
        return;

    bool is_sta = false;
    try
    {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    }
    catch (winrt::hresult_error const& e)
    {
        if (e.code() == RPC_E_CHANGED_MODE)
        {
            // 当前线程已初始化为 STA（如主程序 UI 线程）：改用非阻塞异步回调初始化
            is_sta = true;
        }
        else
        {
            impl->init_pending.store(false);
            m_init_failed.store(true);
            return;
        }
    }
    catch (...)
    {
        impl->init_pending.store(false);
        m_init_failed.store(true);
        return;
    }

    try
    {
        auto op = GlobalSystemMediaTransportControlsSessionManager::RequestAsync();
        if (!is_sta)
        {
            auto mgr = op.get();
            if (mgr)
            {
                impl->AttachManager(mgr, true);
                m_initialized.store(true);
            }
            impl->init_pending.store(false);
        }
        else
        {
            std::weak_ptr<SmtcImpl> weak = impl;
            op.Completed([weak](
                IAsyncOperation<GlobalSystemMediaTransportControlsSessionManager> const& async_op,
                AsyncStatus status)
            {
                auto self = weak.lock();
                if (!self)
                    return;
                if (status == AsyncStatus::Completed && !self->shutdown.load())
                {
                    try
                    {
                        auto mgr = async_op.GetResults();
                        if (mgr)
                            self->AttachManager(mgr, false);
                    }
                    catch (...)
                    {
                    }
                }
                self->init_pending.store(false);
            });
        }
    }
    catch (...)
    {
        impl->init_pending.store(false);
        m_init_failed.store(true);
    }
}

void CSmtcManager::Shutdown()
{
    std::shared_ptr<SmtcImpl> impl;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        impl = AsImpl(m_impl);
        m_impl.reset();
        m_info = MediaInfo{};
    }

    if (impl)
    {
        impl->shutdown.store(true);
        {
            std::lock_guard<std::mutex> lock(impl->cb_mutex);
            impl->callback = nullptr;
        }

        GlobalSystemMediaTransportControlsSessionManager mgr{ nullptr };
        winrt::event_token tok_sc{};
        winrt::event_token tok_cc{};
        bool mgr_sub = false;
        std::vector<RevokeEntry> to_revoke;

        {
            std::lock_guard<std::mutex> lock(impl->state_mutex);
            mgr = impl->manager;
            tok_sc = impl->tok_sessions_changed;
            tok_cc = impl->tok_current_changed;
            mgr_sub = impl->manager_subscribed;
            impl->manager = nullptr;
            impl->manager_subscribed = false;

            for (auto& ts : impl->tracked)
            {
                if (ts.subscribed)
                    to_revoke.push_back({ ts.session, ts.tok_timeline, ts.tok_playback, ts.tok_media });
            }
            impl->tracked.clear();
        }

        for (auto const& r : to_revoke)
        {
            try { if (r.tok_timeline) r.session.TimelinePropertiesChanged(r.tok_timeline); } catch (...) {}
            try { if (r.tok_playback) r.session.PlaybackInfoChanged(r.tok_playback); } catch (...) {}
            try { if (r.tok_media) r.session.MediaPropertiesChanged(r.tok_media); } catch (...) {}
        }

        if (mgr && mgr_sub)
        {
            try { if (tok_sc) mgr.SessionsChanged(tok_sc); } catch (...) {}
            try { if (tok_cc) mgr.CurrentSessionChanged(tok_cc); } catch (...) {}
        }
    }

    m_initialized.store(false);
    m_init_failed.store(false);
}

void CSmtcManager::Refresh()
{
    EnsureInitialized();

    std::shared_ptr<SmtcImpl> impl;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        impl = AsImpl(m_impl);
    }
    if (!impl || impl->shutdown.load())
        return;

    if (impl->ready.load())
        m_initialized.store(true);
    else
        return;

    // 定期或脏标记时兜底重扫会话列表，之后继续读取已跟踪会话的时间轴与播放状态
    bool need_rescan = false;
    {
        std::lock_guard<std::mutex> lock(impl->state_mutex);
        const int64_t now_steady = SteadyMs();
        if (impl->sessions_dirty || impl->tracked.empty() ||
            (now_steady - impl->last_rescan_steady_ms >= 5000))
        {
            need_rescan = true;
        }
    }

    if (need_rescan)
    {
        impl->RescanSessions(false, false);
    }

    std::vector<GlobalSystemMediaTransportControlsSession> sessions_copy;
    std::vector<GlobalSystemMediaTransportControlsSession> props_refresh;
    {
        std::lock_guard<std::mutex> lock(impl->state_mutex);
        sessions_copy.reserve(impl->tracked.size());
        for (auto const& ts : impl->tracked)
        {
            sessions_copy.push_back(ts.session);
            // 若尚未加载属性，或刚做过 5s 周期巡检，异步刷新一次媒体属性兜底防漏事件
            if (!ts.props_loaded || need_rescan)
                props_refresh.push_back(ts.session);
        }
    }

    // 兜底刷新时间轴与播放状态（无需调用阻塞的 TryGetMediaPropertiesAsync）
    std::vector<std::pair<GlobalSystemMediaTransportControlsSession, RawPlaybackSample>> samples;
    samples.reserve(sessions_copy.size());
    for (auto const& s : sessions_copy)
        samples.emplace_back(s, ReadPlaybackAndTimeline(s));

    MediaInfo best;
    {
        std::lock_guard<std::mutex> lock(impl->state_mutex);
        if (impl->shutdown.load())
            return;
        for (auto const& pair : samples)
        {
            for (auto& ts : impl->tracked)
            {
                if (ts.session == pair.first)
                {
                    impl->ApplySampleLocked(ts, pair.second, false);
                    break;
                }
            }
        }
        best = impl->BuildBestInfoLocked();
    }

    impl->PublishAndNotify(best, false);

    for (auto const& s : props_refresh)
        impl->RequestMediaPropsAsync(s, true);
}

CSmtcManager::MediaInfo CSmtcManager::GetSnapshot() const
{
    std::shared_ptr<SmtcImpl> impl;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        impl = AsImpl(m_impl);
    }
    if (!impl)
        return MediaInfo{};

    std::lock_guard<std::mutex> lock(impl->snapshot_mutex);
    return impl->snapshot;
}
