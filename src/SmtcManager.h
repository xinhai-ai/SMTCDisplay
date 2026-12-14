#pragma once
#include <string>
#include <mutex>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

// 封装 Windows SMTC (System Media Transport Controls) 全局会话读取（事件驱动 + 兜底轮询）
class CSmtcManager
{
public:
    enum class PlaybackStatus
    {
        Closed,
        Opened,
        Changing,
        Stopped,
        Playing,
        Paused
    };

    struct MediaInfo
    {
        std::wstring title;
        std::wstring artist;
        std::wstring album;
        std::wstring genres;   // 可能含 NCM-<id>
        std::wstring app_id;
        PlaybackStatus status = PlaybackStatus::Closed;

        int64_t raw_position_ms = 0;    // SMTC 原始 Position（毫秒）
        int64_t position_ms = 0;        // 经 LastUpdatedTime + PlaybackRate 外推到 sample_steady_ms 时刻的进度（毫秒）
        int64_t duration_ms = 0;
        double playback_rate = 1.0;

        int64_t last_updated_100ns = 0; // timeline.LastUpdatedTime() 原始 100ns 时间戳
        int64_t sample_steady_ms = 0;   // 采样瞬间的单调时钟（毫秒）
        int64_t timeline_age_ms = 0;    // 采样时 now - LastUpdatedTime 的毫秒数
        uint64_t timeline_seq = 0;      // 仅在检测到新时间轴更新时递增
        bool has_last_updated = false;
        bool valid = false;
    };

    using UpdateCallback = std::function<void(const MediaInfo&)>;

    CSmtcManager();
    ~CSmtcManager();

    bool Initialize();
    void Shutdown();
    void Refresh();

    // 注册 SMTC 状态/时间轴/曲目变化回调（会在 WinRT 回调线程或 Refresh 线程触发）
    void SetUpdateCallback(UpdateCallback cb);

    MediaInfo GetSnapshot() const;

    // 高精度单调时钟（毫秒，基于 QPC，防 64 位乘法溢出）
    static int64_t SteadyMs();

private:
    void EnsureInitialized();
    static int64_t TimeSpanToMs(int64_t duration100ns);

    mutable std::mutex m_mutex;
    MediaInfo m_info;

    mutable std::mutex m_cb_mutex;
    UpdateCallback m_callback;

    std::atomic<bool> m_initialized{ false };
    std::atomic<bool> m_init_failed{ false };

    // Opaque shared pointer to avoid pulling winrt headers into this header,
    // and to keep WinRT event callbacks memory-safe during Shutdown.
    std::shared_ptr<void> m_impl;
};
