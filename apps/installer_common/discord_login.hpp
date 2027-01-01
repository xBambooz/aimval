#pragma once

#include <memory>
#include <string>

namespace av::installer {
class DiscordLogin {
public:
    DiscordLogin();
    ~DiscordLogin();

    void start();
    void cancel();
    void logout();
    void tick();
    [[nodiscard]] bool signing_in() const;
    [[nodiscard]] bool signed_in() const;
    [[nodiscard]] bool busy() const;
    [[nodiscard]] const std::wstring& status() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
