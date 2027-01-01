#pragma once

#include <memory>

namespace av::agents {

struct BodyPoseKey;

// Only held live keys are presentation fallbacks. If a weapon overlay was
// active while a key was held, do not resume that stale pose when the overlay
// ends. A new authoritative key (or a result/death hold) always takes priority.
class CarriedBodyPosePolicy {
public:
    bool allow_shared(bool carriedLive, bool activeAction,
                      const std::shared_ptr<const BodyPoseKey>& key)
    {
        if (!key) return false;
        if (!carriedLive) {
            rejected_.reset();
            return true;
        }
        if (activeAction) rejected_ = key;
        return rejected_ != key;
    }

    void reset() { rejected_.reset(); }

private:
    std::shared_ptr<const BodyPoseKey> rejected_;
};

} // namespace av::agents
