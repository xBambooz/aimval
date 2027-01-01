#include "../capture_action_clock.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>

int main()
{
    using aimval::CaptureActionClock;
    CaptureActionClock clock;
    assert(clock.inspect_age(0) == -1.f && clock.reload_age(0) == -1.f);
    clock.inspect(1.0);
    assert(clock.inspect_age(1.0) == 0.f);
    assert(clock.inspect_age(10.0) == 9.f); // live inspect can persist until interruption
    assert(clock.reload(2.0, 2.5)); // documented Vandal reload duration from the rules
    assert(clock.inspect_age(2.0) == -1.f);
    assert(clock.reload_age(2.0) == 0.f);
    clock.inspect(3.0);
    assert(clock.inspect_age(3.0) == -1.f); // live inspect is blocked during reload
    assert(clock.reload_age(4.49) > 2.4f);
    assert(clock.reload_age(4.5) == -1.f);
    clock.inspect(4.5); // no advance call needed; expire at event time
    assert(clock.inspect_age(4.5) == 0.f);
    assert(clock.reload_age(4.5) == -1.f);
    clock.fire();
    assert(clock.inspect_age(4.6) == -1.f && clock.reload_age(4.6) == -1.f);
    assert(clock.reload(5.0, 2.5));
    clock.fire(); // a shot, not a trigger attempt, cancels stale reload
    assert(clock.reload_age(5.1) == -1.f);

    for (const int fps : {20, 60, 240}) {
        CaptureActionClock sequence;
        bool reloading = false, inspected = false, fired = false;
        for (int f = 0; f <= 8 * fps; ++f) {
            const double t = double(f) / fps;
            if (f == fps) { assert(sequence.reload(1.0, 2.5)); reloading = true; }
            if (f == 4 * fps) { sequence.inspect(4.0); inspected = true; }
            if (f == 5 * fps) { sequence.fire(); fired = true; }
            sequence.advance(t);
            if (reloading && t < 3.5) assert(sequence.reload_age(t) >= 0.f);
            else assert(sequence.reload_age(t) == -1.f);
            if (inspected && !fired) assert(sequence.inspect_age(t) >= 0.f);
            else assert(sequence.inspect_age(t) == -1.f);
        }
    }
    assert(!clock.reload(0, 0));
    assert(!clock.reload(0, -1));
    assert(!clock.reload(0, std::numeric_limits<double>::infinity()));
    assert(!clock.reload(0, std::numeric_limits<double>::quiet_NaN()));
    clock.inspect(6.0);
    assert(clock.inspect_age(6.0 - 1e-10) == 0.f);
    clock.reset(); // weapon selection changes
    assert(clock.inspect_age(6.0) == -1.f && clock.reload_age(6.0) == -1.f);
    std::cout << "Capture action lifetime tests passed\n";
}
