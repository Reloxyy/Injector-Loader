#pragma once

#include <windows.h>
#include <shellapi.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>

#include "core/auth.h"
#include "core/injector.h"
#include "core/process.h"
#include "core/profiles.h"

namespace rlx::ui {

struct LogLine {
    int         level = 0; // 0 info, 1 ok, 2 warn, 3 error
    std::string text;
};

class App {
public:
    explicit App(HWND window);
    ~App();

    App(const App&)            = delete;
    App& operator=(const App&) = delete;

    void Draw();
    void OnDropFiles(HDROP drop);

private:
    void DrawHeader();
    void DrawLoginView();
    void DrawLoaderView();

    void DrawProfileInfo(ImVec2 origin, ImVec2 size, const Profile& profile);
    void DrawProfileList(ImVec2 pos, ImVec2 size);
    void DrawActionCard(ImVec2 pos, ImVec2 size);
    void DrawStatusCard(ImVec2 pos, ImVec2 size);
    void DrawProfileModal();
    void DrawSettingsModal();
    void DrawModulesModal();
    void DrawMultiDllModal();

    void RefreshTargetModules(DWORD pid);
    void CheckAutoInject();

    void ResizeWindow(int baseWidth, int baseHeight);
    void AttemptLogin();
    void AttemptCreateAccount();
    void ShowSignup(bool enabled);
    void SignOut();
    void LoadPayload();
    void BrowsePayload(char* targetBuf, std::size_t targetSize, bool updateActiveProfile);
    void OpenNewProfileModal();
    void OpenEditProfileModal(int index);
    void SaveProfileModal();
    void DuplicateProfile(int index);
    void RemoveProfile(int index);
    void OpenPayloadFolder(const std::wstring& path);
    void SaveDllList();
    void LoadDllList();
    void Exit();

    void RefreshSnapshotIfDue();
    DWORD FindTargetPid(const std::wstring& executable) const;
    void  PushLog(int level, const std::wstring& text);
    void  PushLog(int level, const char* text);

    Profile*       Active();
    const Profile* Active() const;

    HWND window_ = nullptr;

    bool signedIn_ = false;

    char        user_[64] = {};
    char        pass_[64] = {};
    int         loginLevel_ = 0;
    std::string loginMessage_;

    // Create-account form, drawn in place of the sign-in form on the same card.
    bool        signupMode_    = false;
    char        signupUser_[64]    = {};
    char        signupPass_[64]    = {};
    char        signupConfirm_[64] = {};
    int         signupLevel_   = 0;
    std::string signupMessage_;
    bool        signupFocus_   = false;

    // Name of the account that passed the gate, shown in the header.
    std::wstring signedInUser_;

    CredentialStore      credentials_;
    std::vector<Profile> profiles_;
    int                  active_ = 0;
    int                  method_ = 0;

    std::vector<ProcessEntry> snapshot_;
    double                    nextSnapshot_ = 0.0;

    char newName_[96]      = {};
    char newProcess_[96]   = {};
    char newPayload_[520]  = {};
    char newExport_[128]   = {};  // Exported function to call after injection
    char procFilter_[64]   = {};
    bool profileModalOpen_ = false;
    int  editingIndex_     = -1; // -1 = create new, >= 0 = edit existing

    bool runAsAdmin_     = true;
    bool autoWait_       = false;
    bool closeAfterLoad_ = false;
    bool autoInject_     = false;
    int  injectDelayMs_  = 0;
    bool scrambleDll_    = false;
    bool stealthInject_  = false;

    bool settingsModalOpen_    = false;
    bool processInfoModalOpen_ = false;
    bool modulesModalOpen_     = false;
    bool multiDllModalOpen_    = false;
    DWORD lastAutoInjectPid_   = 0;

    // Multi-DLL injection support
    struct DllEntry {
        std::wstring path;
        bool enabled = true;
        std::string exportFunc;  // Exported function to call after injection
    };
    std::vector<DllEntry> multiDlls_;

    struct ModuleEntryInfo {
        std::string name;
        std::uintptr_t base = 0;
        DWORD size = 0;
    };
    DWORD                        procInfoPid_ = 0;
    std::vector<ModuleEntryInfo> procInfoModules_;

    char multiDllExportEdit_[128] = {};
    int  multiDllEdit_            = -1; // row whose export field is being edited, -1 = none

    char payloadEdit_[520]  = {};
    int  payloadSyncedFor_  = -1;

    std::thread          worker_;
    std::atomic<bool>    busy_{false};
    std::atomic<bool>    cancelWait_{false};
    std::mutex           logMutex_;
    std::vector<LogLine> log_;
};

} // namespace rlx::ui
