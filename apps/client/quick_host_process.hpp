#pragma once

#include "../quick_host/ipc.hpp"

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string_view>

namespace aimval {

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
