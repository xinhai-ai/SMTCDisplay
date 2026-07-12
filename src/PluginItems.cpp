#include "pch.h"
#include "PluginItems.h"
#include "DataManager.h"

const wchar_t* CLyricItem::GetItemName() const
{
    return L"网易云歌词";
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
        return;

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
