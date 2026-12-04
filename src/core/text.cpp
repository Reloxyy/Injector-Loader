#include "core/text.h"

#include <cwctype>
#include <vector>

namespace rlx {

std::string ToUtf8(const std::wstring& text) {
    if (text.empty()) return std::string();
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr,
                                         nullptr);
    if (size <= 0) return std::string();
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring ToWide(const std::string& text) {
    if (text.empty()) return std::wstring();
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) return std::wstring();
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

std::wstring Trim(const std::wstring& text) {
    std::size_t first = 0;
    std::size_t last  = text.size();
    while (first < last && (text[first] == L' ' || text[first] == L'\t' || text[first] == L'\r' || text[first] == L'\n')) {
        ++first;
    }
    while (last > first &&
           (text[last - 1] == L' ' || text[last - 1] == L'\t' || text[last - 1] == L'\r' || text[last - 1] == L'\n')) {
        --last;
    }
    return text.substr(first, last - first);
}

std::wstring Lower(std::wstring text) {
    for (wchar_t& character : text) character = static_cast<wchar_t>(std::towlower(character));
    return text;
}

bool EqualsNoCase(const std::wstring& left, const std::wstring& right) {
    return Lower(left) == Lower(right);
}

std::wstring FileTimestampText(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return std::wstring();

    FILETIME local{};
    if (!FileTimeToLocalFileTime(&data.ftLastWriteTime, &local)) return std::wstring();

    SYSTEMTIME parts{};
    if (!FileTimeToSystemTime(&local, &parts)) return std::wstring();

    wchar_t buffer[64]{};
    swprintf(buffer, 64, L"%04d/%02d/%02d %02d:%02d", static_cast<int>(parts.wYear), static_cast<int>(parts.wMonth),
             static_cast<int>(parts.wDay), static_cast<int>(parts.wHour), static_cast<int>(parts.wMinute));
    return std::wstring(buffer);
}

std::string Monogram(const std::wstring& label) {
    for (wchar_t character : label) {
        if (character == L' ' || character == L'\t') continue;
        if (character < 0x80) {
            char letter = static_cast<char>(character);
            if (letter >= 'a' && letter <= 'z') letter = static_cast<char>(letter - 'a' + 'A');
            return std::string(1, letter);
        }
        break;
    }
    return std::string("?");
}

} // namespace rlx
