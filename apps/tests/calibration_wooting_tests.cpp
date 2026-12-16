// Synthetic semantic fixtures only; no HID/SDK calls.
#include "../../engine/calibration/wooting/wooting_gate.hpp"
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
    return 0;
}
