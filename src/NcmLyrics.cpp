#include "pch.h"
#include "NcmLyrics.h"
#include <winhttp.h>
#include <cctype>

#pragma comment(lib, "winhttp.lib")

namespace NcmLyrics
{
namespace
{
    std::wstring Utf8ToWide(const std::string& utf8)
    {
        if (utf8.empty())
            return {};
        int len = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
        if (len <= 0)
            return {};
        std::wstring out(static_cast<size_t>(len), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), len);
        return out;
    }

    std::string WideToUtf8(const std::wstring& w)
    {
        if (w.empty())
            return {};
        int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        if (len <= 0)
            return {};
        std::string out(static_cast<size_t>(len), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
        return out;
    }

    // 从 JSON 中提取 "key":"value" 的 value（支持转义），key 为 ASCII
    bool ExtractJsonString(const std::string& json, const std::string& key, std::string& out)
    {
        // 找 "key"
        const std::string pat = "\"" + key + "\"";
        size_t pos = 0;
        while (true)
        {
            pos = json.find(pat, pos);
            if (pos == std::string::npos)
                return false;

            size_t colon = json.find(':', pos + pat.size());
            if (colon == std::string::npos)
                return false;

            size_t i = colon + 1;
            while (i < json.size() && (json[i] == ' ' || json[i] == '\t' || json[i] == '\r' || json[i] == '\n'))
                ++i;
            if (i >= json.size() || json[i] != '"')
            {
                pos += pat.size();
                continue;
            }
            ++i;

            std::string value;
            value.reserve(256);
            while (i < json.size())
            {
                char c = json[i++];
                if (c == '\\')
                {
                    if (i >= json.size())
                        break;
                    char e = json[i++];
                    switch (e)
                    {
                    case 'n': value.push_back('\n'); break;
                    case 'r': value.push_back('\r'); break;
                    case 't': value.push_back('\t'); break;
                    case '"': value.push_back('"'); break;
                    case '\\': value.push_back('\\'); break;
                    case '/': value.push_back('/'); break;
                    case 'u':
                    {
                        // \uXXXX
                        if (i + 4 <= json.size())
                        {
                            unsigned code = 0;
                            bool ok = true;
                            for (int k = 0; k < 4; ++k)
                            {
                                char h = json[i + k];
                                code <<= 4;
                                if (h >= '0' && h <= '9') code |= (h - '0');
                                else if (h >= 'a' && h <= 'f') code |= (h - 'a' + 10);
                                else if (h >= 'A' && h <= 'F') code |= (h - 'A' + 10);
                                else { ok = false; break; }
                            }
                            if (ok)
                            {
                                i += 4;
                                wchar_t wch = static_cast<wchar_t>(code);
                                // convert single BMP char to utf8
                                std::wstring ws(1, wch);
                                value += WideToUtf8(ws);
                                break;
                            }
                        }
                        value.push_back('u');
                        break;
                    }
                    default:
                        value.push_back(e);
                        break;
                    }
                }
                else if (c == '"')
                {
                    out = std::move(value);
                    return true;
                }
                else
                {
                    value.push_back(c);
                }
            }
            return false;
        }
    }

    // 在指定对象段内提取 lyric（先定位 "lrc" 或 "tlyric" 对象）
    bool ExtractNestedLyric(const std::string& json, const char* object_key, std::string& out_lyric)
    {
        const std::string key = std::string("\"") + object_key + "\"";
        size_t pos = json.find(key);
        if (pos == std::string::npos)
            return false;

        size_t brace = json.find('{', pos);
        if (brace == std::string::npos)
            return false;

        // 粗略截取到匹配的 }（lyric 字符串内可能有 } 较少出现；用简单括号计数，字符串内跳过）
        int depth = 0;
        size_t end = brace;
        bool in_str = false;
        bool esc = false;
        for (size_t i = brace; i < json.size(); ++i)
        {
            char c = json[i];
            if (in_str)
            {
                if (esc) { esc = false; continue; }
                if (c == '\\') { esc = true; continue; }
                if (c == '"') in_str = false;
                continue;
            }
            if (c == '"') { in_str = true; continue; }
            if (c == '{') ++depth;
            else if (c == '}')
            {
                --depth;
                if (depth == 0)
                {
                    end = i;
                    break;
                }
            }
        }

        std::string object = json.substr(brace, end - brace + 1);
        return ExtractJsonString(object, "lyric", out_lyric);
    }

    bool HttpGet(const std::wstring& host, const std::wstring& path, std::string& body)
    {
        body.clear();
        HINTERNET hSession = WinHttpOpen(L"SMTCDisplay/1.0",
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
            WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!hSession)
            return false;

        bool ok = false;
        HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
        if (hConnect)
        {
            HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", path.c_str(),
                nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
            if (hRequest)
            {
                // 模拟浏览器，降低被拦概率
                WinHttpAddRequestHeaders(hRequest,
                    L"User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36\r\n"
                    L"Referer: https://music.163.com/\r\n",
                    static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD);

                if (WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                        WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                    WinHttpReceiveResponse(hRequest, nullptr))
                {
                    DWORD status = 0;
                    DWORD status_size = sizeof(status);
                    WinHttpQueryHeaders(hRequest,
                        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX);

                    if (status == 200)
                    {
                        for (;;)
                        {
                            DWORD avail = 0;
                            if (!WinHttpQueryDataAvailable(hRequest, &avail) || avail == 0)
                                break;
                            std::string chunk(avail, '\0');
                            DWORD read = 0;
                            if (!WinHttpReadData(hRequest, chunk.data(), avail, &read) || read == 0)
                                break;
                            chunk.resize(read);
                            body += chunk;
                            if (body.size() > 2 * 1024 * 1024) // 2MB 上限
                                break;
                        }
                        ok = !body.empty();
                    }
                }
                WinHttpCloseHandle(hRequest);
            }
            WinHttpCloseHandle(hConnect);
        }
        WinHttpCloseHandle(hSession);
        return ok;
    }
} // namespace

uint64_t ParseSongIdFromGenres(const std::wstring& genres)
{
    // 匹配 NCM-<digits>，大小写不敏感
    const size_t n = genres.size();
    for (size_t i = 0; i + 4 < n; ++i)
    {
        if ((genres[i] == L'N' || genres[i] == L'n') &&
            (genres[i + 1] == L'C' || genres[i + 1] == L'c') &&
            (genres[i + 2] == L'M' || genres[i + 2] == L'm') &&
            genres[i + 3] == L'-')
        {
            size_t j = i + 4;
            uint64_t id = 0;
            bool any = false;
            while (j < n && iswdigit(genres[j]))
            {
                any = true;
                id = id * 10 + static_cast<uint64_t>(genres[j] - L'0');
                ++j;
            }
            if (any)
                return id;
        }
    }
    return 0;
}

bool IsCloudMusicApp(const std::wstring& app_id)
{
    // AppId 可能是 cloudmusic.exe 或带路径/包名
    std::wstring lower = app_id;
    for (auto& ch : lower)
    {
        if (ch >= L'A' && ch <= L'Z')
            ch = static_cast<wchar_t>(ch - L'A' + L'a');
    }
    return lower.find(L"cloudmusic") != std::wstring::npos;
}

bool FetchLyrics(uint64_t song_id, std::wstring& out_lrc, std::wstring& out_tlyric,
    std::wstring& out_source_desc)
{
    out_lrc.clear();
    out_tlyric.clear();
    out_source_desc.clear();
    if (song_id == 0)
        return false;

    wchar_t path[256];
    swprintf_s(path, L"/api/song/lyric?os=pc&id=%llu&lv=-1&tv=-1",
        static_cast<unsigned long long>(song_id));

    std::string body;
    if (!HttpGet(L"music.163.com", path, body))
        return false;

    std::string lrc_utf8;
    std::string tlyric_utf8;
    ExtractNestedLyric(body, "lrc", lrc_utf8);
    ExtractNestedLyric(body, "tlyric", tlyric_utf8);

    out_lrc = Utf8ToWide(lrc_utf8);
    out_tlyric = Utf8ToWide(tlyric_utf8);

    if (out_lrc.empty() && out_tlyric.empty())
        return false;

    wchar_t desc[128];
    swprintf_s(desc, L"网易云 API id=%llu%s",
        static_cast<unsigned long long>(song_id),
        out_tlyric.empty() ? L"" : L" (双语·上下)");
    out_source_desc = desc;
    return true;
}

} // namespace NcmLyrics
