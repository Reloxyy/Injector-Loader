#pragma once

#include <string>
#include <vector>

namespace rlx {

// One card in the loader: a display name, the image name of the game it targets
// and the payload that Load maps into it.
struct Profile {
    std::wstring name;
    std::wstring process;
    std::wstring payload;
    std::string  exportFunc;  // Exported function to call after DLL injection
};

// %APPDATA%\RLX Loader\profiles.ini
std::wstring ProfileFile();

// Reads the profile list, writing a first-run default when the file is absent.
// A missing file is not an error: it is the normal first start.
bool LoadProfiles(std::vector<Profile>& profiles, std::wstring& error);
bool SaveProfiles(const std::vector<Profile>& profiles, std::wstring& error);

} // namespace rlx
