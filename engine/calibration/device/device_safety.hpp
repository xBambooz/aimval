#pragma once
// AimVal MIT; original implementation. No HID access or vendor commands.
#include <av/core/calibration_contracts.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace av::calibration::device {
inline bool same_identity(const Device& a, const Device& b) {
    return a.session_device_id == b.session_device_id &&
        a.capabilities.vid == b.capabilities.vid &&
        a.capabilities.pid == b.capabilities.pid &&
        a.capabilities.firmware == b.capabilities.firmware &&
        a.capabilities.transport == b.capabilities.transport;
}
inline bool same_snapshot(const Snapshot& a, const Snapshot& b) {
    return a.complete && b.complete && a.original_slot == b.original_slot &&
        a.local_recovery_token == b.local_recovery_token &&
        a.local_integrity_hash == b.local_integrity_hash && a.original_keys == b.original_keys;
}
inline bool snapshot_field(const FeatureCapability& f, bool present) {
    if (f.support == Support::unsupported) return !present;
    return f.support == Support::supported && f.readable && present;
}
inline bool complete_keys(const DeviceCapabilities& c, const std::array<MovementProfile,4>& keys) {
    for (const auto& k : keys) {
        if (!k.ap_um || !k.rt_enabled ||
            !snapshot_field(c.ap,bool(k.ap_um)) ||
            !snapshot_field(c.rt_enable,bool(k.rt_enabled)) ||
            !snapshot_field(c.rt_press,bool(k.rt_press_um)) ||
            !snapshot_field(c.rt_release,bool(k.rt_release_um)) ||
            !snapshot_field(c.continuous_rt,bool(k.continuous_rt))) return false;
    }
    return true;
}
inline bool permits(const FeatureCapability& f, bool persistent) {
    return f.support == Support::supported && f.readable && f.writable &&
        (persistent ? f.persistent_write : f.volatile_write);
}
inline std::optional<Micrometers> quantize(std::optional<Micrometers> v,
                                         const FeatureCapability& f) {
    if (!v || !f.min_um || !f.max_um || !f.step_um || *f.step_um <= 0 ||
        *f.min_um < 0 || *f.max_um < *f.min_um || *v < *f.min_um || *v > *f.max_um)
        return {};
    const auto offset = std::int64_t(*v) - *f.min_um;
    const auto step = std::int64_t(*f.step_um);
    auto n = offset / step;
    if (offset % step > step / 2 && (n + 1) * step + *f.min_um <= *f.max_um) ++n;
    return static_cast<Micrometers>(n * step + *f.min_um);
}
// Positive evidence only. Reject a candidate if any active field is unknown,
// or if split RT is not supported and the common effective values differ.
inline PreparedGroup prepare_group(const DeviceCapabilities& c, MovementProfile p,
                                   bool persistent = false) {
    PreparedGroup out{p, effective_profile(p), false};
    auto& q = out.canonical;
    if (c.version != schema_version || !c.physical_wasd_mapping_verified ||
        c.opposing_key_features != ConflictState::clear ||
        c.rollback != Support::supported || !q.rt_enabled ||
        !permits(c.ap, persistent) || !permits(c.rt_enable, persistent)) return out;
    q.ap_um = quantize(q.ap_um, c.ap);
    if (!q.ap_um) return out;
    if (*q.rt_enabled) {
        if (c.split_rt == Support::unknown || !permits(c.rt_press, persistent) ||
            !permits(c.rt_release, persistent)) return out;
        q.rt_press_um = quantize(q.rt_press_um, c.rt_press);
        q.rt_release_um = quantize(q.rt_release_um, c.rt_release);
        if (!q.rt_press_um || !q.rt_release_um ||
            (c.split_rt == Support::unsupported && q.rt_press_um != q.rt_release_um))
            return out;
        if (c.continuous_rt.support == Support::supported) {
            if (!q.continuous_rt || !permits(c.continuous_rt, persistent)) return out;
        } else if (c.continuous_rt.support != Support::unsupported || q.continuous_rt) {
            return out;
        }
    }
    out.valid = true;
    return out;
}
struct RecoveryRecord {
    std::uint64_t session{};
    Device identity;
    Snapshot original;
};
// Local-only corruption checksum, not authentication. Never export the record.
inline std::uint64_t checksum(std::string_view bytes) {
    std::uint64_t h = 14695981039346656037ull;
    for (unsigned char ch : bytes) { h ^= ch; h *= 1099511628211ull; }
    return h;
}
template<class T> inline void put(std::ostream& o, const std::optional<T>& v) {
    o << bool(v) << ' ' << (v ? *v : T{}) << ' ';
}
template<class T> inline bool get(std::istream& i, std::optional<T>& v) {
    int present{}; T value{};
    if (!(i >> present >> value) || (present != 0 && present != 1)) return false;
    if (present) v = value; else v.reset();
    return true;
}
inline std::string encode(const RecoveryRecord& r) {
    std::ostringstream o;
    const auto& d = r.identity;
    const auto& s = r.original;
    o << "AVCAL1 " << r.session << ' ' << d.session_device_id << ' '
      << d.capabilities.vid << ' ' << d.capabilities.pid << ' '
      << std::quoted(d.capabilities.firmware) << ' ' << std::quoted(d.capabilities.transport) << ' '
      << std::quoted(s.local_recovery_token) << ' ' << std::quoted(s.local_integrity_hash) << ' ';
    put(o, s.original_slot);
    o << s.complete << ' ';
    for (const auto& k : s.original_keys) {
        put(o,k.ap_um); put(o,k.rt_enabled); put(o,k.rt_press_um);
        put(o,k.rt_release_um); put(o,k.continuous_rt);
    }
    const auto body = o.str();
    return std::to_string(checksum(body)) + "\n" + body;
}
inline std::optional<RecoveryRecord> decode(const std::string& data) {
    if (data.size() > 16384) return {};
    const auto eol = data.find('\n');
    if (eol == std::string::npos) return {};
    const auto body = data.substr(eol + 1);
    if (data.substr(0,eol) != std::to_string(checksum(body))) return {};
    std::istringstream i(body);
    RecoveryRecord r;
    auto& d = r.identity; auto& s = r.original;
    std::string version;
    if (!(i >> version >> r.session >> d.session_device_id >>
          d.capabilities.vid >> d.capabilities.pid >>
          std::quoted(d.capabilities.firmware) >> std::quoted(d.capabilities.transport) >>
          std::quoted(s.local_recovery_token) >> std::quoted(s.local_integrity_hash)) ||
        version != "AVCAL1" || !get(i,s.original_slot) || !(i >> s.complete) ||
        !r.session || !d.session_device_id || d.capabilities.firmware.empty() ||
        d.capabilities.transport.empty() || !s.complete || !s.original_slot ||
        s.local_recovery_token.empty() || s.local_integrity_hash.empty()) return {};
    for (auto& k : s.original_keys) {
        if (!get(i,k.ap_um) || !get(i,k.rt_enabled) || !get(i,k.rt_press_um) ||
            !get(i,k.rt_release_um) || !get(i,k.continuous_rt) ||
            !k.ap_um || !k.rt_enabled) return {};
    }
    i >> std::ws;
    if (!i.eof()) return {};
    return r;
}
enum class JournalState { empty, pending, corrupt };
struct JournalRead { JournalState state{JournalState::corrupt}; std::optional<RecoveryRecord> record; };
struct Journal {
    virtual ~Journal() = default;
    virtual JournalRead load() = 0;
    virtual bool begin(const RecoveryRecord&) = 0;
    virtual bool clear(const RecoveryRecord&) = 0;
};
inline bool equal_record(const RecoveryRecord& a, const RecoveryRecord& b) {
    return a.session == b.session && same_identity(a.identity,b.identity) &&
        same_snapshot(a.original,b.original);
}
// Synthetic/portable staging journal. Caller must supply a private, exclusive
// session directory. Atomic no-replace publication by hard link; unsupported
// filesystems fail closed. No claim of power-loss durability (native fsync,
// directory flush, ACL/reparse and process lock verification belong to 05/11).
class FileJournal final : public Journal {
    std::filesystem::path root_;
    static constexpr auto pending = "pending.avcal";
    static constexpr auto staging = "staging.avcal";
public:
    explicit FileJournal(std::filesystem::path root) : root_(std::move(root)) {}
    JournalRead load() override {
        try {
            if (!std::filesystem::is_directory(root_)) return {};
            const auto p = root_ / pending;
            if (!std::filesystem::exists(p))
                return std::filesystem::exists(root_ / staging) ? JournalRead{} :
                    JournalRead{JournalState::empty,{}};
            if (!std::filesystem::is_regular_file(p) ||
                std::filesystem::file_size(p) > 16384) return {};
            std::ifstream in(p, std::ios::binary);
            if (!in) return {};
            std::ostringstream buf; buf << in.rdbuf();
            if (in.bad() || buf.bad()) return {};
            auto record = decode(buf.str());
            if (!record) return {};
            return {JournalState::pending,std::move(record)};
        } catch (...) { return {}; }
    }
    bool begin(const RecoveryRecord& r) override {
        try {
            if (load().state != JournalState::empty) return false;
            const auto bytes = encode(r);
            if (!decode(bytes)) return false;
            const auto work = root_ / staging;
            if (!std::filesystem::create_directory(work)) return false;
            const auto tmp = work / "record";
            {
                std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                out << bytes; out.flush(); out.close();
                if (!out) return false;
            }
            std::filesystem::create_hard_link(tmp,root_ / pending);
            std::filesystem::remove(tmp);
            std::filesystem::remove(work);
            const auto check = load();
            return check.record && equal_record(*check.record,r);
        } catch (...) { return false; }
    }
    bool clear(const RecoveryRecord& r) override {
        try {
            const auto check = load();
            if (!check.record || !equal_record(*check.record,r)) return false;
            if (std::filesystem::exists(root_ / staging)) {
                const auto work = root_ / staging;
                if (std::filesystem::is_symlink(work) || !std::filesystem::is_directory(work)) return false;
                std::filesystem::remove(work / "record");
                if (!std::filesystem::remove(work)) return false;
            }
            return std::filesystem::remove(root_ / pending);
        } catch (...) { return false; }
    }
};
class MemoryJournal final : public Journal {
public:
    std::string bytes;
    bool refuse_begin{}, refuse_clear{};
    JournalRead load() override {
        if (bytes.empty()) return {JournalState::empty,{}};
        auto r = decode(bytes);
        return r ? JournalRead{JournalState::pending,std::move(r)} : JournalRead{};
    }
    bool begin(const RecoveryRecord& r) override {
        if (refuse_begin || !bytes.empty()) return false;
        auto b = encode(r);
        if (!decode(b)) return false;
        bytes = std::move(b); return true;
    }
    bool clear(const RecoveryRecord& r) override {
        const auto x = load();
        if (refuse_clear || !x.record || !equal_record(*x.record,r)) return false;
        bytes.clear(); return true;
    }
};
// In-memory synthetic device: no real keyboard is ever enumerated or written.
// All calls are serialized on the controller thread, never the gameplay thread.
class MockAdapter final : public DeviceAdapter {
public:
    enum class Fault { none, delayed, partial, failure, mismatch, unplug, slot_conflict };
    Device hardware;
    std::array<MovementProfile,4> keys;
    unsigned slot{0};
    std::string unrelated{"unchanged-other-keys"};
    std::string recovery_token{"synthetic-device-1"};
    bool connected{true};
    Fault next_fault{Fault::none};
    bool restore_failure{};
    unsigned volatile_writes{}, flash_writes{};
    std::optional<std::array<MovementProfile,4>> aimval_slot;
private:
    Journal& journal_;
    std::uint64_t session_;
    bool transaction_active_{};
    std::optional<std::array<MovementProfile,4>> expected_keys_;
    bool identity(const Device& d) const { return same_identity(d,hardware); }
    Snapshot current() const {
        return {recovery_token,slot,std::to_string(checksum(unrelated)),keys,complete_keys(hardware.capabilities,keys)};
    }
    bool intact(const Snapshot& s) const {
        return s.complete && s.original_slot == slot &&
            s.local_recovery_token == recovery_token &&
            s.local_integrity_hash == std::to_string(checksum(unrelated));
    }
    Status fail_and_restore(const Device& d, const Snapshot& s, Status reason) {
        transaction_active_ = false;
        expected_keys_.reset();
        return restore(d,s) == Status::ok ? reason : Status::restore_required;
    }
    bool can_begin(const Device& d, const Snapshot& s) {
        const auto j = journal_.load();
        if (j.state == JournalState::pending)
            return transaction_active_ && expected_keys_ && keys == *expected_keys_ &&
                j.record && j.record->session == session_ &&
                same_identity(j.record->identity,d) && same_snapshot(j.record->original,s) &&
                intact(s);
        if (j.state != JournalState::empty || !same_snapshot(current(),s)) return false;
        transaction_active_ = journal_.begin({session_,d,s});
        if (transaction_active_) expected_keys_ = keys;
        return transaction_active_;
    }
    bool check_group(const PreparedGroup& g, bool persist) const {
        const auto p = prepare_group(hardware.capabilities,g.requested,persist);
        return g.valid && p.valid && p.canonical == g.canonical;
    }
    Status persist(const Device& d, const PreparedGroup& g, const Snapshot& s,
                   const Consent& consent, bool new_slot) {
        if (!connected) return Status::disconnected;
        if (!identity(d) || !consent.persistent_write ||
            (!new_slot && !consent.explicit_overwrite) ||
            (new_slot && (hardware.capabilities.separate_slot != Support::supported || aimval_slot)) ||
            (!new_slot && hardware.capabilities.separate_slot != Support::unsupported))
            return Status::denied;
        if (!check_group(g,true) || !same_snapshot(current(),s) ||
            journal_.load().state != JournalState::empty) return Status::invalid;
        if (!can_begin(d,s)) return Status::restore_required;
        if (next_fault != Fault::none) {
            const auto fault = std::exchange(next_fault,Fault::none);
            if (fault == Fault::unplug) connected = false;
            return fail_and_restore(d,s,Status::mismatch);
        }
        auto candidate = keys;
        for (auto& k : candidate) apply_active(k,g.canonical);
        if (new_slot) aimval_slot = candidate; else keys = candidate;
        ++flash_writes;
        // Synthetic synchronous write/readback. An outstanding journal blocks
        // activation on storage failure. Native 05 must use a separate durable
        // final-apply state machine for partially-created persistent slots.
        transaction_active_ = false;
        expected_keys_.reset();
        if (!journal_.clear({session_,d,s})) {
            if (new_slot) aimval_slot.reset();
            else keys = s.original_keys;
            return Status::restore_required;
        }
        return Status::ok;
    }
    static void apply_active(MovementProfile& k, const MovementProfile& q) {
        k.ap_um = q.ap_um; k.rt_enabled = q.rt_enabled;
        if (q.rt_enabled == true) {
            k.rt_press_um = q.rt_press_um; k.rt_release_um = q.rt_release_um;
            if (q.continuous_rt) k.continuous_rt = q.continuous_rt;
        }
    }
public:
    MockAdapter(Journal& journal, std::uint64_t session, Device d,
                std::array<MovementProfile,4> original)
        : hardware(std::move(d)), keys(std::move(original)), journal_(journal), session_(session) {
        hardware.capabilities.provenance = "synthetic/mock only";
        hardware.capabilities.mode = Mode::benchmark_only;
    }
    std::vector<Device> enumerate() override {
        return connected ? std::vector<Device>{hardware} : std::vector<Device>{};
    }
    Status read_snapshot(const Device& d, Snapshot& s) override {
        s = {};
        if (!connected) return Status::disconnected;
        if (!identity(d)) return Status::invalid;
        if (journal_.load().state != JournalState::empty) return Status::restore_required;
        s = current(); return s.complete ? Status::ok : Status::unavailable;
    }
    Status prepare(const Device& d, const MovementProfile& p, PreparedGroup& g) override {
        g = {};
        if (!connected) return Status::disconnected;
        if (!identity(d)) return Status::invalid;
        g = prepare_group(hardware.capabilities,p);
        return g.valid ? Status::ok : Status::invalid;
    }
    Status apply_volatile(const Device& d, const PreparedGroup& g, const Snapshot& s,
                          const Consent& consent) override {
        if (!connected) {
            transaction_active_ = false; expected_keys_.reset();
            return Status::disconnected;
        }
        if (!identity(d) || !consent.volatile_write) return Status::denied;
        if (!check_group(g,false)) return Status::invalid;
        if (!can_begin(d,s)) {
            transaction_active_ = false;
            expected_keys_.reset();
            return Status::restore_required;
        }
        const auto fault = std::exchange(next_fault,Fault::none);
        if (fault == Fault::failure || fault == Fault::delayed)
            return fail_and_restore(d,s,Status::mismatch);
        if (fault == Fault::slot_conflict) {
            ++slot; transaction_active_ = false; expected_keys_.reset();
            return Status::restore_required;
        }
        for (std::size_t n=0;n<keys.size();++n) {
            apply_active(keys[n],g.canonical);
            ++volatile_writes;
            if (n == 0 && fault == Fault::unplug) {
                connected = false; transaction_active_ = false; expected_keys_.reset();
                return Status::restore_required;
            }
            if (n == 0 && fault == Fault::partial)
                return fail_and_restore(d,s,Status::mismatch);
        }
        if (fault == Fault::mismatch) keys[0].ap_um.reset();
        Readback rb;
        if (readback(d,rb) != Status::ok || !rb.matches(g.canonical) || !intact(s))
            return fail_and_restore(d,s,Status::mismatch);
        expected_keys_ = keys;
        return Status::ok;
    }
    Status readback(const Device& d, Readback& r) override {
        r = {};
        if (!connected) return Status::disconnected;
        if (!identity(d)) return Status::invalid;
        r.keys = keys; r.complete = complete_keys(hardware.capabilities,keys);
        return r.complete ? Status::ok : Status::unavailable;
    }
    Status restore(const Device& d, const Snapshot& s) override {
        transaction_active_ = false;
        expected_keys_.reset();
        if (!connected || !identity(d) || restore_failure) return Status::restore_required;
        const auto j = journal_.load();
        if (j.state == JournalState::empty)
            return same_snapshot(current(),s) ? Status::ok : Status::restore_required;
        if (!j.record || !complete_keys(hardware.capabilities,s.original_keys) ||
            !same_identity(j.record->identity,d) ||
            !same_snapshot(j.record->original,s) || !intact(s)) return Status::restore_required;
        keys = s.original_keys;
        if (!same_snapshot(current(),s) || !journal_.clear(*j.record))
            return Status::restore_required;
        return Status::ok;
    }
    Status recover(const Device& d) {
        const auto j = journal_.load();
        if (j.state == JournalState::empty) return Status::ok;
        if (!j.record) return Status::restore_required;
        return restore(d,j.record->original);
    }
    Status persist_new_slot(const Device& d,const PreparedGroup& g,const Snapshot& s,
                            const Consent& c) override { return persist(d,g,s,c,true); }
    Status persist_overwrite(const Device& d,const PreparedGroup& g,const Snapshot& s,
                             const Consent& c) override { return persist(d,g,s,c,false); }
    Status poll_analog(const Device&,std::span<InputSample>,unsigned& written) override {
        written = 0; return Status::unavailable;
    }
};
// Manual reports are intentionally separate from verified DeviceAdapter
// snapshot/readback. Agent 06 presents these instructions in vendor UI flow.
class ManualAdapter final : public DeviceAdapter {
    Device device_;
    std::optional<std::array<MovementProfile,4>> original_;
    std::optional<MovementProfile> pending_;
    bool restoration_confirmed_{};
public:
    explicit ManualAdapter(Device device, bool adjustable) : device_(std::move(device)) {
        device_.capabilities.mode = adjustable ? Mode::manual : Mode::benchmark_only;
        device_.capabilities.provenance = "manual self-report, not hardware verified";
        device_.capabilities.analog_read = Support::unsupported;
        for (auto* f : {&device_.capabilities.ap,&device_.capabilities.rt_enable,
                        &device_.capabilities.rt_press,&device_.capabilities.rt_release,
                        &device_.capabilities.continuous_rt}) {
            f->readable = f->writable = f->volatile_write = f->persistent_write = false;
        }
    }
    std::vector<Device> enumerate() override { return {device_}; }
    bool report_original(std::array<MovementProfile,4> original, bool conflict_clear,
                         bool mapping_confirmed) {
        if (device_.capabilities.mode != Mode::manual || original_ ||
            !conflict_clear || !mapping_confirmed) return false;
        for (const auto& k : original) if (!k.ap_um || !k.rt_enabled) return false;
        original_ = original; restoration_confirmed_ = true; return true;
    }
    bool request_candidate(MovementProfile p) {
        if (!original_ || pending_ || device_.capabilities.mode != Mode::manual ||
            !p.ap_um || *p.ap_um < 0 || !p.rt_enabled) return false;
        p = effective_profile(p);
        if (*p.rt_enabled && (!p.rt_press_um || !p.rt_release_um ||
            *p.rt_press_um < 0 || *p.rt_release_um < 0)) return false;
        pending_ = p; restoration_confirmed_ = false; return true;
    }
    bool confirm_candidate(const std::array<MovementProfile,4>& values) {
        if (!pending_) return false;
        for (const auto& k : values) if (effective_profile(k) != *pending_) return false;
        pending_.reset(); return true;
    }
    bool confirm_restoration(const std::array<MovementProfile,4>& values) {
        if (!original_ || values != *original_) return false;
        pending_.reset(); restoration_confirmed_ = true; return true;
    }
    [[nodiscard]] bool restoration_confirmed() const { return restoration_confirmed_; }
    [[nodiscard]] Evidence evidence() const { return Evidence::manual_self_report; }
    [[nodiscard]] const std::optional<MovementProfile>& requested() const { return pending_; }
    Status read_snapshot(const Device&,Snapshot& s) override { s={}; return Status::unavailable; }
    Status prepare(const Device&,const MovementProfile&,PreparedGroup& g) override { g={}; return Status::unavailable; }
    Status apply_volatile(const Device&,const PreparedGroup&,const Snapshot&,const Consent&) override { return Status::denied; }
    Status readback(const Device&,Readback& r) override { r={}; return Status::unavailable; }
    Status restore(const Device&,const Snapshot&) override { return restoration_confirmed_ ? Status::unavailable : Status::restore_required; }
    Status persist_new_slot(const Device&,const PreparedGroup&,const Snapshot&,const Consent&) override { return Status::denied; }
    Status persist_overwrite(const Device&,const PreparedGroup&,const Snapshot&,const Consent&) override { return Status::denied; }
    Status poll_analog(const Device&,std::span<InputSample>,unsigned& n) override { n=0; return Status::unavailable; }
};
} // namespace av::calibration::device
