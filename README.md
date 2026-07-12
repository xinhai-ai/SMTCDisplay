# 桌面歌词（TrafficMonitor 插件）

仅支持 **网易云音乐**（`cloudmusic.exe`）的 SMTC 会话：从 `Genres` 中的 `NCM-<id>` 拉取在线双语歌词并同步显示。

非网易云播放器（Chrome / Spotify / QQ 等）**不显示任何内容**。

## 前置依赖：InfLink-rs（必装）

网易云桌面端自带的 SMTC **往往不提供可靠时间轴**，也可能缺少用于取词的 `NCM-<id>` 元数据。本插件依赖 SMTC 中的：

- `Genres` 中的 `NCM-<歌曲id>` —— 用于请求歌词 API
- 播放进度（`Position`）—— 用于歌词逐句同步

因此需要先安装 **[InfLink-rs](https://github.com/apoint123/inflink-rs)**（BetterNCM 生态插件），为网易云补全 / 增强 SMTC 信息。

| 说明 | 内容                                                |
| ---- | --------------------------------------------------- |
| 仓库 | https://github.com/apoint123/inflink-rs             |
| 作用 | 向系统暴露完整 SMTC（进度、曲目 id 等）             |
| 注意 | 请使用**InfLink-rs**，不要与旧版 InfLink 混装 |

未安装或未正确启用时，常见现象：

- `SmtcDebug` 中进度 / 总时长为 `00:00`
- `Genres` 中没有 `NCM-...`，插件无法取词、界面空白

## 功能

| 项目                 | 说明                                                                                                           |
| -------------------- | -------------------------------------------------------------------------------------------------------------- |
| **网易云歌词** | 上原文、下译文；本地计时器同步                                                                                 |
| 在线歌词             | 使用官方API`https://music.163.com/api/song/lyric?os=pc&id=<id>&lv=-1&tv=-1`                                  |
| 进度策略             | 平时用 QPC 本地时钟推进歌词；每次 SMTC 更新时与本地进度比对，切歌/播停或偏差≥1.5s（拖动进度条）时用 SMTC 重锚 |
| 会话选择             | 枚举全部 SMTC；**排除**无 `NCM-id` 的网易云残缺会话（本体常双开推送）；只采用含 `NCM-...` 的有效会话 |
| 选项                 | 宽度、对齐、暂停隐藏、长句滚动                                                                                 |

## 安装

1. **安装 InfLink-rs**（见上方「前置依赖」），并确认网易云播放时系统媒体控件有进度
2. 将 `bin\x64\Release\SMTCDisplay.dll`（或 x86 对应目录）复制到`<TrafficMonitor>\plugins\`
3. 位数须与 TrafficMonitor 一致（x64 / x86）
4. 重启 TrafficMonitor，勾选显示项目 **网易云歌词**

## 编译

```powershell
msbuild SMTCDisplay.sln /p:Configuration=Release /p:Platform=x64
```

## SMTC 调试工具

```powershell
msbuild SMTCDisplay.sln /t:SmtcDebug /p:Configuration=Release /p:Platform=x64
.\bin\x64\Release\SmtcDebug.exe --once
```

确认：

- `AppId: cloudmusic.exe`
- `Genres: NCM-...`（有歌曲 id）
- `Position` / 总时长非全 0（InfLink-rs 生效的标志）

若进度仍为 0 或没有 `NCM-` id，请检查 InfLink-rs 是否已安装并启用。
