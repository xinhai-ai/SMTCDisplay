#pragma once
#include "SmtcManager.h"
#include "LrcParser.h"
#include <string>
#include <mutex>
#include <atomic>
#include <cstdint>

#define g_data CDataManager::Instance()

enum class LyricAlign
{
    Left = 0,
    Center = 1,
    Right = 2
};

// 歌词加载状态（界面可见提示）
enum class LyricLoadState
{
    Idle = 0,       // 非网易云 / 无会话
    WaitingId,      // 网易云但尚无 NCM-id
    Loading,        // 正在请求歌词 API
    Ready,          // 已加载，可同步显示
    Failed,         // 请求或解析失败
};

struct SettingData
{
    int window_width = 220;           // custom-draw width @ 96DPI
    bool hide_when_paused = true;     // 暂停时隐藏
    bool enable_scroll = true;        // 长歌词滚动
    LyricAlign align = LyricAlign::Left;
};

class CDataManager
{
public:
    static CDataManager& Instance();

    void LoadConfig(const std::wstring& config_dir);
    void SaveConfig() const;

    // 由主程序周期性调用：只处理 SMTC「播放信息变化」与拉词，不用 SMTC 推进歌词
    void Update();

    // 绘制/取值前调用：用内置时钟刷新当前歌词行
    void RefreshLyricDisplay();

    void ResetLyricsCache();

    const std::wstring& GetLyricText() const { return m_lyric_text; }
    const std::wstring& GetSecondLineText() const { return m_second_line_text; }
    bool IsSecondLineTranslation() const { return m_second_is_translation; }
    const std::wstring& GetTooltipText() const { return m_tooltip_text; }

    bool IsCloudMusicSession() const { return m_is_cloudmusic; }
    bool ShouldHideDisplay() const;
    LyricLoadState GetLoadState() const { return m_load_state; }
    bool IsShowingStatusText() const { return m_showing_status; }

    // 本地估计的播放进度（毫秒）
    int64_t GetLocalPositionMs() const;

    int GetScrollOffset(int text_width, int area_width) const;

    SettingData m_setting_data;

private:
    CDataManager();
    ~CDataManager();

    void TryLoadNcmLyrics(const CSmtcManager::MediaInfo& info);
    void RequestNcmLyrics(uint64_t song_id);
    void ApplyPendingNcmLyrics();

    // 播放时钟：以某次 SMTC 位置为锚点，之后用 QPC 计时
    void AnchorClock(int64_t position_ms, bool playing);
    void ResetClock();
    static int64_t SteadyMs();
    static std::wstring MakeMediaKey(const CSmtcManager::MediaInfo& info, uint64_t song_id);

    static CDataManager m_instance;

    CSmtcManager m_smtc;
    CLrcParser m_lrc;
    std::mutex m_lrc_mutex;

    std::wstring m_config_path;
    std::wstring m_loaded_key; // ncm:<id> 或 ncm:<id>:fail
    std::wstring m_media_key;  // 当前曲目指纹，用于检测 SMTC 切歌

    std::wstring m_lyric_text;
    std::wstring m_second_line_text;
    bool m_second_is_translation = false;
    std::wstring m_tooltip_text;
    std::wstring m_lyric_source;
    std::wstring m_tip_title;
    std::wstring m_tip_artist;
    std::wstring m_tip_genres;
    int64_t m_tip_duration_ms = 0;

    bool m_is_playing = false;
    bool m_is_cloudmusic = false;
    bool m_has_lrc = false;
    LyricLoadState m_load_state = LyricLoadState::Idle;
    bool m_showing_status = false; // 当前绘制的是状态文案而非歌词

    // 内置计时器锚点
    bool m_clock_valid = false;
    bool m_clock_playing = false;
    int64_t m_clock_base_pos_ms = 0;
    int64_t m_clock_base_steady_ms = 0;
    int64_t m_clock_duration_ms = 0;

    std::atomic<bool> m_ncm_fetching{ false };
    std::atomic<uint64_t> m_ncm_fetching_id{ 0 };
    std::mutex m_ncm_pending_mutex;
    bool m_ncm_pending_ready = false;
    uint64_t m_ncm_pending_id = 0;
    std::wstring m_ncm_pending_lrc;
    std::wstring m_ncm_pending_tlyric;
    std::wstring m_ncm_pending_desc;
    bool m_ncm_pending_ok = false;

    mutable ULONGLONG m_scroll_start_tick = 0;
    mutable std::wstring m_scroll_text_cache;
};
