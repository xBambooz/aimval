#include "av/render/render_mt/frame_dependency.hpp"
#include <array>
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>
using namespace av::render_mt;
static void check(bool b) { if (!b) std::abort(); }
struct Snapshot { int value{42}; };
int main() {
    constexpr unsigned all = (1u << prep_count) - 1u;
    // Every mixed serial/worker combination, real concurrent dispatcher, and
    // dependency visibility at each join. No Windows or private assets.
    for (unsigned mask = 0; mask <= all; ++mask) {
        std::array<bool, prep_count> done{};
        auto input = std::make_shared<const Snapshot>();
        unsigned submissions = 0;
        const auto owner = std::this_thread::get_id();
        auto r = schedule_frame(7, input, mask, {}, [&](int k) {
            check(std::this_thread::get_id() == owner); return k == 7;
        }, [&](PrepNode n, const Snapshot& s, std::stop_token) {
            check(s.value == 42);
            if (n == PrepNode::tracers) check(done[prep_index(PrepNode::pose)]);
            if (n == PrepNode::packets)
                for (std::size_t i = 0; i < prep_index(n); ++i) check(done[i]);
            check(!done[prep_index(n)]);
            check((std::this_thread::get_id() != owner) == bool(mask & prep_bit(n)));
            done[prep_index(n)] = true; return true;
        }, [](std::span<const PrepNode> nodes, auto callback, std::stop_token) {
            std::vector<std::jthread> workers;
            for (auto node : nodes) workers.emplace_back([&, node] { callback(node); });
            workers.clear(); return true;
        }, [&](const Snapshot&) {
            check(std::this_thread::get_id() == owner);
            for (bool b : done) check(b);
            ++submissions;
        });
        check(r.status == ScheduleStatus::submitted && submissions == 1);
        check(r.completed_nodes == all && r.dispatched_nodes == mask && r.serial_nodes == (all ^ mask));
    }
    for (int scenario = 0; scenario < 5; ++scenario) {
        std::stop_source stop;
        bool current = scenario != 0;
        bool submitted = false;
        unsigned jobs = 0;
        auto input = std::make_shared<const Snapshot>();
        std::weak_ptr<const Snapshot> weak = input;
        auto r = schedule_frame(1, input, all, stop.get_token(),
            [&](int) { return current; },
            [&](PrepNode, const Snapshot&, std::stop_token) { ++jobs; return scenario != 3; },
            [&](std::span<const PrepNode> nodes, auto callback, std::stop_token) {
                input.reset(); check(!weak.expired());
                for (auto node : nodes) callback(node);
                if (scenario == 1) stop.request_stop();
                if (scenario == 2) current = false;
                return scenario != 4;
            }, [&](const Snapshot&) { submitted = true; });
        check(!submitted);
        check(r.status == (scenario == 0 ? ScheduleStatus::rejected :
            scenario == 3 ? ScheduleStatus::preparation_failed : ScheduleStatus::cancelled));
        check(jobs == (scenario == 0 ? 0u : 3u));
        if (scenario != 0) check(weak.expired());
    }
    std::cout << "frame dependency tests passed\n";
}
