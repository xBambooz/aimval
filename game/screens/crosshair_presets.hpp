#pragma once

#include <string_view>

namespace aimval {

struct CrosshairPreset {
    std::string_view name, tag, code;
};

// Source: openVaim BiMsX6Xn.js preset list, inspected 2027-01-01.
inline constexpr CrosshairPreset crosshair_presets[]{
    {"Da Dongyan", "", "0;s;1;P;o;1;d;1;0l;2;0o;0;0a;1;0f;0;1t;0;1l;0;1o;0;1a;0;1m;0;1f;0;S;s;0.6;o;1"},
    {"ZmjjKK", "EDG", "0;P;h;0;d;1;f;0;0l;2;0v;2;0g;1;0o;1;0f;0;1b;0"},
    {"Aspas", "MIBR", "0;P;h;0;0l;4;0o;0;0a;1;0f;0;1b;0"},
    {"Demon1", "Team Envy", "0;p;0;s;1;P;o;1;f;0;0t;1;0l;3;0o;2;0a;1;0f;0;1b;0;A;o;1;0t;1;0l;3;0o;2;0a;1;0f;0;1b;0;S;c;1;o;1"},
    {"CHICHOO", "EDG", "0;s;1;P;c;5;h;0;f;0;s;0;0l;3;0o;0;0a;1;0f;0;1b;0"},
    {"Smoggy", "EDG", "0;p;0;s;1;P;o;0.3;f;0;0l;3;0o;2;0a;1;0f;0;1b;0;A;o;0.3;d;1;0b;0;1b;0"},
    {"Derke", "Team Vitality", "0;P;o;1;0t;1;0l;4;0o;2;0a;1;0f;0;1t;0;1l;1;1o;0;1a;1;1m;0;1f;0"},
    {"Chronicle", "Team Vitality", "0;P;h;0;f;0;0t;1;0l;4;0o;0;0a;1;0f;0;1b;0"},
    {"Jinggg", "Paper Rex", "0;s;1;P;c;5;o;1;f;0;m;1;0t;3;0l;0;0v;1;0g;1;0o;0;0a;1;0f;0;1t;1;1l;4;1g;1;1o;0;1a;1;1m;0;1f;0;S;c;5;o;1"},
    {"f0rsakeN", "Paper Rex", "0;p;0;c;1;s;1;P;h;0;f;0;s;0;0l;3;0v;3;0g;1;0o;0;0a;1;0f;0;1b;0;A;o;1;d;1;0b;0;1b;0;S;d;0"},
    {"something", "Paper Rex", "0;s;1;P;h;0;0l;2;0o;1;0a;1;0f;0;1b;0;S;c;0;s;0.713;o;1"},
    {"Alfajer", "Fnatic", "0;p;0;s;1;P;h;0;f;0;0l;2;0o;2;0a;1;0f;0;1b;0;A;c;5;o;1;d;1;0b;0;1b;0;S;s;0.628;o;1"},
    {"Zekken", "MIBR", "0;s;1;P;c;1;t;2;o;1;d;1;0b;0;1b;0;S;b;1;c;8;s;0.823"},
    {"Cryocells", "100 Thieves", "0;s;1;P;c;5;o;1;0l;3;0o;0;0a;1;0f;0;1b;0"},
    {"Less", "KRÜ Esports", "0;s;1;P;o;1;d;1;f;0;0l;2;0o;0;0a;1;0f;0;1b;0"},
    {"yay", "Free agent", "0;s;1;P;o;1;d;1;z;1;0b;0;1b;0;S;o;1"},
    {"TenZ", "T1", "0;s;1;P;c;5;o;0;f;0;0l;2;0v;2;0g;1;0o;1;0a;1;0f;0;1b;0"},
};

}
