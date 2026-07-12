#pragma once
#include <string>
#include <mutex>
#include <atomic>
#include <cstdint>

// 封装 Windows SMTC (System Media Transport Controls) 全局会话读取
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
        int64_t position_ms = 0;
        int64_t duration_ms = 0;
        bool valid = false;
    };

    CSmtcManager();
    ~CSmtcManager();

    bool Initialize();
    void Shutdown();
    void Refresh();

    MediaInfo GetSnapshot() const;

private:
    void EnsureInitialized();
    int64_t TimeSpanToMs(int64_t duration100ns) const;

    mutable std::mutex m_mutex;
    MediaInfo m_info;
    std::atomic<bool> m_initialized{ false };
    std::atomic<bool> m_init_failed{ false };

    // Opaque pointer to avoid pulling winrt headers into this header
    void* m_impl = nullptr;
};
