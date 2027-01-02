#include "wooting_adapter.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>
#ifdef DeviceCapabilities
#undef DeviceCapabilities
#endif
#else
#include <cerrno>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#endif

namespace av::calibration::wooting {

namespace {

TimeNs monotonic_now_ns() noexcept {
#ifdef _WIN32
    static LARGE_INTEGER freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    if (freq.QuadPart <= 0) return 0;
    const auto whole = static_cast<std::uint64_t>(now.QuadPart / freq.QuadPart);
    const auto rem = static_cast<std::uint64_t>(now.QuadPart % freq.QuadPart);
    return whole * 1000000000ull + (rem * 1000000000ull) / static_cast<std::uint64_t>(freq.QuadPart);
#else
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<TimeNs>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
#endif
}

std::uint32_t float_to_bits(float v) noexcept {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

float bits_to_float(std::uint32_t bits) noexcept {
    float v = 0.f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}

Action action_for_index(std::size_t idx) noexcept {
    constexpr std::array<Action, 4> kActions{
        Action::forward, Action::left, Action::backward, Action::right
    };
    return idx < kActions.size() ? kActions[idx] : Action::unbound;
}

#ifdef _WIN32
std::string wide_to_utf8(const wchar_t* wstr) {
    if (!wstr || !*wstr) return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<std::size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring get_env_wide(const wchar_t* name) {
    const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (!needed) return {};
    std::wstring buf(needed, L'\0');
    const DWORD written = GetEnvironmentVariableW(name, buf.data(), needed);
    if (!written || written >= needed) return {};
    buf.resize(written);
    return buf;
}

std::wstring get_exe_dir_wide() {
    std::wstring buf(MAX_PATH, L'\0');
    DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (!len) return {};
    buf.resize(len);
    const auto slash = buf.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring{} : buf.substr(0, slash);
}

HMODULE try_load_wooting_sdk_dll() {
    std::vector<std::wstring> candidates;
    if (auto env_path = get_env_wide(L"AIMVAL_WOOTING_SDK_DLL"); !env_path.empty()) {
        candidates.push_back(std::move(env_path));
    }
    // The bundled SDK 0.9 distributable comes first; it delegates to a newer system install.
    // The older wrapper names stay as fallbacks for installs from before 0.9.
    if (auto exe_dir = get_exe_dir_wide(); !exe_dir.empty()) {
        candidates.push_back(exe_dir + L"\\wooting_analog_sdk_dist.dll");
        candidates.push_back(exe_dir + L"\\wooting_analog_wrapper.dll");
    }
    if (auto pf = get_env_wide(L"ProgramFiles"); !pf.empty()) {
        candidates.push_back(pf + L"\\wooting-analog-sdk\\wooting_analog_wrapper.dll");
        candidates.push_back(pf + L"\\Wootility\\wooting_analog_wrapper.dll");
    }
    if (auto lad = get_env_wide(L"LOCALAPPDATA"); !lad.empty()) {
        candidates.push_back(lad + L"\\Wooting\\wooting_analog_wrapper.dll");
        candidates.push_back(lad + L"\\Programs\\wooting-analog-sdk\\wooting_analog_wrapper.dll");
    }
    candidates.push_back(L"wooting_analog_wrapper.dll");

    for (const auto& path : candidates) {
        if (HMODULE mod = LoadLibraryW(path.c_str())) {
            return mod;
        }
    }
    return nullptr;
}

template <class Fn>
void load_proc(HMODULE mod, const char* name, Fn& out) {
    out = reinterpret_cast<Fn>(GetProcAddress(mod, name));
}
#else
void* try_load_wooting_sdk() {
    std::vector<std::string> candidates;
    if (const char* path = std::getenv("AIMVAL_WOOTING_SDK_LIB"); path && *path) {
        candidates.emplace_back(path);
    }
    std::error_code error;
    const auto exe = std::filesystem::read_symlink("/proc/self/exe", error);
    if (!error) {
        candidates.push_back((exe.parent_path() / "libwooting_analog_sdk_dist.so").string());
    }
    candidates.emplace_back("libwooting_analog_sdk_dist.so");
    candidates.emplace_back("libwooting_analog_wrapper.so");
    for (const auto& path : candidates) {
        if (void* lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL)) return lib;
    }
    return nullptr;
}

template <class Fn>
void load_proc(void* lib, const char* name, Fn& out) {
    out = reinterpret_cast<Fn>(dlsym(lib, name));
}

// The first usage page in a HID report descriptor.
std::uint16_t first_usage_page(std::span<const std::uint8_t> desc) {
    for (std::size_t pos = 0; pos < desc.size();) {
        const std::uint8_t prefix = desc[pos];
        if (prefix == 0xFE) {
            if (pos + 1 >= desc.size()) break;
            pos += 3u + desc[pos + 1];
            continue;
        }
        const std::size_t size = (prefix & 3u) == 3u ? 4u : (prefix & 3u);
        if (pos + 1 + size > desc.size()) break;
        if ((prefix & 0xFCu) == 0x04u) {
            std::uint16_t page = size ? desc[pos + 1] : 0;
            if (size > 1) page |= static_cast<std::uint16_t>(desc[pos + 2] << 8u);
            return page;
        }
        pos += 1 + size;
    }
    return 0;
}

std::string read_line(const std::filesystem::path& path) {
    std::ifstream file(path);
    std::string line;
    std::getline(file, line);
    return line;
}
#endif

} // namespace

Model classify_model(std::uint16_t vid, std::uint16_t pid) noexcept {
    if (vid != kWootingVid) return Model::unknown;
    if (pid >= 0x1310 && pid <= 0x131F) return Model::original_60he;
    if (pid >= 0x1320 && pid <= 0x132F) return Model::he60_plus;
    if (pid >= 0x1330 && pid <= 0x133F) return Model::he60_v2;
    if (pid >= 0x1400 && pid <= 0x14FF) return Model::he80;
    return Model::unknown;
}

std::string_view model_display_name(Model m) noexcept {
    switch (m) {
        case Model::original_60he: return "Wooting 60HE";
        case Model::he60_plus: return "Wooting 60HE+";
        case Model::he80: return "Wooting 80HE";
        case Model::he60_v2: return "Wooting 60HE v2";
        default: return "Wooting Keyboard";
    }
}

std::string format_bcd_version(std::uint16_t bcd) {
    const unsigned major = ((bcd >> 12) & 0x0Fu) * 10u + ((bcd >> 8) & 0x0Fu);
    const unsigned minor = ((bcd >> 4) & 0x0Fu) * 10u + (bcd & 0x0Fu);
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "v%u.%02u (bcd %04X)", major, minor, static_cast<unsigned>(bcd));
    return buf;
}

std::optional<std::size_t> wasd_index_from_hid(std::uint16_t hid_code) noexcept {
    for (std::size_t i = 0; i < movement_keys.size(); ++i) {
        if (static_cast<std::uint16_t>(movement_keys[i]) == hid_code) return i;
    }
    return std::nullopt;
}

bool decode_analog_v2_report(std::span<const std::uint8_t> report,
                             std::array<float, 4>& wasd_out) noexcept {
    std::size_t offset = 0;
    if (report.size() == 65) {
        offset = 1; // Windows HID ReadFile prepends the 1-byte Report ID.
    } else if (report.size() != 64) {
        return false;
    }
    wasd_out.fill(0.f);
    for (std::size_t pos = offset; pos + 4 <= report.size(); pos += 4) {
        const std::uint8_t key_code = report[pos + 1];
        const std::uint8_t packed = report[pos + 2];
        const std::uint8_t value_byte = report[pos + 3];
        if (key_code == 0 && packed == 0 && value_byte == 0) continue;
        // Standard USB HID usage namespace is (packed >> 2) & 0x0F == 0.
        if (((packed >> 2) & 0x0Fu) != 0u) continue;
        if (auto idx = wasd_index_from_hid(key_code)) {
            const unsigned raw10 = (static_cast<unsigned>(value_byte) << 2u) |
                                   ((static_cast<unsigned>(packed) >> 6u) & 0x03u);
            wasd_out[*idx] = std::clamp(static_cast<float>(raw10) / 1023.0f, 0.0f, 1.0f);
        }
    }
    return true;
}

bool decode_analog_v1_report(std::span<const std::uint8_t> report,
                             std::array<float, 4>& wasd_out) noexcept {
    std::size_t offset = 0;
    if (report.size() == 49) {
        offset = 1; // Windows HID ReadFile prepends the 1-byte Report ID.
    } else if (report.size() != 48) {
        return false;
    }
    wasd_out.fill(0.f);
    for (std::size_t pos = offset; pos + 3 <= report.size(); pos += 3) {
        const std::uint8_t key_code = report[pos + 1];
        const std::uint8_t pressure = report[pos + 2];
        if (key_code == 0 && pressure == 0) continue;
        if (auto idx = wasd_index_from_hid(key_code)) {
            wasd_out[*idx] = std::clamp(static_cast<float>(pressure) / 255.0f, 0.0f, 1.0f);
        }
    }
    return true;
}

DeviceCapabilities make_wooting_capabilities(
    std::uint16_t vid, std::uint16_t pid, std::string firmware,
    std::string transport, std::string provenance,
    std::optional<unsigned> measured_hz) {
    DeviceCapabilities caps;
    caps.vid = vid;
    caps.pid = pid;
    caps.firmware = std::move(firmware);
    caps.transport = std::move(transport);
    caps.provenance = std::move(provenance);
    // Official Wooting Analog SDK and HID 0xFF53/0xFF54 are read-only analog streams.
    // Profile AP/RT edits stay in guided manual mode (Wootility) with live analog readback.
    caps.mode = Mode::manual;
    caps.analog_read = Support::supported;
    caps.split_rt = Support::supported;
    caps.separate_slot = Support::unknown;
    caps.rollback = Support::unsupported;
    caps.opposing_key_features = ConflictState::unknown;
    caps.physical_wasd_mapping_verified = false;
    caps.measured_report_hz = measured_hz;
    caps.ap = FeatureCapability{Support::supported, false, false, false, false, 100, 4000, 100};
    caps.rt_enable = FeatureCapability{Support::supported, false, false, false, false, {}, {}, {}};
    caps.rt_press = FeatureCapability{Support::supported, false, false, false, false, 150, 2350, 50};
    caps.rt_release = FeatureCapability{Support::supported, false, false, false, false, 150, 2350, 50};
    caps.continuous_rt = FeatureCapability{Support::supported, false, false, false, false, {}, {}, {}};
    return caps;
}

struct WootingAdapter::Impl {
    std::mutex mutex;
    bool injected_mode{};
    bool sdk_dll_loaded{};
    bool sdk_initialised{};
    SdkApi sdk{};
    std::string sdk_transport{"wooting-analog-sdk"};

#ifdef _WIN32
    HMODULE sdk_module{nullptr};
    HANDLE hid_handle{INVALID_HANDLE_VALUE};
    HANDLE hid_stop_event{nullptr};
    std::thread hid_thread;
    std::uint16_t hid_input_report_len{};
    std::uint16_t hid_usage_page{};
#else
    void* sdk_module{nullptr};
    int hid_fd{-1};
    int hid_stop_fd{-1};
    std::thread hid_thread;
    std::uint16_t hid_usage_page{};
#endif

    bool connected{};
    bool using_sdk{};
    std::uint64_t session_device_id{};
    SdkDeviceId sdk_device_id{};
    Model model{Model::unknown};
    std::uint16_t vid{};
    std::uint16_t pid{};
    std::string device_name;
    std::string manufacturer;
    std::string firmware;
    std::string backend{"None"};
    std::string transport;
    std::string provenance;

    std::array<std::atomic<std::uint32_t>, 4> hid_wasd_bits{};
    std::atomic<std::uint64_t> hid_packets{0};
    std::atomic<TimeNs> hid_first_ns{0};
    std::atomic<TimeNs> hid_last_ns{0};
    std::atomic<std::uint64_t> sequence{1};

    Impl() {
        for (auto& b : hid_wasd_bits) b.store(0, std::memory_order_relaxed);
    }

    ~Impl() {
        stop_hid_locked();
        unload_sdk_locked();
    }

    void stop_hid_locked() {
#ifdef _WIN32
        if (hid_stop_event) {
            SetEvent(hid_stop_event);
        }
        if (hid_handle != INVALID_HANDLE_VALUE) {
            CancelIoEx(hid_handle, nullptr);
        }
        if (hid_thread.joinable()) {
            hid_thread.join();
        }
        if (hid_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(hid_handle);
            hid_handle = INVALID_HANDLE_VALUE;
        }
        if (hid_stop_event) {
            CloseHandle(hid_stop_event);
            hid_stop_event = nullptr;
        }
        hid_input_report_len = 0;
        hid_usage_page = 0;
#else
        if (hid_stop_fd >= 0) eventfd_write(hid_stop_fd, 1);
        if (hid_thread.joinable()) hid_thread.join();
        if (hid_fd >= 0) close(hid_fd);
        if (hid_stop_fd >= 0) close(hid_stop_fd);
        hid_fd = -1;
        hid_stop_fd = -1;
        hid_usage_page = 0;
#endif
        for (auto& b : hid_wasd_bits) b.store(0, std::memory_order_relaxed);
        hid_packets.store(0, std::memory_order_relaxed);
        hid_first_ns.store(0, std::memory_order_relaxed);
        hid_last_ns.store(0, std::memory_order_relaxed);
    }

    void unload_sdk_locked() {
        if (sdk_initialised && sdk.uninitialise) {
            sdk.uninitialise();
        }
        sdk_initialised = false;
#ifdef _WIN32
        if (!injected_mode && sdk_module) {
            FreeLibrary(sdk_module);
            sdk_module = nullptr;
            sdk = {};
            sdk_dll_loaded = false;
        }
#else
        if (!injected_mode && sdk_module) {
            dlclose(sdk_module);
            sdk_module = nullptr;
            sdk = {};
            sdk_dll_loaded = false;
        }
#endif
    }

    bool ensure_sdk_loaded_locked() {
        if (injected_mode) {
            if (!sdk.valid()) return false;
            if (!sdk_initialised) {
                const int rc = sdk.initialise();
                if (rc < 0) return false;
                sdk_initialised = true;
                if (sdk.set_keycode_mode) {
                    sdk.set_keycode_mode(SdkKeycodeType::HID);
                }
            }
            return true;
        }
        if (!sdk_module) {
#ifdef _WIN32
            sdk_module = try_load_wooting_sdk_dll();
#else
            sdk_module = try_load_wooting_sdk();
#endif
            if (!sdk_module) return false;
            load_proc(sdk_module, "wooting_analog_initialise", sdk.initialise);
            load_proc(sdk_module, "wooting_analog_uninitialise", sdk.uninitialise);
            load_proc(sdk_module, "wooting_analog_is_initialised", sdk.is_initialised);
            load_proc(sdk_module, "wooting_analog_set_keycode_mode", sdk.set_keycode_mode);
            load_proc(sdk_module, "wooting_analog_get_connected_devices_info", sdk.get_connected_devices_info);
            load_proc(sdk_module, "wooting_analog_read_analog", sdk.read_analog);
            load_proc(sdk_module, "wooting_analog_read_analog_device", sdk.read_analog_device);
            load_proc(sdk_module, "wooting_analog_read_full_buffer", sdk.read_full_buffer);
            load_proc(sdk_module, "wooting_analog_read_full_buffer_device", sdk.read_full_buffer_device);
            if (!sdk.valid()) {
#ifdef _WIN32
                FreeLibrary(sdk_module);
#else
                dlclose(sdk_module);
#endif
                sdk_module = nullptr;
                sdk = {};
                return false;
            }
            sdk_dll_loaded = true;
        }
        if (!sdk_initialised) {
            const int rc = sdk.initialise();
            if (rc < 0) return false;
            sdk_initialised = true;
            if (sdk.set_keycode_mode) {
                sdk.set_keycode_mode(SdkKeycodeType::HID);
            }
        }
        return true;
    }

    bool probe_sdk_locked() {
        if (!ensure_sdk_loaded_locked()) return false;
        std::array<SdkDeviceInfoFFI*, 16> infos{};
        const int count = sdk.get_connected_devices_info(infos.data(), static_cast<unsigned int>(infos.size()));
        if (count <= 0) return false;

        const SdkDeviceInfoFFI* chosen = nullptr;
        for (int i = 0; i < count; ++i) {
            if (!infos[i]) continue;
            if (infos[i]->vendor_id == kWootingVid) {
                chosen = infos[i];
                break;
            }
            if (!chosen) chosen = infos[i];
        }
        if (!chosen) return false;

        stop_hid_locked();
        connected = true;
        using_sdk = true;
        vid = chosen->vendor_id;
        pid = chosen->product_id;
        model = classify_model(vid, pid);
        sdk_device_id = chosen->device_id;
        session_device_id = chosen->device_id ? chosen->device_id
                                              : ((static_cast<std::uint64_t>(vid) << 16u) | pid);
        manufacturer = chosen->manufacturer_name ? chosen->manufacturer_name : "Wooting";
        device_name = (chosen->device_name && *chosen->device_name)
                          ? chosen->device_name
                          : std::string(model_display_name(model));
        firmware = "sdk-managed";
        backend = "Wooting Analog SDK";
        transport = sdk_transport;
        provenance = "wooting-analog-sdk";
        return true;
    }

    bool probe_hid_locked() {
#ifdef _WIN32
        if (injected_mode) return false;
        stop_hid_locked();

        GUID hid_guid{};
        HidD_GetHidGuid(&hid_guid);
        HDEVINFO dev_info = SetupDiGetClassDevsW(
            &hid_guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (dev_info == INVALID_HANDLE_VALUE) return false;

        struct Candidate {
            std::wstring path;
            std::uint16_t vid{};
            std::uint16_t pid{};
            std::uint16_t version{};
            std::uint16_t usage_page{};
            std::uint16_t input_len{};
            std::string product;
            std::string manufacturer;
        };
        std::optional<Candidate> best;

        SP_DEVICE_INTERFACE_DATA if_data{};
        if_data.cbSize = sizeof(if_data);
        for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(dev_info, nullptr, &hid_guid, idx, &if_data); ++idx) {
            DWORD needed = 0;
            SetupDiGetDeviceInterfaceDetailW(dev_info, &if_data, nullptr, 0, &needed, nullptr);
            if (!needed) continue;
            std::vector<std::uint8_t> detail_buf(needed);
            auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(detail_buf.data());
            detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            if (!SetupDiGetDeviceInterfaceDetailW(dev_info, &if_data, detail, needed, nullptr, nullptr)) {
                continue;
            }

            HANDLE h = CreateFileW(
                detail->DevicePath, GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                h = CreateFileW(
                    detail->DevicePath, 0,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                    OPEN_EXISTING, 0, nullptr);
            }
            if (h == INVALID_HANDLE_VALUE) continue;

            HIDD_ATTRIBUTES attrs{};
            attrs.Size = sizeof(attrs);
            if (HidD_GetAttributes(h, &attrs) && attrs.VendorID == kWootingVid) {
                PHIDP_PREPARSED_DATA preparsed = nullptr;
                if (HidD_GetPreparsedData(h, &preparsed) && preparsed) {
                    HIDP_CAPS caps{};
                    if (HidP_GetCaps(preparsed, &caps) == HIDP_STATUS_SUCCESS) {
                        const std::uint16_t page = static_cast<std::uint16_t>(caps.UsagePage & 0xFFFFu);
                        if (page == kUsagePageAnalogV2 || page == kUsagePageAnalogV1) {
                            const bool prefer = !best ||
                                                (page == kUsagePageAnalogV2 && best->usage_page != kUsagePageAnalogV2);
                            if (prefer) {
                                Candidate c;
                                c.path = detail->DevicePath;
                                c.vid = attrs.VendorID;
                                c.pid = attrs.ProductID;
                                c.version = attrs.VersionNumber;
                                c.usage_page = page;
                                c.input_len = caps.InputReportByteLength;
                                wchar_t wbuf[128]{};
                                if (HidD_GetProductString(h, wbuf, sizeof(wbuf))) {
                                    c.product = wide_to_utf8(wbuf);
                                }
                                std::memset(wbuf, 0, sizeof(wbuf));
                                if (HidD_GetManufacturerString(h, wbuf, sizeof(wbuf))) {
                                    c.manufacturer = wide_to_utf8(wbuf);
                                }
                                best = std::move(c);
                            }
                        }
                    }
                    HidD_FreePreparsedData(preparsed);
                }
            }
            CloseHandle(h);
        }
        SetupDiDestroyDeviceInfoList(dev_info);

        if (!best) return false;

        HANDLE reader_handle = CreateFileW(
            best->path.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
            OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (reader_handle == INVALID_HANDLE_VALUE) return false;

        HANDLE stop_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!stop_ev) {
            CloseHandle(reader_handle);
            return false;
        }

        hid_handle = reader_handle;
        hid_stop_event = stop_ev;
        hid_usage_page = best->usage_page;
        hid_input_report_len = best->input_len ? best->input_len
                                               : (best->usage_page == kUsagePageAnalogV2 ? 65 : 49);

        connected = true;
        using_sdk = false;
        vid = best->vid;
        pid = best->pid;
        model = classify_model(vid, pid);
        session_device_id = (static_cast<std::uint64_t>(vid) << 16u) | pid;
        manufacturer = best->manufacturer.empty() ? "Wooting" : best->manufacturer;
        device_name = best->product.empty() ? std::string(model_display_name(model)) : best->product;
        firmware = format_bcd_version(best->version);
        if (hid_usage_page == kUsagePageAnalogV2) {
            backend = "Windows HID Analog v2 (0xFF53)";
            transport = "win-hid-0xff53";
            provenance = "win-hid-analog-v2";
        } else {
            backend = "Windows HID Analog v1 (0xFF54)";
            transport = "win-hid-0xff54";
            provenance = "win-hid-analog-v1";
        }

        hid_thread = std::thread([this] { run_hid_reader(); });
        return true;
#else
        if (injected_mode) return false;
        stop_hid_locked();

        namespace fs = std::filesystem;
        struct Candidate {
            fs::path node;
            fs::path usb;
            std::uint16_t pid{};
            std::uint16_t usage_page{};
        };
        std::optional<Candidate> best;
        std::error_code error;
        for (fs::directory_iterator it("/sys/class/hidraw", error), end; !error && it != end; it.increment(error)) {
            const fs::path dir = it->path() / "device";
            std::ifstream uevent(dir / "uevent");
            unsigned bus = 0, vendor = 0, product = 0;
            for (std::string line; std::getline(uevent, line);) {
                if (std::sscanf(line.c_str(), "HID_ID=%x:%x:%x", &bus, &vendor, &product) == 3) break;
            }
            if (vendor != kWootingVid) continue;
            std::ifstream file(dir / "report_descriptor", std::ios::binary);
            const std::vector<std::uint8_t> desc{std::istreambuf_iterator<char>(file), {}};
            const std::uint16_t page = first_usage_page(desc);
            if (page != kUsagePageAnalogV2 && page != kUsagePageAnalogV1) continue;
            if (best && (page != kUsagePageAnalogV2 || best->usage_page == kUsagePageAnalogV2)) continue;
            std::error_code ignored;
            best = Candidate{fs::path("/dev") / it->path().filename(), fs::canonical(dir, ignored) / "../..",
                             static_cast<std::uint16_t>(product), page};
        }
        if (!best) return false;

        hid_fd = open(best->node.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (hid_fd < 0) return false;
        hid_stop_fd = eventfd(0, EFD_CLOEXEC);
        if (hid_stop_fd < 0) {
            close(hid_fd);
            hid_fd = -1;
            return false;
        }

        connected = true;
        using_sdk = false;
        vid = kWootingVid;
        pid = best->pid;
        hid_usage_page = best->usage_page;
        model = classify_model(vid, pid);
        session_device_id = (static_cast<std::uint64_t>(vid) << 16u) | pid;
        manufacturer = read_line(best->usb / "manufacturer");
        if (manufacturer.empty()) manufacturer = "Wooting";
        device_name = read_line(best->usb / "product");
        if (device_name.empty()) device_name = model_display_name(model);
        firmware = format_bcd_version(static_cast<std::uint16_t>(
            std::strtoul(read_line(best->usb / "bcdDevice").c_str(), nullptr, 16)));
        if (hid_usage_page == kUsagePageAnalogV2) {
            backend = "hidraw Analog v2 (0xFF53)";
            transport = "hidraw-0xff53";
            provenance = "hidraw-analog-v2";
        } else {
            backend = "hidraw Analog v1 (0xFF54)";
            transport = "hidraw-0xff54";
            provenance = "hidraw-analog-v1";
        }
        hid_thread = std::thread([this] { run_hid_reader(); });
        return true;
#endif
    }

    void store_report(std::span<const std::uint8_t> report) {
        std::array<float, 4> depths{};
        const bool decoded = (hid_usage_page == kUsagePageAnalogV2)
                                 ? decode_analog_v2_report(report, depths)
                                 : decode_analog_v1_report(report, depths);
        if (!decoded) return;
        for (std::size_t i = 0; i < 4; ++i) {
            hid_wasd_bits[i].store(float_to_bits(depths[i]), std::memory_order_relaxed);
        }
        const TimeNs now = monotonic_now_ns();
        TimeNs expected = 0;
        hid_first_ns.compare_exchange_strong(expected, now, std::memory_order_relaxed);
        hid_last_ns.store(now, std::memory_order_relaxed);
        hid_packets.fetch_add(1, std::memory_order_relaxed);
    }

#ifdef _WIN32
    void run_hid_reader() {
        HANDLE io_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!io_event) return;
        std::vector<std::uint8_t> buf(std::max<std::size_t>(hid_input_report_len, 65), 0);
        const HANDLE waits[2] = {hid_stop_event, io_event};

        while (true) {
            ResetEvent(io_event);
            OVERLAPPED ov{};
            ov.hEvent = io_event;
            DWORD bytes_read = 0;
            BOOL ok = ReadFile(hid_handle, buf.data(), static_cast<DWORD>(buf.size()), &bytes_read, &ov);
            if (!ok) {
                const DWORD err = GetLastError();
                if (err != ERROR_IO_PENDING) break;
                const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0) {
                    CancelIoEx(hid_handle, &ov);
                    break;
                }
                if (w != WAIT_OBJECT_0 + 1) break;
                if (!GetOverlappedResult(hid_handle, &ov, &bytes_read, FALSE)) break;
            }
            if (bytes_read == 0) continue;

            store_report({buf.data(), bytes_read});
        }
        CloseHandle(io_event);
    }
#else
    void run_hid_reader() {
        std::array<std::uint8_t, 256> buf{};
        pollfd fds[2] = {{hid_stop_fd, POLLIN, 0}, {hid_fd, POLLIN, 0}};
        while (true) {
            if (poll(fds, 2, -1) < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (fds[0].revents) break;
            if (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) break;
            const ssize_t size = read(hid_fd, buf.data(), buf.size());
            if (size > 0) {
                store_report({buf.data(), static_cast<std::size_t>(size)});
            } else if (size < 0 && errno != EAGAIN && errno != EINTR) {
                break;
            }
        }
    }
#endif

    void refresh_locked() {
        if (probe_sdk_locked()) return;
        if (probe_hid_locked()) return;
        stop_hid_locked();
        connected = false;
        using_sdk = false;
        session_device_id = 0;
        sdk_device_id = 0;
        model = Model::unknown;
        vid = 0;
        pid = 0;
        device_name.clear();
        manufacturer.clear();
        firmware.clear();
        backend = "None";
        transport.clear();
        provenance.clear();
    }

    std::optional<unsigned> compute_measured_hz_locked() const noexcept {
        if (using_sdk) return std::nullopt;
        const auto count = hid_packets.load(std::memory_order_relaxed);
        const auto first = hid_first_ns.load(std::memory_order_relaxed);
        const auto last = hid_last_ns.load(std::memory_order_relaxed);
        if (count < 4 || last <= first) return std::nullopt;
        const double secs = static_cast<double>(last - first) / 1e9;
        if (secs < 0.05) return std::nullopt;
        return static_cast<unsigned>(std::lround(static_cast<double>(count - 1) / secs));
    }

    bool read_wasd_locked(std::array<float, 4>& out) {
        out.fill(0.f);
        if (!connected) return false;
        if (using_sdk) {
            if (sdk.read_full_buffer_device || sdk.read_full_buffer) {
                std::array<std::uint16_t, 32> codes{};
                std::array<float, 32> values{};
                const int n = sdk.read_full_buffer_device
                                  ? sdk.read_full_buffer_device(codes.data(), values.data(),
                                                                static_cast<unsigned>(codes.size()),
                                                                sdk_device_id)
                                  : sdk.read_full_buffer(codes.data(), values.data(),
                                                         static_cast<unsigned>(codes.size()));
                if (n < 0) return false;
                for (int i = 0; i < n && i < static_cast<int>(codes.size()); ++i) {
                    if (auto idx = wasd_index_from_hid(codes[static_cast<std::size_t>(i)])) {
                        if (auto v = normalized(values[static_cast<std::size_t>(i)])) {
                            out[*idx] = static_cast<float>(*v);
                        }
                    }
                }
                return true;
            }
            for (std::size_t i = 0; i < movement_keys.size(); ++i) {
                const auto code = static_cast<std::uint16_t>(movement_keys[i]);
                const float raw = sdk.read_analog_device
                                      ? sdk.read_analog_device(code, sdk_device_id)
                                      : sdk.read_analog(code);
                if (raw < 0.f) return false;
                if (auto v = normalized(raw)) {
                    out[i] = static_cast<float>(*v);
                }
            }
            return true;
        }
        for (std::size_t i = 0; i < 4; ++i) {
            out[i] = bits_to_float(hid_wasd_bits[i].load(std::memory_order_relaxed));
        }
        return true;
    }
};

WootingAdapter::WootingAdapter() : impl_(std::make_unique<Impl>()) {
    refresh();
}

WootingAdapter::WootingAdapter(SdkApi injected_sdk, std::string transport_override)
    : impl_(std::make_unique<Impl>()) {
    impl_->injected_mode = true;
    impl_->sdk = injected_sdk;
    impl_->sdk_dll_loaded = injected_sdk.valid();
    impl_->sdk_transport = std::move(transport_override);
    refresh();
}

WootingAdapter::~WootingAdapter() = default;

void WootingAdapter::refresh() {
    std::lock_guard lock(impl_->mutex);
    impl_->refresh_locked();
}

LiveStatus WootingAdapter::live_status() {
    std::lock_guard lock(impl_->mutex);
    LiveStatus st;
    st.connected = impl_->connected;
    st.sdk_dll_loaded = impl_->sdk_dll_loaded;
    st.model = impl_->model;
    st.vid = impl_->vid;
    st.pid = impl_->pid;
    st.device_name = impl_->device_name;
    st.manufacturer = impl_->manufacturer;
    st.firmware = impl_->firmware;
    st.backend = impl_->backend;
    st.transport = impl_->transport;
    st.packet_count = impl_->hid_packets.load(std::memory_order_relaxed);
    st.measured_hz = impl_->compute_measured_hz_locked();
    if (impl_->connected) {
        impl_->read_wasd_locked(st.wasd_depth);
    }
    return st;
}

std::vector<Device> WootingAdapter::enumerate() {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->connected) {
        impl_->refresh_locked();
    }
    if (!impl_->connected) return {};
    Device dev;
    dev.session_device_id = impl_->session_device_id;
    dev.capabilities = make_wooting_capabilities(
        impl_->vid, impl_->pid, impl_->firmware, impl_->transport,
        impl_->provenance, impl_->compute_measured_hz_locked());
    return {dev};
}

Status WootingAdapter::read_snapshot(const Device&, Snapshot& out) {
    out = {};
    return Status::unavailable;
}

Status WootingAdapter::prepare(const Device& dev, const MovementProfile& profile, PreparedGroup& out) {
    out = device::prepare_group(dev.capabilities, profile, false);
    return out.valid ? Status::ok : Status::unavailable;
}

Status WootingAdapter::apply_volatile(const Device&, const PreparedGroup&, const Snapshot&, const Consent&) {
    return Status::denied;
}

Status WootingAdapter::readback(const Device&, Readback& out) {
    out = {};
    return Status::unavailable;
}

Status WootingAdapter::restore(const Device&, const Snapshot&) {
    return Status::restore_required;
}

Status WootingAdapter::persist_new_slot(const Device&, const PreparedGroup&, const Snapshot&, const Consent&) {
    return Status::denied;
}

Status WootingAdapter::persist_overwrite(const Device&, const PreparedGroup&, const Snapshot&, const Consent&) {
    return Status::denied;
}

Status WootingAdapter::poll_analog(const Device& dev, std::span<InputSample> out, unsigned& written) {
    written = 0;
    std::lock_guard lock(impl_->mutex);
    if (!impl_->connected || dev.session_device_id != impl_->session_device_id) {
        return Status::disconnected;
    }
    if (out.size() < movement_keys.size()) {
        return Status::invalid;
    }
    std::array<float, 4> depths{};
    if (!impl_->read_wasd_locked(depths)) {
        return Status::disconnected;
    }
    const TimeNs now = monotonic_now_ns();
    for (std::size_t i = 0; i < movement_keys.size(); ++i) {
        InputSample s;
        s.arrival_ns = now;
        s.session_device_id = impl_->session_device_id;
        s.sequence = impl_->sequence.fetch_add(1, std::memory_order_relaxed);
        s.key = movement_keys[i];
        s.action = action_for_index(i);
        s.depth_kind = DepthKind::normalized;
        s.normalized_depth = static_cast<double>(depths[i]);
        s.measured_depth_um = static_cast<Micrometers>(std::lround(depths[i] * static_cast<float>(kDefaultTravelUm)));
        s.calibration_provenance = impl_->provenance;
        s.missing = false;
        out[i] = std::move(s);
    }
    written = static_cast<unsigned>(movement_keys.size());
    return Status::ok;
}

} // namespace av::calibration::wooting
