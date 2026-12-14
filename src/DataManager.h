#pragma once
#include "SmtcManager.h"
#include "LrcParser.h"
#include "AudioVisualizer.h"
#include <string>
#include <deque>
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

enum class VisualizerStyle
{
    Bars = 0,    // 频谱柱状图
    Mirror = 1,  // 对称波形柱
    Wave = 2     // 时域波形曲线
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
    int lyric_offset_ms = 0;          // 歌词提前量（毫秒）：正值提前显示，负值延后
    int spectrum_width = 80;          // 音频波形显示宽度 @ 96DPI
    VisualizerStyle visualizer_style = VisualizerStyle::Bars;
    bool lyric_bg_wave = true;        // 在歌词背景叠加音频波形（前景歌词+背景波形）
    int wave_opacity = 35;            // 波形不透明度百分比（5~100）
    bool wave_fallback_global = true; // 网易云暂停/未运行时改为监听系统全局波形
};

class CDataManager
{
public:
    static CDataManager& Instance();

    void LoadConfig(const std::wstring& config_dir);
    void SaveConfig() const;

    // 由主程序周期性调用：触发兜底刷新并处理 SMTC 状态与拉词
    void Update();

    // 绘制/取值前调用（UI 线程）：用内置时钟刷新当前歌词行与 Tooltip
    void RefreshLyricDisplay();

    void ResetLyricsCache();

    const std::wstring& GetLyricText() const { return m_lyric_text; }
    const std::wstring& GetSecondLineText() const { return m_second_line_text; }
    bool IsSecondLineTranslation() const { return m_second_is_translation; }
    const std::wstring& GetTooltipText() const { return m_tooltip_text; }

    bool IsCloudMusicSession() const;
    bool ShouldHideDisplay() const;
    bool ShouldHideSpectrum(const CAudioVisualizer::VisualData& vis) const;
    LyricLoadState GetLoadState() const;
    bool IsShowingStatusText() const { return m_showing_status; }

    // 音频频谱 / 波形可视化
    void TouchVisualizer();
    CAudioVisualizer::VisualData GetVisualSnapshot() const;

    // 本地估计的播放进度（毫秒）
    int64_t GetLocalPositionMs() const;

    int GetScrollOffset(int text_width, int area_width) const;

    SettingData m_setting_data;

private:
    CDataManager();
    ~CDataManager();

    void OnSmtcUpdate(const CSmtcManager::MediaInfo& info);
    void ProcessSmtcInfo(const CSmtcManager::MediaInfo& info);

    void TryLoadNcmLyrics(bool is_cloud, uint64_t song_id);
    void RequestNcmLyrics(uint64_t song_id);
    void ApplyPendingNcmLyrics();

    // 播放时钟（需持有 m_state_mutex 调用）
    void AnchorClockLocked(int64_t position_ms, int64_t steady_ms, double rate, bool playing);
    void ResetClockLocked();
    int64_t PredictLocalPosLocked(int64_t steady_ms) const;

    static int64_t SteadyMs();
    static std::wstring MakeMediaKey(const CSmtcManager::MediaInfo& info, uint64_t song_id);

    static CDataManager m_instance;

    CSmtcManager m_smtc;
    CLrcParser m_lrc;
    CAudioVisualizer m_visualizer;

    // 锁顺序约定：m_state_mutex -> m_lrc_mutex -> m_ncm_pending_mutex（避免交叉加锁）
    mutable std::mutex m_state_mutex;
    mutable std::mutex m_lrc_mutex;

    std::wstring m_config_path;
    std::wstring m_loaded_key; // ncm:<id> 或 ncm:<id>:fail
    std::wstring m_media_key;  // 当前曲目指纹，用于检测 SMTC 切歌
    uint64_t m_current_song_id = 0;

    // 以下显示字符串仅在 UI 线程的 RefreshLyricDisplay() 中写入
    std::wstring m_lyric_text;
    std::wstring m_second_line_text;
    bool m_second_is_translation = false;
    std::wstring m_tooltip_text;
    bool m_showing_status = false; // 当前绘制的是状态文案而非歌词

    // 共享元数据与状态（由 m_state_mutex 保护）
    std::wstring m_lyric_source;
    std::wstring m_tip_title;
    std::wstring m_tip_artist;
    std::wstring m_tip_genres;
    int64_t m_tip_duration_ms = 0;
    int64_t m_last_timeline_age_ms = 0;
    bool m_last_has_updated_time = false;

    bool m_is_playing = false;
    bool m_is_cloudmusic = false;
    bool m_has_lrc = false;
    LyricLoadState m_load_state = LyricLoadState::Idle;

    // 内置计时器锚点与最小延迟包络校准状态（由 m_state_mutex 保护）
    bool m_clock_valid = false;
    bool m_clock_playing = false;
    int64_t m_clock_base_pos_ms = 0;
    int64_t m_clock_base_steady_ms = 0;
    int64_t m_clock_duration_ms = 0;
    double m_clock_rate = 1.0;

    uint64_t m_last_timeline_seq = 0;
    int m_fast_converge_remaining = 0;
    std::deque<int64_t> m_err_window;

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
