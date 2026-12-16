#include "engine/calibration/device/device_safety.hpp"
#include <cstdlib>
#include <chrono>
#include <iostream>

using namespace av::calibration;
using namespace av::calibration::device;

#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::exit(1); } } while(false)

static FeatureCapability range() {
    FeatureCapability f;
    f.support = Support::supported;
    f.readable = f.writable = f.volatile_write = f.persistent_write = true;
    f.min_um = 100; f.max_um = 4000; f.step_um = 100;
    return f;
}
static Device fixture() {
    Device d; d.session_device_id = 7;
    auto& c = d.capabilities;
    c.vid = 1; c.pid = 2; c.firmware = "synthetic-v1"; c.transport = "mock";
    c.ap = c.rt_enable = c.rt_press = c.rt_release = c.continuous_rt = range();
    c.split_rt = c.rollback = c.separate_slot = Support::supported;
    c.opposing_key_features = ConflictState::clear;
    c.physical_wasd_mapping_verified = true;
    return d;
}
static MovementProfile candidate() {
    return {349,true,244,445,false};
}
static std::array<MovementProfile,4> original() {
    std::array<MovementProfile,4> a{};
    a.fill({500,true,300,500,true});
    a[0].ap_um = 600;
    a[3].rt_enabled = false; // preserve inactive fields exactly
    return a;
}
int main() {
    const auto d = fixture();
    const auto orig = original();
    Consent yes; yes.volatile_write = true;
    MemoryJournal journal;
    MockAdapter a(journal,11,d,orig);
    Snapshot s;
    CHECK(a.enumerate().size() == 1);
    CHECK(a.enumerate()[0].capabilities.mode != Mode::wooting_verified);
    CHECK(a.read_snapshot(d,s) == Status::ok);
    CHECK(s.original_keys == orig);
    PreparedGroup g;
    CHECK(a.prepare(d,candidate(),g) == Status::ok);
    CHECK(g.canonical.ap_um == 300 && g.canonical.rt_press_um == 200 &&
          g.canonical.rt_release_um == 400);
    CHECK(a.apply_volatile(d,g,s,{}) == Status::denied);
    CHECK(a.volatile_writes == 0 && a.flash_writes == 0);
    auto tampered = g; tampered.canonical.ap_um = 900;
    CHECK(a.apply_volatile(d,tampered,s,yes) == Status::invalid);
    journal.refuse_begin = true;
    CHECK(a.apply_volatile(d,g,s,yes) == Status::restore_required);
    CHECK(a.keys == orig && a.volatile_writes == 0);
    journal.refuse_begin = false;
    CHECK(a.apply_volatile(d,g,s,yes) == Status::ok);
    Readback rb;
    CHECK(a.readback(d,rb) == Status::ok && rb.matches(g.canonical));
    CHECK(a.flash_writes == 0 && journal.load().state == JournalState::pending);
    Snapshot bad;
    CHECK(a.read_snapshot(d,bad) == Status::restore_required);
    // A second candidate retains the exact original snapshot.
    auto off = candidate(); off.rt_enabled = false;
    PreparedGroup offg;
    CHECK(a.prepare(d,off,offg) == Status::ok);
    CHECK(a.apply_volatile(d,offg,s,yes) == Status::ok);
    CHECK(a.keys[0].rt_press_um == 200 && !offg.canonical.rt_press_um);
    CHECK(a.restore(d,s) == Status::ok && a.keys == orig);
    CHECK(a.restore(d,s) == Status::ok);
    CHECK(journal.load().state == JournalState::empty);
    for (auto fault : {MockAdapter::Fault::partial, MockAdapter::Fault::failure,
                       MockAdapter::Fault::delayed, MockAdapter::Fault::mismatch}) {
        a.next_fault = fault;
        CHECK(a.apply_volatile(d,g,s,yes) == Status::mismatch);
        CHECK(a.keys == orig && journal.load().state == JournalState::empty);
    }
    a.next_fault = MockAdapter::Fault::unplug;
    CHECK(a.apply_volatile(d,g,s,yes) == Status::restore_required);
    CHECK(a.enumerate().empty() && journal.load().state == JournalState::pending);
    CHECK(a.recover(d) == Status::restore_required);
    a.connected = true;
    CHECK(a.apply_volatile(d,g,s,yes) == Status::restore_required);
    auto other = d; other.session_device_id++;
    CHECK(a.recover(other) == Status::restore_required);
    a.hardware.capabilities.firmware = "synthetic-v2";
    CHECK(a.recover(a.hardware) == Status::restore_required);
    a.hardware.capabilities.firmware = d.capabilities.firmware;
    a.restore_failure = true;
    CHECK(a.recover(d) == Status::restore_required);
    a.restore_failure = false;
    CHECK(a.recover(d) == Status::ok && a.keys == orig);
    a.next_fault = MockAdapter::Fault::slot_conflict;
    CHECK(a.apply_volatile(d,g,s,yes) == Status::restore_required);
    CHECK(a.recover(d) == Status::restore_required);
    a.slot = *s.original_slot; // user resolves selected-slot conflict
    CHECK(a.recover(d) == Status::ok);
    CHECK(a.apply_volatile(d,g,s,yes) == Status::ok);
    const auto saved = journal.bytes;
    journal.bytes[0] = journal.bytes[0] == '0' ? '1' : '0';
    CHECK(a.recover(d) == Status::restore_required);
    journal.bytes = saved;
    a.unrelated = "external change";
    CHECK(a.recover(d) == Status::restore_required);
    a.unrelated = "unchanged-other-keys";
    journal.refuse_clear = true;
    CHECK(a.recover(d) == Status::restore_required && a.keys == orig);
    journal.refuse_clear = false;
    CHECK(a.recover(d) == Status::ok);
    // Capability flags are checked independently, not by model family.
    a.hardware.capabilities.rt_release.readable = false;
    CHECK(a.read_snapshot(d,bad) == Status::unavailable && !bad.complete);
    a.hardware.capabilities.rt_release.readable = true;
    a.hardware.capabilities.ap.volatile_write = false;
    CHECK(a.prepare(d,candidate(),g) == Status::invalid);
    a.hardware.capabilities.ap.volatile_write = true;
    a.hardware.capabilities.split_rt = Support::unsupported;
    CHECK(a.prepare(d,candidate(),g) == Status::invalid);
    a.hardware.capabilities.split_rt = Support::supported;
    a.hardware.capabilities.opposing_key_features = ConflictState::unknown;
    CHECK(a.prepare(d,candidate(),g) == Status::invalid);
    a.hardware.capabilities.opposing_key_features = ConflictState::active;
    CHECK(a.prepare(d,candidate(),g) == Status::invalid);
    a.hardware.capabilities.opposing_key_features = ConflictState::clear;
    a.hardware.capabilities.physical_wasd_mapping_verified = false;
    CHECK(a.prepare(d,candidate(),g) == Status::invalid);
    a.hardware.capabilities.physical_wasd_mapping_verified = true;
    CHECK(a.prepare(d,candidate(),g) == Status::ok);
    CHECK(a.persist_new_slot(d,g,s,yes) == Status::denied);
    CHECK(a.flash_writes == 0);
    yes.persistent_write = true;
    CHECK(a.persist_overwrite(d,g,s,yes) == Status::denied);
    CHECK(a.apply_volatile(d,g,s,yes) == Status::ok);
    CHECK(a.persist_new_slot(d,g,s,yes) == Status::invalid);
    CHECK(a.restore(d,s) == Status::ok);
    CHECK(a.persist_new_slot(d,g,s,yes) == Status::ok);
    CHECK(a.flash_writes == 1 && a.aimval_slot && a.keys == orig);
    CHECK(a.persist_new_slot(d,g,s,yes) == Status::denied);
    a.hardware.capabilities.separate_slot = Support::unsupported;
    CHECK(a.persist_overwrite(d,g,s,yes) == Status::denied);
    yes.explicit_overwrite = true;
    CHECK(a.persist_overwrite(d,g,s,yes) == Status::ok);
    CHECK(a.flash_writes == 2);
    CHECK(a.readback(d,rb) == Status::ok && rb.matches(g.canonical));
    ManualAdapter manual(d,true), fixed(d,false);
    CHECK(!fixed.report_original(orig,true,true));
    CHECK(!manual.report_original(orig,false,true));
    CHECK(manual.report_original(orig,true,true));
    CHECK(manual.evidence() == Evidence::manual_self_report);
    CHECK(manual.request_candidate(g.canonical));
    CHECK(!manual.restoration_confirmed());
    CHECK(!manual.confirm_candidate(orig));
    CHECK(manual.confirm_candidate(a.keys));
    CHECK(manual.readback(d,rb) == Status::unavailable && !rb.complete);
    CHECK(manual.apply_volatile(d,g,s,yes) == Status::denied);
    CHECK(manual.persist_new_slot(d,g,s,yes) == Status::denied);
    CHECK(manual.restore(d,s) == Status::restore_required);
    CHECK(!manual.confirm_restoration(a.keys));
    CHECK(manual.confirm_restoration(orig) && manual.restoration_confirmed());
    CHECK(manual.restore(d,s) == Status::unavailable); // not hardware verified
    // Re-open file journal and recover from the exact record across instances.
    // A private directory is created exclusively; never remove pre-existing data.
    auto root = std::filesystem::temp_directory_path() / ("aimval-calibration-device-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    CHECK(std::filesystem::create_directory(root));
    FileJournal file(root);
    RecoveryRecord record{99,d,s};
    CHECK(file.begin(record));
    CHECK(!file.begin(record));
    FileJournal reopened(root);
    const auto loaded = reopened.load();
    CHECK(loaded.record && equal_record(*loaded.record,record));
    CHECK(!reopened.clear({98,d,s}));
    CHECK(reopened.clear(record));
    CHECK(reopened.load().state == JournalState::empty);
    // Slotless devices (original_slot absent) must round-trip through the journal.
    auto slotless_snap = s; slotless_snap.original_slot.reset();
    RecoveryRecord slotless{100,d,slotless_snap};
    CHECK(reopened.begin(slotless));
    const auto loaded_slotless = reopened.load();
    CHECK(loaded_slotless.record && equal_record(*loaded_slotless.record,slotless) &&
          !loaded_slotless.record->original.original_slot);
    CHECK(reopened.clear(slotless));
    CHECK(reopened.load().state == JournalState::empty);
    CHECK(std::filesystem::remove(root));
    std::cout << "synthetic calibration device tests passed\n";
}
