#include "installer.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>

#include <array>
#include <system_error>

namespace av::installer {
namespace {
void check(NTSTATUS status) {
    if (status < 0) {
        throw std::runtime_error("Windows hash operation failed: " + std::to_string(status));
    }
}
struct Hash {
    BCRYPT_ALG_HANDLE algorithm{};
    BCRYPT_HASH_HANDLE handle{};
    ~Hash() {
        if (handle) BCryptDestroyHash(handle);
        if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    void update(const char* data, ULONG count) const {
        check(BCryptHashData(handle, reinterpret_cast<PUCHAR>(const_cast<char*>(data)), count, 0));
    }
};

std::string digest(const std::filesystem::path& path, bool git_blob,
                   std::optional<std::uint64_t> expected_size = {}) {
    const auto handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                    nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        throw std::system_error(GetLastError(), std::system_category(), "Cannot open file for hashing");
    }
    const std::unique_ptr<void, decltype(&CloseHandle)> file(handle, CloseHandle);
    LARGE_INTEGER length_on_disk{};
    if (!GetFileSizeEx(file.get(), &length_on_disk)) {
        throw std::system_error(GetLastError(), std::system_category(), "Cannot read file size for hashing");
    }
    const auto size = static_cast<std::uint64_t>(length_on_disk.QuadPart);
    if (expected_size && size != *expected_size) return {};

    Hash hash;
    check(BCryptOpenAlgorithmProvider(&hash.algorithm,
        git_blob ? BCRYPT_SHA1_ALGORITHM : BCRYPT_SHA256_ALGORITHM, nullptr, 0));
    check(BCryptCreateHash(hash.algorithm, &hash.handle, nullptr, 0, nullptr, 0, 0));
    if (git_blob) {
        const auto header = "blob " + std::to_string(size);
        hash.update(header.c_str(), static_cast<ULONG>(header.size() + 1));
    }
    std::array<char, 65536> buffer;
    std::uint64_t bytes_read = 0;
    for (;;) {
        DWORD count = 0;
        if (!ReadFile(file.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr)) {
            throw std::system_error(GetLastError(), std::system_category(), "Cannot read file for hashing");
        }
        if (count == 0) break;
        hash.update(buffer.data(), count);
        bytes_read += count;
    }
    if (bytes_read != size) {
        throw std::system_error(ERROR_HANDLE_EOF, std::system_category(), "File size changed during hashing");
    }
    const ULONG length = git_blob ? 20 : 32;
    std::array<unsigned char, 32> bytes;
    check(BCryptFinishHash(hash.handle, bytes.data(), length, 0));
    std::string result;
    constexpr std::string_view digits = "0123456789abcdef";
    for (ULONG i = 0; i < length; ++i) {
        result += digits[bytes[i] >> 4];
        result += digits[bytes[i] & 15];
    }
    return result;
}

void move(const std::filesystem::path& staged, const std::filesystem::path& target, DWORD flags) {
    if (!MoveFileExW(staged.c_str(), target.c_str(), flags | MOVEFILE_WRITE_THROUGH)) {
        throw std::system_error(GetLastError(), std::system_category(), "Rename failed");
    }
}
}

std::string sha256(const std::filesystem::path& path) { return digest(path, false); }
std::string git_blob_sha1(const std::filesystem::path& path) { return digest(path, true); }

void verify_file(const std::filesystem::path& path, const File& file, bool git_blob) {
    const auto actual = digest(path, git_blob, file.size);
    if (actual.empty() || actual != file.hash) {
        throw std::runtime_error("File hash or size mismatch: " + file.path);
    }
}

namespace {
template <typename Operation>
auto retry_download_io(const File& file, std::string_view action, Operation operation) {
    for (int attempt = 0;; ++attempt) {
        try {
            return operation();
        } catch (const std::system_error& error) {
            const auto code = error.code().value();
            const bool busy = code == ERROR_SHARING_VIOLATION || code == ERROR_LOCK_VIOLATION;
            if ((busy || code == ERROR_ACCESS_DENIED) && attempt < 10) {
                Sleep(50);
                continue;
            }
            std::string reason = "Windows error " + std::to_string(code);
            if (busy) reason += ", file in use";
            else if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) reason += ", file missing";
            else if (code == ERROR_ACCESS_DENIED) reason += ", access denied";
            throw DownloadVerificationError(std::string(action) + file.path + ". " + reason + ".");
        } catch (const std::runtime_error& error) {
            throw DownloadVerificationError(std::string(action) + file.path + ". " + error.what());
        }
    }
}
}

bool verify_download(const std::filesystem::path& path, const File& file, bool git_blob) {
    return retry_download_io(file, "Cannot verify ", [&] {
        const auto actual = digest(path, git_blob, file.size);
        return !actual.empty() && actual == file.hash;
    });
}

void promote_download(const std::filesystem::path& staged, const std::filesystem::path& target,
                      const File& file) {
    retry_download_io(file, "Cannot save verified download for ", [&] {
        replace_file(staged, target);
    });
}

void replace_file(const std::filesystem::path& staged, const std::filesystem::path& target) {
    move(staged, target, MOVEFILE_REPLACE_EXISTING);
}

void install_directory(const std::filesystem::path& staged,
                       const std::filesystem::path& target) {
    // Rename into an unused version directory. Switch active versions with replace_file().
    if (!std::filesystem::is_directory(staged)) {
        throw std::runtime_error("Staged version directory is missing");
    }
    move(staged, target, 0);
}
}
