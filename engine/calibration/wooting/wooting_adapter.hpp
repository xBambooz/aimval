#pragma once
// AimVal MIT. Wooting Analog SDK (bundled wooting_analog_sdk_dist.dll) and native Windows HID analog adapter.
#include "wooting_gate.hpp"
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace av::calibration::wooting {

inline constexpr std::uint16_t kWootingVid = 0x31E3;
inline constexpr std::uint16_t kUsagePageAnalogV2 = 0xFF53;
inline constexpr std::uint16_t kUsagePageAnalogV1 = 0xFF54;
inline constexpr Micrometers kDefaultTravelUm = 4000;

// Official Wooting Analog SDK C FFI definitions (WootingKb/wooting-analog-sdk).
using SdkDeviceId = std::uint64_t;

enum class SdkDeviceType : std::int32_t {
    Keyboard = 1,
    Keypad = 2,
    Other = 3
};

enum class SdkKeycodeType : std::int32_t {
    HID = 0,
    ScanCode1 = 1,
    VirtualKey = 2,
    VirtualKeyTranslate = 3
};

struct SdkDeviceInfoFFI {
    std::uint16_t vendor_id{};
    std::uint16_t product_id{};
    char* manufacturer_name{};
    char* device_name{};
    SdkDeviceId device_id{};
    SdkDeviceType device_type{SdkDeviceType::Keyboard};
};

// Function pointer table for the Wooting Analog SDK DLL (also injectable in tests).
struct SdkApi {
    int (*initialise)() = nullptr;
    int (*uninitialise)() = nullptr;
    bool (*is_initialised)() = nullptr;
    int (*set_keycode_mode)(SdkKeycodeType) = nullptr;
    int (*get_connected_devices_info)(SdkDeviceInfoFFI**, unsigned int) = nullptr;
    float (*read_analog)(std::uint16_t) = nullptr;
    float (*read_analog_device)(std::uint16_t, SdkDeviceId) = nullptr;
    int (*read_full_buffer)(std::uint16_t*, float*, unsigned int) = nullptr;
    int (*read_full_buffer_device)(std::uint16_t*, float*, unsigned int, SdkDeviceId) = nullptr;

    [[nodiscard]] bool valid() const noexcept {
        return initialise && uninitialise && get_connected_devices_info &&
               (read_analog_device || read_analog || read_full_buffer_device || read_full_buffer);
    }
};

struct LiveStatus {
    bool connected{};
    bool sdk_dll_loaded{};
    Model model{Model::unknown};
    std::uint16_t vid{};
    std::uint16_t pid{};
    std::string device_name;
    std::string manufacturer;
    std::string firmware;
    std::string backend;
    std::string transport;
    std::array<float, 4> wasd_depth{0.f, 0.f, 0.f, 0.f}; // W, A, S, D in [0, 1]
    std::uint64_t packet_count{};
    std::optional<unsigned> measured_hz;
};

// Pure helpers (portable, unit-tested on all platforms).
[[nodiscard]] Model classify_model(std::uint16_t vid, std::uint16_t pid) noexcept;
[[nodiscard]] std::string_view model_display_name(Model m) noexcept;
[[nodiscard]] std::string format_bcd_version(std::uint16_t bcd);
[[nodiscard]] std::optional<std::size_t> wasd_index_from_hid(std::uint16_t hid_code) noexcept;

// Decodes a 64-byte (or 65-byte with leading Report ID) Wooting analog v2 (0xFF53) report.
// Returns true if the report length is valid and writes normalized [0, 1] depths for W, A, S, D.
[[nodiscard]] bool decode_analog_v2_report(std::span<const std::uint8_t> report,
                                           std::array<float, 4>& wasd_out) noexcept;

// Decodes a 48-byte (or 49-byte with leading Report ID) Wooting analog v1 (0xFF54) report.
[[nodiscard]] bool decode_analog_v1_report(std::span<const std::uint8_t> report,
                                           std::array<float, 4>& wasd_out) noexcept;

// Builds read-only Wooting DeviceCapabilities with Lekker switch ranges and live analog support.
[[nodiscard]] DeviceCapabilities make_wooting_capabilities(
    std::uint16_t vid, std::uint16_t pid, std::string firmware,
    std::string transport, std::string provenance,
    std::optional<unsigned> measured_hz = std::nullopt);

// Production Wooting analog adapter:
// 1. Dynamically loads the bundled wooting_analog_sdk_dist.dll (or a legacy wrapper).
// 2. Falls back to native Windows HID analog stream (0xFF53 v2 / 0xFF54 v1) when the DLL is absent.
// 3. Keeps hardware profile writes fail-closed (official Wooting Analog SDK is read-only).
class WootingAdapter final : public DeviceAdapter {
public:
    WootingAdapter();
    explicit WootingAdapter(SdkApi injected_sdk, std::string transport_override = "wooting-analog-sdk");
    ~WootingAdapter() override;

    WootingAdapter(const WootingAdapter&) = delete;
    WootingAdapter& operator=(const WootingAdapter&) = delete;

    // Re-scans SDK and native HID devices. Safe to call from UI/controller thread.
    void refresh();

    // Returns current connection metadata and live WASD depths [0, 1].
    [[nodiscard]] LiveStatus live_status();

    // DeviceAdapter interface.
    std::vector<Device> enumerate() override;
    Status read_snapshot(const Device&, Snapshot& out) override;
    Status prepare(const Device&, const MovementProfile&, PreparedGroup& out) override;
    Status apply_volatile(const Device&, const PreparedGroup&, const Snapshot&, const Consent&) override;
    Status readback(const Device&, Readback& out) override;
    Status restore(const Device&, const Snapshot&) override;
    Status persist_new_slot(const Device&, const PreparedGroup&, const Snapshot&, const Consent&) override;
    Status persist_overwrite(const Device&, const PreparedGroup&, const Snapshot&, const Consent&) override;
    Status poll_analog(const Device&, std::span<InputSample> out, unsigned& written) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace av::calibration::wooting
