#include "pch.h"
#include "LrcParser.h"

namespace
{
    void TrimInPlace(std::wstring& s)
    {
        while (!s.empty() && iswspace(s.front()))
            s.erase(s.begin());
        while (!s.empty() && iswspace(s.back()))
            s.pop_back();
    }
}

bool CLrcParser::ParseTimeTag(const std::wstring& tag, int64_t& out_ms)
{
    int minute = 0, second = 0, frac = 0, frac_digits = 0;
    size_t i = 0;
    auto read_num = [&](int& value) -> bool
    {
        if (i >= tag.size() || !iswdigit(tag[i]))
            return false;
        value = 0;
        while (i < tag.size() && iswdigit(tag[i]))
        {
            value = value * 10 + (tag[i] - L'0');
            ++i;
        }
        return true;
    };

    if (!read_num(minute))
        return false;
    if (i >= tag.size() || tag[i] != L':')
        return false;
    ++i;
    if (!read_num(second))
        return false;

    if (i < tag.size() && (tag[i] == L'.' || tag[i] == L':'))
    {
        ++i;
        size_t start = i;
        if (!read_num(frac))
            return false;
        frac_digits = static_cast<int>(i - start);
    }

    int ms = 0;
    if (frac_digits <= 0)
        ms = 0;
    else if (frac_digits == 1)
        ms = frac * 100;
    else if (frac_digits == 2)
        ms = frac * 10;
    else
    {
        while (frac_digits > 3)
        {
            frac /= 10;
            --frac_digits;
        }
        while (frac_digits < 3)
        {
            frac *= 10;
            ++frac_digits;
        }
        ms = frac;
    }

    out_ms = static_cast<int64_t>(minute) * 60000 + static_cast<int64_t>(second) * 1000 + ms;
    return true;
}

void CLrcParser::ParseToMap(const std::wstring& content, std::map<int64_t, std::wstring>& out)
{
    out.clear();
    int64_t offset_ms = 0;
    std::wstringstream stream(content);
    std::wstring line;
    while (std::getline(stream, line))
    {
        if (!line.empty() && line.back() == L'\r')
            line.pop_back();
        TrimInPlace(line);
        if (line.empty())
            continue;

        std::vector<int64_t> times;
        size_t pos = 0;
        while (pos < line.size() && line[pos] == L'[')
        {
            size_t end = line.find(L']', pos);
            if (end == std::wstring::npos)
                break;
            std::wstring tag = line.substr(pos + 1, end - pos - 1);
            pos = end + 1;

            if (tag.size() >= 7 && _wcsnicmp(tag.c_str(), L"offset:", 7) == 0)
            {
                offset_ms = _wtoi64(tag.c_str() + 7);
                continue;
            }

            int64_t t = 0;
            if (ParseTimeTag(tag, t))
                times.push_back(t);
        }
        if (times.empty())
            continue;

        std::wstring text = line.substr(pos);
        TrimInPlace(text);
        if (text.empty())
            continue;
        for (int64_t t : times)
        {
            // 按标准 LRC 规范：正 offset 表示提前显示（即有效时间戳前移）
            int64_t adjusted = t - offset_ms;
            if (adjusted < 0)
                adjusted = 0;
            out[adjusted] = text;
        }
    }
}

std::wstring CLrcParser::FindNearest(const std::map<int64_t, std::wstring>& m, int64_t t, int64_t tolerance_ms)
{
    if (m.empty())
        return {};
    auto it = m.find(t);
    if (it != m.end())
        return it->second;

    auto lb = m.lower_bound(t);
    int64_t best_dt = tolerance_ms + 1;
    std::wstring best;
    if (lb != m.end())
    {
        int64_t dt = lb->first - t;
        if (dt < 0) dt = -dt;
        if (dt <= tolerance_ms)
        {
            best_dt = dt;
            best = lb->second;
        }
    }
    if (lb != m.begin())
    {
        auto prev = std::prev(lb);
        int64_t dt = t - prev->first;
        if (dt < 0) dt = -dt;
        if (dt < best_dt && dt <= tolerance_ms)
            best = prev->second;
    }
    return best;
}

bool CLrcParser::ParseContent(const std::wstring& content)
{
    m_lines.clear();
    m_offset_ms = 0;
    m_has_translation = false;

    std::wstringstream stream(content);
    std::wstring line;
    while (std::getline(stream, line))
    {
        if (!line.empty() && line.back() == L'\r')
            line.pop_back();
        TrimInPlace(line);
        if (line.empty())
            continue;

        std::vector<int64_t> times;
        size_t pos = 0;
        while (pos < line.size() && line[pos] == L'[')
        {
            size_t end = line.find(L']', pos);
            if (end == std::wstring::npos)
                break;
            std::wstring tag = line.substr(pos + 1, end - pos - 1);
            pos = end + 1;

            if (tag.size() >= 7 && _wcsnicmp(tag.c_str(), L"offset:", 7) == 0)
            {
                m_offset_ms = _wtoi64(tag.c_str() + 7);
                continue;
            }

            int64_t t = 0;
            if (ParseTimeTag(tag, t))
                times.push_back(t);
        }

        if (times.empty())
            continue;

        std::wstring text = line.substr(pos);
        TrimInPlace(text);
        for (int64_t t : times)
        {
            LrcLine item;
            // 按标准 LRC 规范：正 offset 表示提前显示（有效时间戳减去 offset）
            int64_t adjusted = t - m_offset_ms;
            item.time_ms = (adjusted < 0) ? 0 : adjusted;
            item.text = text;
            m_lines.push_back(std::move(item));
        }
    }

    std::sort(m_lines.begin(), m_lines.end(),
        [](const LrcLine& a, const LrcLine& b) { return a.time_ms < b.time_ms; });

    return !m_lines.empty();
}

bool CLrcParser::LoadFromString(const std::wstring& content, const std::wstring& source)
{
    Clear();
    if (content.empty())
        return false;
    if (!ParseContent(content))
        return false;
    m_file_path = source.empty() ? L"(memory)" : source;
    return true;
}

bool CLrcParser::LoadBilingual(const std::wstring& lrc, const std::wstring& tlyric, const std::wstring& source)
{
    Clear();

    if (lrc.empty() && !tlyric.empty())
        return LoadFromString(tlyric, source);
    if (tlyric.empty())
        return LoadFromString(lrc, source);

    std::map<int64_t, std::wstring> orig;
    std::map<int64_t, std::wstring> trans;
    ParseToMap(lrc, orig);
    ParseToMap(tlyric, trans);

    if (orig.empty())
        return LoadFromString(tlyric, source);

    m_lines.reserve(orig.size());
    for (const auto& kv : orig)
    {
        LrcLine item;
        item.time_ms = kv.first;
        item.text = kv.second;
        item.translation = FindNearest(trans, kv.first, 80);
        if (!item.translation.empty() && item.translation == item.text)
            item.translation.clear();
        if (!item.translation.empty())
            m_has_translation = true;
        m_lines.push_back(std::move(item));
    }

    std::sort(m_lines.begin(), m_lines.end(),
        [](const LrcLine& a, const LrcLine& b) { return a.time_ms < b.time_ms; });

    m_file_path = source.empty() ? L"(bilingual)" : source;
    return !m_lines.empty();
}

void CLrcParser::Clear()
{
    m_lines.clear();
    m_file_path.clear();
    m_offset_ms = 0;
    m_has_translation = false;
}

int CLrcParser::GetCurrentIndex(int64_t position_ms) const
{
    if (m_lines.empty())
        return -1;

    auto it = std::upper_bound(m_lines.begin(), m_lines.end(), position_ms,
        [](int64_t pos, const LrcLine& line) { return pos < line.time_ms; });
    if (it == m_lines.begin())
        return -1;
    return static_cast<int>(std::distance(m_lines.begin(), it) - 1);
}

std::wstring CLrcParser::GetCurrentLine(int64_t position_ms) const
{
    int idx = GetCurrentIndex(position_ms);
    if (idx < 0)
        return {};
    return m_lines[static_cast<size_t>(idx)].text;
}

std::wstring CLrcParser::GetCurrentTranslation(int64_t position_ms) const
{
    int idx = GetCurrentIndex(position_ms);
    if (idx < 0)
        return {};
    return m_lines[static_cast<size_t>(idx)].translation;
}

std::wstring CLrcParser::GetNextLine(int64_t position_ms) const
{
    int idx = GetCurrentIndex(position_ms);
    if (idx < 0)
    {
        if (!m_lines.empty())
            return m_lines.front().text;
        return {};
    }
    if (static_cast<size_t>(idx + 1) < m_lines.size())
        return m_lines[static_cast<size_t>(idx + 1)].text;
    return {};
}
