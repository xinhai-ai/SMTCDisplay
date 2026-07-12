#pragma once
#include "PluginInterface.h"
#include "PluginItems.h"
#include <string>

class CSMTCDisplay : public ITMPlugin
{
private:
    CSMTCDisplay();

public:
    static CSMTCDisplay& Instance();

    IPluginItem* GetItem(int index) override;
    void DataRequired() override;
    OptionReturn ShowOptionsDialog(void* hParent) override;
    const wchar_t* GetInfo(PluginInfoIndex index) override;
    const wchar_t* GetTooltipInfo() override;
    void OnExtenedInfo(ExtendedInfoIndex index, const wchar_t* data) override;
    void* GetPluginIcon() override;

    int GetCommandCount() override;
    const wchar_t* GetCommandName(int command_index) override;
    void OnPluginCommand(int command_index, void* hWnd, void* para) override;

private:
    enum CommandIndex
    {
        CMD_PLAY_PAUSE = 0,
        CMD_NEXT,
        CMD_PREV,
        CMD_MAX
    };

    static CSMTCDisplay m_instance;
    CLyricItem m_lyric_item;
    HICON m_icon = nullptr;
};

#ifdef __cplusplus
extern "C" {
#endif
    __declspec(dllexport) ITMPlugin* TMPluginGetInstance();
#ifdef __cplusplus
}
#endif
