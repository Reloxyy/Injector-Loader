#include "ui/app.h"

#include <commdlg.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <set>

#include <imgui.h>

#include "config.h"
#include "core/text.h"
#include "ui/theme.h"

namespace rlx::ui {
namespace {

constexpr ImGuiWindowFlags kRootFlags =
    ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoCollapse |
    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;

constexpr const char* kMethodItems[] = {
    "Launch External (.exe / .py / .bat)",
    "LoadLibrary (Standard)",
    "LdrLoadDll (NTDLL Stub)",
    "Thread Hijacking",
    "Manual Map",
};

bool IsExternalExtension(const std::wstring& path) {
    const std::size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    const std::wstring ext = Lower(path.substr(dot));
    return ext == L".exe" || ext == L".py" || ext == L".pyw" || ext == L".bat" || ext == L".cmd";
}

bool IsDllExtension(const std::wstring& path) {
    const std::size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    return Lower(path.substr(dot)) == L".dll";
}

bool ContainsNoCase(const std::wstring& haystack, const std::wstring& needle) {
    if (needle.empty()) return true;
    return Lower(haystack).find(Lower(needle)) != std::wstring::npos;
}

ImU32 LogColour(int level) {
    switch (level) {
    case 1:
        return kOk;
    case 2:
        return kWarn;
    case 3:
        return kErr;
    default:
        return IM_COL32(196, 198, 204, 255);
    }
}

int PaletteIndex(const std::wstring& name) {
    std::uint32_t hash = 2166136261u;
    for (wchar_t character : name) {
        hash ^= static_cast<std::uint32_t>(character & 0xFF);
        hash *= 16777619u;
    }
    return static_cast<int>(hash % 6u);
}

void CopyInto(wchar_t* destination, std::size_t capacity, const std::wstring& source) {
    const std::size_t length = source.size() < capacity - 1 ? source.size() : capacity - 1;
    std::memcpy(destination, source.c_str(), length * sizeof(wchar_t));
    destination[length] = L'\0';
}

std::wstring Hex64(std::uint64_t value) {
    wchar_t buffer[24]{};
    std::swprintf(buffer, 24, L"0x%llX", static_cast<unsigned long long>(value));
    return std::wstring(buffer);
}

// Reads `source`, runs it through ScrambleDll and writes the copy to a fresh
// %TEMP% file. Returns the temp path, or an empty string on any failure - the
// caller then injects the untouched payload.
std::wstring WriteScrambledCopy(const std::wstring& source) {
    HANDLE file = CreateFileW(source.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return std::wstring();

    LARGE_INTEGER size{};
    std::vector<std::uint8_t> bytes;
    bool ok = GetFileSizeEx(file, &size) != FALSE && size.QuadPart > 0 &&
              static_cast<unsigned long long>(size.QuadPart) <= 256ull * 1024ull * 1024ull;

    if (ok) {
        bytes.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD read = 0;
        ok = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) != FALSE &&
             read == bytes.size();
    }
    CloseHandle(file);

    if (!ok) return std::wstring();

    const std::vector<std::uint8_t> scrambled = ScrambleDll(bytes);
    if (scrambled.size() < bytes.size()) return std::wstring(); // ScrambleDll refused the file

    wchar_t tempDirectory[MAX_PATH]{};
    if (GetTempPathW(MAX_PATH, tempDirectory) == 0) return std::wstring();

    wchar_t tempFile[MAX_PATH]{};
    if (GetTempFileNameW(tempDirectory, L"rlx", 0, tempFile) == 0) return std::wstring();

    HANDLE out = CreateFileW(tempFile, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) {
        DeleteFileW(tempFile);
        return std::wstring();
    }

    DWORD written = 0;
    ok = WriteFile(out, scrambled.data(), static_cast<DWORD>(scrambled.size()), &written, nullptr) != FALSE &&
         written == scrambled.size();
    CloseHandle(out);

    if (!ok) {
        DeleteFileW(tempFile);
        return std::wstring();
    }

    return std::wstring(tempFile);
}

} // namespace

App::App(HWND window) : window_(window) {
    EnableDebugPrivilege();

    std::wstring error;
    credentials_ = OpenCredentialStore(error);
    if (!credentials_.ok) {
        PushLog(3, error.empty() ? L"the account store is unavailable" : error);
    }

    std::wstring profileError;
    if (!LoadProfiles(profiles_, profileError)) {
        PushLog(3, profileError.empty() ? L"profiles could not be loaded" : profileError);
    } else if (!profileError.empty()) {
        PushLog(2, profileError);
    }

    LoadDllList();
    if (!multiDlls_.empty()) {
        PushLog(0, std::to_wstring(multiDlls_.size()) + L" additional dll(s) loaded from dlls.ini");
    }

    PushLog(0, std::wstring(L"RLX Loader ") + ToWide(config::kVersion) + L" ready");
    if (credentials_.ok && credentials_.created) {
        PushLog(2, L"first run: account written to " + credentials_.path);
        PushLog(2, L"user 'olive' / password 'loader' - change it in auth.ini");
    }
    PushLog(0, std::to_wstring(profiles_.size()) + L" profile(s) loaded from " + ProfileFile());

    if (credentials_.ok) {
        if (const Account* first = credentials_.First()) {
            std::snprintf(user_, sizeof(user_), "%s", ToUtf8(first->user).c_str());
        }
    }

    snapshot_ = EnumerateProcesses();
}

App::~App() {
    cancelWait_ = true;
    if (worker_.joinable()) worker_.join();
}

// ---------------------------------------------------------------------------
// Frame
// ---------------------------------------------------------------------------

void App::Draw() {
    RefreshSnapshotIfDue();
    CheckAutoInject();

    const ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, Color(kWindowBg));
    ImGui::PushStyleColor(ImGuiCol_Text, GetThemeColors().text);
    ImGui::Begin("##root", nullptr, kRootFlags);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();

    DrawHeader();
    if (!signedIn_) {
        DrawLoginView();
    } else {
        DrawLoaderView();
        DrawProfileModal();
        DrawSettingsModal();
        DrawMultiDllModal();
        DrawModulesModal();
    }

    ImGui::End();
}

void App::DrawHeader() {
    ImDrawList*  list   = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetWindowPos();
    const float  scale  = GetDpiScale();
    const float  height = config::kHeaderHeight * scale;
    const float  width  = ImGui::GetWindowWidth();
    const float  pad    = config::kContentPad * scale;

    const float dragRightExclude = signedIn_ ? 320.0f * scale : 90.0f * scale;
    ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
    ImGui::InvisibleButton("##drag", ImVec2(width - dragRightExclude, height));
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) {
        ReleaseCapture();
        SendMessageW(window_, WM_NCLBUTTONDOWN, HTCAPTION, 0);
    }

    const Fonts& fonts = GetFonts();
    ImFont*      title = fonts.title ? fonts.title : ImGui::GetFont();
    ImFont*      small = fonts.small ? fonts.small : ImGui::GetFont();

    // The window is borderless, so the icon owner-drawn here is the only place the
    // mark is visible on screen. Same shape and colour as rlx.ico.
    const float  markSize = 22.0f * scale;
    const ImVec2 markPos(pad, (height - markSize) * 0.5f);
    list->AddRectFilled(origin + markPos, origin + markPos + ImVec2(markSize, markSize), kAccent, 6.0f * scale);
    {
        const char*  glyph     = "R";
        const float  glyphSize = markSize * 0.74f;
        const ImVec2 glyphBox  = title->CalcTextSizeA(glyphSize, FLT_MAX, 0.0f, glyph);
        list->AddText(title, glyphSize,
                      origin + markPos + ImVec2((markSize - glyphBox.x) * 0.5f, (markSize - glyphBox.y) * 0.5f - 1.0f * scale),
                      IM_COL32(12, 13, 17, 255), glyph);
    }

    const float markX = pad + markSize + 9.0f * scale;
    list->AddText(title, title->FontSize, origin + ImVec2(markX, (height - title->FontSize) * 0.5f - 1.0f * scale),
                  kText, "RLX");

    const float markWidth = title->CalcTextSizeA(title->FontSize, FLT_MAX, 0.0f, "RLX").x;
    const float smallY    = (height - small->FontSize) * 0.5f;
    const float loaderX   = markX + markWidth + 7.0f * scale;

    list->AddText(small, small->FontSize, origin + ImVec2(loaderX, smallY), kAccent, "LOADER");

    const float labelWidth = small->CalcTextSizeA(small->FontSize, FLT_MAX, 0.0f, "LOADER").x;
    list->AddText(small, small->FontSize, origin + ImVec2(loaderX + labelWidth + 9.0f * scale, smallY), kTextFaint,
                  config::kVersion);

    list->AddLine(origin + ImVec2(0.0f, height - 1.0f), origin + ImVec2(width, height - 1.0f), kBorderSoft, 1.0f);

    const float  buttonSize = 24.0f * scale;
    const float  buttonY    = (height - buttonSize) * 0.5f;
    const ImVec2 closePos(width - pad - buttonSize, buttonY);

    ImGui::SetCursorPos(closePos);
    if (ImGui::InvisibleButton("##close", ImVec2(buttonSize, buttonSize))) Exit();

    const bool closeHovered = ImGui::IsItemHovered();
    if (closeHovered) {
        list->AddRectFilled(origin + closePos, origin + closePos + ImVec2(buttonSize, buttonSize),
                            IM_COL32(196, 62, 74, 140), 5.0f * scale);
    }
    {
        const ImVec2 centre = origin + closePos + ImVec2(buttonSize * 0.5f, buttonSize * 0.5f);
        const float  arm    = buttonSize * 0.19f;
        const ImU32  colour = closeHovered ? IM_COL32(255, 255, 255, 255) : IM_COL32(150, 152, 160, 255);
        list->AddLine(centre + ImVec2(-arm, -arm), centre + ImVec2(arm, arm), colour, 1.5f);
        list->AddLine(centre + ImVec2(-arm, arm), centre + ImVec2(arm, -arm), colour, 1.5f);
    }

    const ImVec2 minimizePos(width - pad - buttonSize * 2.0f - 6.0f * scale, buttonY);
    ImGui::SetCursorPos(minimizePos);
    if (ImGui::InvisibleButton("##minimize", ImVec2(buttonSize, buttonSize))) ShowWindow(window_, SW_MINIMIZE);

    const bool minimizeHovered = ImGui::IsItemHovered();
    if (minimizeHovered) {
        list->AddRectFilled(origin + minimizePos, origin + minimizePos + ImVec2(buttonSize, buttonSize),
                            IM_COL32(255, 255, 255, 18), 5.0f * scale);
    }
    {
        const ImVec2 centre = origin + minimizePos + ImVec2(buttonSize * 0.5f, buttonSize * 0.5f);
        const float  arm    = buttonSize * 0.19f;
        const ImU32  colour = minimizeHovered ? IM_COL32(255, 255, 255, 255) : IM_COL32(150, 152, 160, 255);
        list->AddLine(centre + ImVec2(-arm, 0.0f), centre + ImVec2(arm, 0.0f), colour, 1.5f);
    }

    if (signedIn_) {
        const float signOutW  = 68.0f * scale;
        const float settingsW = 72.0f * scale;
        const float btnH      = 22.0f * scale;
        const ImVec2 signOutPos(minimizePos.x - signOutW - 10.0f * scale, (height - btnH) * 0.5f);
        const ImVec2 settingsPos(signOutPos.x - settingsW - 8.0f * scale, (height - btnH) * 0.5f);

        const std::string userUtf8  = ToUtf8(signedInUser_);
        const float       userWidth = small->CalcTextSizeA(small->FontSize, FLT_MAX, 0.0f, userUtf8.c_str()).x;
        const float       dotX      = settingsPos.x - userWidth - 20.0f * scale;
        list->AddCircleFilled(origin + ImVec2(dotX, height * 0.5f), 3.5f * scale, kOk);
        list->AddText(small, small->FontSize, origin + ImVec2(dotX + 9.0f * scale, smallY), kTextDim,
                      userUtf8.c_str());

        ImGui::SetCursorPos(settingsPos);
        if (GradientButton("##settings_hdr", "Settings", ImVec2(settingsW, btnH), false)) {
            settingsModalOpen_ = true;
        }

        ImGui::SetCursorPos(signOutPos);
        if (GradientButton("##signout_hdr", "Sign out", ImVec2(signOutW, btnH), false)) SignOut();
    }
}

// ---------------------------------------------------------------------------
// Stage 1: Login View
// ---------------------------------------------------------------------------

void App::DrawLoginView() {
    const float scale  = GetDpiScale();
    const float pad    = 22.0f * scale;
    const float top    = config::kHeaderHeight * scale + 16.0f * scale;
    const float width  = ImGui::GetWindowWidth();
    const float height = ImGui::GetWindowHeight();

    const ImVec2 cardPos(pad, top);
    const ImVec2 cardSize(width - pad * 2.0f, height - top - pad);

    BeginCard("##login_card", cardPos, cardSize);

    const Fonts& fonts = GetFonts();
    ImFont*      title = fonts.title ? fonts.title : ImGui::GetFont();

    ImGui::Dummy(ImVec2(0.0f, 4.0f * scale));
    ImGui::PushFont(title);
    ImGui::PushStyleColor(ImGuiCol_Text, Color(kText));
    ImGui::TextUnformatted(signupMode_ ? "Create account" : "Sign in");
    ImGui::PopStyleColor();
    ImGui::PopFont();

    DimLabel(signupMode_ ? "Pick a name and a password, stored in auth.ini as a sha256"
                         : "Enter your RLX account credentials to unlock the loader");
    ImGui::Dummy(ImVec2(0.0f, 14.0f * scale));

    bool submit = false;

    if (!signupMode_) {
        SectionLabel("USERNAME");
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##user", "Username", user_, IM_ARRAYSIZE(user_));

        ImGui::Dummy(ImVec2(0.0f, 8.0f * scale));
        SectionLabel("PASSWORD");
        ImGui::SetNextItemWidth(-1.0f);
        submit = ImGui::InputTextWithHint("##pass", "Password", pass_, IM_ARRAYSIZE(pass_),
                                          ImGuiInputTextFlags_Password |
                                              ImGuiInputTextFlags_EnterReturnsTrue);
    } else {
        if (ImGui::IsWindowAppearing() || signupFocus_) {
            ImGui::SetKeyboardFocusHere();
            signupFocus_ = false;
        }
        SectionLabel("USERNAME");
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##signup_user", "Username", signupUser_, IM_ARRAYSIZE(signupUser_));

        ImGui::Dummy(ImVec2(0.0f, 8.0f * scale));
        SectionLabel("PASSWORD");
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##signup_pass", "At least 4 characters", signupPass_,
                                 IM_ARRAYSIZE(signupPass_), ImGuiInputTextFlags_Password);

        ImGui::Dummy(ImVec2(0.0f, 8.0f * scale));
        SectionLabel("CONFIRM PASSWORD");
        ImGui::SetNextItemWidth(-1.0f);
        submit = ImGui::InputTextWithHint("##signup_confirm", "Repeat the password", signupConfirm_,
                                          IM_ARRAYSIZE(signupConfirm_),
                                          ImGuiInputTextFlags_Password | ImGuiInputTextFlags_EnterReturnsTrue);
    }

    ImGui::Dummy(ImVec2(0.0f, 14.0f * scale));

    if (!signupMode_) {
        if (GradientButton("##login", "Login", ImVec2(-1.0f, 34.0f * scale), true)) AttemptLogin();
        ImGui::Dummy(ImVec2(0.0f, 6.0f * scale));

        // Two half-width buttons: create account, then exit.
        const float half = (((cardSize.x - 26.0f * scale) - 8.0f * scale) * 0.5f);
        if (GradientButton("##create_link", "Create account", ImVec2(half, 30.0f * scale), false)) {
            ShowSignup(true);
        }
        ImGui::SameLine(0.0f, 8.0f * scale);
        if (GradientButton("##exit_login", "Exit", ImVec2(half, 30.0f * scale), false)) Exit();
    } else {
        if (GradientButton("##signup_create", "Create account", ImVec2(-1.0f, 34.0f * scale), true)) {
            AttemptCreateAccount();
        }
        ImGui::Dummy(ImVec2(0.0f, 6.0f * scale));

        const float half = (((cardSize.x - 26.0f * scale) - 8.0f * scale) * 0.5f);
        if (GradientButton("##signup_back", "Back to sign in", ImVec2(half, 30.0f * scale), false)) {
            ShowSignup(false);
        }
        ImGui::SameLine(0.0f, 8.0f * scale);
        if (GradientButton("##signup_exit", "Exit", ImVec2(half, 30.0f * scale), false)) Exit();
    }

    if (submit) {
        if (signupMode_) {
            AttemptCreateAccount();
        } else {
            AttemptLogin();
        }
    }

    const std::string& message = signupMode_ ? signupMessage_ : loginMessage_;
    const int          level   = signupMode_ ? signupLevel_ : loginLevel_;

    if (!message.empty()) {
        ImGui::Dummy(ImVec2(0.0f, 8.0f * scale));
        const ImU32 colour = level == 3 ? kErr : (level == 1 ? kOk : kWarn);
        ImGui::PushStyleColor(ImGuiCol_Text, Color(colour));
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(message.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }

    EndCard();
}

// ---------------------------------------------------------------------------
// Stage 2: Main Loader View
// ---------------------------------------------------------------------------

void App::DrawLoaderView() {
    const float scale = GetDpiScale();
    const float pad   = config::kContentPad * scale;
    const float top   = config::kHeaderHeight * scale + 14.0f * scale;
    const float gap   = config::kCardGap * scale;

    const float totalW = ImGui::GetWindowWidth() - pad * 2.0f;
    const float totalH = ImGui::GetWindowHeight() - top - pad;
    if (totalW < 300.0f * scale || totalH < 200.0f * scale) return;

    const float leftW   = 256.0f * scale;
    const float rightW  = totalW - leftW - gap;
    // Measured against the action card's contents: 88 profile block, payload label
    // and field, method row with the 38 px LOAD button, then two option rows. The
    // card must be tall enough for the second row or the status card covers it.
    const float actionH = 366.0f * scale;
    const float statusH = totalH - actionH - gap;

    DrawProfileList(ImVec2(pad, top), ImVec2(leftW, totalH));
    DrawActionCard(ImVec2(pad + leftW + gap, top), ImVec2(rightW, actionH));
    DrawStatusCard(ImVec2(pad + leftW + gap, top + actionH + gap), ImVec2(rightW, statusH));
}

void App::DrawProfileList(ImVec2 pos, ImVec2 size) {
    const float scale = GetDpiScale();
    BeginCard("##profiles_card", pos, size);

    SectionLabel("PROFILES");

    const float btnW = 58.0f * scale;
    const float btnH = 22.0f * scale;
    ImGui::SameLine(size.x - 14.0f * scale - btnW * 2.0f - 6.0f * scale);
    if (GradientButton("##add", "+ Add", ImVec2(btnW, btnH), false)) OpenNewProfileModal();
    ImGui::SameLine(0.0f, 6.0f * scale);
    if (GradientButton("##remove", "Remove", ImVec2(btnW, btnH), false, !profiles_.empty())) {
        RemoveProfile(active_ < 0 ? 0 : active_);
    }

    ImGui::Dummy(ImVec2(0.0f, 6.0f * scale));

    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 7.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f * scale, 6.0f * scale));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Color(kPanelDeep));
    ImGui::PushStyleColor(ImGuiCol_Border, Color(kBorderSoft));
    ImGui::BeginChild("##profiles_list", ImVec2(-1.0f, -1.0f), ImGuiChildFlags_Border);

    if (profiles_.empty()) {
        DimLabel("No profiles - click + Add");
    }

    ImDrawList* draw       = ImGui::GetWindowDrawList();
    int         deleteIdx  = -1;
    int         dupIdx     = -1;
    int         editIdx    = -1;
    int         loadIdx    = -1;
    std::wstring openDirOf;

    for (int index = 0; index < static_cast<int>(profiles_.size()); ++index) {
        const Profile& profile = profiles_[static_cast<std::size_t>(index)];
        const bool     running = FindTargetPid(profile.process) != 0;

        ImGui::PushID(index);
        const ImVec2 itemMin  = ImGui::GetCursorScreenPos();
        const float  itemH    = 44.0f * scale;
        const bool   selected = (index == active_);

        if (ImGui::Selectable("##item", selected, ImGuiSelectableFlags_None, ImVec2(0.0f, itemH))) {
            active_           = index;
            payloadSyncedFor_ = -1;
        }

        if (ImGui::BeginPopupContextItem("##ctx")) {
            active_           = index;
            payloadSyncedFor_ = -1;

            if (ImGui::MenuItem("Load / Launch")) loadIdx = index;
            if (ImGui::MenuItem("Rename / Edit...")) editIdx = index;
            if (ImGui::MenuItem("Duplicate")) dupIdx = index;
            if (ImGui::MenuItem("Open Payload Folder", nullptr, false, !profile.payload.empty())) {
                openDirOf = profile.payload;
            }
            ImGui::Separator();
            ImGui::PushStyleColor(ImGuiCol_Text, Color(kErr));
            if (ImGui::MenuItem("Delete")) deleteIdx = index;
            ImGui::PopStyleColor();
            ImGui::EndPopup();
        }

        const ImVec2 itemMax = ImGui::GetItemRectMax();
        const Fonts& fonts   = GetFonts();

        draw->AddCircleFilled(ImVec2(itemMin.x + 12.0f * scale, itemMin.y + itemH * 0.5f), 4.0f * scale,
                              running ? kOk : kTextFaint);

        draw->AddText(fonts.regular, fonts.regular->FontSize,
                      ImVec2(itemMin.x + 24.0f * scale, itemMin.y + 6.0f * scale), kText,
                      ToUtf8(profile.name).c_str());
        draw->AddText(fonts.small, fonts.small->FontSize,
                      ImVec2(itemMin.x + 24.0f * scale, itemMin.y + 24.0f * scale),
                      running ? kOk : kTextDim, ToUtf8(profile.process).c_str());

        if (selected) {
            draw->AddRect(itemMin, itemMax, kAccent, 5.0f * scale, 0, 1.0f);
        }

        ImGui::PopID();
    }

    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);

    EndCard();

    if (editIdx >= 0) OpenEditProfileModal(editIdx);
    if (dupIdx >= 0) DuplicateProfile(dupIdx);
    if (!openDirOf.empty()) OpenPayloadFolder(openDirOf);
    if (deleteIdx >= 0) RemoveProfile(deleteIdx);
    if (loadIdx >= 0) LoadPayload();
}

void App::DrawActionCard(ImVec2 pos, ImVec2 size) {
    const float scale = GetDpiScale();
    BeginCard("##action_card", pos, size);

    const float    innerW  = size.x - 28.0f * scale;
    const ImVec2   origin  = ImGui::GetCursorScreenPos();
    const Profile* profile = Active();

    if (profile) {
        DrawProfileInfo(origin, ImVec2(innerW, 88.0f * scale), *profile);
        ImGui::Dummy(ImVec2(0.0f, 94.0f * scale));
    } else {
        DimLabel("Select or add a profile on the left to get started.");
        ImGui::Dummy(ImVec2(0.0f, 76.0f * scale));
    }

    // Payload row
    SectionLabel("PAYLOAD (EXE / PY / BAT / DLL - OR DRAG & DROP)");
    Profile* mutableProfile = Active();
    if (mutableProfile && payloadSyncedFor_ != active_) {
        const std::string current = ToUtf8(mutableProfile->payload);
        std::snprintf(payloadEdit_, sizeof(payloadEdit_), "%s", current.c_str());
        payloadSyncedFor_ = active_;
        if (IsExternalExtension(mutableProfile->payload)) {
            method_ = 0;
        } else if (IsDllExtension(mutableProfile->payload) && method_ == 0) {
            method_ = 1;
        }
    }
    if (!mutableProfile) payloadEdit_[0] = '\0';

    const float browseW = 86.0f * scale;
    ImGui::SetNextItemWidth(innerW - browseW - 8.0f * scale);
    if (ImGui::InputTextWithHint("##payload", "C:\\path\\to\\run.py or cheat.exe or cheat.dll", payloadEdit_,
                                 IM_ARRAYSIZE(payloadEdit_))) {
        if (mutableProfile) {
            mutableProfile->payload = ToWide(payloadEdit_);
            if (IsExternalExtension(mutableProfile->payload)) {
                method_ = 0;
            } else if (IsDllExtension(mutableProfile->payload) && method_ == 0) {
                method_ = 1;
            }
            std::wstring error;
            if (!SaveProfiles(profiles_, error)) PushLog(3, error);
        }
    }
    ImGui::SameLine(0.0f, 8.0f * scale);
    if (GradientButton("##browse", "Browse", ImVec2(browseW, ImGui::GetFrameHeight()), false,
                       mutableProfile != nullptr)) {
        BrowsePayload(payloadEdit_, sizeof(payloadEdit_), true);
    }

    ImGui::Dummy(ImVec2(0.0f, 8.0f * scale));

    // Method + Load row
    const float methodW = 248.0f * scale;
    const float loadW   = innerW - methodW - 12.0f * scale;

    ImGui::BeginGroup();
    SectionLabel("METHOD / MAPPER");
    ImGui::SetNextItemWidth(methodW);
    ImGui::Combo("##method", &method_, kMethodItems, IM_ARRAYSIZE(kMethodItems));
    ImGui::EndGroup();

    ImGui::SameLine(0.0f, 12.0f * scale);

    const bool  busy      = busy_.load();
    const char* loadLabel = busy ? "CANCEL WAIT" : "LOAD";
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 4.0f * scale);
    if (busy) {
        if (GradientButton("##cancel_wait", loadLabel, ImVec2(loadW, 38.0f * scale), false)) {
            cancelWait_ = true;
        }
    } else if (GradientButton("##load", loadLabel, ImVec2(loadW, 38.0f * scale), true, mutableProfile != nullptr)) {
        LoadPayload();
    }

    ImGui::Dummy(ImVec2(0.0f, 8.0f * scale));

    // Options row
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f * scale, 3.0f * scale));
    ImGui::Checkbox("Auto Inject", &autoInject_);
    ImGui::SameLine(0.0f, 16.0f * scale);
    ImGui::Checkbox("Close on Inject", &closeAfterLoad_);
    ImGui::SameLine(0.0f, 16.0f * scale);
    ImGui::Checkbox("Run as Admin", &runAsAdmin_);
    ImGui::SameLine(0.0f, 16.0f * scale);
    ImGui::Checkbox("Wait for Process", &autoWait_);

    ImGui::Dummy(ImVec2(0.0f, 4.0f * scale));
    
    // Second row of options
    const bool isDllMethod = method_ >= 1;
    if (isDllMethod) {
        ImGui::Checkbox("Scramble DLL", &scrambleDll_);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Writes a byte-changed copy to %TEMP%, injects it, deletes it again");
        }
        ImGui::SameLine(0.0f, 16.0f * scale);
        ImGui::Checkbox("Stealth (hide from PEB)", &stealthInject_);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Unlinks the module from the target's three loader lists");
        }
        ImGui::SameLine(0.0f, 16.0f * scale);

        // Modules button to view/eject loaded modules
        const float modulesW = 100.0f * scale;
        if (GradientButton("##modules", "Modules...", ImVec2(modulesW, ImGui::GetFrameHeight()), false)) {
            modulesModalOpen_ = true;
            if (Profile* p = Active()) {
                DWORD pid = FindTargetPid(p->process);
                if (pid != 0) {
                    procInfoPid_ = pid;
                    RefreshTargetModules(pid);
                }
            }
        }
        ImGui::SameLine(0.0f, 8.0f * scale);
        const std::string dllLabel = "DLLs (" + std::to_string(multiDlls_.size()) + ")";
        if (GradientButton("##multi_dll", dllLabel.c_str(), ImVec2(modulesW, ImGui::GetFrameHeight()), false)) {
            multiDllModalOpen_ = true;
        }
    }
    ImGui::PopStyleVar();

    EndCard();
}

void App::DrawProfileInfo(ImVec2 origin, ImVec2 size, const Profile& profile) {
    ImDrawList* list  = ImGui::GetWindowDrawList();
    const float scale = GetDpiScale();

    const ImVec2 max = origin + size;
    list->AddRectFilled(origin, max, kPanelDeep, 7.0f * scale);
    list->AddRect(origin, max, kBorderSoft, 7.0f * scale);

    const float tileSize = 56.0f * scale;
    list->PushClipRect(origin, max, true);
    ProfileTile(list, origin + ImVec2(14.0f * scale, (size.y - tileSize) * 0.5f), tileSize,
                Monogram(profile.name).c_str(), PaletteIndex(profile.name));

    const Fonts& fonts = GetFonts();
    ImFont*      title = fonts.title ? fonts.title : ImGui::GetFont();
    ImFont*      small = fonts.small ? fonts.small : ImGui::GetFont();

    const float textX = origin.x + 14.0f * scale + tileSize + 14.0f * scale;

    list->AddText(title, title->FontSize, ImVec2(textX, origin.y + 13.0f * scale), kText,
                  ToUtf8(profile.name).c_str());

    const std::wstring updated = FileTimestampText(profile.payload);
    const std::string  updatedText =
        updated.empty() ? std::string("payload: not set") : "payload updated: " + ToUtf8(updated);
    list->AddText(small, small->FontSize, ImVec2(textX, origin.y + 37.0f * scale),
                  updated.empty() ? kLabel : IM_COL32(178, 180, 188, 255), updatedText.c_str());

    const DWORD  pid = FindTargetPid(profile.process);
    std::wstring state;
    ImU32        stateColour = kTextDim;
    if (profile.process.empty()) {
        state = L"no target process bound";
    } else if (pid != 0) {
        state       = profile.process + L"  -  running (PID " + std::to_wstring(pid) + L")";
        stateColour = kOk;
    } else {
        state = profile.process + L"  -  not running";
    }
    list->AddText(fonts.regular, fonts.regular->FontSize, ImVec2(textX, origin.y + 57.0f * scale), stateColour,
                  ToUtf8(state).c_str());

    list->PopClipRect();
}

void App::DrawStatusCard(ImVec2 pos, ImVec2 size) {
    const float scale = GetDpiScale();
    BeginCard("##status_card", pos, size);

    SectionLabel("STATUS LOG");
    const float clearW = 54.0f * scale;
    ImGui::SameLine(size.x - 14.0f * scale - clearW);
    if (GradientButton("##clear_log", "Clear", ImVec2(clearW, 20.0f * scale), false)) {
        std::lock_guard<std::mutex> lock(logMutex_);
        log_.clear();
    }

    ImGui::Dummy(ImVec2(0.0f, 4.0f * scale));

    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 7.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f * scale, 8.0f * scale));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Color(kPanelDeep));
    ImGui::PushStyleColor(ImGuiCol_Border, Color(kBorderSoft));
    ImGui::BeginChild("##status", ImVec2(-1.0f, -1.0f), ImGuiChildFlags_Border);

    const bool atBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f;

    std::vector<LogLine> lines;
    {
        std::lock_guard<std::mutex> lock(logMutex_);
        lines = log_;
    }

    const Fonts& fonts = GetFonts();
    if (fonts.mono) ImGui::PushFont(fonts.mono);
    // Paths in the log are longer than the card; wrap them instead of clipping at
    // the right edge. 0.0f means "wrap at the child's own right edge".
    ImGui::PushTextWrapPos(0.0f);
    for (const LogLine& line : lines) {
        ImGui::PushStyleColor(ImGuiCol_Text, Color(LogColour(line.level)));
        ImGui::TextUnformatted(line.text.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::PopTextWrapPos();
    if (fonts.mono) ImGui::PopFont();

    if (atBottom) ImGui::SetScrollHereY(1.0f);

    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);

    EndCard();
}

void App::DrawProfileModal() {
    const float scale = GetDpiScale();

    if (profileModalOpen_) {
        ImGui::OpenPopup("##profile_modal");
        profileModalOpen_ = false;
    }

    const ImVec2 centre = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(430.0f * scale, 0.0f));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f * scale, 16.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 9.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, Color(kPanel));
    ImGui::PushStyleColor(ImGuiCol_Border, Color(kBorder));

    const bool open = ImGui::BeginPopupModal("##profile_modal", nullptr,
                                             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize);
    if (!open) {
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(3);
        return;
    }

    // Top gradient strip
    {
        ImDrawList*  list   = ImGui::GetWindowDrawList();
        const ImVec2 winPos = ImGui::GetWindowPos();
        const ImVec2 winSz  = ImGui::GetWindowSize();
        DrawGradientStrip(list, winPos + ImVec2(1.0f, 1.0f),
                          winPos + ImVec2(winSz.x - 1.0f, 1.0f + 2.5f * scale));
    }

    const Fonts& fonts = GetFonts();
    ImFont*      title = fonts.title ? fonts.title : ImGui::GetFont();
    const bool   isEdit = editingIndex_ >= 0;

    ImGui::PushFont(title);
    ImGui::PushStyleColor(ImGuiCol_Text, Color(kText));
    ImGui::TextUnformatted(isEdit ? "Edit Profile" : "New Profile");
    ImGui::PopStyleColor();
    ImGui::PopFont();
    DimLabel(isEdit ? "Update display name, target process, or payload path"
                    : "Create a loader profile for your game and payload");

    ImGui::Dummy(ImVec2(0.0f, 10.0f * scale));

    // Display name
    SectionLabel("DISPLAY NAME");
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##newname", "e.g. Counter-Strike 2", newName_, IM_ARRAYSIZE(newName_));

    ImGui::Dummy(ImVec2(0.0f, 8.0f * scale));

    // Process image + running process picker
    SectionLabel("PROCESS IMAGE");
    const float pickW  = 86.0f * scale;
    const float availW = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(availW - pickW - 8.0f * scale);
    ImGui::InputTextWithHint("##newprocess", "e.g. cs2.exe", newProcess_, IM_ARRAYSIZE(newProcess_));
    ImGui::SameLine(0.0f, 8.0f * scale);
    if (GradientButton("##pick_proc", "Pick...", ImVec2(pickW, ImGui::GetFrameHeight()), false)) {
        procFilter_[0] = '\0';
        snapshot_      = EnumerateProcesses();
        ImGui::OpenPopup("##proc_picker");
    }

    ImGui::SetNextWindowSize(ImVec2(320.0f * scale, 260.0f * scale));
    if (ImGui::BeginPopup("##proc_picker")) {
        SectionLabel("SELECT RUNNING 64-BIT PROCESS");
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##pfilter", "Filter processes...", procFilter_, IM_ARRAYSIZE(procFilter_));
        ImGui::Dummy(ImVec2(0.0f, 4.0f * scale));

        ImGui::BeginChild("##plist", ImVec2(-1.0f, -1.0f), ImGuiChildFlags_Border);
        const std::wstring needle = ToWide(procFilter_);
        std::set<std::wstring> seen;
        for (const ProcessEntry& entry : snapshot_) {
            if (!entry.accessible || !entry.is64 || entry.name.empty()) continue;
            const std::wstring lowerName = Lower(entry.name);
            if (seen.count(lowerName) != 0) continue;
            if (!ContainsNoCase(entry.name, needle)) continue;
            seen.insert(lowerName);

            const std::string utf8 = ToUtf8(entry.name);
            if (ImGui::Selectable(utf8.c_str())) {
                std::snprintf(newProcess_, sizeof(newProcess_), "%s", utf8.c_str());
                if (newName_[0] == '\0') {
                    const std::size_t dot = utf8.find_last_of('.');
                    const std::string base = dot != std::string::npos ? utf8.substr(0, dot) : utf8;
                    std::snprintf(newName_, sizeof(newName_), "%s", base.c_str());
                }
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndChild();
        ImGui::EndPopup();
    }

    ImGui::Dummy(ImVec2(0.0f, 8.0f * scale));

    // Payload + Browse
    SectionLabel("PAYLOAD (EXE / PY / BAT / DLL - OPTIONAL)");
    ImGui::SetNextItemWidth(availW - pickW - 8.0f * scale);
    ImGui::InputTextWithHint("##newpayload", "C:\\path\\to\\run.py or cheat.dll", newPayload_,
                             IM_ARRAYSIZE(newPayload_));
    ImGui::SameLine(0.0f, 8.0f * scale);
    if (GradientButton("##modal_browse", "Browse", ImVec2(pickW, ImGui::GetFrameHeight()), false)) {
        BrowsePayload(newPayload_, sizeof(newPayload_), false);
    }

    ImGui::Dummy(ImVec2(0.0f, 8.0f * scale));

    // Export function (for DLLs)
    SectionLabel("EXPORT FUNCTION (OPTIONAL - CALLED AFTER DLL INJECTION)");
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##newexport", "e.g. Initialize or OnInject (leave empty for DllMain only)", newExport_,
                             IM_ARRAYSIZE(newExport_));
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("If set, this exported function will be called after the DLL is loaded");
    }

    ImGui::Dummy(ImVec2(0.0f, 14.0f * scale));

    const float half = (ImGui::GetContentRegionAvail().x - 8.0f * scale) * 0.5f;
    if (GradientButton("##save_profile", isEdit ? "Save Changes" : "Create Profile", ImVec2(half, 32.0f * scale),
                       true)) {
        SaveProfileModal();
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine(0.0f, 8.0f * scale);
    if (GradientButton("##cancel", "Cancel", ImVec2(half, 32.0f * scale), false)) ImGui::CloseCurrentPopup();

    ImGui::EndPopup();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

// ---------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------

void App::ResizeWindow(int baseWidth, int baseHeight) {
    if (!window_) return;
    const float scale = GetDpiScale();
    const int   w     = static_cast<int>(static_cast<float>(baseWidth) * scale);
    const int   h     = static_cast<int>(static_cast<float>(baseHeight) * scale);

    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    const int x = workArea.left + ((workArea.right - workArea.left) - w) / 2;
    const int y = workArea.top + ((workArea.bottom - workArea.top) - h) / 2;
    SetWindowPos(window_, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

void App::ShowSignup(bool enabled) {
    signupMode_ = enabled;
    signupLevel_ = 0;
    signupMessage_.clear();
    signupFocus_ = true;
    SecureZeroMemory(signupPass_, sizeof(signupPass_));
    SecureZeroMemory(signupConfirm_, sizeof(signupConfirm_));

    if (enabled) {
        loginMessage_.clear();
        SecureZeroMemory(signupUser_, sizeof(signupUser_));
        ResizeWindow(config::kLoginWindowWidth, config::kSignupWindowHeight);
    } else {
        ResizeWindow(config::kLoginWindowWidth, config::kLoginWindowHeight);
    }
}

void App::AttemptCreateAccount() {
    if (signedIn_) return;

    std::wstring error;
    const std::wstring name     = ToWide(signupUser_);
    const std::wstring password = ToWide(signupPass_);
    const std::wstring confirm  = ToWide(signupConfirm_);

    if (!password.empty() && password != confirm) {
        signupLevel_   = 3;
        signupMessage_ = "the two passwords do not match";
        SecureZeroMemory(signupPass_, sizeof(signupPass_));
        SecureZeroMemory(signupConfirm_, sizeof(signupConfirm_));
        return;
    }

    if (!CreateAccount(credentials_, name, password, error)) {
        signupLevel_   = 3;
        signupMessage_ = ToUtf8(error);
        SecureZeroMemory(signupPass_, sizeof(signupPass_));
        SecureZeroMemory(signupConfirm_, sizeof(signupConfirm_));
        PushLog(2, L"create account rejected: " + error);
        return;
    }

    SecureZeroMemory(signupPass_, sizeof(signupPass_));
    SecureZeroMemory(signupConfirm_, sizeof(signupConfirm_));
    SecureZeroMemory(signupUser_, sizeof(signupUser_));

    // Hand the new name to the sign-in field and drop back to it.
    std::snprintf(user_, sizeof(user_), "%s", ToUtf8(Trim(name)).c_str());
    signupMode_ = false;
    loginLevel_ = 1;
    loginMessage_ = "account created - sign in with it";
    ResizeWindow(config::kLoginWindowWidth, config::kLoginWindowHeight);
    PushLog(1, L"account created: " + Trim(name));
}

void App::AttemptLogin() {
    if (signedIn_) return;

    if (!credentials_.ok) {
        loginLevel_   = 3;
        loginMessage_ = "the account store is unavailable";
        return;
    }

    const std::wstring user = ToWide(user_);
    const std::wstring pass = ToWide(pass_);

    if (user.empty() || pass.empty()) {
        loginLevel_   = 2;
        loginMessage_ = "enter a user and a password";
        return;
    }

    if (!VerifyPassword(credentials_, user, pass)) {
        loginLevel_   = 3;
        loginMessage_ = "wrong user or password";
        PushLog(3, L"login rejected for " + user);
        SecureZeroMemory(pass_, sizeof(pass_));
        return;
    }

    signedIn_     = true;
    signedInUser_ = credentials_.Find(user)->user;
    loginLevel_   = 0;
    loginMessage_.clear();
    signupMode_       = false;
    signupMessage_.clear();
    SecureZeroMemory(pass_, sizeof(pass_));

    ResizeWindow(config::kWindowWidth, config::kWindowHeight);

    PushLog(1, L"connected - welcome back, " + signedInUser_);
    if (const Profile* profile = Active()) {
        PushLog(0, L"active profile: " + profile->name + L" -> " + profile->process);
        if (profile->payload.empty()) {
            PushLog(2, L"no payload set for " + profile->name + L" - use Browse or drop a file");
        }
    }
}

void App::SignOut() {
    signedIn_ = false;
    signedInUser_.clear();
    loginLevel_ = 0;
    loginMessage_.clear();
    signupMode_ = false;
    signupLevel_ = 0;
    signupMessage_.clear();
    SecureZeroMemory(pass_, sizeof(pass_));
    SecureZeroMemory(signupPass_, sizeof(signupPass_));
    SecureZeroMemory(signupConfirm_, sizeof(signupConfirm_));
    ResizeWindow(config::kLoginWindowWidth, config::kLoginWindowHeight);
    PushLog(0, L"signed out");
}

void App::LoadPayload() {
    if (busy_.load() || !signedIn_) return;

    const Profile* profile = Active();
    if (!profile) {
        PushLog(2, L"no profile selected");
        return;
    }
    if (profile->payload.empty()) {
        PushLog(2, L"no payload set for " + profile->name);
        return;
    }
    if (GetFileAttributesW(profile->payload.c_str()) == INVALID_FILE_ATTRIBUTES) {
        PushLog(3, L"payload file is missing: " + profile->payload);
        return;
    }

    const int          chosenMethod = method_;
    const std::wstring name         = profile->name;
    const std::wstring procName     = profile->process;
    const std::wstring payload      = profile->payload;
    const std::string  exportFunc   = profile->exportFunc;
    const bool         elevate      = runAsAdmin_;
    const bool         waitProc     = autoWait_;
    const bool         closeOk      = closeAfterLoad_;
    const bool         stealth      = stealthInject_;
    const bool         scramble     = scrambleDll_;
    const std::vector<DllEntry> extraDlls = multiDlls_; // copied: the list may change while the worker runs

    if (chosenMethod == 0) {
        auto launchExternal = [this, payload, procName, elevate, closeOk]() {
            const std::size_t  slash   = payload.find_last_of(L"\\/");
            const std::wstring workDir = slash != std::wstring::npos ? payload.substr(0, slash) : L"";
            const std::size_t  dot     = payload.find_last_of(L'.');
            const std::wstring ext     = dot != std::wstring::npos ? Lower(payload.substr(dot)) : L"";

            SHELLEXECUTEINFOW sei{};
            sei.cbSize      = sizeof(sei);
            sei.fMask       = SEE_MASK_NOCLOSEPROCESS;
            sei.hwnd        = window_;
            sei.lpVerb      = elevate ? L"runas" : L"open";
            sei.lpDirectory = workDir.empty() ? nullptr : workDir.c_str();
            sei.nShow       = SW_SHOW;

            std::wstring params;
            if (ext == L".py" || ext == L".pyw") {
                sei.lpFile       = (ext == L".pyw") ? L"pythonw.exe" : L"python.exe";
                params           = L"\"" + payload + L"\"";
                sei.lpParameters = params.c_str();
            } else {
                sei.lpFile = payload.c_str();
            }

            if (ShellExecuteExW(&sei)) {
                if (sei.hProcess) CloseHandle(sei.hProcess);
                PushLog(1, L"launched external: " + payload);
                if (closeOk) Exit();
            } else {
                PushLog(3, L"launch failed (" + std::to_wstring(GetLastError()) + L")");
            }
        };

        const DWORD pid = FindTargetPid(procName);
        if (pid != 0) {
            PushLog(0, L"target running: " + procName + L" (PID " + std::to_wstring(pid) + L")");
            launchExternal();
            return;
        }

        if (!waitProc || procName.empty()) {
            if (!procName.empty()) PushLog(2, L"note: " + procName + L" is not running yet");
            launchExternal();
            return;
        }
    }

    if (worker_.joinable()) worker_.join();
    cancelWait_ = false;
    busy_       = true;

    worker_ = std::thread([this, name, procName, payload, exportFunc, chosenMethod, elevate, waitProc, closeOk,
                           stealth, scramble, extraDlls] {
        DWORD pid = FindTargetPid(procName);
        if (pid == 0 && waitProc && !procName.empty()) {
            PushLog(2, L"waiting for " + procName + L" to start...");
            while (!cancelWait_.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                const auto list = EnumerateProcesses();
                for (const ProcessEntry& e : list) {
                    if (e.accessible && e.is64 && EqualsNoCase(e.name, procName)) {
                        pid = e.pid;
                        break;
                    }
                }
                if (pid != 0) break;
            }
        }

        if (cancelWait_.load()) {
            PushLog(2, L"wait cancelled");
            busy_ = false;
            return;
        }

        if (pid == 0) {
            PushLog(2, procName + L" is not running");
            busy_ = false;
            return;
        }

        if (chosenMethod == 0) {
            PushLog(1, L"detected " + procName + L" (PID " + std::to_wstring(pid) + L"), launching...");
            const std::size_t  slash   = payload.find_last_of(L"\\/");
            const std::wstring workDir = slash != std::wstring::npos ? payload.substr(0, slash) : L"";
            const std::size_t  dot     = payload.find_last_of(L'.');
            const std::wstring ext     = dot != std::wstring::npos ? Lower(payload.substr(dot)) : L"";

            SHELLEXECUTEINFOW sei{};
            sei.cbSize      = sizeof(sei);
            sei.fMask       = SEE_MASK_NOCLOSEPROCESS;
            sei.lpVerb      = elevate ? L"runas" : L"open";
            sei.lpDirectory = workDir.empty() ? nullptr : workDir.c_str();
            sei.nShow       = SW_SHOW;

            std::wstring params;
            if (ext == L".py" || ext == L".pyw") {
                sei.lpFile       = (ext == L".pyw") ? L"pythonw.exe" : L"python.exe";
                params           = L"\"" + payload + L"\"";
                sei.lpParameters = params.c_str();
            } else {
                sei.lpFile = payload.c_str();
            }

            if (ShellExecuteExW(&sei)) {
                if (sei.hProcess) CloseHandle(sei.hProcess);
                PushLog(1, L"launched external: " + payload);
                if (closeOk) Exit();
            } else {
                PushLog(3, L"launch failed (" + std::to_wstring(GetLastError()) + L")");
            }
            busy_ = false;
            return;
        }

        // Map method index to InjectMethod enum
        // 0 = External (handled above), 1 = LoadLibrary, 2 = LdrLoadDll, 3 = ThreadHijack, 4 = ManualMap
        InjectMethod method = InjectMethod::LoadLibrary;
        switch (chosenMethod) {
            case 1: method = InjectMethod::LoadLibrary; break;
            case 2: method = InjectMethod::LdrLoadDll; break;
            case 3: method = InjectMethod::ThreadHijack; break;
            case 4: method = InjectMethod::ManualMap; break;
            default: method = InjectMethod::LoadLibrary; break;
        }

        PushLog(0, L"load: " + name + L" -> pid " + std::to_wstring(pid));
        PushLog(0, std::wstring(L"method: ") + ToWide(InjectMethodName(method)));

        if (scramble) {
            PushLog(0, L"DLL scrambling enabled");
        }
        if (stealth) {
            PushLog(0, L"Stealth injection mode enabled");
        }

        HANDLE process = OpenTargetProcess(pid);
        if (!process) {
            const DWORD err = GetLastError();
            if (err == ERROR_INVALID_PARAMETER) {
                PushLog(3, L"OpenTargetProcess failed (87: target process is no longer running)");
            } else if (err == ERROR_ACCESS_DENIED) {
                PushLog(3, L"OpenTargetProcess failed (5: access denied - try running as Administrator)");
            } else {
                PushLog(3, L"OpenTargetProcess failed (" + std::to_wstring(err) + L")");
            }
            busy_ = false;
            return;
        }

        // Visual C++ runtime check: a payload built against the MSVC runtime fails
        // silently inside a target that does not have it, so it is checked first.
        if (IsDllExtension(payload)) {
            const std::vector<std::string> missing = MissingRuntimeModules(process, payload);
            if (!missing.empty()) {
                std::string list;
                for (const std::string& module : missing) {
                    if (!list.empty()) list += ", ";
                    list += module;
                }
                PushLog(2, ToWide("payload needs runtime modules the target lacks: " + list));

                wchar_t exePath[MAX_PATH]{};
                GetModuleFileNameW(nullptr, exePath, MAX_PATH);
                std::wstring loaderDir(exePath);
                const std::size_t slash = loaderDir.find_last_of(L"\\/");
                loaderDir = slash == std::wstring::npos ? std::wstring() : loaderDir.substr(0, slash);

                bool         found = false;
                std::wstring installMessage;
                if (InstallRuntimeRedist(loaderDir, found, installMessage)) {
                    PushLog(1, installMessage);
                } else {
                    PushLog(2, installMessage);
                    PushLog(2, L"install the Visual C++ 2015-2022 x64 runtime and load again");
                }
            }
        }

        // Apply DLL scrambling if enabled
        std::wstring actualPayload = payload;
        std::wstring scrambledPath;
        if (scramble && IsDllExtension(payload)) {
            scrambledPath = WriteScrambledCopy(payload);
            if (scrambledPath.empty()) {
                PushLog(2, L"scrambling skipped: the payload could not be read or the temp copy could not be written");
            } else {
                actualPayload = scrambledPath;
                PushLog(0, L"scrambled copy written to " + scrambledPath);
            }
        }

        const InjectResult result =
            InjectDll(process, actualPayload, method, [this](const std::wstring& line) { PushLog(0, line); });

        // Clean up scrambled temp file
        if (!scrambledPath.empty()) {
            DeleteFileW(scrambledPath.c_str());
        }

        // Call export function if specified and injection succeeded
        if (result.ok && !exportFunc.empty() && result.moduleBase != 0) {
            PushLog(0, L"calling export: " + ToWide(exportFunc));
            std::uint64_t exportResult = 0;
            std::wstring  exportError;
            if (ExecuteExport(process, result.moduleBase, exportFunc.c_str(), exportResult, exportError)) {
                PushLog(1, L"export returned " + Hex64(exportResult));
            } else {
                PushLog(2, L"export call failed: " + exportError);
            }
        }

        // Stealth: drop the module out of the PEB loader lists after the load.
        if (result.ok && stealth && result.moduleBase != 0) {
            std::wstring hideError;
            if (HideModuleFromPeb(process, result.moduleBase, hideError)) {
                PushLog(1, L"module unlinked from the PEB loader lists");
            } else {
                PushLog(2, L"PEB hide skipped: " + hideError);
            }
        }

        // Every additional DLL the user enabled, in list order.
        if (result.ok) {
            for (const DllEntry& entry : extraDlls) {
                if (!entry.enabled || entry.path.empty()) continue;
                if (GetFileAttributesW(entry.path.c_str()) == INVALID_FILE_ATTRIBUTES) {
                    PushLog(2, L"extra dll missing: " + entry.path);
                    continue;
                }

                PushLog(0, L"extra dll: " + entry.path);
                const InjectResult extra = InjectDll(process, entry.path, method,
                                                     [this](const std::wstring& line) { PushLog(0, line); });
                PushLog(extra.ok ? 1 : 3, extra.message);

                if (extra.ok && !entry.exportFunc.empty() && extra.moduleBase != 0) {
                    std::uint64_t exportResult = 0;
                    std::wstring  exportError;
                    if (ExecuteExport(process, extra.moduleBase, entry.exportFunc.c_str(), exportResult, exportError)) {
                        PushLog(1, L"export " + ToWide(entry.exportFunc) + L" returned " + Hex64(exportResult));
                    } else {
                        PushLog(2, L"export call failed: " + exportError);
                    }
                }
            }
        }

        CloseHandle(process);
        PushLog(result.ok ? 1 : 3, result.message);
        busy_ = false;
        if (result.ok && closeOk) Exit();
    });
}

void App::BrowsePayload(char* targetBuf, std::size_t targetSize, bool updateActiveProfile) {
    wchar_t buffer[520]{};
    const std::wstring current = ToWide(targetBuf);
    CopyInto(buffer, 520, current);

    OPENFILENAMEW spec{};
    spec.lStructSize = sizeof(spec);
    spec.hwndOwner   = window_;
    spec.lpstrFilter =
        L"Payloads (*.exe;*.py;*.bat;*.dll)\0*.exe;*.py;*.pyw;*.bat;*.cmd;*.dll\0"
        L"Python (*.py;*.pyw)\0*.py;*.pyw\0"
        L"Executables (*.exe;*.bat)\0*.exe;*.bat;*.cmd\0"
        L"DLL (*.dll)\0*.dll\0"
        L"All files (*.*)\0*.*\0";
    spec.lpstrFile   = buffer;
    spec.nMaxFile    = 520;
    spec.lpstrTitle  = L"Select payload (external or dll)";
    spec.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (!GetOpenFileNameW(&spec)) return;

    const std::string utf8 = ToUtf8(buffer);
    std::snprintf(targetBuf, targetSize, "%s", utf8.c_str());

    if (updateActiveProfile) {
        if (Profile* profile = Active()) {
            profile->payload  = buffer;
            payloadSyncedFor_ = -1;
            if (IsExternalExtension(profile->payload)) {
                method_ = 0;
            } else if (IsDllExtension(profile->payload) && method_ == 0) {
                method_ = 1;
            }
            std::wstring error;
            if (!SaveProfiles(profiles_, error)) PushLog(3, error);
            PushLog(1, L"payload set: " + profile->payload);
        }
    }
}

void App::OpenNewProfileModal() {
    editingIndex_     = -1;
    newName_[0]       = '\0';
    newProcess_[0]    = '\0';
    newPayload_[0]    = '\0';
    newExport_[0]     = '\0';
    profileModalOpen_ = true;
}

void App::OpenEditProfileModal(int index) {
    if (index < 0 || index >= static_cast<int>(profiles_.size())) return;
    const Profile& p  = profiles_[static_cast<std::size_t>(index)];
    editingIndex_     = index;
    std::snprintf(newName_, sizeof(newName_), "%s", ToUtf8(p.name).c_str());
    std::snprintf(newProcess_, sizeof(newProcess_), "%s", ToUtf8(p.process).c_str());
    std::snprintf(newPayload_, sizeof(newPayload_), "%s", ToUtf8(p.payload).c_str());
    std::snprintf(newExport_, sizeof(newExport_), "%s", p.exportFunc.c_str());
    profileModalOpen_ = true;
}

void App::SaveProfileModal() {
    Profile profile;
    profile.name    = Trim(ToWide(newName_));
    profile.process = Trim(ToWide(newProcess_));
    profile.payload = Trim(ToWide(newPayload_));
    profile.exportFunc = ToUtf8(Trim(ToWide(newExport_)));

    if (profile.name.empty()) {
        PushLog(2, L"a profile needs a display name");
        return;
    }
    if (profile.process.empty()) {
        PushLog(2, L"a profile needs a process image name, e.g. cs2.exe");
        return;
    }

    if (editingIndex_ >= 0 && editingIndex_ < static_cast<int>(profiles_.size())) {
        profiles_[static_cast<std::size_t>(editingIndex_)] = profile;
        active_           = editingIndex_;
        payloadSyncedFor_ = -1;
        PushLog(1, L"profile updated: " + profile.name + L" -> " + profile.process);
    } else {
        profiles_.push_back(profile);
        active_           = static_cast<int>(profiles_.size()) - 1;
        payloadSyncedFor_ = -1;
        PushLog(1, L"profile added: " + profile.name + L" -> " + profile.process);
    }

    std::wstring error;
    if (!SaveProfiles(profiles_, error)) PushLog(3, error);
}

void App::DuplicateProfile(int index) {
    if (index < 0 || index >= static_cast<int>(profiles_.size())) return;
    Profile copy = profiles_[static_cast<std::size_t>(index)];
    copy.name += L" (Copy)";
    profiles_.push_back(copy);
    active_           = static_cast<int>(profiles_.size()) - 1;
    payloadSyncedFor_ = -1;

    std::wstring error;
    if (!SaveProfiles(profiles_, error)) PushLog(3, error);
    PushLog(1, L"profile duplicated: " + copy.name);
}

void App::RemoveProfile(int index) {
    if (index < 0 || index >= static_cast<int>(profiles_.size())) return;

    const std::wstring name = profiles_[static_cast<std::size_t>(index)].name;
    profiles_.erase(profiles_.begin() + index);

    if (active_ >= static_cast<int>(profiles_.size())) active_ = static_cast<int>(profiles_.size()) - 1;
    if (active_ < 0) active_ = profiles_.empty() ? -1 : 0;
    payloadSyncedFor_ = -1;

    std::wstring error;
    if (!SaveProfiles(profiles_, error)) PushLog(3, error);
    PushLog(0, L"profile removed: " + name);
}

void App::OpenPayloadFolder(const std::wstring& path) {
    if (path.empty()) return;
    const std::size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return;
    const std::wstring dir = path.substr(0, slash);
    ShellExecuteW(window_, L"open", dir.c_str(), nullptr, nullptr, SW_SHOW);
}

void App::Exit() {
    PostMessageW(window_, WM_CLOSE, 0, 0);
}

void App::OnDropFiles(HDROP drop) {
    wchar_t path[520]{};
    if (DragQueryFileW(drop, 0, path, 520) > 0) {
        if (Profile* profile = Active()) {
            profile->payload  = path;
            payloadSyncedFor_ = -1;
            if (IsExternalExtension(profile->payload)) {
                method_ = 0;
            } else if (IsDllExtension(profile->payload) && method_ == 0) {
                method_ = 1;
            }
            std::wstring error;
            if (SaveProfiles(profiles_, error)) {
                PushLog(1, L"payload set from drop: " + profile->payload);
            } else {
                PushLog(3, error);
            }
        } else {
            PushLog(2, L"dropped file ignored: no profile");
        }
    }
    DragFinish(drop);
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

void App::RefreshSnapshotIfDue() {
    const double now = ImGui::GetTime();
    if (now < nextSnapshot_) return;
    nextSnapshot_ = now + 1.5;
    snapshot_     = EnumerateProcesses();
}

DWORD App::FindTargetPid(const std::wstring& executable) const {
    if (executable.empty()) return 0;
    for (const ProcessEntry& entry : snapshot_) {
        if (!entry.accessible || !entry.is64) continue;
        if (EqualsNoCase(entry.name, executable)) return entry.pid;
    }
    return 0;
}

void App::PushLog(int level, const std::wstring& text) {
    PushLog(level, ToUtf8(text).c_str());
}

void App::PushLog(int level, const char* text) {
    std::lock_guard<std::mutex> lock(logMutex_);
    log_.push_back(LogLine{level, text != nullptr ? std::string(text) : std::string()});
    if (log_.size() > 400) log_.erase(log_.begin(), log_.begin() + 100);
}

Profile* App::Active() {
    if (active_ < 0 || active_ >= static_cast<int>(profiles_.size())) return nullptr;
    return &profiles_[static_cast<std::size_t>(active_)];
}

const Profile* App::Active() const {
    if (active_ < 0 || active_ >= static_cast<int>(profiles_.size())) return nullptr;
    return &profiles_[static_cast<std::size_t>(active_)];
}

// ---------------------------------------------------------------------------
// Module Management (Un-inject)
// ---------------------------------------------------------------------------

void App::RefreshTargetModules(DWORD pid) {
    procInfoModules_.clear();
    procInfoPid_ = pid;

    if (pid == 0) return;

    HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!process) return;

    auto modules = rlx::GetRemoteModules(process);
    for (const auto& mod : modules) {
        ModuleEntryInfo info;
        info.name = ToUtf8(mod.name);
        info.base = mod.base;
        info.size = mod.size;
        procInfoModules_.push_back(info);
    }

    CloseHandle(process);
}

void App::DrawModulesModal() {
    const float scale = GetDpiScale();

    if (modulesModalOpen_) {
        ImGui::OpenPopup("##modules_modal");
        modulesModalOpen_ = false;
    }

    const ImVec2 centre = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(480.0f * scale, 380.0f * scale));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f * scale, 16.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 9.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, Color(kPanel));
    ImGui::PushStyleColor(ImGuiCol_Border, Color(kBorder));

    const bool open = ImGui::BeginPopupModal("##modules_modal", nullptr,
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);

    if (!open) {
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(3);
        return;
    }

    // Top gradient strip
    {
        ImDrawList* list = ImGui::GetWindowDrawList();
        const ImVec2 winPos = ImGui::GetWindowPos();
        const ImVec2 winSz = ImGui::GetWindowSize();
        DrawGradientStrip(list, winPos + ImVec2(1.0f, 1.0f),
            winPos + ImVec2(winSz.x - 1.0f, 1.0f + 2.5f * scale));
    }

    const Fonts& fonts = GetFonts();
    ImFont* title = fonts.title ? fonts.title : ImGui::GetFont();

    ImGui::PushFont(title);
    ImGui::PushStyleColor(ImGuiCol_Text, Color(kText));
    ImGui::TextUnformatted("Loaded Modules");
    ImGui::PopStyleColor();
    ImGui::PopFont();

    DimLabel("View and eject loaded DLLs from the target process");

    ImGui::Dummy(ImVec2(0.0f, 10.0f * scale));

    // Refresh button
    if (GradientButton("##refresh_mods", "Refresh", ImVec2(80.0f * scale, 24.0f * scale), false)) {
        if (Profile* p = Active()) {
            DWORD pid = FindTargetPid(p->process);
            if (pid != 0) RefreshTargetModules(pid);
        }
    }

    ImGui::SameLine(0.0f, 8.0f * scale);
    ImGui::PushStyleColor(ImGuiCol_Text, Color(kTextDim));
    ImGui::Text("PID: %lu  Modules: %zu", procInfoPid_, procInfoModules_.size());
    ImGui::PopStyleColor();

    ImGui::Dummy(ImVec2(0.0f, 8.0f * scale));

    // Module list
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 7.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * scale, 6.0f * scale));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Color(kPanelDeep));
    ImGui::PushStyleColor(ImGuiCol_Border, Color(kBorderSoft));
    ImGui::BeginChild("##module_list", ImVec2(-1.0f, -50.0f), ImGuiChildFlags_Border);

    int ejectIdx = -1;
    for (int i = 0; i < static_cast<int>(procInfoModules_.size()); ++i) {
        const auto& mod = procInfoModules_[i];

        ImGui::PushID(i);

        const bool isSystem = mod.name.find("Windows") != std::string::npos ||
                              mod.name.find("System32") != std::string::npos ||
                              Lower(ToWide(mod.name)) == L"ntdll.dll" ||
                              Lower(ToWide(mod.name)) == L"kernel32.dll" ||
                              Lower(ToWide(mod.name)) == L"kernelbase.dll";

        ImGui::Bullet();
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, isSystem ? Color(kTextDim) : Color(kText));
        ImGui::Text("%s", mod.name.c_str());
        ImGui::PopStyleColor();

        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Base: 0x%llX  Size: %lu KB", 
                static_cast<unsigned long long>(mod.base), mod.size / 1024);
        }

        if (!isSystem) {
            ImGui::SameLine(ImGui::GetWindowWidth() - 70.0f * scale);
            if (ImGui::SmallButton("Eject")) {
                ejectIdx = i;
            }
        }

        ImGui::PopID();
    }

    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);

    // Eject module
    if (ejectIdx >= 0 && ejectIdx < static_cast<int>(procInfoModules_.size())) {
        const auto& mod = procInfoModules_[ejectIdx];
        HANDLE process = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
            FALSE, procInfoPid_);
        if (process) {
            std::wstring error;
            if (EjectModuleByBase(process, mod.base, error)) {
                PushLog(1, L"Ejected: " + ToWide(mod.name));
                procInfoModules_.erase(procInfoModules_.begin() + ejectIdx);
            } else {
                PushLog(3, L"Failed to eject " + ToWide(mod.name) + L": " + error);
            }
            CloseHandle(process);
        } else {
            PushLog(3, L"Failed to open process for ejection");
        }
    }

    // Close button
    ImGui::SetCursorPosY(ImGui::GetWindowHeight() - 40.0f * scale);
    if (GradientButton("##close_modules", "Close", ImVec2(-1.0f, 28.0f * scale), false)) {
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

// ---------------------------------------------------------------------------
// Additional DLL list, kept in %APPDATA%\RLX Loader\dlls.ini
// ---------------------------------------------------------------------------

namespace {

std::wstring DllListPath() {
    const std::wstring directory = DataDirectory();
    if (directory.empty()) return std::wstring();
    return directory + L"\\dlls.ini";
}

} // namespace

void App::SaveDllList() {
    const std::wstring path = DllListPath();
    if (path.empty()) return;

    std::string text = "; RLX Loader additional DLL list\r\n";
    for (const DllEntry& entry : multiDlls_) {
        text += "[dll]\r\n";
        text += std::string("enabled=") + (entry.enabled ? "1" : "0") + "\r\n";
        text += "export=" + entry.exportFunc + "\r\n";
        text += "path=" + ToUtf8(entry.path) + "\r\n";
    }

    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;

    DWORD      written = 0;
    WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(file);
}

void App::LoadDllList() {
    multiDlls_.clear();

    const std::wstring path = DllListPath();
    if (path.empty()) return;

    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > 1048576) {
        CloseHandle(file);
        return;
    }

    std::string bytes(static_cast<std::size_t>(size.QuadPart), '\0');
    DWORD       read = 0;
    const BOOL  ok   = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(file);
    if (!ok) return;

    bytes.resize(read);

    const std::wstring text   = ToWide(bytes);
    std::size_t        cursor = 0;
    bool               open   = false;

    while (cursor <= text.size()) {
        const std::size_t  end  = text.find(L'\n', cursor);
        const std::wstring line =
            Trim(text.substr(cursor, end == std::wstring::npos ? std::wstring::npos : end - cursor));
        cursor = end == std::wstring::npos ? text.size() + 1 : end + 1;

        if (line.empty() || line[0] == L';' || line[0] == L'#') continue;

        if (line.front() == L'[' && line.back() == L']') {
            multiDlls_.push_back(DllEntry{});
            open = true;
            continue;
        }
        if (!open) continue;

        const std::size_t split = line.find(L'=');
        if (split == std::wstring::npos) continue;

        const std::wstring key   = Lower(Trim(line.substr(0, split)));
        const std::wstring value = Trim(line.substr(split + 1));

        if (key == L"path") {
            multiDlls_.back().path = value;
        } else if (key == L"enabled") {
            multiDlls_.back().enabled = (value == L"1");
        } else if (key == L"export") {
            multiDlls_.back().exportFunc = ToUtf8(value);
        }
    }

    multiDlls_.erase(std::remove_if(multiDlls_.begin(), multiDlls_.end(),
                                    [](const DllEntry& entry) { return entry.path.empty(); }),
                     multiDlls_.end());
}

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------

void App::DrawSettingsModal() {
    const float scale = GetDpiScale();

    if (settingsModalOpen_) {
        ImGui::OpenPopup("##settings_modal");
        settingsModalOpen_ = false;
    }

    const ImVec2 centre = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(410.0f * scale, 0.0f));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f * scale, 16.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 9.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, Color(kPanel));
    ImGui::PushStyleColor(ImGuiCol_Border, Color(kBorder));

    if (!ImGui::BeginPopupModal("##settings_modal", nullptr,
                                ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(3);
        return;
    }

    {
        ImDrawList*  list   = ImGui::GetWindowDrawList();
        const ImVec2 winPos = ImGui::GetWindowPos();
        const ImVec2 winSz  = ImGui::GetWindowSize();
        DrawGradientStrip(list, winPos + ImVec2(1.0f, 1.0f),
                          winPos + ImVec2(winSz.x - 1.0f, 1.0f + 2.5f * scale));
    }

    const Fonts& fonts = GetFonts();
    ImFont*      title = fonts.title ? fonts.title : ImGui::GetFont();

    ImGui::PushFont(title);
    ImGui::PushStyleColor(ImGuiCol_Text, Color(kText));
    ImGui::TextUnformatted("Settings");
    ImGui::PopStyleColor();
    ImGui::PopFont();
    DimLabel("Accent colour and load behaviour");

    ImGui::Dummy(ImVec2(0.0f, 10.0f * scale));

    SectionLabel("ACCENT COLOUR");
    ThemeColors& colors  = GetThemeColors();
    bool         changed = false;
    ImGui::SetNextItemWidth(150.0f * scale);
    changed |= ImGui::ColorEdit3("##accent_top", &colors.accent1.x, ImGuiColorEditFlags_NoInputs);
    ImGui::SameLine(0.0f, 10.0f * scale);
    ImGui::SetNextItemWidth(150.0f * scale);
    changed |= ImGui::ColorEdit3("##accent_bottom", &colors.accent2.x, ImGuiColorEditFlags_NoInputs);
    ImGui::SameLine(0.0f, 10.0f * scale);
    if (GradientButton("##reset_theme", "Reset", ImVec2(70.0f * scale, ImGui::GetFrameHeight()), false)) {
        ResetThemeColors();
        changed = true;
    }

    ImGui::Dummy(ImVec2(0.0f, 12.0f * scale));

    SectionLabel("BEHAVIOUR");
    ImGui::Checkbox("Run the payload elevated (runas)", &runAsAdmin_);
    ImGui::Checkbox("Wait for the target process to start", &autoWait_);
    ImGui::Checkbox("Auto-inject when the target appears", &autoInject_);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Fires once per process instance, using the selected profile");
    }
    ImGui::Checkbox("Close the loader after a successful load", &closeAfterLoad_);

    ImGui::Dummy(ImVec2(0.0f, 14.0f * scale));

    if (GradientButton("##close_settings", "Close", ImVec2(-1.0f, 30.0f * scale), false)) {
        ImGui::CloseCurrentPopup();
    }

    if (changed) ApplyTheme(GetDpiScale());

    ImGui::EndPopup();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

// ---------------------------------------------------------------------------
// Additional DLL list
// ---------------------------------------------------------------------------

void App::DrawMultiDllModal() {
    const float scale = GetDpiScale();

    if (multiDllModalOpen_) {
        ImGui::OpenPopup("##multi_dll_modal");
        multiDllModalOpen_ = false;
    }

    const ImVec2 centre = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(520.0f * scale, 430.0f * scale));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f * scale, 16.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 9.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, Color(kPanel));
    ImGui::PushStyleColor(ImGuiCol_Border, Color(kBorder));

    if (!ImGui::BeginPopupModal("##multi_dll_modal", nullptr,
                                ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize)) {
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(3);
        return;
    }

    {
        ImDrawList*  list   = ImGui::GetWindowDrawList();
        const ImVec2 winPos = ImGui::GetWindowPos();
        const ImVec2 winSz  = ImGui::GetWindowSize();
        DrawGradientStrip(list, winPos + ImVec2(1.0f, 1.0f),
                          winPos + ImVec2(winSz.x - 1.0f, 1.0f + 2.5f * scale));
    }

    const Fonts& fonts = GetFonts();
    ImFont*      title = fonts.title ? fonts.title : ImGui::GetFont();

    ImGui::PushFont(title);
    ImGui::PushStyleColor(ImGuiCol_Text, Color(kText));
    ImGui::TextUnformatted("Additional DLLs");
    ImGui::PopStyleColor();
    ImGui::PopFont();
    DimLabel("Every enabled DLL is injected after the profile payload, in list order");

    ImGui::Dummy(ImVec2(0.0f, 10.0f * scale));

    const float addW = 110.0f * scale;
    if (GradientButton("##dll_add", "Add DLLs...", ImVec2(addW, 26.0f * scale), true)) {
        wchar_t buffer[8192]{};

        OPENFILENAMEW spec{};
        spec.lStructSize = sizeof(spec);
        spec.hwndOwner   = window_;
        spec.lpstrFilter = L"DLL (*.dll)\0*.dll\0All files (*.*)\0*.*\0";
        spec.lpstrFile   = buffer;
        spec.nMaxFile    = 8192;
        spec.lpstrTitle  = L"Select DLLs to inject";
        spec.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_ALLOWMULTISELECT |
                           OFN_EXPLORER;

        if (GetOpenFileNameW(&spec)) {
            const wchar_t* cursor    = buffer;
            const std::wstring first = cursor;
            cursor += first.size() + 1;

            if (*cursor == L'\0') {
                multiDlls_.push_back(DllEntry{first, true, std::string()});
            } else {
                while (*cursor != L'\0') {
                    const std::wstring file = cursor;
                    cursor += file.size() + 1;
                    multiDlls_.push_back(DllEntry{first + L"\\" + file, true, std::string()});
                }
            }

            multiDllEdit_ = static_cast<int>(multiDlls_.size()) - 1;
            if (multiDllEdit_ >= 0) {
                const std::string current = multiDlls_[static_cast<std::size_t>(multiDllEdit_)].exportFunc;
                std::snprintf(multiDllExportEdit_, sizeof(multiDllExportEdit_), "%s", current.c_str());
            }
            SaveDllList();
        }
    }

    ImGui::SameLine(0.0f, 8.0f * scale);
    if (GradientButton("##dll_remove", "Remove selected", ImVec2(130.0f * scale, 26.0f * scale), false,
                       multiDllEdit_ >= 0 && multiDllEdit_ < static_cast<int>(multiDlls_.size()))) {
        multiDlls_.erase(multiDlls_.begin() + multiDllEdit_);
        multiDllEdit_ = multiDlls_.empty() ? -1 : static_cast<int>(multiDlls_.size()) - 1;
        multiDllExportEdit_[0] = '\0';
        SaveDllList();
    }

    ImGui::Dummy(ImVec2(0.0f, 8.0f * scale));

    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 7.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * scale, 6.0f * scale));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Color(kPanelDeep));
    ImGui::PushStyleColor(ImGuiCol_Border, Color(kBorderSoft));
    ImGui::BeginChild("##dll_list", ImVec2(-1.0f, 170.0f * scale), ImGuiChildFlags_Border);

    if (multiDlls_.empty()) {
        DimLabel("No DLLs - use Add DLLs... (multi-select works)");
    }

    for (int index = 0; index < static_cast<int>(multiDlls_.size()); ++index) {
        DllEntry& entry = multiDlls_[static_cast<std::size_t>(index)];

        ImGui::PushID(index);
        if (ImGui::Checkbox("##on", &entry.enabled)) SaveDllList();
        ImGui::SameLine();

        const std::size_t slash = entry.path.find_last_of(L"\\/");
        const std::wstring file = slash == std::wstring::npos ? entry.path : entry.path.substr(slash + 1);
        const std::string  label = ToUtf8(file);
        if (ImGui::Selectable(label.c_str(), index == multiDllEdit_, ImGuiSelectableFlags_None,
                              ImVec2(0.0f, 20.0f * scale))) {
            multiDllEdit_ = index;
            std::snprintf(multiDllExportEdit_, sizeof(multiDllExportEdit_), "%s", entry.exportFunc.c_str());
        }
        ImGui::PopID();
    }

    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);

    ImGui::Dummy(ImVec2(0.0f, 8.0f * scale));

    SectionLabel("EXPORT FUNCTION FOR THE SELECTED DLL (OPTIONAL)");
    const bool hasSelection = multiDllEdit_ >= 0 && multiDllEdit_ < static_cast<int>(multiDlls_.size());
    ImGui::BeginDisabled(!hasSelection);
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputTextWithHint("##dll_export", "e.g. Initialize - left empty means DllMain only",
                                 multiDllExportEdit_, IM_ARRAYSIZE(multiDllExportEdit_))) {
        if (hasSelection) {
            multiDlls_[static_cast<std::size_t>(multiDllEdit_)].exportFunc =
                ToUtf8(Trim(ToWide(multiDllExportEdit_)));
            SaveDllList();
        }
    }
    ImGui::EndDisabled();

    ImGui::Dummy(ImVec2(0.0f, 10.0f * scale));
    if (GradientButton("##close_dlls", "Close", ImVec2(-1.0f, 28.0f * scale), false)) {
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

// ---------------------------------------------------------------------------
// Auto-inject
// ---------------------------------------------------------------------------

void App::CheckAutoInject() {
    if (!autoInject_ || busy_.load() || !signedIn_) return;

    const Profile* profile = Active();
    if (!profile || profile->payload.empty()) {
        lastAutoInjectPid_ = 0;
        return;
    }

    const DWORD pid = FindTargetPid(profile->process);
    if (pid == 0) {
        lastAutoInjectPid_ = 0; // re-arm for the next instance
        return;
    }
    if (pid == lastAutoInjectPid_) return;

    lastAutoInjectPid_ = pid;
    PushLog(0, L"auto-inject: " + profile->process + L" appeared as PID " + std::to_wstring(pid));
    LoadPayload();
}

} // namespace rlx::ui
