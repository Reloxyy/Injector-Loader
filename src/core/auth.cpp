#include "core/auth.h"

#include <windows.h>
#include <shlobj.h>

#include <cstdint>
#include <vector>

#include "config.h"
#include "core/text.h"

namespace rlx {
namespace {

constexpr std::uint32_t kRound[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

inline std::uint32_t RotateRight(std::uint32_t value, int bits) {
    return (value >> bits) | (value << (32 - bits));
}

std::wstring ReadFileText(const std::wstring& path, bool& exists) {
    exists           = false;
    HANDLE file      = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return std::wstring();

    exists              = true;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > 65536) {
        CloseHandle(file);
        return std::wstring();
    }

    std::string bytes(static_cast<std::size_t>(size.QuadPart), '\0');
    DWORD       read = 0;
    const BOOL  ok   = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(file);
    if (!ok) return std::wstring();

    bytes.resize(read);
    return ToWide(bytes);
}

bool WriteFileText(const std::wstring& path, const std::string& utf8) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    DWORD      written = 0;
    const BOOL ok      = WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    CloseHandle(file);
    return ok && written == utf8.size();
}

} // namespace

const Account* CredentialStore::Find(const std::wstring& user) const {
    for (const Account& account : accounts) {
        if (EqualsNoCase(account.user, user)) return &account;
    }
    return nullptr;
}

std::string Sha256Hex(const std::string& input) {
    std::uint32_t state[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                              0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};

    std::vector<std::uint8_t> data(input.begin(), input.end());
    const std::uint64_t       bitLength = static_cast<std::uint64_t>(data.size()) * 8ull;

    data.push_back(0x80);
    while (data.size() % 64 != 56) data.push_back(0x00);
    for (int index = 7; index >= 0; --index) {
        data.push_back(static_cast<std::uint8_t>((bitLength >> (index * 8)) & 0xFFu));
    }

    for (std::size_t block = 0; block < data.size(); block += 64) {
        std::uint32_t schedule[64]{};
        for (int index = 0; index < 16; ++index) {
            schedule[index] = (static_cast<std::uint32_t>(data[block + index * 4 + 0]) << 24) |
                              (static_cast<std::uint32_t>(data[block + index * 4 + 1]) << 16) |
                              (static_cast<std::uint32_t>(data[block + index * 4 + 2]) << 8) |
                              (static_cast<std::uint32_t>(data[block + index * 4 + 3]));
        }
        for (int index = 16; index < 64; ++index) {
            const std::uint32_t s0 = RotateRight(schedule[index - 15], 7) ^ RotateRight(schedule[index - 15], 18) ^
                                     (schedule[index - 15] >> 3);
            const std::uint32_t s1 = RotateRight(schedule[index - 2], 17) ^ RotateRight(schedule[index - 2], 19) ^
                                     (schedule[index - 2] >> 10);
            schedule[index] = schedule[index - 16] + s0 + schedule[index - 7] + s1;
        }

        std::uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
        std::uint32_t e = state[4], f = state[5], g = state[6], h = state[7];

        for (int index = 0; index < 64; ++index) {
            const std::uint32_t s1      = RotateRight(e, 6) ^ RotateRight(e, 11) ^ RotateRight(e, 25);
            const std::uint32_t choose  = (e & f) ^ (~e & g);
            const std::uint32_t temp1   = h + s1 + choose + kRound[index] + schedule[index];
            const std::uint32_t s0      = RotateRight(a, 2) ^ RotateRight(a, 13) ^ RotateRight(a, 22);
            const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2   = s0 + majority;

            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        state[0] += a;
        state[1] += b;
        state[2] += c;
        state[3] += d;
        state[4] += e;
        state[5] += f;
        state[6] += g;
        state[7] += h;
    }

    static constexpr char kDigits[] = "0123456789abcdef";
    std::string           hex;
    hex.reserve(64);
    for (std::uint32_t word : state) {
        for (int shift = 28; shift >= 0; shift -= 4) hex.push_back(kDigits[(word >> shift) & 0xFu]);
    }
    return hex;
}

std::wstring DataDirectory() {
    PWSTR roaming = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &roaming)) || roaming == nullptr) {
        return std::wstring();
    }

    std::wstring directory(roaming);
    CoTaskMemFree(roaming);

    directory += L"\\";
    directory += config::kDataDirName;
    CreateDirectoryW(directory.c_str(), nullptr);
    return directory;
}

CredentialStore OpenCredentialStore(std::wstring& error) {
    CredentialStore store;

    const std::wstring directory = DataDirectory();
    if (directory.empty()) {
        error = L"the roaming appdata folder is not reachable";
        return store;
    }

    store.path = directory + L"\\" + config::kAuthFile;

    bool               exists = false;
    const std::wstring text   = ReadFileText(store.path, exists);
    if (exists) {
        // Two layouts are accepted: the [user] / password= blocks written by this
        // build, and the original flat user= / sha256= pair. Anything with a
        // malformed hash is dropped rather than trusted.
        std::wstring currentUser;
        std::wstring legacyUser;
        std::string  legacyHash;

        std::size_t cursor = 0;
        while (cursor <= text.size()) {
            const std::size_t  end  = text.find(L'\n', cursor);
            const std::wstring line =
                Trim(text.substr(cursor, end == std::wstring::npos ? std::wstring::npos : end - cursor));
            cursor = end == std::wstring::npos ? text.size() + 1 : end + 1;

            if (line.empty() || line[0] == L'#' || line[0] == L';') continue;

            if (line.front() == L'[' && line.back() == L']') {
                currentUser = Trim(line.substr(1, line.size() - 2));
                continue;
            }

            const std::size_t split = line.find(L'=');
            if (split == std::wstring::npos) continue;

            const std::wstring key   = Lower(Trim(line.substr(0, split)));
            const std::wstring value = Trim(line.substr(split + 1));

            if ((key == L"password" || key == L"sha256") && !currentUser.empty()) {
                const std::string hash = ToUtf8(value);
                if (hash.size() == 64) {
                    store.accounts.push_back(Account{currentUser, hash});
                }
            } else if (key == L"user") {
                legacyUser = value;
            } else if (key == L"sha256") {
                legacyHash = ToUtf8(value);
            }
        }

        if (store.accounts.empty() && !legacyUser.empty() && legacyHash.size() == 64) {
            store.accounts.push_back(Account{legacyUser, legacyHash});
        }

        if (store.accounts.empty()) {
            error = L"auth.ini is present but holds no usable account";
            return store;
        }

        store.ok = true;
        return store;
    }

    Account seeded;
    seeded.user         = config::kDefaultUser;
    seeded.passwordHash = Sha256Hex(ToUtf8(std::wstring(config::kDefaultPassword)));
    store.accounts.push_back(seeded);

    if (!SaveCredentialStore(store)) {
        store.accounts.clear();
        error = L"auth.ini could not be written";
        return store;
    }

    store.created = true;
    store.ok      = true;
    return store;
}

bool SaveCredentialStore(const CredentialStore& store) {
    if (store.path.empty() || store.accounts.empty()) return false;

    std::string file;
    file += "; RLX Loader account file\r\n";
    file += "; one [user] block per account, password is the sha256 of the password\r\n";
    file += "; create accounts in the loader, or write a hash here by hand\r\n";

    for (const Account& account : store.accounts) {
        file += "\r\n[";
        file += ToUtf8(account.user);
        file += "]\r\n";
        file += "password=" + account.passwordHash + "\r\n";
    }

    return WriteFileText(store.path, file);
}

bool CreateAccount(CredentialStore& store, const std::wstring& user, const std::wstring& password,
                   std::wstring& error) {
    error.clear();

    if (!store.ok) {
        error = L"the account store is unavailable";
        return false;
    }

    const std::wstring name = Trim(user);
    if (name.empty()) {
        error = L"enter a user name";
        return false;
    }
    if (name.size() > 32) {
        error = L"user names stop at 32 characters";
        return false;
    }
    for (wchar_t character : name) {
        if (character == L'[' || character == L']' || character == L'=' || character == L'\r' ||
            character == L'\n') {
            error = L"the user name cannot contain [ ] = or a line break";
            return false;
        }
    }
    if (store.Find(name) != nullptr) {
        error = L"that user name is already taken";
        return false;
    }
    if (password.size() < kMinPasswordLength) {
        error = L"the password needs at least 4 characters";
        return false;
    }

    store.accounts.push_back(Account{name, Sha256Hex(ToUtf8(password))});
    if (!SaveCredentialStore(store)) {
        store.accounts.pop_back();
        error = L"auth.ini could not be written";
        return false;
    }

    return true;
}

bool VerifyPassword(const CredentialStore& store, const std::wstring& user, const std::wstring& password) {
    if (!store.ok) return false;

    const Account* account = store.Find(user);
    if (account == nullptr) return false;

    return Sha256Hex(ToUtf8(password)) == account->passwordHash;
}

} // namespace rlx
