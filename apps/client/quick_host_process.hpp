#pragma once

#include "../quick_host/ipc.hpp"

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string_view>

namespace aimval {

// The lobby uses expiry:identity usernames and base64 passwords. Escape both
// before libdatachannel splits the user info at the first colon.
inline std::string turn_url(std::string_view url, std::string_view user, std::string_view password)
{
    const auto escape = [](std::string_view value) {
        constexpr char hex[] = "0123456789ABCDEF";
        std::string out;
        for (unsigned char ch : value) {
            if (std::isalnum(ch) || ch == '-' || ch == '.' || ch == '_' || ch == '~') {
                out += static_cast<char>(ch);
            } else {
                out += '%';
                out += hex[ch >> 4];
                out += hex[ch & 15];
            }
        }
        return out;
    };
    const auto start = url.find(':') + 1;
    return std::string(url.substr(0, start)) + escape(user) + ":" + escape(password) + "@" +
           std::string(url.substr(start));
}

void verify_quick_host_binary(const std::filesystem::path& child_exe);

class QuickHostChildProcess {
public:
    using FrameHandler = std::function<void(quick_host::IpcFrame)>;
    using CloseHandler = std::function<void()>;

    QuickHostChildProcess();
    ~QuickHostChildProcess();
    QuickHostChildProcess(const QuickHostChildProcess&) = delete;
    QuickHostChildProcess& operator=(const QuickHostChildProcess&) = delete;

    void launch(const std::filesystem::path& child_exe,
                const std::filesystem::path& working_dir,
                FrameHandler on_frame,
                CloseHandler on_close);

    [[nodiscard]] bool send(quick_host::MsgType type, std::string_view payload = {});
    [[nodiscard]] bool is_alive() const;
    [[nodiscard]] DWORD process_id() const;
    [[nodiscard]] DWORD exit_code() const;
    [[nodiscard]] HANDLE process_handle() const;
    [[nodiscard]] HANDLE job_handle() const;
    void close();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace aimval
