#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace av::installer {
struct File {
    std::string path;
    std::uint64_t size;
    std::string hash;
    // Nonzero when the server also hosts blobs/<hash>.zst of this many bytes. The hash and size
    // always describe the decompressed file, and the raw blob stays available for old launchers.
    std::uint64_t packed_size{};
    // Optional concatenation of small raw files in manifest order, addressed by SHA-256.
    std::string bundle;
};

struct Manifest {
    std::string version;
    std::optional<File> launcher;
    std::vector<File> files;
    std::string upstream_commit;
    std::vector<File> content;
    std::string notes;
};

std::string_view public_key();
// Wire format: one lowercase hex signature line, then the exact UTF-8 JSON bytes.
Manifest read_manifest(std::string_view signed_bytes, std::string_view key = public_key());
// Signed Windows server package. It carries "product": "server" so neither reader accepts the other.
Manifest read_server_manifest(std::string_view signed_bytes, std::string_view key = public_key());
std::map<std::string, std::string> read_channels(
    std::string_view signed_bytes, std::string_view key = public_key());

// Decompresses a zstd frame stream to target and requires exactly expected_size output bytes.
void unpack_zstd(const std::filesystem::path& packed, const std::filesystem::path& target,
                 std::uint64_t expected_size);

std::string sha256(const std::filesystem::path& path);
std::string git_blob_sha1(const std::filesystem::path& path);
void verify_file(const std::filesystem::path& path, const File& file, bool git_blob = false);

struct HttpAccessDenied : std::runtime_error {
    int status;
    HttpAccessDenied(int code, const std::string& message)
        : std::runtime_error(message), status(code) {}
};

// Reuses one WinHTTP session and per-host connections across sequential requests on a worker.
using UpdatePause = std::function<bool()>;

class DownloadSession {
public:
    DownloadSession();
    ~DownloadSession();
    DownloadSession(const DownloadSession&) = delete;
    DownloadSession& operator=(const DownloadSession&) = delete;

    // Streams one file to partial. Reports (total_written, delta_bytes) per chunk.
    void download(std::wstring_view url, std::wstring_view access_key,
                  const std::filesystem::path& partial,
                  const std::function<void(std::uint64_t, std::uint64_t)>& progress = {},
                  const std::atomic<bool>* cancel = nullptr,
                  const UpdatePause& pause = {},
                  std::wstring_view dev_access = {});

    // Lowers CPU and disk priority. Set only while the player updates with VALORANT running:
    // background I/O priority otherwise starves the writes and stalls the download.
    bool background{};

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Returns only when the response has finished. Transport failures retain the partial file.
// Always verify the expected digest before moving the partial file into the install.
void download(std::wstring_view url, std::wstring_view access_key,
              const std::filesystem::path& partial,
              const std::function<void(std::uint64_t)>& progress = {},
              std::wstring_view dev_access = {});

// Both paths must be siblings on the same volume.
void replace_file(const std::filesystem::path& staged, const std::filesystem::path& target);
void install_directory(const std::filesystem::path& staged,
                       const std::filesystem::path& target);
}
