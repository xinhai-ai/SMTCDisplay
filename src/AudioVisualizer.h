#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <thread>

// 基于 Windows WASAPI Loopback 的轻量实时音频频谱 / 波形采集器
// 懒启动：仅在界面实际绘制时运行采集线程，空闲超过阈值自动休眠以降低 CPU 占用。
class CAudioVisualizer
{
public:
    static constexpr size_t kBarCount = 24;
    static constexpr size_t kWavePoints = 64;

    struct VisualData
    {
        std::array<float, kBarCount> bars{};     // [0.0, 1.0] 对数频段能量
        std::array<float, kBarCount> peaks{};    // [0.0, 1.0] 缓降峰值点
        std::array<float, kWavePoints> wave{};   // [-1.0, 1.0] 时域波形包络
        float rms = 0.0f;                        // 当前 RMS 响度 [0.0, 1.0]
        bool has_signal = false;                 // 最近 1.5s 内是否存在有效音频信号
        bool capturing = false;
    };

    CAudioVisualizer();
    ~CAudioVisualizer();

    // 由绘制方调用：标记当前需要音频可视化，按需启动采集线程
    void Touch();

    // 停止采集线程并释放资源
    void Shutdown();

    VisualData GetSnapshot() const;

private:
    void EnsureThreadRunning();
    void CaptureThreadProc();
    void AnalyzeFrame(const float* samples, size_t count, uint32_t sample_rate,
        std::array<float, kBarCount>& smooth_bars,
        std::array<float, kBarCount>& smooth_peaks,
        float& agc_gain,
        int64_t& last_signal_tick);
    void DecayFrame(std::array<float, kBarCount>& smooth_bars,
        std::array<float, kBarCount>& smooth_peaks,
        int64_t last_signal_tick);

    mutable std::mutex m_data_mutex;
    VisualData m_data;

    std::mutex m_thread_mutex;
    std::thread m_thread;
    std::atomic<bool> m_stop{ false };
    std::atomic<bool> m_running{ false };
    std::atomic<int64_t> m_last_touch_tick{ 0 };
};
