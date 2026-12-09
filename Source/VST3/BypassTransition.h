#pragma once

#include <algorithm>
#include <cmath>

namespace phi
{
    // Audio-thread-owned linear wet/dry ramp. Reversals start from the
    // current value rather than restarting from either endpoint.
    class BypassTransition
    {
    public:
        void reset(double sampleRate, bool bypassed) noexcept
        {
            length = std::max(1, static_cast<int>(std::round(sampleRate * 0.010)));
            target = current = bypassed ? 0.0f : 1.0f;
            remaining = 0;
            step = 0.0f;
        }

        bool setBypassed(bool bypassed) noexcept
        {
            const float next = bypassed ? 0.0f : 1.0f;
            if (next == target)
                return false;
            target = next;
            remaining = length;
            step = (target - current) / static_cast<float>(remaining);
            return true;
        }

        bool isFullyBypassed() const noexcept { return remaining == 0 && target == 0.0f; }
        bool isFullyWet() const noexcept { return remaining == 0 && target == 1.0f; }

        float nextWet() noexcept
        {
            if (remaining > 0)
            {
                if (--remaining == 0)
                    current = target;
                else
                    current = std::clamp(current + step, 0.0f, 1.0f);
            }
            return current;
        }

        static float mix(float wet, float dry, float amount) noexcept
        {
            if (amount <= 0.0f) return dry;
            if (amount >= 1.0f) return wet;
            return dry * (1.0f - amount) + wet * amount;
        }

    private:
        int length = 441;
        int remaining = 0;
        float current = 1.0f;
        float target = 1.0f;
        float step = 0.0f;
    };
}
