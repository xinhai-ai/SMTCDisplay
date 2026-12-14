#include "pch.h"
#include "DataManager.h"
#include "NcmLyrics.h"
#include <thread>
#include <cmath>
#include <algorithm>

CDataManager CDataManager::m_instance;

CDataManager::CDataManager() = default;

CDataManager::~CDataManager()
{
    m_visualizer.Shutdown();
    m_smtc.SetUpdateCallback(nullptr);
    m_smtc.Shutdown();

    for (int i = 0; i < 40 && m_ncm_fetching.load(); ++i)
        Sleep(50);

    SaveConfig();
}

CDataManager& CDataManager::Instance()
{
    return m_instance;
}

static void WritePrivateProfileIntW_(const wchar_t* app, const wchar_t* key, int value, const wchar_t* path)
{
    wchar_t buff[32];
    swprintf_s(buff, L"%d", value);
    WritePrivateProfileStringW(app, key, buff, path);
}

int64_t CDataManager::SteadyMs()
{
    return CSmtcManager::SteadyMs();
}

void CDataManager::AnchorClockLocked(int64_t position_ms, int64_t steady_ms, double rate, bool playing)
{
    if (position_ms < 0)
        position_ms = 0;
    if (m_clock_duration_ms > 0 && position_ms > m_clock_duration_ms)
        position_ms = m_clock_duration_ms;
    if (rate <= 0.05 || rate > 8.0)
        rate = 1.0;

    m_clock_base_pos_ms = position_ms;
    m_clock_base_steady_ms = (steady_ms > 0) ? steady_ms : SteadyMs();
    m_clock_rate = rate;
    m_clock_playing = playing;
    m_clock_valid = true;
}

void CDataManager::ResetClockLocked()
{
    m_clock_valid = false;
    m_clock_playing = false;
    m_clock_base_pos_ms = 0;
    m_clock_base_steady_ms = 0;
    m_clock_duration_ms = 0;
    m_clock_rate = 1.0;
    m_last_timeline_seq = 0;
    m_fast_converge_remaining = 0;
    m_err_window.clear();
}

int64_t CDataManager::PredictLocalPosLocked(int64_t steady_ms) const
{
    if (!m_clock_valid)
        return 0;

    int64_t pos = m_clock_base_pos_ms;
    if (m_clock_playing)
    {
        const int64_t elapsed = steady_ms - m_clock_base_steady_ms;
        pos += static_cast<int64_t>(std::llround(static_cast<double>(elapsed) * m_clock_rate));
    }

    if (pos < 0)
        pos = 0;
    if (m_clock_duration_ms > 0 && pos > m_clock_duration_ms)
        pos = m_clock_duration_ms;
    return pos;
}

int64_t CDataManager::GetLocalPositionMs() const
{
    std::lock_guard<std::mutex> lock(m_state_mutex);
    return PredictLocalPosLocked(SteadyMs());
}

bool CDataManager::IsCloudMusicSession() const
{
    std::lock_guard<std::mutex> lock(m_state_mutex);
    return m_is_cloudmusic;
}

LyricLoadState CDataManager::GetLoadState() const
{
    std::lock_guard<std::mutex> lock(m_state_mutex);
    return m_load_state;
}

std::wstring CDataManager::MakeMediaKey(const CSmtcManager::MediaInfo& info, uint64_t song_id)
{
    if (song_id != 0)
    {
        wchar_t buf[64];
        swprintf_s(buf, L"ncm:%llu", static_cast<unsigned long long>(song_id));
        return buf;
    }
    return info.app_id + L"|" + info.title + L"|" + info.artist + L"|" + info.genres;
}

void CDataManager::LoadConfig(const std::wstring& config_dir)
{
    HMODULE hModule = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&m_instance), &hModule);

    wchar_t module_path[MAX_PATH] = {};
    GetModuleFileNameW(hModule, module_path, MAX_PATH);
    std::wstring path = module_path;

    if (!config_dir.empty())
    {
        size_t pos = path.find_last_of(L"\\/");
        std::wstring file_name = (pos == std::wstring::npos) ? path : path.substr(pos + 1);
        path = config_dir;
        if (!path.empty() && path.back() != L'\\' && path.back() != L'/')
            path.push_back(L'\\');
        path += file_name;
    }
    path += L".ini";
    m_config_path = path;

    m_setting_data.window_width = GetPrivateProfileIntW(L"config", L"window_width", 220, m_config_path.c_str());
    if (m_setting_data.window_width < 40)
        m_setting_data.window_width = 40;
    if (m_setting_data.window_width > 2000)
        m_setting_data.window_width = 2000;

    m_setting_data.hide_when_paused = GetPrivateProfileIntW(L"config", L"hide_when_paused", 1, m_config_path.c_str()) != 0;
    m_setting_data.enable_scroll = GetPrivateProfileIntW(L"config", L"enable_scroll", 1, m_config_path.c_str()) != 0;
    m_setting_data.align = static_cast<LyricAlign>(
        GetPrivateProfileIntW(L"config", L"align", 0, m_config_path.c_str()));

    wchar_t offset_buf[32] = {};
    GetPrivateProfileStringW(L"config", L"lyric_offset_ms", L"0", offset_buf, 32, m_config_path.c_str());
    int offset_ms = _wtoi(offset_buf);
    if (offset_ms < -5000)
        offset_ms = -5000;
    if (offset_ms > 5000)
        offset_ms = 5000;
    m_setting_data.lyric_offset_ms = offset_ms;

    int spec_w = GetPrivateProfileIntW(L"config", L"spectrum_width", 80, m_config_path.c_str());
    if (spec_w < 30)
        spec_w = 30;
    if (spec_w > 600)
        spec_w = 600;
    m_setting_data.spectrum_width = spec_w;

    int vis_style = GetPrivateProfileIntW(L"config", L"visualizer_style", 0, m_config_path.c_str());
    if (vis_style < 0 || vis_style > 2)
        vis_style = 0;
    m_setting_data.visualizer_style = static_cast<VisualizerStyle>(vis_style);
    m_setting_data.lyric_bg_wave = GetPrivateProfileIntW(L"config", L"lyric_bg_wave", 1, m_config_path.c_str()) != 0;

    int wave_op = GetPrivateProfileIntW(L"config", L"wave_opacity", 35, m_config_path.c_str());
    if (wave_op < 5)
        wave_op = 5;
    if (wave_op > 100)
        wave_op = 100;
    m_setting_data.wave_opacity = wave_op;
    m_setting_data.wave_fallback_global = GetPrivateProfileIntW(L"config", L"wave_fallback_global", 1, m_config_path.c_str()) != 0;

    // 绑定 SMTC 事件驱动回调：收到时间轴/播放状态/曲目变化立即更新时钟与歌词状态
    m_smtc.SetUpdateCallback([this](const CSmtcManager::MediaInfo& info) {
        OnSmtcUpdate(info);
    });
    m_smtc.Initialize();
}

void CDataManager::SaveConfig() const
{
    if (m_config_path.empty())
        return;

    WritePrivateProfileIntW_(L"config", L"window_width", m_setting_data.window_width, m_config_path.c_str());
    WritePrivateProfileIntW_(L"config", L"hide_when_paused", m_setting_data.hide_when_paused ? 1 : 0, m_config_path.c_str());
    WritePrivateProfileIntW_(L"config", L"enable_scroll", m_setting_data.enable_scroll ? 1 : 0, m_config_path.c_str());
    WritePrivateProfileIntW_(L"config", L"align", static_cast<int>(m_setting_data.align), m_config_path.c_str());
    WritePrivateProfileIntW_(L"config", L"lyric_offset_ms", m_setting_data.lyric_offset_ms, m_config_path.c_str());
    WritePrivateProfileIntW_(L"config", L"spectrum_width", m_setting_data.spectrum_width, m_config_path.c_str());
    WritePrivateProfileIntW_(L"config", L"visualizer_style", static_cast<int>(m_setting_data.visualizer_style), m_config_path.c_str());
    WritePrivateProfileIntW_(L"config", L"lyric_bg_wave", m_setting_data.lyric_bg_wave ? 1 : 0, m_config_path.c_str());
    WritePrivateProfileIntW_(L"config", L"wave_opacity", m_setting_data.wave_opacity, m_config_path.c_str());
    WritePrivateProfileIntW_(L"config", L"wave_fallback_global", m_setting_data.wave_fallback_global ? 1 : 0, m_config_path.c_str());
}

void CDataManager::RequestNcmLyrics(uint64_t song_id)
{
    if (song_id == 0)
        return;

    bool expected = false;
    if (!m_ncm_fetching.compare_exchange_strong(expected, true))
        return;

    m_ncm_fetching_id.store(song_id);

    std::thread([this, song_id]() {
        std::wstring lrc;
        std::wstring tlyric;
        std::wstring desc;
        bool ok = NcmLyrics::FetchLyrics(song_id, lrc, tlyric, desc);

        {
            std::lock_guard<std::mutex> lock(m_ncm_pending_mutex);
            m_ncm_pending_id = song_id;
            m_ncm_pending_lrc = std::move(lrc);
            m_ncm_pending_tlyric = std::move(tlyric);
            m_ncm_pending_desc = std::move(desc);
            m_ncm_pending_ok = ok;
            m_ncm_pending_ready = true;
        }

        m_ncm_fetching.store(false);
    }).detach();
}

void CDataManager::ApplyPendingNcmLyrics()
{
    uint64_t id = 0;
    std::wstring lrc;
    std::wstring tlyric;
    std::wstring desc;
    bool ok = false;

    {
        std::lock_guard<std::mutex> lock(m_ncm_pending_mutex);
        if (!m_ncm_pending_ready)
            return;
        id = m_ncm_pending_id;
        lrc = std::move(m_ncm_pending_lrc);
        tlyric = std::move(m_ncm_pending_tlyric);
        desc = std::move(m_ncm_pending_desc);
        ok = m_ncm_pending_ok;
        m_ncm_pending_ready = false;
    }

    // 在锁外解析 LRC，避免占用状态/绘制锁
    CLrcParser parsed;
    const bool parsed_ok = ok && parsed.LoadBilingual(lrc, tlyric, desc);

    wchar_t key_buf[64];
    swprintf_s(key_buf, L"ncm:%llu", static_cast<unsigned long long>(id));

    uint64_t refetch_song_id = 0;
    {
        std::lock_guard<std::mutex> state_lock(m_state_mutex);
        // 如果网络返回期间已经切歌，丢弃过期结果，并触发当前曲目的拉取
        if (m_current_song_id != 0 && m_current_song_id != id)
        {
            wchar_t cur_key[64];
            swprintf_s(cur_key, L"ncm:%llu", static_cast<unsigned long long>(m_current_song_id));
            if (m_loaded_key != cur_key && m_loaded_key != (std::wstring(cur_key) + L":fail"))
                refetch_song_id = m_current_song_id;
        }
        else if (m_current_song_id == id)
        {
            std::lock_guard<std::mutex> lrc_lock(m_lrc_mutex);
            if (parsed_ok)
            {
                m_lrc = std::move(parsed);
                m_has_lrc = true;
                m_loaded_key = key_buf;
                m_lyric_source = desc;
                m_load_state = LyricLoadState::Ready;
            }
            else
            {
                m_loaded_key = std::wstring(key_buf) + L":fail";
                m_has_lrc = false;
                m_lrc.Clear();
                m_lyric_source = L"歌词加载失败";
                m_load_state = LyricLoadState::Failed;
            }
        }
    }

    if (refetch_song_id != 0)
        RequestNcmLyrics(refetch_song_id);
}

void CDataManager::TryLoadNcmLyrics(bool is_cloud, uint64_t song_id)
{
    ApplyPendingNcmLyrics();

    uint64_t need_fetch_id = 0;
    {
        std::lock_guard<std::mutex> state_lock(m_state_mutex);
        if (!is_cloud)
        {
            if (m_is_cloudmusic || m_has_lrc || !m_loaded_key.empty())
            {
                std::lock_guard<std::mutex> lrc_lock(m_lrc_mutex);
                m_loaded_key.clear();
                m_lrc.Clear();
                m_has_lrc = false;
                m_lyric_source.clear();
            }
            m_current_song_id = 0;
            m_load_state = LyricLoadState::Idle;
            return;
        }

        m_current_song_id = song_id;
        if (song_id == 0)
        {
            if (m_has_lrc || !m_loaded_key.empty())
            {
                std::lock_guard<std::mutex> lrc_lock(m_lrc_mutex);
                m_loaded_key.clear();
                m_lrc.Clear();
                m_has_lrc = false;
            }
            m_lyric_source = L"未解析到歌曲 id";
            m_load_state = LyricLoadState::WaitingId;
            return;
        }

        wchar_t key_buf[64];
        swprintf_s(key_buf, L"ncm:%llu", static_cast<unsigned long long>(song_id));
        const std::wstring fail_key = std::wstring(key_buf) + L":fail";

        if (m_loaded_key == key_buf && m_has_lrc)
        {
            m_load_state = LyricLoadState::Ready;
            return;
        }

        if (m_loaded_key == fail_key)
        {
            m_load_state = LyricLoadState::Failed;
            m_lyric_source = L"歌词加载失败";
            return;
        }

        if (m_loaded_key != key_buf)
        {
            if (m_has_lrc || !m_loaded_key.empty())
            {
                std::lock_guard<std::mutex> lrc_lock(m_lrc_mutex);
                m_lrc.Clear();
                m_has_lrc = false;
                m_loaded_key.clear();
            }
            m_lyric_source = L"正在加载歌词...";
            m_load_state = LyricLoadState::Loading;
        }

        if (m_ncm_fetching.load() && m_ncm_fetching_id.load() == song_id)
        {
            m_load_state = LyricLoadState::Loading;
            m_lyric_source = L"正在加载歌词...";
        }
        else
        {
            need_fetch_id = song_id;
        }
    }

    if (need_fetch_id != 0)
        RequestNcmLyrics(need_fetch_id);
}

void CDataManager::ResetLyricsCache()
{
    std::lock_guard<std::mutex> state_lock(m_state_mutex);
    std::lock_guard<std::mutex> lrc_lock(m_lrc_mutex);
    m_loaded_key.clear();
    m_media_key.clear();
    m_current_song_id = 0;
    m_lrc.Clear();
    m_has_lrc = false;
    m_lyric_source.clear();
    m_load_state = LyricLoadState::Idle;
    ResetClockLocked();
}

bool CDataManager::ShouldHideDisplay() const
{
    std::lock_guard<std::mutex> lock(m_state_mutex);
    // 非网易云不显示
    if (!m_is_cloudmusic)
        return true;
    // 暂停且开启隐藏：歌词与状态都不显示
    if (m_setting_data.hide_when_paused && !m_is_playing)
        return true;
    // 网易云下：Ready 显示歌词，其它状态显示状态文案
    return false;
}

bool CDataManager::ShouldHideSpectrum(const CAudioVisualizer::VisualData& vis) const
{
    if (!m_setting_data.hide_when_paused)
        return false;

    if (m_setting_data.wave_fallback_global)
        return !vis.has_signal;

    bool is_cloud = false;
    bool is_playing = false;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        is_cloud = m_is_cloudmusic;
        is_playing = m_is_playing;
    }

    // 网易云会话存在时，跟随网易云播停状态；否则按系统是否有音频信号决定
    if (is_cloud)
        return !is_playing;
    return !vis.has_signal;
}

void CDataManager::TouchVisualizer()
{
    m_visualizer.Touch();
}

CAudioVisualizer::VisualData CDataManager::GetVisualSnapshot() const
{
    return m_visualizer.GetSnapshot();
}

void CDataManager::RefreshLyricDisplay()
{
    // 若后台拉词刚完成，直接在下一次 UI 刷新时生效，不等下个 DataRequired 周期
    ApplyPendingNcmLyrics();

    m_lyric_text.clear();
    m_second_line_text.clear();
    m_second_is_translation = false;
    m_showing_status = false;

    bool is_cloud = false;
    bool is_playing = false;
    bool has_lrc = false;
    LyricLoadState load_state = LyricLoadState::Idle;
    int64_t pos_ms = 0;
    int64_t duration_ms = 0;
    int64_t timeline_age_ms = 0;
    bool has_updated_time = false;
    std::wstring lyric_source;
    std::wstring tip_title;
    std::wstring tip_artist;
    std::wstring tip_genres;

    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        is_cloud = m_is_cloudmusic;
        is_playing = m_is_playing;
        has_lrc = m_has_lrc;
        load_state = m_load_state;
        pos_ms = PredictLocalPosLocked(SteadyMs());
        duration_ms = m_tip_duration_ms;
        timeline_age_ms = m_last_timeline_age_ms;
        has_updated_time = m_last_has_updated_time;
        lyric_source = m_lyric_source;
        tip_title = m_tip_title;
        tip_artist = m_tip_artist;
        tip_genres = m_tip_genres;
    }

    if (!is_cloud || (m_setting_data.hide_when_paused && !is_playing))
    {
        if (m_setting_data.wave_fallback_global && m_visualizer.GetSnapshot().has_signal)
            m_tooltip_text = L"系统全局音频波形";
        else
            m_tooltip_text.clear();
        return;
    }

    auto fmt = [](int64_t ms) {
        if (ms < 0)
            ms = 0;
        wchar_t b[32];
        swprintf_s(b, L"%02lld:%02lld", static_cast<long long>(ms / 60000),
            static_cast<long long>((ms / 1000) % 60));
        return std::wstring(b);
    };

    // 未就绪：显示加载/失败等状态
    if (load_state != LyricLoadState::Ready || !has_lrc)
    {
        m_showing_status = true;
        switch (load_state)
        {
        case LyricLoadState::Loading:
            m_lyric_text = L"正在加载歌词...";
            break;
        case LyricLoadState::Failed:
            m_lyric_text = L"歌词加载失败";
            break;
        case LyricLoadState::WaitingId:
            m_lyric_text = L"等待歌曲信息...";
            break;
        default:
            if (m_ncm_fetching.load())
                m_lyric_text = L"正在加载歌词...";
            else if (!lyric_source.empty())
                m_lyric_text = lyric_source;
            else
                m_lyric_text = L"暂无歌词";
            break;
        }

        std::wstringstream tip;
        if (!tip_title.empty() || !tip_artist.empty())
        {
            if (!tip_artist.empty())
                tip << tip_artist;
            if (!tip_title.empty())
            {
                if (!tip_artist.empty())
                    tip << L" - ";
                tip << tip_title;
            }
            tip << L"\r\n";
        }
        tip << m_lyric_text;
        if (!lyric_source.empty() && lyric_source != m_lyric_text)
            tip << L"\r\n" << lyric_source;
        m_tooltip_text = tip.str();
        return;
    }

    int64_t lookup_pos = pos_ms + static_cast<int64_t>(m_setting_data.lyric_offset_ms);
    if (lookup_pos < 0)
        lookup_pos = 0;

    {
        std::lock_guard<std::mutex> lock(m_lrc_mutex);
        m_lyric_text = m_lrc.GetCurrentLine(lookup_pos);
        m_second_line_text = m_lrc.GetCurrentTranslation(lookup_pos);
        m_second_is_translation = !m_second_line_text.empty();
        // 有歌词但当前时刻尚无文本（如前奏）
        if (m_lyric_text.empty() && !m_lrc.Empty())
        {
            m_showing_status = true;
            m_lyric_text = L"♪";
        }
    }

    std::wstringstream tip;
    if (!tip_artist.empty())
        tip << tip_artist;
    if (!tip_title.empty())
    {
        if (!tip_artist.empty())
            tip << L" - ";
        tip << tip_title;
    }
    if (!tip_genres.empty())
        tip << L"\r\nGenres: " << tip_genres;

    tip << L"\r\n" << fmt(pos_ms);
    if (duration_ms > 0)
        tip << L" / " << fmt(duration_ms);
    tip << (has_updated_time ? L" (SMTC外推+本地校准)" : L" (本地计时)");
    if (m_setting_data.lyric_offset_ms != 0)
    {
        tip << L" 偏移 " << (m_setting_data.lyric_offset_ms > 0 ? L"+" : L"")
            << m_setting_data.lyric_offset_ms << L"ms";
    }
    if (has_updated_time && timeline_age_ms > 0)
    {
        tip << L" [age " << timeline_age_ms << L"ms]";
    }

    if (!lyric_source.empty())
        tip << L"\r\n歌词: " << lyric_source;

    m_tooltip_text = tip.str();
}

void CDataManager::OnSmtcUpdate(const CSmtcManager::MediaInfo& info)
{
    ProcessSmtcInfo(info);
}

void CDataManager::ProcessSmtcInfo(const CSmtcManager::MediaInfo& info)
{
    const bool cloud = info.valid && NcmLyrics::IsCloudMusicApp(info.app_id);
    const bool playing = (info.status == CSmtcManager::PlaybackStatus::Playing);
    const uint64_t song_id = cloud ? NcmLyrics::ParseSongIdFromGenres(info.genres) : 0;

    if (!cloud)
    {
        std::lock_guard<std::mutex> state_lock(m_state_mutex);
        if (m_is_cloudmusic || m_has_lrc || !m_loaded_key.empty() || m_clock_valid)
        {
            std::lock_guard<std::mutex> lrc_lock(m_lrc_mutex);
            m_loaded_key.clear();
            m_media_key.clear();
            m_current_song_id = 0;
            m_lrc.Clear();
            m_has_lrc = false;
            m_lyric_source.clear();
            ResetClockLocked();
        }
        m_is_cloudmusic = false;
        m_is_playing = false;
        m_load_state = LyricLoadState::Idle;
        m_tip_title.clear();
        m_tip_artist.clear();
        m_tip_genres.clear();
        m_tip_duration_ms = 0;
        m_last_timeline_age_ms = 0;
        m_last_has_updated_time = false;
        return;
    }

    // 拉词：仅在曲目 id 变化或尚未就绪时触发
    TryLoadNcmLyrics(true, song_id);

    const std::wstring media_key = MakeMediaKey(info, song_id);
    const int64_t sample_steady = (info.sample_steady_ms > 0) ? info.sample_steady_ms : SteadyMs();
    const double rate = (info.playback_rate > 0.05 && info.playback_rate <= 8.0) ? info.playback_rate : 1.0;

    // 校准参数：
    // - 偏差 >= 1500ms 视为拖动进度条/大幅跳变，立即硬重锚
    // - 因为 IPC/客户端推送延迟只会让上报位置“偏慢”不会“超前”：
    //   当新采样显示 SMTC 超前本地时钟（err_ms > 0），说明本地确实滞后，应快速追赶；
    //   当新采样显示 SMTC 落后本地时钟（err_ms < 0），可能是单次推送抖动，
    //   仅在连续多个新采样的“最大（最不负）误差”仍 <= -120ms 时才平滑回拉。
    static constexpr int64_t kSeekResyncThresholdMs = 1500;
    static constexpr int64_t kLeadCatchupMinMs = 40;
    static constexpr int64_t kLeadSnapThresholdMs = 220;
    static constexpr int64_t kLagPullbackThresholdMs = 120;
    static constexpr size_t kErrWindowSize = 4;

    std::lock_guard<std::mutex> lock(m_state_mutex);

    m_is_cloudmusic = true;
    m_tip_title = info.title;
    m_tip_artist = info.artist;
    m_tip_genres = info.genres;
    m_tip_duration_ms = info.duration_ms;
    m_clock_duration_ms = info.duration_ms;
    m_last_timeline_age_ms = info.timeline_age_ms;
    m_last_has_updated_time = info.has_last_updated;

    const bool media_changed = (media_key != m_media_key);
    const bool play_state_changed = (playing != m_is_playing);
    const bool is_fresh_timeline = (info.timeline_seq != 0 && info.timeline_seq != m_last_timeline_seq);

    if (media_changed)
    {
        // 首次连接 / 切歌：先用当前经 LastUpdatedTime 外推的位置锚定，
        // 并允许后续前 3 次新时间轴采样快速收敛（消除起播缓冲瞬态误差）
        m_media_key = media_key;
        m_last_timeline_seq = info.timeline_seq;
        m_err_window.clear();
        m_fast_converge_remaining = 3;
        AnchorClockLocked(info.position_ms, sample_steady, rate, playing);
    }
    else if (play_state_changed)
    {
        m_err_window.clear();
        if (playing)
        {
            // 从暂停恢复：设置快速收敛窗口，收到恢复后的首个新时间轴立即精确对齐
            m_fast_converge_remaining = 3;
            if (is_fresh_timeline)
                m_last_timeline_seq = info.timeline_seq;
            AnchorClockLocked(info.position_ms, sample_steady, rate, true);
        }
        else
        {
            // 暂停：若同时带新时间轴则以 SMTC 原始位置冻结，否则冻结在当前本地位置
            if (is_fresh_timeline)
            {
                m_last_timeline_seq = info.timeline_seq;
                AnchorClockLocked(info.raw_position_ms, sample_steady, rate, false);
            }
            else
            {
                AnchorClockLocked(PredictLocalPosLocked(sample_steady), sample_steady, rate, false);
            }
        }
    }
    else if (!m_clock_valid)
    {
        m_last_timeline_seq = info.timeline_seq;
        m_err_window.clear();
        m_fast_converge_remaining = 3;
        AnchorClockLocked(info.position_ms, sample_steady, rate, playing);
    }
    else if (is_fresh_timeline)
    {
        m_last_timeline_seq = info.timeline_seq;

        if (!playing)
        {
            // 暂停期间拖动进度条：直接同步冻结位置
            AnchorClockLocked(info.raw_position_ms, sample_steady, rate, false);
        }
        else
        {
            // 倍速变化时先原地重锚，防止历史 elapsed 按新倍速重算产生跳变
            if (std::abs(rate - m_clock_rate) > 1e-3)
            {
                const int64_t cur = PredictLocalPosLocked(sample_steady);
                AnchorClockLocked(cur, sample_steady, rate, true);
            }

            const int64_t predicted = PredictLocalPosLocked(sample_steady);
            const int64_t err_ms = info.position_ms - predicted;
            const int64_t abs_err = (err_ms < 0) ? -err_ms : err_ms;

            if (abs_err >= kSeekResyncThresholdMs)
            {
                // 拖动进度条 / 大幅跳变：硬重锚并开启短收敛窗口
                AnchorClockLocked(info.position_ms, sample_steady, rate, true);
                m_err_window.clear();
                m_fast_converge_remaining = 2;
            }
            else if (m_fast_converge_remaining > 0)
            {
                --m_fast_converge_remaining;
                if (err_ms > 20 || abs_err >= 120)
                {
                    AnchorClockLocked(info.position_ms, sample_steady, rate, true);
                    m_err_window.clear();
                }
            }
            else
            {
                m_err_window.push_back(err_ms);
                while (m_err_window.size() > kErrWindowSize)
                    m_err_window.pop_front();

                if (err_ms >= kLeadSnapThresholdMs)
                {
                    // SMTC 明显超前本地时钟：直接对齐，立刻消除滞后
                    AnchorClockLocked(info.position_ms, sample_steady, rate, true);
                    m_err_window.clear();
                }
                else if (err_ms >= kLeadCatchupMinMs)
                {
                    // SMTC 小幅超前本地时钟：快速平滑追赶 70%
                    const int64_t adjust = (err_ms * 7) / 10;
                    AnchorClockLocked(predicted + adjust, sample_steady, rate, true);
                    m_err_window.clear();
                }
                else if (m_err_window.size() >= kErrWindowSize)
                {
                    // 仅当连续多个新采样的最小滞后样本仍显示本地偏快时才平滑回拉
                    const int64_t max_err = *std::max_element(m_err_window.begin(), m_err_window.end());
                    if (max_err <= -kLagPullbackThresholdMs)
                    {
                        const int64_t adjust = max_err / 2;
                        AnchorClockLocked(predicted + adjust, sample_steady, rate, true);
                        m_err_window.clear();
                    }
                }
            }
        }
    }

    m_is_playing = playing;
}

void CDataManager::Update()
{
    m_smtc.Refresh();
    auto info = m_smtc.GetSnapshot();
    ProcessSmtcInfo(info);
}

int CDataManager::GetScrollOffset(int text_width, int area_width) const
{
    if (!m_setting_data.enable_scroll || text_width <= area_width || area_width <= 0)
        return 0;

    if (m_scroll_text_cache != m_lyric_text)
    {
        m_scroll_text_cache = m_lyric_text;
        m_scroll_start_tick = GetTickCount64();
    }

    const ULONGLONG elapsed = GetTickCount64() - m_scroll_start_tick;
    const int gap = 40;
    const int distance = text_width + gap;
    const ULONGLONG pause_ms = 1200;
    const double speed = 40.0;
    const ULONGLONG move_ms = static_cast<ULONGLONG>(distance / speed * 1000.0);
    const ULONGLONG cycle = pause_ms + move_ms + pause_ms;
    if (cycle == 0)
        return 0;

    ULONGLONG t = elapsed % cycle;
    if (t < pause_ms)
        return 0;
    t -= pause_ms;
    if (t >= move_ms)
        return distance;
    return static_cast<int>(t * speed / 1000.0);
}
