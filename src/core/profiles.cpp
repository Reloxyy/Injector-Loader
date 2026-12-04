#include "core/profiles.h"

#include <windows.h>

#include "config.h"
#include "core/auth.h"
#include "core/text.h"

namespace rlx {
namespace {

std::wstring SanitizeName(const std::wstring& name) {
    std::wstring cleaned;
    for (wchar_t character : name) {
        if (character == L'[' || character == L']' || character == L'\r' || character == L'\n') continue;
        cleaned.push_back(character);
    }
    cleaned = Trim(cleaned);
    if (cleaned.empty()) cleaned = L"profile";
    return cleaned;
}

Profile DefaultProfile() {
    Profile profile;
    profile.name    = config::kDefaultProfileName;
    profile.process = config::kDefaultProcess;
    return profile;
}

} // namespace

std::wstring ProfileFile() {
    const std::wstring directory = DataDirectory();
    if (directory.empty()) return std::wstring();
    return directory + L"\\" + config::kProfilesFile;
}

bool LoadProfiles(std::vector<Profile>& profiles, std::wstring& error) {
    profiles.clear();

    const std::wstring path = ProfileFile();
    if (path.empty()) {
        error = L"the roaming appdata folder is not reachable";
        return false;
    }

    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        profiles.push_back(DefaultProfile());
        return SaveProfiles(profiles, error);
    }

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || size.QuadPart > 1048576) {
        CloseHandle(file);
        profiles.push_back(DefaultProfile());
        error = L"profiles.ini is unreadable, a default profile was written";
        return SaveProfiles(profiles, error);
    }

    std::string bytes(static_cast<std::size_t>(size.QuadPart), '\0');
    DWORD       read = 0;
    const BOOL  ok   = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(file);

    if (!ok) {
        profiles.push_back(DefaultProfile());
        error = L"profiles.ini could not be read, a default profile was written";
        return SaveProfiles(profiles, error);
    }

    bytes.resize(read);

    std::wstring text = ToWide(bytes);
    std::size_t  from = 0;
    bool         open = false;

    while (from <= text.size()) {
        const std::size_t  end  = text.find(L'\n', from);
        const std::wstring line =
            Trim(text.substr(from, end == std::wstring::npos ? std::wstring::npos : end - from));
        from = end == std::wstring::npos ? text.size() + 1 : end + 1;

        if (line.empty() || line[0] == L';' || line[0] == L'#') continue;

        if (line.front() == L'[' && line.back() == L']') {
            Profile profile;
            profile.name = Trim(line.substr(1, line.size() - 2));
            if (!profile.name.empty()) {
                profiles.push_back(profile);
                open = true;
            }
            continue;
        }

        if (!open) continue;

        const std::size_t split = line.find(L'=');
        if (split == std::wstring::npos) continue;

        const std::wstring key   = Lower(Trim(line.substr(0, split)));
        const std::wstring value = Trim(line.substr(split + 1));

        if (key == L"process") {
            profiles.back().process = value;
        } else if (key == L"payload") {
            profiles.back().payload = value;
        } else if (key == L"name") {
            profiles.back().name = value;
        } else if (key == L"export") {
            profiles.back().exportFunc = ToUtf8(value);
        }
    }

    if (profiles.empty()) {
        profiles.push_back(DefaultProfile());
        error = L"profiles.ini held no profile, a default one was written";
        return SaveProfiles(profiles, error);
    }

    for (Profile& profile : profiles) {
        profile.name = SanitizeName(profile.name);
    }
    return true;
}

bool SaveProfiles(const std::vector<Profile>& profiles, std::wstring& error) {
    const std::wstring path = ProfileFile();
    if (path.empty()) {
        error = L"the roaming appdata folder is not reachable";
        return false;
    }

    std::string text = "; RLX Loader profiles\r\n; [display name] / process=<image name> / payload=<absolute dll path>\r\n";
    for (const Profile& profile : profiles) {
        text += "\r\n[" + ToUtf8(SanitizeName(profile.name)) + "]\r\n";
        text += "process=" + ToUtf8(profile.process) + "\r\n";
        text += "payload=" + ToUtf8(profile.payload) + "\r\n";
        if (!profile.exportFunc.empty()) {
            text += "export=" + profile.exportFunc + "\r\n";
        }
    }

    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = L"profiles.ini could not be written (" + std::to_wstring(GetLastError()) + L")";
        return false;
    }

    DWORD      written = 0;
    const BOOL ok      = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(file);

    if (!ok || written != text.size()) {
        error = L"profiles.ini write was incomplete";
        return false;
    }
    return true;
}

} // namespace rlx
