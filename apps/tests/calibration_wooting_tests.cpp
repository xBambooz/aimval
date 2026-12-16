// Synthetic semantic fixtures plus Wooting SDK/HID adapter tests.
#include "../../engine/calibration/wooting/wooting_adapter.hpp"
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
using namespace av::calibration;
namespace w = av::calibration::wooting;
namespace d = av::calibration::device;
static void check(bool ok, const char* what) {
    if (!ok) {std::cerr << what << '\n'; std::exit(1);}
}
int main() {
    Device board;
    board.session_device_id=42;
    auto& c=board.capabilities;
    c.vid=1; c.pid=2; c.firmware="synthetic"; c.transport="fixture";
    c.physical_wasd_mapping_verified=true; c.opposing_key_features=ConflictState::clear;
    c.split_rt=Support::supported; c.rollback=Support::supported;
    c.separate_slot=Support::supported;
    FeatureCapability distance{Support::supported,true,true,true,true,100,4000,100};
    FeatureCapability flag{Support::supported,true,true,true,true,{},{},{}};
    c.ap=c.rt_press=c.rt_release=distance; c.rt_enable=c.continuous_rt=flag;
    const MovementProfile base{1000,true,300,400,false};
    w::ProfileObservation profile;
    profile.active_slot=0; profile.base=base; profile.complete_profile=true;
    profile.complete_override_table=true; profile.physical_wasd=true;
    profile.conflicts=ConflictState::clear; profile.unrelated_digest="fixture-other-fields";
    profile.recovery_token="fixture-device";
    profile.overrides[1].ap_um=1200;
    profile.overrides[2].rt_enabled=false;
    profile.overrides[3].continuous_rt=true;
    const auto original=w::observed_snapshot(profile,c);
    check(original && original->original_keys[1].ap_um==1200 &&
          original->original_keys[2].rt_enabled==false &&
          original->original_keys[3].continuous_rt==true,"override resolution");
    auto bad=profile; bad.complete_override_table=false;
    check(!w::observed_snapshot(bad,c),"incomplete override table");
    bad=profile; bad.conflicts=ConflictState::unknown;
    check(!w::observed_snapshot(bad,c),"unknown opposing feature state");
    bad=profile; bad.physical_wasd=false;
    check(!w::observed_snapshot(bad,c),"mapping unknown");
    auto off=d::prepare_group(c,{500,false,{}, {}, {}});
    auto on=d::prepare_group(c,{500,true,200,300,true});
    auto continuous_off=d::prepare_group(c,{500,true,200,300,false});
    check(off.valid && on.valid && continuous_off.valid,"RT modes");
    auto linked=c; linked.split_rt=Support::unsupported;
    check(!d::prepare_group(linked,on.requested).valid &&
        d::prepare_group(linked,{500,true,200,200,true}).valid,"linked RT");
    auto actual=*original;
    for(auto& k:actual.original_keys){k.ap_um=500;k.rt_enabled=false;}
    check(w::group_verified(*original,actual,off,c),"RT off retains inactive fields");
    actual.original_keys[0].rt_press_um=100;
    check(!w::group_verified(*original,actual,off,c),"inactive field mutation");
    actual=*original; for(auto& k:actual.original_keys)k=on.canonical;
    check(w::group_verified(*original,actual,on,c),"all four split settings");
    for(auto& k:actual.original_keys)k=continuous_off.canonical;
    check(w::group_verified(*original,actual,continuous_off,c),"continuous off");
    actual.original_keys[3].ap_um=600;
    check(!w::group_verified(*original,actual,continuous_off,c),"one key mismatch");
    actual=*original;for(auto& k:actual.original_keys)k=on.canonical;
    actual.local_integrity_hash="changed";
    check(!w::group_verified(*original,actual,on,c),"unrelated change");
    actual.local_integrity_hash=original->local_integrity_hash;actual.original_slot=1;
    check(!w::group_verified(*original,actual,on,c),"slot mismatch");
    for(auto model:w::priority) {
        check(!w::configuration_allowed({model,1,2,"synthetic","fixture"}),"allowlist must be empty");
    }
    check(!w::normalized(-1) && !w::normalized(1.1f) &&
        !w::normalized(std::numeric_limits<float>::quiet_NaN()) &&
        w::normalized(0)==0 && w::normalized(1)==1,"normalized SDK values");
    w::GatedAdapter gate; Snapshot ignored; PreparedGroup prepared; Readback rb;
    Consent consent; consent.volatile_write=true; consent.persistent_write=true;
    consent.explicit_overwrite=true; consent.local_capture=true;
    unsigned count=123;
    check(gate.enumerate().empty() && gate.read_snapshot(board,ignored)==Status::unavailable &&
        gate.prepare(board,on.requested,prepared)==Status::unavailable &&
        gate.apply_volatile(board,on,*original,consent)==Status::denied &&
        gate.persist_new_slot(board,on,*original,consent)==Status::denied &&
        gate.persist_overwrite(board,on,*original,consent)==Status::denied &&
        gate.readback(board,rb)==Status::unavailable &&
        gate.poll_analog(board,{},count)==Status::unavailable && count==0,"hard native gate");
    // Agent 03 mock + journal exercise, not Wooting transport validation.
    d::MemoryJournal journal;
    d::MockAdapter mock(journal,1,board,original->original_keys);
    Snapshot backup; check(mock.read_snapshot(board,backup)==Status::ok,"mock backup");
    check(mock.apply_volatile(board,on,backup,Consent{})==Status::denied &&
        mock.volatile_writes==0,"no consent");
    check(mock.apply_volatile(board,on,backup,consent)==Status::ok,"mock four keys");
    check(mock.restore(board,backup)==Status::ok && mock.keys==original->original_keys,"asymmetric restore");
    mock.next_fault=d::MockAdapter::Fault::mismatch;
    check(mock.apply_volatile(board,on,backup,consent)==Status::mismatch &&
        mock.keys==original->original_keys,"mismatch rollback");
    mock.next_fault=d::MockAdapter::Fault::unplug;
    check(mock.apply_volatile(board,on,backup,consent)==Status::restore_required &&
        journal.load().state==d::JournalState::pending,"unplug journal");
    // Simulate process restart with same synthetic identity, changed keys.
    d::MockAdapter restarted(journal,2,board,mock.keys);
    check(restarted.apply_volatile(board,on,backup,consent)==Status::restore_required,"pending journal blocks");
    check(restarted.recover(board)==Status::ok && restarted.keys==original->original_keys,"mock crash recovery");
    check(restarted.flash_writes==0 && mock.flash_writes==0,"no flash writes");
    check(restarted.persist_new_slot(board,on,backup,consent)==Status::ok &&
        restarted.aimval_slot.has_value() && restarted.keys==original->original_keys,"mock separate slot");

    // Wooting model classification and HID v2 (0xFF53) / v1 (0xFF54) report decoding.
    check(w::classify_model(0x31E3, 0x1322) == w::Model::he60_plus, "60HE+ classification");
    check(w::classify_model(0x31E3, 0x1310) == w::Model::original_60he, "60HE classification");
    check(w::classify_model(0x31E3, 0x1400) == w::Model::he80, "80HE classification");
    check(w::classify_model(0x1234, 0x1322) == w::Model::unknown, "non-Wooting VID");
    check(w::format_bcd_version(0x0250) == "v2.50 (bcd 0250)", "bcd format");

    // 65-byte Windows HID analog v2 report (Report ID 0 + 4-byte records).
    std::array<std::uint8_t, 65> v2_report{};
    // Record 0: W (0x1A), standard namespace (packed bits 2..5 == 0), 10-bit pressure = 1023 (0xFF << 2 | 0x03).
    v2_report[1 + 0] = 0x11;
    v2_report[1 + 1] = 0x1A;
    v2_report[1 + 2] = 0xC0; // low 2 bits = 3 in bits 6..7, namespace = 0
    v2_report[1 + 3] = 0xFF;
    // Record 1: A (0x04), 10-bit pressure = 512 (0x80 << 2 | 0x00).
    v2_report[1 + 4] = 0x20;
    v2_report[1 + 5] = 0x04;
    v2_report[1 + 6] = 0x00;
    v2_report[1 + 7] = 0x80;
    // Record 2: non-standard namespace ((packed >> 2) & 0x0F != 0) must be ignored.
    v2_report[1 + 8] = 0x22;
    v2_report[1 + 9] = 0x07;
    v2_report[1 + 10] = 0x04; // namespace 1
    v2_report[1 + 11] = 0xFF;
    std::array<float, 4> decoded{};
    check(w::decode_analog_v2_report(v2_report, decoded), "v2 decode ok");
    check(std::fabs(decoded[0] - 1.0f) < 1e-4f, "v2 W full depth");
    check(std::fabs(decoded[1] - (512.0f / 1023.0f)) < 1e-4f, "v2 A half depth");
    check(decoded[2] == 0.0f && decoded[3] == 0.0f, "v2 ignores released S and non-HID D");

    // 49-byte Windows HID analog v1 report (Report ID 0 + 3-byte records).
    std::array<std::uint8_t, 49> v1_report{};
    v1_report[1 + 0] = 0x00;
    v1_report[1 + 1] = 0x16; // S
    v1_report[1 + 2] = 255;
    v1_report[1 + 3] = 0x00;
    v1_report[1 + 4] = 0x07; // D
    v1_report[1 + 5] = 128;
    check(w::decode_analog_v1_report(v1_report, decoded), "v1 decode ok");
    check(decoded[0] == 0.0f && decoded[1] == 0.0f &&
          std::fabs(decoded[2] - 1.0f) < 1e-4f &&
          std::fabs(decoded[3] - (128.0f / 255.0f)) < 1e-4f, "v1 S/D depths");

    // Injected Wooting Analog SDK C FFI test (verifies SDK path without DLL installed).
    static bool sdk_inited = false;
    static w::SdkKeycodeType sdk_mode = w::SdkKeycodeType::VirtualKey;
    static char sdk_mfg[] = "Wooting";
    static char sdk_name[] = "Wooting 60HE+";
    static w::SdkDeviceInfoFFI sdk_dev{0x31E3, 0x1322, sdk_mfg, sdk_name, 777, w::SdkDeviceType::Keyboard};
    w::SdkApi fake_sdk;
    fake_sdk.initialise = []() -> int { sdk_inited = true; return 1; };
    fake_sdk.uninitialise = []() -> int { sdk_inited = false; return 1; };
    fake_sdk.is_initialised = []() -> bool { return sdk_inited; };
    fake_sdk.set_keycode_mode = [](w::SdkKeycodeType m) -> int { sdk_mode = m; return 1; };
    fake_sdk.get_connected_devices_info = [](w::SdkDeviceInfoFFI** buf, unsigned int len) -> int {
        if (len == 0) return 0;
        buf[0] = &sdk_dev;
        return 1;
    };
    fake_sdk.read_full_buffer_device = [](std::uint16_t* codes, float* vals, unsigned int len, w::SdkDeviceId id) -> int {
        if (id != 777 || len < 2) return -1;
        codes[0] = 0x1A; vals[0] = 0.75f; // W
        codes[1] = 0x07; vals[1] = 0.25f; // D
        return 2;
    };
    {
        w::WootingAdapter adapter(fake_sdk);
        check(sdk_inited && sdk_mode == w::SdkKeycodeType::HID, "sdk init and HID keycode mode");
        const auto devs = adapter.enumerate();
        check(devs.size() == 1 && devs[0].session_device_id == 777 &&
              devs[0].capabilities.vid == 0x31E3 && devs[0].capabilities.pid == 0x1322 &&
              devs[0].capabilities.analog_read == Support::supported &&
              devs[0].capabilities.mode == Mode::manual, "sdk enumerate");
        std::array<InputSample, 4> samples{};
        unsigned written = 0;
        check(adapter.poll_analog(devs[0], samples, written) == Status::ok && written == 4, "sdk poll_analog");
        check(samples[0].key == Key::w && samples[0].normalized_depth && std::fabs(*samples[0].normalized_depth - 0.75) < 1e-4, "sdk W sample");
        check(samples[3].key == Key::d && samples[3].normalized_depth && std::fabs(*samples[3].normalized_depth - 0.25) < 1e-4, "sdk D sample");
        check(adapter.apply_volatile(devs[0], on, *original, consent) == Status::denied, "sdk writes stay fail-closed");
        const auto st = adapter.live_status();
        check(st.connected && st.sdk_dll_loaded && st.device_name == "Wooting 60HE+" &&
              std::fabs(st.wasd_depth[0] - 0.75f) < 1e-4f, "sdk live_status");
    }
    check(!sdk_inited, "sdk uninitialised on destruction");
    return 0;
}
