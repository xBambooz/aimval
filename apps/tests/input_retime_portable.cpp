#include "av/input/retime_sample.hpp"
#include <cassert>
#include <iostream>
#include <string_view>

namespace {
struct Fixture {
    av::MouseRetimer retimer;
    av::InputSample sample;
    std::uint64_t sequence{};
    void motion(std::int64_t dx, std::int64_t dy) {
        av::InputEvent e;
        e.dx = dx; e.dy = dy; e.sequence = sequence++; e.qpc = 10;
        sample.dx += dx; sample.dy += dy; sample.events.push_back(e);
    }
    void edge(unsigned key, bool down) {
        av::InputEvent e;
        e.kind = av::InputEvent::Kind::key;
        e.key = key; e.down = down; e.sequence = sequence++; e.qpc = 20;
        sample.edges.push_back({key, down, 20}); sample.events.push_back(e);
    }
    void finish(double time) {
        av::detail::retime_sample(sample, retimer, time, sequence, [] { return std::int64_t{30}; });
    }
    void next() { sample = {}; }
    void exact(std::int64_t dx, std::int64_t dy) const {
        assert(sample.dx == dx && sample.dy == dy);
        std::int64_t sum_x = 0, sum_y = 0;
        for (std::size_t i=0; i<sample.events.size(); ++i) {
            const auto& e = sample.events[i];
            if (i) assert(sample.events[i-1].sequence < e.sequence);
            sum_x += e.dx; sum_y += e.dy;
        }
        assert(sum_x == dx && sum_y == dy);
    }
    void action(unsigned key, bool down, std::int64_t before) const {
        std::int64_t sum = 0;
        for (const auto& e : sample.events) {
            if (e.kind == av::InputEvent::Kind::key && e.key == key && e.down == down) {
                assert(e.qpc == 20 && sum == before); return;
            }
            sum += e.dx;
        }
        assert(false && "missing action");
    }
};

void action_boundaries() {
    for (unsigned key : {1u, unsigned('X'), 5u}) {
        for (bool down : {true,false}) {
            Fixture f;
            f.retimer.set_enabled(true); f.motion(13,-7); f.finish(1000); f.exact(0,0);
            f.next(); f.motion(40,-8); f.edge(key,down); f.motion(90,16); f.finish(1001);
            f.exact(143,1); f.action(key,down,53);
            assert(f.sample.events.size() == 4);
            assert(f.sample.events.back().dx == 90 && f.sample.events.back().dy == 16);
            f.next(); f.finish(1005); f.exact(0,0);
        }
    }
}

void toggle_boundaries() {
    for (bool reenable : {false,true}) {
        Fixture f;
        f.retimer.set_enabled(true); f.motion(7,-3); f.finish(2000); f.exact(0,0);
        f.retimer.set_enabled(false);
        if (reenable) f.retimer.set_enabled(true);
        f.next(); f.edge(1,true); f.motion(21,-11); f.finish(2001);
        f.exact(28,-14); f.action(1,true,7);
        f.next(); f.finish(2006); f.exact(0,0);
    }
}

void wheel_boundary() {
    Fixture f;
    f.retimer.set_enabled(true); f.motion(5,2); f.finish(3000); f.exact(0,0);
    f.next(); f.motion(-6,3); f.sample.wheel_runs = {2,-2}; f.sample.hwheel = -1;
    f.motion(8,-4); f.finish(3001); f.exact(7,1);
    assert((f.sample.wheel_runs == std::vector<int>{2,-2}));
    assert(f.sample.wheel == 0 && f.sample.hwheel == -1);
    assert(f.sample.events.size() == 3 && f.sample.events[1].dy == 3 && f.sample.events[2].dy == -4);
    f.next(); f.finish(3005); f.exact(0,0);
}

void focus_clear() {
    Fixture f;
    f.retimer.set_enabled(true); f.motion(99,-100); f.finish(4000); f.exact(0,0);
    f.retimer.clear(); f.next(); f.edge(5,false); f.finish(4001);
    f.exact(0,0); f.action(5,false,0);
}

void raw_order() {
    Fixture f; f.motion(10,-80); f.edge(1,true); f.motion(20,80);
    auto sequence = f.sequence;
    f.finish(5000); f.exact(30,0); f.action(1,true,10);
    assert(f.sample.events.size() == 3 && f.sequence == sequence);
    assert(f.sample.events[0].dy == -80 && f.sample.events[2].dy == 80);
}

void motion_only_delay() {
    Fixture f; f.retimer.set_enabled(true); f.motion(100,-50); f.finish(6000); f.exact(0,0);
    f.next(); f.finish(6001.5); f.exact(50,-25);
    f.next(); f.finish(6004); f.exact(50,-25);
}

void multiple_actions_and_fractional_pending() {
    Fixture f;
    f.retimer.set_enabled(true); f.motion(21,-15); f.finish(7000); f.exact(0,0);
    f.next(); f.finish(7001.5); f.exact(10,-8);
    f.next(); f.motion(-17,44); f.edge(1,true); f.motion(8,-55);
    f.edge(1,false); f.motion(-3,20); f.finish(7002);
    f.exact(-1,2); f.action(1,true,-6); f.action(1,false,2);
    assert(f.sample.events.size() == 6 && f.sample.events.back().dx == -3);
    f.next(); f.finish(7008); f.exact(0,0);
}
}

int main(int argc, char** argv) {
    const std::string_view group = argc > 1 ? argv[1] : "all";
    if (group == "all" || group == "action") action_boundaries();
    if (group == "all" || group == "toggle") toggle_boundaries();
    if (group == "all" || group == "wheel") wheel_boundary();
    if (group == "all" || group == "focus") focus_clear();
    if (group == "all" || group == "raw") raw_order();
    if (group == "all" || group == "delay") motion_only_delay();
    if (group == "all" || group == "fractional") multiple_actions_and_fractional_pending();
    std::cout << group << " passed\n";
}
