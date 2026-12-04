#pragma once

#include <windows.h>

#include <string>

namespace rlx {

std::string  ToUtf8(const std::wstring& text);
std::wstring ToWide(const std::string& text);

std::wstring Trim(const std::wstring& text);
std::wstring Lower(std::wstring text);
bool         EqualsNoCase(const std::wstring& left, const std::wstring& right);

// "2026/12/01 14:22" for an existing file, empty string when it is missing.
std::wstring FileTimestampText(const std::wstring& path);

// First UTF-8 character of the label, uppercased when it is ASCII. Falls back to
// "?" for names that start outside ASCII.
std::string Monogram(const std::wstring& label);

} // namespace rlx
