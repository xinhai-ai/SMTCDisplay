#include "pch.h"
#include "SMTCDisplay.h"
#include "DataManager.h"
#include "OptionsDlg.h"

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Control.h>

using namespace winrt;
using namespace Windows::Media::Control;

CSMTCDisplay CSMTCDisplay::m_instance;

CSMTCDisplay::CSMTCDisplay() = default;

CSMTCDisplay& CSMTCDisplay::Instance()
{
    return m_instance;
}

IPluginItem* CSMTCDisplay::GetItem(int index)
{
    switch (index)
    {
    case 0: return &m_lyric_item;
    default: return nullptr;
    }
}

void CSMTCDisplay::DataRequired()
{
    g_data.Update();
}

ITMPlugin::OptionReturn CSMTCDisplay::ShowOptionsDialog(void* hParent)
{
    SettingData data = g_data.m_setting_data;
    if (ShowOptionsDlg(static_cast<HWND>(hParent), data))
    {
        g_data.m_setting_data = data;
        g_data.SaveConfig();
        g_data.ResetLyricsCache();
        g_data.Update();
        return OR_OPTION_CHANGED;
    }
    return OR_OPTION_UNCHANGED;
}

const wchar_t* CSMTCDisplay::GetInfo(PluginInfoIndex index)
{
    switch (index)
    {
    case TMI_NAME:
        return L"网易云桌面歌词";
    case TMI_DESCRIPTION:
        return L"仅支持网易云音乐（cloudmusic.exe）：从 SMTC 读取 NCM 歌曲 id，在线获取并同步显示双语歌词";
    case TMI_AUTHOR:
        return L"SMTCDisplay";
    case TMI_COPYRIGHT:
        return L"Copyright (C) 2026";
    case TMI_VERSION:
        return L"1.1.0";
    case TMI_URL:
        return L"https://github.com/zhongyang219/TrafficMonitor";
    default:
        return L"";
    }
}

const wchar_t* CSMTCDisplay::GetTooltipInfo()
{
    return g_data.GetTooltipText().c_str();
}

void CSMTCDisplay::OnExtenedInfo(ExtendedInfoIndex index, const wchar_t* data)
{
    switch (index)
    {
    case EI_CONFIG_DIR:
        if (data)
            g_data.LoadConfig(data);
        else
            g_data.LoadConfig(L"");
        break;
    default:
        break;
    }
}

void* CSMTCDisplay::GetPluginIcon()
{
    if (!m_icon)
    {
        // 使用系统多媒体图标作为默认图标
        m_icon = LoadIconW(nullptr, IDI_APPLICATION);
    }
    return m_icon;
}

int CSMTCDisplay::GetCommandCount()
{
    return CMD_MAX;
}

const wchar_t* CSMTCDisplay::GetCommandName(int command_index)
{
    switch (command_index)
    {
    case CMD_PLAY_PAUSE: return L"播放/暂停";
    case CMD_NEXT: return L"下一曲";
    case CMD_PREV: return L"上一曲";
    default: return nullptr;
    }
}

void CSMTCDisplay::OnPluginCommand(int command_index, void* /*hWnd*/, void* /*para*/)
{
    try
    {
        auto manager = GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
        if (!manager)
            return;
        auto session = manager.GetCurrentSession();
        if (!session)
            return;

        switch (command_index)
        {
        case CMD_PLAY_PAUSE:
        {
            auto info = session.GetPlaybackInfo();
            if (info && info.PlaybackStatus() == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing)
                session.TryPauseAsync().get();
            else
                session.TryPlayAsync().get();
            break;
        }
        case CMD_NEXT:
            session.TrySkipNextAsync().get();
            break;
        case CMD_PREV:
            session.TrySkipPreviousAsync().get();
            break;
        default:
            break;
        }
    }
    catch (...)
    {
    }
}

ITMPlugin* TMPluginGetInstance()
{
    return &CSMTCDisplay::Instance();
}
