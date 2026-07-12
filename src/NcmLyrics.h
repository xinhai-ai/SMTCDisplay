#pragma once
#include <string>
#include <cstdint>

// 网易云 SMTC Genres 字段形如 "NCM-2027310408"
// 仅在 AppId 为 cloudmusic.exe 时使用官方歌词 API。
namespace NcmLyrics
{
    // 从 genres 文本中解析歌曲 id；失败返回 0
    uint64_t ParseSongIdFromGenres(const std::wstring& genres);

    // AppId 是否为网易云桌面客户端
    bool IsCloudMusicApp(const std::wstring& app_id);

    // 同步请求歌词 API
    // out_lrc / out_tlyric 为原文、翻译 LRC（UTF-16）；翻译可为空
    bool FetchLyrics(uint64_t song_id, std::wstring& out_lrc, std::wstring& out_tlyric,
        std::wstring& out_source_desc);
}
