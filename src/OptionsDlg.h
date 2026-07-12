#pragma once
#include "DataManager.h"

// 显示选项对话框；用户点击确定返回 true，并写回 data
bool ShowOptionsDlg(HWND hParent, SettingData& data);
