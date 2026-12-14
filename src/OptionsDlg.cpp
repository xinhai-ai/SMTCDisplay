#include "pch.h"
#include "OptionsDlg.h"
#include "resource.h"

extern HINSTANCE g_hInstance;

namespace
{
    struct DlgState
    {
        SettingData* data = nullptr;
    };

    void InitAlignCombo(HWND hCombo, LyricAlign current)
    {
        const wchar_t* items[] = { L"左对齐", L"居中", L"右对齐" };
        for (const wchar_t* s : items)
            SendMessageW(hCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(s));
        SendMessageW(hCombo, CB_SETCURSEL, static_cast<WPARAM>(current), 0);
    }

    void InitWaveStyleCombo(HWND hCombo, VisualizerStyle current)
    {
        const wchar_t* items[] = { L"频谱柱状", L"对称波形", L"波形曲线" };
        for (const wchar_t* s : items)
            SendMessageW(hCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(s));
        SendMessageW(hCombo, CB_SETCURSEL, static_cast<WPARAM>(current), 0);
    }

    void UpdateOpacityText(HWND hDlg, int opacity)
    {
        wchar_t buf[16];
        swprintf_s(buf, L"%d%%", opacity);
        SetDlgItemTextW(hDlg, IDC_WAVE_OPACITY_TEXT, buf);
    }

    void LoadToUi(HWND hDlg, const SettingData& data)
    {
        SetDlgItemInt(hDlg, IDC_WIDTH_EDIT, data.window_width, FALSE);
        wchar_t offset_buf[32];
        swprintf_s(offset_buf, L"%d", data.lyric_offset_ms);
        SetDlgItemTextW(hDlg, IDC_OFFSET_EDIT, offset_buf);
        SetDlgItemInt(hDlg, IDC_SPEC_WIDTH_EDIT, data.spectrum_width, FALSE);

        HWND hSlider = GetDlgItem(hDlg, IDC_WAVE_OPACITY_SLIDER);
        int op = data.wave_opacity;
        if (op < 5) op = 5;
        if (op > 100) op = 100;
        SendMessageW(hSlider, TBM_SETRANGEMIN, FALSE, 5);
        SendMessageW(hSlider, TBM_SETRANGEMAX, FALSE, 100);
        SendMessageW(hSlider, TBM_SETPAGESIZE, 0, 5);
        SendMessageW(hSlider, TBM_SETPOS, TRUE, op);
        UpdateOpacityText(hDlg, op);

        CheckDlgButton(hDlg, IDC_HIDE_WHEN_PAUSED, data.hide_when_paused ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(hDlg, IDC_ENABLE_SCROLL, data.enable_scroll ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(hDlg, IDC_LYRIC_BG_WAVE, data.lyric_bg_wave ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(hDlg, IDC_WAVE_FALLBACK_GLOBAL, data.wave_fallback_global ? BST_CHECKED : BST_UNCHECKED);
        InitAlignCombo(GetDlgItem(hDlg, IDC_ALIGN_COMBO), data.align);
        InitWaveStyleCombo(GetDlgItem(hDlg, IDC_WAVE_STYLE_COMBO), data.visualizer_style);
    }

    void SaveFromUi(HWND hDlg, SettingData& data)
    {
        BOOL translated = FALSE;
        UINT width = GetDlgItemInt(hDlg, IDC_WIDTH_EDIT, &translated, FALSE);
        if (translated)
        {
            if (width < 40) width = 40;
            if (width > 2000) width = 2000;
            data.window_width = static_cast<int>(width);
        }

        wchar_t offset_buf[32] = {};
        if (GetDlgItemTextW(hDlg, IDC_OFFSET_EDIT, offset_buf, 32) > 0)
        {
            wchar_t* end = nullptr;
            long val = wcstol(offset_buf, &end, 10);
            if (end != offset_buf)
            {
                if (val < -5000) val = -5000;
                if (val > 5000) val = 5000;
                data.lyric_offset_ms = static_cast<int>(val);
            }
        }

        BOOL spec_ok = FALSE;
        UINT spec_w = GetDlgItemInt(hDlg, IDC_SPEC_WIDTH_EDIT, &spec_ok, FALSE);
        if (spec_ok)
        {
            if (spec_w < 30) spec_w = 30;
            if (spec_w > 600) spec_w = 600;
            data.spectrum_width = static_cast<int>(spec_w);
        }

        data.hide_when_paused = IsDlgButtonChecked(hDlg, IDC_HIDE_WHEN_PAUSED) == BST_CHECKED;
        data.enable_scroll = IsDlgButtonChecked(hDlg, IDC_ENABLE_SCROLL) == BST_CHECKED;
        data.lyric_bg_wave = IsDlgButtonChecked(hDlg, IDC_LYRIC_BG_WAVE) == BST_CHECKED;
        data.wave_fallback_global = IsDlgButtonChecked(hDlg, IDC_WAVE_FALLBACK_GLOBAL) == BST_CHECKED;

        int al = static_cast<int>(SendDlgItemMessageW(hDlg, IDC_ALIGN_COMBO, CB_GETCURSEL, 0, 0));
        if (al < 0) al = 0;
        data.align = static_cast<LyricAlign>(al);

        int ws = static_cast<int>(SendDlgItemMessageW(hDlg, IDC_WAVE_STYLE_COMBO, CB_GETCURSEL, 0, 0));
        if (ws < 0 || ws > 2) ws = 0;
        data.visualizer_style = static_cast<VisualizerStyle>(ws);

        int op = static_cast<int>(SendDlgItemMessageW(hDlg, IDC_WAVE_OPACITY_SLIDER, TBM_GETPOS, 0, 0));
        if (op < 5) op = 5;
        if (op > 100) op = 100;
        data.wave_opacity = op;
    }

    INT_PTR CALLBACK OptionsDlgProc(HWND hDlg, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        DlgState* state = reinterpret_cast<DlgState*>(GetWindowLongPtrW(hDlg, GWLP_USERDATA));

        switch (msg)
        {
        case WM_INITDIALOG:
        {
            state = reinterpret_cast<DlgState*>(lParam);
            SetWindowLongPtrW(hDlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
            if (state && state->data)
                LoadToUi(hDlg, *state->data);
            return TRUE;
        }
        case WM_HSCROLL:
            if (reinterpret_cast<HWND>(lParam) == GetDlgItem(hDlg, IDC_WAVE_OPACITY_SLIDER))
            {
                int op = static_cast<int>(SendDlgItemMessageW(hDlg, IDC_WAVE_OPACITY_SLIDER, TBM_GETPOS, 0, 0));
                UpdateOpacityText(hDlg, op);
                return TRUE;
            }
            break;
        case WM_COMMAND:
            switch (LOWORD(wParam))
            {
            case IDOK:
                if (state && state->data)
                    SaveFromUi(hDlg, *state->data);
                EndDialog(hDlg, IDOK);
                return TRUE;
            case IDCANCEL:
                EndDialog(hDlg, IDCANCEL);
                return TRUE;
            }
            break;
        }
        return FALSE;
    }
}

bool ShowOptionsDlg(HWND hParent, SettingData& data)
{
    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_BAR_CLASSES };
    InitCommonControlsEx(&icc);

    DlgState state;
    state.data = &data;
    INT_PTR ret = DialogBoxParamW(g_hInstance, MAKEINTRESOURCEW(IDD_OPTIONS_DIALOG),
        hParent, OptionsDlgProc, reinterpret_cast<LPARAM>(&state));
    return ret == IDOK;
}
