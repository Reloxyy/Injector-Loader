#pragma once

#include <string_view>

namespace rlx::config {

// Shell identity. Nothing here is build dependent - it is the loader, not the
// payload it maps.
inline constexpr std::wstring_view kAppName       = L"RLX Loader";
inline constexpr wchar_t           kWindowClass[] = L"RLXLoaderWindow";
inline constexpr char              kVersion[]     = "2.0.0";

// Client area at 100% DPI. Scaled by the monitor DPI on start-up.
inline constexpr int kLoginWindowWidth  = 420;
inline constexpr int kLoginWindowHeight = 470;
// The create-account form carries one extra field and a second message line.
inline constexpr int kSignupWindowHeight = 540;
inline constexpr int kWindowWidth        = 880;
inline constexpr int kWindowHeight       = 660;

inline constexpr float kHeaderHeight = 38.0f;
inline constexpr float kContentPad   = 16.0f;
inline constexpr float kCardGap      = 14.0f;

// Data directory under %APPDATA%. The loader writes nothing next to the exe, so
// it works from a read-only folder.
inline constexpr wchar_t kDataDirName[]    = L"RLX Loader";
inline constexpr wchar_t kAuthFile[]       = L"auth.ini";
inline constexpr wchar_t kProfilesFile[]   = L"profiles.ini";

// First-run account. Created only when auth.ini is absent; the password is
// stored as a SHA-256 hex digest, never in clear text.
inline constexpr wchar_t kDefaultUser[]     = L"olive";
inline constexpr wchar_t kDefaultPassword[] = L"loader";

// First-run profile. `process` binds a game image name to the Load button.
inline constexpr wchar_t kDefaultProfileName[] = L"Counter-Strike 2";
inline constexpr wchar_t kDefaultProcess[]     = L"cs2.exe";

} // namespace rlx::config
