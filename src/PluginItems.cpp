#include "pch.h"
#include "PluginItems.h"
#include "DataManager.h"

namespace
{
    COLORREF BlendColor(COLORREF base, COLORREF target, int num, int den)
    {
        const int r = (GetRValue(base) * (den - num) + GetRValue(target) * num) / den;
        const int g = (GetGValue(base) * (den - num) + GetGValue(target) * num) / den;
        const int b = (GetBValue(base) * (den - num) + GetBValue(target) * num) / den;
        return RGB(r, g, b);
    }

    bool HasVisibleWave(const CAudioVisualizer::VisualData& vis)
    {
        if (vis.has_signal || vis.rms >= 0.005f)
            return true;
        for (float b : vis.bars)
        {
            if (b > 0.02f)
                return true;
        }
        return false;
    }

    // 绘制频谱 / 波形；as_background=true 时采用柔和配色，保证前景歌词清晰易读
    void DrawVisualizer(HDC hdc, int x, int y, int w, int h, bool dark_mode,
        const CAudioVisualizer::VisualData& vis, bool as_background)
    {
        if (!hdc || w <= 4 || h <= 4)
            return;

        // 背景模式下若静音且能量已回落完，跳过绘制以保持文字区纯净
        if (as_background && !HasVisibleWave(vis))
            return;

        const COLORREF fg = GetTextColor(hdc);
        const COLORREF bg_hint = dark_mode ? RGB(24, 24, 24) : RGB(242, 242, 242);

        int opacity = g_data.m_setting_data.wave_opacity;
        if (opacity < 5) opacity = 5;
        if (opacity > 100) opacity = 100;

        const COLORREF bar_col = BlendColor(fg, bg_hint, 100 - opacity, 100);
        const int peak_opacity = (std::min)(100, opacity + 15);
        const COLORREF peak_col = (opacity >= 95)
            ? BlendColor(fg, dark_mode ? RGB(255, 255, 255) : RGB(0, 0, 0), 1, 3)
            : BlendColor(fg, bg_hint, 100 - peak_opacity, 100);
        const int subtle_opacity = (std::max)(5, opacity / 2);
        const COLORREF subtle_col = BlendColor(fg, bg_hint, 100 - subtle_opacity, 100);

        const int pad_x = 2;
        const int pad_y = (h >= 16) ? 2 : 1;
        const int inner_x = x + pad_x;
        const int inner_y = y + pad_y;
        const int inner_w = w - pad_x * 2;
        const int inner_h = h - pad_y * 2;

        if (inner_w <= 4 || inner_h <= 2)
            return;

        const VisualizerStyle style = g_data.m_setting_data.visualizer_style;

        if (style == VisualizerStyle::Wave)
        {
            const int cy = inner_y + inner_h / 2;
            const int half_h = (std::max)(1, (as_background ? (inner_h * 4 / 10) : ((inner_h - 2) / 2)));

            HPEN hBasePen = CreatePen(PS_SOLID, 1, subtle_col);
            HGDIOBJ old_pen = SelectObject(hdc, hBasePen);
            if (!as_background)
            {
                MoveToEx(hdc, inner_x, cy, nullptr);
                LineTo(hdc, inner_x + inner_w, cy);
            }

            constexpr size_t N = CAudioVisualizer::kWavePoints;
            POINT pts[N]{};
            for (size_t i = 0; i < N; ++i)
            {
                const int px = inner_x + static_cast<int>((i * static_cast<size_t>(inner_w - 1)) / (N - 1));
                float v = vis.wave[i];
                if (v > 1.0f) v = 1.0f;
                if (v < -1.0f) v = -1.0f;
                const int py = cy - static_cast<int>(std::lround(v * static_cast<float>(half_h)));
                pts[i].x = px;
                pts[i].y = py;
            }

            const int pen_w = (!as_background && h >= 28) ? 2 : 1;
            HPEN hWavePen = CreatePen(PS_SOLID, pen_w, bar_col);
            SelectObject(hdc, hWavePen);
            Polyline(hdc, pts, static_cast<int>(N));

            SelectObject(hdc, old_pen);
            DeleteObject(hWavePen);
            DeleteObject(hBasePen);
            return;
        }

        // 频谱柱状图（Bars）或对称波形柱（Mirror）
        const int gap = (inner_w >= 48) ? 2 : 1;
        int bar_count = static_cast<int>(CAudioVisualizer::kBarCount);
        while (bar_count > 4 && (inner_w - gap * (bar_count - 1)) / bar_count < 2)
            --bar_count;

        const int bar_w = (std::max)(2, (inner_w - gap * (bar_count - 1)) / bar_count);
        const int total_w = bar_w * bar_count + gap * (bar_count - 1);
        const int start_x = inner_x + (inner_w - total_w) / 2;

        HBRUSH hBarBrush = CreateSolidBrush(bar_col);
        HBRUSH hPeakBrush = CreateSolidBrush(peak_col);
        HBRUSH hSubtleBrush = CreateSolidBrush(subtle_col);

        const float height_scale = as_background ? 0.88f : 1.0f;

        for (int i = 0; i < bar_count; ++i)
        {
            const size_t b0 = (static_cast<size_t>(i) * CAudioVisualizer::kBarCount) / static_cast<size_t>(bar_count);
            const size_t b1 = (std::max)(b0 + 1,
                (static_cast<size_t>(i + 1) * CAudioVisualizer::kBarCount) / static_cast<size_t>(bar_count));
            float val = 0.0f;
            float peak = 0.0f;
            for (size_t b = b0; b < b1 && b < CAudioVisualizer::kBarCount; ++b)
            {
                if (vis.bars[b] > val) val = vis.bars[b];
                if (vis.peaks[b] > peak) peak = vis.peaks[b];
            }

            const int bx = start_x + i * (bar_w + gap);

            if (style == VisualizerStyle::Mirror)
            {
                const int cy = inner_y + inner_h / 2;
                const int max_half = (std::max)(1, static_cast<int>(std::lround((inner_h / 2.0f) * height_scale)));
                int half_len = static_cast<int>(std::lround(val * static_cast<float>(max_half)));
                if (half_len < 1)
                {
                    if (!as_background)
                    {
                        RECT dot{ bx, cy, bx + bar_w, cy + 1 };
                        FillRect(hdc, &dot, hSubtleBrush);
                    }
                }
                else
                {
                    RECT rc{ bx, cy - half_len, bx + bar_w, cy + half_len + 1 };
                    if (rc.top < inner_y) rc.top = inner_y;
                    if (rc.bottom > inner_y + inner_h) rc.bottom = inner_y + inner_h;
                    FillRect(hdc, &rc, hBarBrush);
                }
            }
            else
            {
                const int bottom = inner_y + inner_h;
                const int max_h = (std::max)(1, static_cast<int>(std::lround(inner_h * height_scale)));
                int bar_h = static_cast<int>(std::lround(val * static_cast<float>(max_h)));
                if (bar_h < 1)
                {
                    if (!as_background)
                    {
                        RECT base_rc{ bx, bottom - 1, bx + bar_w, bottom };
                        FillRect(hdc, &base_rc, hSubtleBrush);
                    }
                }
                else
                {
                    if (bar_h > inner_h) bar_h = inner_h;
                    RECT bar_rc{ bx, bottom - bar_h, bx + bar_w, bottom };
                    FillRect(hdc, &bar_rc, hBarBrush);
                }

                const int peak_h = static_cast<int>(std::lround(peak * static_cast<float>(max_h)));
                if (peak_h >= 2 && peak_h > bar_h + 1)
                {
                    const int py = (std::max)(inner_y, bottom - peak_h);
                    RECT pk_rc{ bx, py, bx + bar_w, (std::min)(bottom, py + 2) };
                    FillRect(hdc, &pk_rc, hPeakBrush);
                }
            }
        }

        DeleteObject(hSubtleBrush);
        DeleteObject(hPeakBrush);
        DeleteObject(hBarBrush);
    }
}

const wchar_t* CLyricItem::GetItemName() const
{
    return L"桌面歌词";
}

const wchar_t* CLyricItem::GetItemId() const
{
    return L"sMtcLyr1";
}

const wchar_t* CLyricItem::GetItemLableText() const
{
    return L"";
}

const wchar_t* CLyricItem::GetItemValueText() const
{
    // 用本地时钟刷新当前句（不依赖 SMTC 刷新频率）
    g_data.RefreshLyricDisplay();
    if (g_data.ShouldHideDisplay())
        return L"";
    return g_data.GetLyricText().c_str();
}

const wchar_t* CLyricItem::GetItemValueSampleText() const
{
    return L"♪ 网易云歌词";
}

bool CLyricItem::IsCustomDraw() const
{
    return true;
}

int CLyricItem::GetItemWidth() const
{
    return g_data.m_setting_data.window_width;
}

int CLyricItem::GetItemWidthEx(void* /*hDC*/) const
{
    HDC screen = GetDC(nullptr);
    int dpi = screen ? GetDeviceCaps(screen, LOGPIXELSX) : 96;
    if (screen)
        ReleaseDC(nullptr, screen);
    return g_data.m_setting_data.window_width * dpi / 96;
}

void CLyricItem::DrawItem(void* hDC, int x, int y, int w, int h, bool dark_mode)
{
    if (!hDC)
        return;

    HDC hdc = static_cast<HDC>(hDC);

    // 每次绘制按本地计时器取句，SMTC 不参与进度推进
    g_data.RefreshLyricDisplay();

    if (g_data.ShouldHideDisplay())
    {
        // 网易云暂停或未运行时，若开启“暂停后监听全局波形”，有系统音频时在歌词位显示全局波形
        if (g_data.m_setting_data.wave_fallback_global)
        {
            g_data.TouchVisualizer();
            const auto vis = g_data.GetVisualSnapshot();
            if (HasVisibleWave(vis))
            {
                int saved = SaveDC(hdc);
                IntersectClipRect(hdc, x, y, x + w, y + h);
                DrawVisualizer(hdc, x, y, w, h, dark_mode, vis, false);
                RestoreDC(hdc, saved);
            }
        }
        return;
    }

    const std::wstring& line1 = g_data.GetLyricText();
    const std::wstring& line2 = g_data.GetSecondLineText();
    if (line1.empty() && line2.empty())
        return;

    SetBkMode(hdc, TRANSPARENT);

    // 状态文案单行；歌词有翻译时上下两行
    const bool multi = !g_data.IsShowingStatusText()
        && (h > 30) && !line2.empty() && g_data.IsSecondLineTranslation();

    RECT clip{ x, y, x + w, y + h };
    int saved = SaveDC(hdc);
    IntersectClipRect(hdc, clip.left, clip.top, clip.right, clip.bottom);

    // 1) 背景波形（低对比度柔和渲染，位于歌词下方）
    if (g_data.m_setting_data.lyric_bg_wave)
    {
        g_data.TouchVisualizer();
        const auto vis = g_data.GetVisualSnapshot();
        DrawVisualizer(hdc, x, y, w, h, dark_mode, vis, true);
    }

    // 2) 前景歌词
    auto draw_line = [&](const std::wstring& text, const RECT& rc, bool secondary)
    {
        if (text.empty())
            return;

        SIZE ts{};
        GetTextExtentPoint32W(hdc, text.c_str(), static_cast<int>(text.size()), &ts);

        int scroll = g_data.GetScrollOffset(ts.cx, w);
        int text_x = rc.left - scroll;

        UINT align = DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP;
        switch (g_data.m_setting_data.align)
        {
        case LyricAlign::Center:
            if (ts.cx <= w && scroll == 0)
                align |= DT_CENTER;
            else
                align |= DT_LEFT;
            break;
        case LyricAlign::Right:
            if (ts.cx <= w && scroll == 0)
                align |= DT_RIGHT;
            else
                align |= DT_LEFT;
            break;
        default:
            align |= DT_LEFT;
            break;
        }

        RECT text_rc = rc;
        if ((align & DT_CENTER) == 0 && (align & DT_RIGHT) == 0)
            text_rc.left = text_x;

        COLORREF old = 0;
        bool color_changed = false;
        if (secondary)
        {
            COLORREF cur = GetTextColor(hdc);
            BYTE r = GetRValue(cur), g = GetGValue(cur), b = GetBValue(cur);
            if (dark_mode)
            {
                r = static_cast<BYTE>((r + 80) / 2);
                g = static_cast<BYTE>((g + 80) / 2);
                b = static_cast<BYTE>((b + 80) / 2);
            }
            else
            {
                r = static_cast<BYTE>((r + 160) / 2);
                g = static_cast<BYTE>((g + 160) / 2);
                b = static_cast<BYTE>((b + 160) / 2);
            }
            old = SetTextColor(hdc, RGB(r, g, b));
            color_changed = true;
        }

        DrawTextW(hdc, text.c_str(), static_cast<int>(text.size()), &text_rc, align);

        if (scroll > 0 && ts.cx > w)
        {
            RECT cont = text_rc;
            cont.left = text_x + ts.cx + 40;
            DrawTextW(hdc, text.c_str(), static_cast<int>(text.size()), &cont,
                DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP | DT_LEFT);
        }

        if (color_changed)
            SetTextColor(hdc, old);
    };

    if (multi)
    {
        int mid = y + h / 2;
        RECT r1{ x, y, x + w, mid };
        RECT r2{ x, mid, x + w, y + h };
        draw_line(line1, r1, false);
        draw_line(line2, r2, true);
    }
    else
    {
        RECT r{ x, y, x + w, y + h };
        draw_line(line1, r, false);
    }

    RestoreDC(hdc, saved);
}

// ============================================================================
// CSpectrumItem - 原生嵌入 TrafficMonitor 的独立音频频谱 / 波形显示
// ============================================================================

const wchar_t* CSpectrumItem::GetItemName() const
{
    return L"音频波形";
}

const wchar_t* CSpectrumItem::GetItemId() const
{
    return L"sMtcWav1";
}

const wchar_t* CSpectrumItem::GetItemLableText() const
{
    return L"";
}

const wchar_t* CSpectrumItem::GetItemValueText() const
{
    return L"";
}

const wchar_t* CSpectrumItem::GetItemValueSampleText() const
{
    return L"▁▃▅▇▅▃";
}

bool CSpectrumItem::IsCustomDraw() const
{
    return true;
}

int CSpectrumItem::GetItemWidth() const
{
    return g_data.m_setting_data.spectrum_width;
}

int CSpectrumItem::GetItemWidthEx(void* /*hDC*/) const
{
    HDC screen = GetDC(nullptr);
    int dpi = screen ? GetDeviceCaps(screen, LOGPIXELSX) : 96;
    if (screen)
        ReleaseDC(nullptr, screen);
    return g_data.m_setting_data.spectrum_width * dpi / 96;
}

void CSpectrumItem::DrawItem(void* hDC, int x, int y, int w, int h, bool dark_mode)
{
    if (!hDC || w <= 4 || h <= 4)
        return;

    g_data.TouchVisualizer();
    const auto vis = g_data.GetVisualSnapshot();
    if (g_data.ShouldHideSpectrum(vis))
        return;

    HDC hdc = static_cast<HDC>(hDC);
    int saved = SaveDC(hdc);
    IntersectClipRect(hdc, x, y, x + w, y + h);

    DrawVisualizer(hdc, x, y, w, h, dark_mode, vis, false);

    RestoreDC(hdc, saved);
}
