#pragma once

#include "av/sim/drill_round.hpp"

struct SDL_Window;

void draw_round(SDL_Window* window, const av::sim::DrillRound& round,
                const av::sim::DrillBodies& bodies, std::span<const av::sim::Triangle> arena,
                av::sim::ViewAngles view);
