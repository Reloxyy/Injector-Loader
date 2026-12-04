#pragma once

#include <string>
#include <vector>

namespace rlx {

// SHA-256 over the UTF-8 bytes of `input`, lowercase hex. Self-contained: the
// loader has no crypto dependency and does not need one for a local gate.
std::string Sha256Hex(const std::string& input);

// %APPDATA%\RLX Loader, created on demand. Empty string on failure.
std::wstring DataDirectory();

struct Account {
    std::wstring user;
    std::string  passwordHash; // hex of SHA-256(password)
};

struct CredentialStore {
    std::wstring         path;
    std::vector<Account> accounts;
    bool                 created = false; // the default account was written on this run
    bool                 ok      = false;

    // First account on file, used to prefill the sign-in field.
    const Account* First() const { return accounts.empty() ? nullptr : &accounts.front(); }
    const Account* Find(const std::wstring& user) const;
};

// Reads auth.ini, or writes one holding the default account when it is missing.
// `error` is filled only when the file is unusable.
CredentialStore OpenCredentialStore(std::wstring& error);

bool VerifyPassword(const CredentialStore& store, const std::wstring& user, const std::wstring& password);

// Appends an account and rewrites auth.ini. Rejects an empty or already used
// user name and a password shorter than four characters. On success the new
// entry is present in store.accounts and `error` is cleared.
bool CreateAccount(CredentialStore& store, const std::wstring& user, const std::wstring& password,
                   std::wstring& error);

// Rewrites auth.ini from store.accounts. Called by CreateAccount; exposed so a
// caller can persist a store it built itself.
bool SaveCredentialStore(const CredentialStore& store);

// Minimum password length the create form enforces.
inline constexpr std::size_t kMinPasswordLength = 4;

} // namespace rlx
