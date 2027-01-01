#pragma once

#include <cstdint>
#include <unordered_map>
#include <utility>

namespace aimval {

// Preserve the previous-tick snapshot's lookup semantics without freeing and
// recreating a hash node for every bot on every fixed tick. A bot absent from
// the capture is forgotten, and the first occurrence of a duplicate id wins
// just as unordered_map::emplace did.
template <class Pose>
class PreviousPoseCache {
public:
    void begin_capture()
    {
        for (auto& entry : entries_) entry.second.present = false;
    }

    void record(std::uint32_t id, Pose pose)
    {
        auto it = entries_.find(id);
        if (it == entries_.end()) {
            entries_.emplace(id, Entry{std::move(pose), true});
        } else if (!it->second.present) {
            it->second.pose = std::move(pose);
            it->second.present = true;
        }
    }

    void end_capture()
    {
        std::erase_if(entries_, [](const auto& entry) { return !entry.second.present; });
    }

    [[nodiscard]] const Pose* find(std::uint32_t id) const
    {
        const auto it = entries_.find(id);
        return it != entries_.end() && it->second.present ? &it->second.pose : nullptr;
    }

private:
    struct Entry {
        Pose pose;
        bool present;
    };
    std::unordered_map<std::uint32_t, Entry> entries_;
};

}
