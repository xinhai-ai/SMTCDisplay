#pragma once
#include <string>
#include <vector>
#include <map>
#include <cstdint>

struct LrcLine
{
    int64_t time_ms = 0;
    std::wstring text;          // 原文
    std::wstring translation;   // 译文（可空）
};

class CLrcParser
{
public:
    // 从内存中的 LRC 文本加载
    bool LoadFromString(const std::wstring& content, const std::wstring& source = L"");
    // 双语：原文 LRC + 翻译 LRC，按时间对齐，译文写入 translation 字段
    bool LoadBilingual(const std::wstring& lrc, const std::wstring& tlyric, const std::wstring& source = L"");

    void Clear();
    bool Empty() const { return m_lines.empty(); }

    // 根据播放进度（毫秒）返回当前/下一行歌词
    std::wstring GetCurrentLine(int64_t position_ms) const;
    std::wstring GetCurrentTranslation(int64_t position_ms) const;
    std::wstring GetNextLine(int64_t position_ms) const;
    int GetCurrentIndex(int64_t position_ms) const;
    bool HasAnyTranslation() const { return m_has_translation; }

    const std::vector<LrcLine>& Lines() const { return m_lines; }
    const std::wstring& FilePath() const { return m_file_path; }

private:
    bool ParseContent(const std::wstring& content);
    static bool ParseTimeTag(const std::wstring& tag, int64_t& out_ms);
    static void ParseToMap(const std::wstring& content, std::map<int64_t, std::wstring>& out);
    static std::wstring FindNearest(const std::map<int64_t, std::wstring>& m, int64_t t, int64_t tolerance_ms = 80);

    std::vector<LrcLine> m_lines;
    std::wstring m_file_path;
    int64_t m_offset_ms = 0;
    bool m_has_translation = false;
};
