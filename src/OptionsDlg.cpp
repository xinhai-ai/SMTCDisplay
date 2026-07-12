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

    void LoadToUi(HWND hDlg, const SettingData& data)
    {
        SetDlgItemInt(hDlg, IDC_WIDTH_EDIT, data.window_width, FALSE);
        CheckDlgButton(hDlg, IDC_HIDE_WHEN_PAUSED, data.hide_when_paused ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(hDlg, IDC_ENABLE_SCROLL, data.enable_scroll ? BST_CHECKED : BST_UNCHECKED);
        InitAlignCombo(GetDlgItem(hDlg, IDC_ALIGN_COMBO), data.align);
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

        data.hide_when_paused = IsDlgButtonChecked(hDlg, IDC_HIDE_WHEN_PAUSED) == BST_CHECKED;
        data.enable_scroll = IsDlgButtonChecked(hDlg, IDC_ENABLE_SCROLL) == BST_CHECKED;

        int al = static_cast<int>(SendDlgItemMessageW(hDlg, IDC_ALIGN_COMBO, CB_GETCURSEL, 0, 0));
        if (al < 0) al = 0;
        data.align = static_cast<LyricAlign>(al);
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
    DlgState state;
    state.data = &data;
    INT_PTR ret = DialogBoxParamW(g_hInstance, MAKEINTRESOURCEW(IDD_OPTIONS_DIALOG),
        hParent, OptionsDlgProc, reinterpret_cast<LPARAM>(&state));
    return ret == IDOK;
}
