#include "pch.h"
#include "DataManager.h"
#include "NcmLyrics.h"
#include <thread>

CDataManager CDataManager::m_instance;

CDataManager::CDataManager() = default;

CDataManager::~CDataManager()
{
    for (int i = 0; i < 40 && m_ncm_fetching.load(); ++i)
        Sleep(50);

    SaveConfig();
    m_smtc.Shutdown();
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
    static LARGE_INTEGER freq{};
    static bool inited = false;
    if (!inited)
    {
        QueryPerformanceFrequency(&freq);
        inited = true;
    }
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    if (freq.QuadPart == 0)
        return static_cast<int64_t>(GetTickCount64());
    return now.QuadPart * 1000 / freq.QuadPart;
}

void CDataManager::AnchorClock(int64_t position_ms, bool playing)
{
    if (position_ms < 0)
        position_ms = 0;
    m_clock_base_pos_ms = position_ms;
    m_clock_base_steady_ms = SteadyMs();
    m_clock_playing = playing;
    m_clock_valid = true;
}

void CDataManager::ResetClock()
{
    m_clock_valid = false;
    m_clock_playing = false;
    m_clock_base_pos_ms = 0;
    m_clock_base_steady_ms = 0;
    m_clock_duration_ms = 0;
}

int64_t CDataManager::GetLocalPositionMs() const
{
    if (!m_clock_valid)
        return 0;

    int64_t pos = m_clock_base_pos_ms;
    if (m_clock_playing)
        pos += SteadyMs() - m_clock_base_steady_ms;

    if (pos < 0)
        pos = 0;
    if (m_clock_duration_ms > 0 && pos > m_clock_duration_ms)
        pos = m_clock_duration_ms;
    return pos;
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
}

void CDataManager::RequestNcmLyrics(uint64_t song_id)
{
    if (song_id == 0)
        return;
    if (m_ncm_fetching.load())
        return;

    wchar_t key_buf[64];
    swprintf_s(key_buf, L"ncm:%llu", static_cast<unsigned long long>(song_id));
    if (m_loaded_key == key_buf && m_has_lrc)
        return;

    m_ncm_fetching.store(true);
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
    bool ready = false;

    {
        std::lock_guard<std::mutex> lock(m_ncm_pending_mutex);
        if (!m_ncm_pending_ready)
            return;
        ready = true;
        id = m_ncm_pending_id;
        lrc = std::move(m_ncm_pending_lrc);
        tlyric = std::move(m_ncm_pending_tlyric);
        desc = std::move(m_ncm_pending_desc);
        ok = m_ncm_pending_ok;
        m_ncm_pending_ready = false;
    }

    if (!ready)
        return;

    wchar_t key_buf[64];
    swprintf_s(key_buf, L"ncm:%llu", static_cast<unsigned long long>(id));

    std::lock_guard<std::mutex> lock(m_lrc_mutex);
    if (ok && m_lrc.LoadBilingual(lrc, tlyric, desc))
    {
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

void CDataManager::TryLoadNcmLyrics(const CSmtcManager::MediaInfo& info)
{
    ApplyPendingNcmLyrics();

    if (!NcmLyrics::IsCloudMusicApp(info.app_id))
    {
        if (m_is_cloudmusic || m_has_lrc || !m_loaded_key.empty())
            ResetLyricsCache();
        m_load_state = LyricLoadState::Idle;
        return;
    }

    const uint64_t song_id = NcmLyrics::ParseSongIdFromGenres(info.genres);
    if (song_id == 0)
    {
        if (m_has_lrc || !m_loaded_key.empty())
            ResetLyricsCache();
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
            std::lock_guard<std::mutex> lock(m_lrc_mutex);
            m_lrc.Clear();
            m_has_lrc = false;
        }
        m_lyric_source = L"正在加载歌词...";
        m_load_state = LyricLoadState::Loading;
    }

    if (m_ncm_fetching.load() && m_ncm_fetching_id.load() == song_id)
    {
        m_load_state = LyricLoadState::Loading;
        m_lyric_source = L"正在加载歌词...";
    }

    if (m_loaded_key != fail_key)
        RequestNcmLyrics(song_id);
}

void CDataManager::ResetLyricsCache()
{
    std::lock_guard<std::mutex> lock(m_lrc_mutex);
    m_loaded_key.clear();
    m_media_key.clear();
    m_lrc.Clear();
    m_has_lrc = false;
    m_lyric_source.clear();
    m_load_state = LyricLoadState::Idle;
    m_showing_status = false;
    ResetClock();
}

bool CDataManager::ShouldHideDisplay() const
{
    // 非网易云不显示
    if (!m_is_cloudmusic)
        return true;
    // 暂停且开启隐藏：歌词与状态都不显示
    if (m_setting_data.hide_when_paused && !m_is_playing)
        return true;
    // 网易云下：Ready 显示歌词，其它状态显示状态文案
    return false;
}

void CDataManager::RefreshLyricDisplay()
{
    m_lyric_text.clear();
    m_second_line_text.clear();
    m_second_is_translation = false;
    m_showing_status = false;

    if (!m_is_cloudmusic)
        return;
    if (m_setting_data.hide_when_paused && !m_is_playing)
        return;

    auto fmt = [](int64_t ms) {
        wchar_t b[32];
        swprintf_s(b, L"%02lld:%02lld", static_cast<long long>(ms / 60000),
            static_cast<long long>((ms / 1000) % 60));
        return std::wstring(b);
    };

    // 未就绪：显示加载/失败等状态
    if (m_load_state != LyricLoadState::Ready || !m_has_lrc)
    {
        m_showing_status = true;
        switch (m_load_state)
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
            else if (!m_lyric_source.empty())
                m_lyric_text = m_lyric_source;
            else
                m_lyric_text = L"暂无歌词";
            break;
        }

        std::wstringstream tip;
        if (!m_tip_title.empty() || !m_tip_artist.empty())
        {
            if (!m_tip_artist.empty())
                tip << m_tip_artist;
            if (!m_tip_title.empty())
            {
                if (!m_tip_artist.empty())
                    tip << L" - ";
                tip << m_tip_title;
            }
            tip << L"\r\n";
        }
        tip << m_lyric_text;
        if (!m_lyric_source.empty() && m_lyric_source != m_lyric_text)
            tip << L"\r\n" << m_lyric_source;
        m_tooltip_text = tip.str();
        return;
    }

    const int64_t pos = GetLocalPositionMs();

    {
        std::lock_guard<std::mutex> lock(m_lrc_mutex);
        m_lyric_text = m_lrc.GetCurrentLine(pos);
        m_second_line_text = m_lrc.GetCurrentTranslation(pos);
        m_second_is_translation = !m_second_line_text.empty();
        // 有歌词但当前时刻尚无文本（如前奏）
        if (m_lyric_text.empty() && !m_lrc.Empty())
        {
            m_showing_status = true;
            m_lyric_text = L"♪";
        }
    }

    std::wstringstream tip;
    if (!m_tip_artist.empty())
        tip << m_tip_artist;
    if (!m_tip_title.empty())
    {
        if (!m_tip_artist.empty())
            tip << L" - ";
        tip << m_tip_title;
    }
    if (!m_tip_genres.empty())
        tip << L"\r\nGenres: " << m_tip_genres;

    tip << L"\r\n" << fmt(pos);
    if (m_tip_duration_ms > 0)
        tip << L" / " << fmt(m_tip_duration_ms);
    tip << L" (本地计时)";

    if (!m_lyric_source.empty())
        tip << L"\r\n歌词: " << m_lyric_source;

    m_tooltip_text = tip.str();
}

void CDataManager::Update()
{
    m_smtc.Refresh();
    auto info = m_smtc.GetSnapshot();

    const bool cloud = info.valid && NcmLyrics::IsCloudMusicApp(info.app_id);
    const bool playing = (info.status == CSmtcManager::PlaybackStatus::Playing);
    const uint64_t song_id = cloud ? NcmLyrics::ParseSongIdFromGenres(info.genres) : 0;

    if (!cloud)
    {
        if (m_is_cloudmusic || m_has_lrc || !m_loaded_key.empty() || m_clock_valid)
            ResetLyricsCache();
        m_is_cloudmusic = false;
        m_is_playing = false;
        m_load_state = LyricLoadState::Idle;
        m_showing_status = false;
        m_tip_title.clear();
        m_tip_artist.clear();
        m_tip_genres.clear();
        m_tip_duration_ms = 0;
        m_tooltip_text.clear();
        m_lyric_text.clear();
        m_second_line_text.clear();
        m_second_is_translation = false;
        return;
    }

    m_is_cloudmusic = true;
    m_tip_title = info.title;
    m_tip_artist = info.artist;
    m_tip_genres = info.genres;
    m_tip_duration_ms = info.duration_ms;
    m_clock_duration_ms = info.duration_ms;

    // 拉词：仅在曲目 id 变化时触发
    TryLoadNcmLyrics(info);

    const std::wstring media_key = MakeMediaKey(info, song_id);
    const bool media_changed = (media_key != m_media_key);
    const bool play_state_changed = (playing != m_is_playing);

    // 每次 SMTC 更新都校验本地时钟；仅在「信息变化 / 播停 / 拖动进度」时重锚
    // SMTC 进度本身有抖动，用阈值避免误判
    static constexpr int64_t kSeekResyncThresholdMs = 1500;

    if (media_changed)
    {
        // 首次连接 / 切歌：用当前 SMTC 进度锚定
        m_media_key = media_key;
        AnchorClock(info.position_ms, playing);
    }
    else if (play_state_changed)
    {
        if (playing)
        {
            // 从暂停恢复：再读一次 SMTC 进度作为新锚点
            AnchorClock(info.position_ms, true);
        }
        else
        {
            // 暂停：冻结在本地估计位置
            AnchorClock(GetLocalPositionMs(), false);
        }
    }
    else if (m_clock_valid)
    {
        // 播放信息未变：检查是否拖动了进度条（本地与 SMTC 偏差过大）
        const int64_t local_pos = GetLocalPositionMs();
        const int64_t smtc_pos = info.position_ms >= 0 ? info.position_ms : 0;
        int64_t delta = local_pos - smtc_pos;
        if (delta < 0)
            delta = -delta;

        if (delta >= kSeekResyncThresholdMs)
        {
            // 判定为 seek / 大幅漂移，用 SMTC 重锚
            AnchorClock(smtc_pos, playing);
        }
        // 偏差在阈值内：忽略 SMTC 进度，继续本地计时
    }
    else
    {
        // 时钟尚未建立（异常恢复）
        AnchorClock(info.position_ms, playing);
    }

    m_is_playing = playing;

    RefreshLyricDisplay();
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
