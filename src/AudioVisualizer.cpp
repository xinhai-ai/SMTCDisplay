#include "pch.h"
#include "AudioVisualizer.h"

#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmreg.h>

#include <cmath>
#include <cstring>
#include <vector>
#include <algorithm>

namespace
{
    constexpr size_t kFftSize = 1024;
    constexpr float kPi = 3.14159265358979323846f;
    constexpr int64_t kIdleStopMs = 6000;      // 超过 6 秒未绘制则自动停采
    constexpr int64_t kSignalHoldMs = 1500;    // 无信号保持判定阈值
    constexpr int64_t kDeviceCheckMs = 2000;   // 检查默认播放设备是否切换

    constexpr GUID kSubtypePcm =
        { 0x00000001, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
    constexpr GUID kSubtypeIeeeFloat =
        { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };

    template <typename T>
    void SafeRelease(T*& p)
    {
        if (p)
        {
            p->Release();
            p = nullptr;
        }
    }

    enum class SampleFormat
    {
        Unknown,
        Float32,
        Pcm16,
        Pcm24,
        Pcm32
    };

    SampleFormat DetectSampleFormat(const WAVEFORMATEX* fmt)
    {
        if (!fmt)
            return SampleFormat::Unknown;

        if (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT && fmt->wBitsPerSample == 32)
            return SampleFormat::Float32;
        if (fmt->wFormatTag == WAVE_FORMAT_PCM)
        {
            if (fmt->wBitsPerSample == 16) return SampleFormat::Pcm16;
            if (fmt->wBitsPerSample == 24) return SampleFormat::Pcm24;
            if (fmt->wBitsPerSample == 32) return SampleFormat::Pcm32;
        }
        if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && fmt->cbSize >= 22)
        {
            const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(fmt);
            if (IsEqualGUID(ext->SubFormat, kSubtypeIeeeFloat) && fmt->wBitsPerSample == 32)
                return SampleFormat::Float32;
            if (IsEqualGUID(ext->SubFormat, kSubtypePcm))
            {
                if (fmt->wBitsPerSample == 16) return SampleFormat::Pcm16;
                if (fmt->wBitsPerSample == 24) return SampleFormat::Pcm24;
                if (fmt->wBitsPerSample == 32) return SampleFormat::Pcm32;
            }
        }
        return SampleFormat::Unknown;
    }

    // 原地基-2 Cooley-Tukey FFT（N 须为 2 的幂）
    void ComputeFft(std::array<float, kFftSize>& re, std::array<float, kFftSize>& im)
    {
        // 位反转重排
        size_t j = 0;
        for (size_t i = 1; i < kFftSize; ++i)
        {
            size_t bit = kFftSize >> 1;
            for (; j & bit; bit >>= 1)
                j ^= bit;
            j ^= bit;
            if (i < j)
            {
                std::swap(re[i], re[j]);
                std::swap(im[i], im[j]);
            }
        }

        // 蝶形迭代
        for (size_t len = 2; len <= kFftSize; len <<= 1)
        {
            const float ang = -2.0f * kPi / static_cast<float>(len);
            const float wlen_re = std::cos(ang);
            const float wlen_im = std::sin(ang);

            for (size_t i = 0; i < kFftSize; i += len)
            {
                float w_re = 1.0f;
                float w_im = 0.0f;
                const size_t half = len >> 1;
                for (size_t k = 0; k < half; ++k)
                {
                    const size_t u = i + k;
                    const size_t v = i + k + half;
                    const float t_re = re[v] * w_re - im[v] * w_im;
                    const float t_im = re[v] * w_im + im[v] * w_re;
                    re[v] = re[u] - t_re;
                    im[v] = im[u] - t_im;
                    re[u] += t_re;
                    im[u] += t_im;

                    const float next_w_re = w_re * wlen_re - w_im * wlen_im;
                    w_im = w_re * wlen_im + w_im * wlen_re;
                    w_re = next_w_re;
                }
            }
        }
    }

    const std::array<float, kFftSize>& GetHannWindow()
    {
        static const std::array<float, kFftSize> win = []() {
            std::array<float, kFftSize> w{};
            for (size_t i = 0; i < kFftSize; ++i)
            {
                w[i] = 0.5f * (1.0f - std::cos(2.0f * kPi * static_cast<float>(i) / static_cast<float>(kFftSize - 1)));
            }
            return w;
        }();
        return win;
    }

    std::wstring GetDefaultDeviceId(IMMDeviceEnumerator* enumerator)
    {
        if (!enumerator)
            return {};
        IMMDevice* dev = nullptr;
        if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) || !dev)
            return {};
        LPWSTR raw_id = nullptr;
        std::wstring id;
        if (SUCCEEDED(dev->GetId(&raw_id)) && raw_id)
        {
            id = raw_id;
            CoTaskMemFree(raw_id);
        }
        SafeRelease(dev);
        return id;
    }
}

CAudioVisualizer::CAudioVisualizer() = default;

CAudioVisualizer::~CAudioVisualizer()
{
    Shutdown();
}

void CAudioVisualizer::Touch()
{
    m_last_touch_tick.store(static_cast<int64_t>(GetTickCount64()), std::memory_order_relaxed);
    if (!m_running.load(std::memory_order_acquire) && !m_stop.load(std::memory_order_acquire))
        EnsureThreadRunning();
}

void CAudioVisualizer::EnsureThreadRunning()
{
    std::lock_guard<std::mutex> lock(m_thread_mutex);
    if (m_stop.load() || m_running.load())
        return;

    if (m_thread.joinable())
        m_thread.join();

    m_running.store(true);
    m_thread = std::thread([this]() {
        CaptureThreadProc();
        m_running.store(false);
    });
}

void CAudioVisualizer::Shutdown()
{
    m_stop.store(true);
    std::thread to_join;
    {
        std::lock_guard<std::mutex> lock(m_thread_mutex);
        if (m_thread.joinable())
            to_join = std::move(m_thread);
    }
    if (to_join.joinable())
        to_join.join();
    m_running.store(false);

    std::lock_guard<std::mutex> lock(m_data_mutex);
    m_data = VisualData{};
}

CAudioVisualizer::VisualData CAudioVisualizer::GetSnapshot() const
{
    std::lock_guard<std::mutex> lock(m_data_mutex);
    return m_data;
}

void CAudioVisualizer::AnalyzeFrame(const float* samples, size_t count, uint32_t sample_rate,
    std::array<float, kBarCount>& smooth_bars,
    std::array<float, kBarCount>& smooth_peaks,
    float& agc_gain,
    int64_t& last_signal_tick)
{
    if (!samples || count < kFftSize || sample_rate == 0)
        return;

    // 计算 RMS 与时域波形包络（每段取绝对值最大的带符号峰值，避免下采样抵消）
    double sum_sq = 0.0;
    float max_abs = 0.0f;
    for (size_t i = 0; i < count; ++i)
    {
        const float s = samples[i];
        sum_sq += static_cast<double>(s) * static_cast<double>(s);
        const float a = std::fabs(s);
        if (a > max_abs)
            max_abs = a;
    }
    const float rms = static_cast<float>(std::sqrt(sum_sq / static_cast<double>(count)));

    const int64_t now_tick = static_cast<int64_t>(GetTickCount64());
    if (rms > 0.0008f || max_abs > 0.003f)
        last_signal_tick = now_tick;

    // 温和自动增益（让中小音量也能看到清晰波形，同时不削顶）
    const float target_gain = (max_abs > 0.01f) ? (std::min)(4.0f, 0.85f / max_abs) : 1.0f;
    agc_gain = agc_gain * 0.90f + target_gain * 0.10f;

    std::array<float, kWavePoints> wave{};
    for (size_t p = 0; p < kWavePoints; ++p)
    {
        const size_t i0 = (p * count) / kWavePoints;
        const size_t i1 = (std::max)(i0 + 1, ((p + 1) * count) / kWavePoints);
        float peak_val = 0.0f;
        for (size_t i = i0; i < i1 && i < count; ++i)
        {
            if (std::fabs(samples[i]) > std::fabs(peak_val))
                peak_val = samples[i];
        }
        float v = peak_val * agc_gain;
        if (v > 1.0f) v = 1.0f;
        if (v < -1.0f) v = -1.0f;
        wave[p] = v;
    }

    // 取最新 kFftSize 个采样加 Hann 窗并计算 FFT
    const float* fft_src = samples + (count - kFftSize);
    const auto& win = GetHannWindow();
    std::array<float, kFftSize> re{};
    std::array<float, kFftSize> im{};
    for (size_t i = 0; i < kFftSize; ++i)
        re[i] = fft_src[i] * win[i];

    ComputeFft(re, im);

    // 将 [50Hz .. min(16kHz, 0.45*sr)] 按对数划分为 kBarCount 个频段
    const float f_min = 50.0f;
    const float f_max = (std::min)(16000.0f, static_cast<float>(sample_rate) * 0.45f);
    const float ratio = (f_max > f_min) ? (f_max / f_min) : 2.0f;
    const float bin_hz = static_cast<float>(sample_rate) / static_cast<float>(kFftSize);
    const size_t max_bin = kFftSize / 2 - 1;
    const float norm_scale = 4.0f / static_cast<float>(kFftSize);

    for (size_t b = 0; b < kBarCount; ++b)
    {
        const float f0 = f_min * std::pow(ratio, static_cast<float>(b) / static_cast<float>(kBarCount));
        const float f1 = f_min * std::pow(ratio, static_cast<float>(b + 1) / static_cast<float>(kBarCount));

        size_t k0 = static_cast<size_t>(std::floor(f0 / bin_hz));
        size_t k1 = static_cast<size_t>(std::ceil(f1 / bin_hz));
        if (k0 < 1) k0 = 1;
        if (k0 > max_bin) k0 = max_bin;
        if (k1 < k0) k1 = k0;
        if (k1 > max_bin) k1 = max_bin;

        float band_mag = 0.0f;
        for (size_t k = k0; k <= k1; ++k)
        {
            const float mag = std::sqrt(re[k] * re[k] + im[k] * im[k]) * norm_scale;
            if (mag > band_mag)
                band_mag = mag;
        }

        // 适度高频补偿（音乐能量天然向低频倾斜）
        const float tilt = 1.0f + 0.055f * static_cast<float>(b);
        const float db = 20.0f * std::log10(band_mag * tilt + 1e-6f);
        // 将 [-52dB, -6dB] 映射到 [0, 1]
        float level = (db + 52.0f) / 46.0f;
        if (level < 0.0f) level = 0.0f;
        if (level > 1.0f) level = 1.0f;

        // 快起慢落平滑
        if (level > smooth_bars[b])
            smooth_bars[b] = smooth_bars[b] * 0.30f + level * 0.70f;
        else
            smooth_bars[b] = smooth_bars[b] * 0.76f + level * 0.24f;

        if (smooth_bars[b] >= smooth_peaks[b])
            smooth_peaks[b] = smooth_bars[b];
        else
            smooth_peaks[b] = (std::max)(0.0f, smooth_peaks[b] - 0.035f);
    }

    {
        std::lock_guard<std::mutex> lock(m_data_mutex);
        m_data.bars = smooth_bars;
        m_data.peaks = smooth_peaks;
        m_data.wave = wave;
        m_data.rms = (std::min)(1.0f, rms * 3.0f);
        m_data.has_signal = (now_tick - last_signal_tick) <= kSignalHoldMs;
        m_data.capturing = true;
    }
}

void CAudioVisualizer::DecayFrame(std::array<float, kBarCount>& smooth_bars,
    std::array<float, kBarCount>& smooth_peaks,
    int64_t last_signal_tick)
{
    for (size_t b = 0; b < kBarCount; ++b)
    {
        smooth_bars[b] *= 0.72f;
        if (smooth_bars[b] < 0.005f)
            smooth_bars[b] = 0.0f;
        smooth_peaks[b] = (std::max)(smooth_bars[b], smooth_peaks[b] - 0.04f);
    }

    const int64_t now_tick = static_cast<int64_t>(GetTickCount64());
    std::lock_guard<std::mutex> lock(m_data_mutex);
    m_data.bars = smooth_bars;
    m_data.peaks = smooth_peaks;
    for (auto& w : m_data.wave)
        w *= 0.70f;
    m_data.rms *= 0.70f;
    m_data.has_signal = (now_tick - last_signal_tick) <= kSignalHoldMs;
    m_data.capturing = true;
}

void CAudioVisualizer::CaptureThreadProc()
{
    const HRESULT hr_co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool need_uninit = SUCCEEDED(hr_co);

    std::array<float, kBarCount> smooth_bars{};
    std::array<float, kBarCount> smooth_peaks{};
    float agc_gain = 1.5f;
    int64_t last_signal_tick = 0;

    std::vector<float> ring(kFftSize * 2, 0.0f);
    size_t ring_write = 0;
    std::vector<float> linear(kFftSize, 0.0f);

    while (!m_stop.load(std::memory_order_acquire))
    {
        const int64_t now_idle = static_cast<int64_t>(GetTickCount64());
        if (now_idle - m_last_touch_tick.load(std::memory_order_relaxed) > kIdleStopMs)
            break;

        IMMDeviceEnumerator* enumerator = nullptr;
        IMMDevice* device = nullptr;
        IAudioClient* audio_client = nullptr;
        IAudioCaptureClient* capture_client = nullptr;
        WAVEFORMATEX* mix_fmt = nullptr;
        std::wstring active_device_id;

        bool started = false;
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
            __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));

        if (SUCCEEDED(hr) && enumerator)
        {
            hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
        }
        if (SUCCEEDED(hr) && device)
        {
            LPWSTR raw_id = nullptr;
            if (SUCCEEDED(device->GetId(&raw_id)) && raw_id)
            {
                active_device_id = raw_id;
                CoTaskMemFree(raw_id);
            }
            hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                reinterpret_cast<void**>(&audio_client));
        }
        if (SUCCEEDED(hr) && audio_client)
        {
            hr = audio_client->GetMixFormat(&mix_fmt);
        }

        SampleFormat sample_fmt = DetectSampleFormat(mix_fmt);
        if (SUCCEEDED(hr) && audio_client && mix_fmt && sample_fmt != SampleFormat::Unknown)
        {
            // 100ms 共享模式环回缓冲
            const REFERENCE_TIME buf_duration = 1000000;
            hr = audio_client->Initialize(
                AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_LOOPBACK,
                buf_duration,
                0,
                mix_fmt,
                nullptr);
            if (SUCCEEDED(hr))
            {
                hr = audio_client->GetService(__uuidof(IAudioCaptureClient),
                    reinterpret_cast<void**>(&capture_client));
            }
            if (SUCCEEDED(hr) && capture_client)
            {
                hr = audio_client->Start();
                started = SUCCEEDED(hr);
            }
        }

        if (started && capture_client && mix_fmt)
        {
            const uint32_t channels = (mix_fmt->nChannels > 0) ? mix_fmt->nChannels : 1;
            const uint32_t sample_rate = (mix_fmt->nSamplesPerSec > 0) ? mix_fmt->nSamplesPerSec : 48000;
            int64_t last_dev_check = static_cast<int64_t>(GetTickCount64());

            while (!m_stop.load(std::memory_order_acquire))
            {
                const int64_t tick = static_cast<int64_t>(GetTickCount64());
                if (tick - m_last_touch_tick.load(std::memory_order_relaxed) > kIdleStopMs)
                    break;

                if (tick - last_dev_check >= kDeviceCheckMs)
                {
                    last_dev_check = tick;
                    const std::wstring cur_id = GetDefaultDeviceId(enumerator);
                    if (!cur_id.empty() && cur_id != active_device_id)
                        break; // 默认播放设备已切换，重新绑定
                }

                bool got_audio = false;
                bool device_lost = false;

                for (;;)
                {
                    UINT32 packet_frames = 0;
                    hr = capture_client->GetNextPacketSize(&packet_frames);
                    if (FAILED(hr))
                    {
                        device_lost = true;
                        break;
                    }
                    if (packet_frames == 0)
                        break;

                    BYTE* data = nullptr;
                    UINT32 num_frames = 0;
                    DWORD flags = 0;
                    hr = capture_client->GetBuffer(&data, &num_frames, &flags, nullptr, nullptr);
                    if (FAILED(hr))
                    {
                        device_lost = true;
                        break;
                    }

                    const bool is_silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr;
                    if (is_silent)
                    {
                        for (UINT32 f = 0; f < num_frames; ++f)
                        {
                            ring[ring_write] = 0.0f;
                            ring_write = (ring_write + 1) % ring.size();
                        }
                    }
                    else
                    {
                        const float inv_ch = 1.0f / static_cast<float>(channels);
                        for (UINT32 f = 0; f < num_frames; ++f)
                        {
                            float mono = 0.0f;
                            if (sample_fmt == SampleFormat::Float32)
                            {
                                const float* ptr = reinterpret_cast<const float*>(data) + f * channels;
                                for (uint32_t c = 0; c < channels; ++c)
                                    mono += ptr[c];
                            }
                            else if (sample_fmt == SampleFormat::Pcm16)
                            {
                                const int16_t* ptr = reinterpret_cast<const int16_t*>(data) + f * channels;
                                for (uint32_t c = 0; c < channels; ++c)
                                    mono += static_cast<float>(ptr[c]) / 32768.0f;
                            }
                            else if (sample_fmt == SampleFormat::Pcm32)
                            {
                                const int32_t* ptr = reinterpret_cast<const int32_t*>(data) + f * channels;
                                for (uint32_t c = 0; c < channels; ++c)
                                    mono += static_cast<float>(ptr[c]) / 2147483648.0f;
                            }
                            else if (sample_fmt == SampleFormat::Pcm24)
                            {
                                const BYTE* base = data + f * channels * 3;
                                for (uint32_t c = 0; c < channels; ++c)
                                {
                                    const BYTE* p = base + c * 3;
                                    int32_t v = (static_cast<int32_t>(p[0])) |
                                                (static_cast<int32_t>(p[1]) << 8) |
                                                (static_cast<int32_t>(static_cast<int8_t>(p[2])) << 16);
                                    mono += static_cast<float>(v) / 8388608.0f;
                                }
                            }
                            ring[ring_write] = mono * inv_ch;
                            ring_write = (ring_write + 1) % ring.size();
                        }
                        got_audio = true;
                    }

                    capture_client->ReleaseBuffer(num_frames);
                }

                if (device_lost)
                    break;

                if (got_audio)
                {
                    // 从环形缓冲拷贝最新 kFftSize 个样本
                    const size_t rsize = ring.size();
                    const size_t start = (ring_write + rsize - kFftSize) % rsize;
                    for (size_t i = 0; i < kFftSize; ++i)
                        linear[i] = ring[(start + i) % rsize];

                    AnalyzeFrame(linear.data(), linear.size(), sample_rate,
                        smooth_bars, smooth_peaks, agc_gain, last_signal_tick);
                }
                else
                {
                    DecayFrame(smooth_bars, smooth_peaks, last_signal_tick);
                }

                Sleep(25);
            }

            audio_client->Stop();
        }
        else
        {
            // 设备暂不可用时优雅退避，不空转
            DecayFrame(smooth_bars, smooth_peaks, last_signal_tick);
            for (int i = 0; i < 10 && !m_stop.load(std::memory_order_acquire); ++i)
                Sleep(50);
        }

        if (mix_fmt)
            CoTaskMemFree(mix_fmt);
        SafeRelease(capture_client);
        SafeRelease(audio_client);
        SafeRelease(device);
        SafeRelease(enumerator);
    }

    {
        std::lock_guard<std::mutex> lock(m_data_mutex);
        m_data = VisualData{};
    }

    if (need_uninit)
        CoUninitialize();
}
