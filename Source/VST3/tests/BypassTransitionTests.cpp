#include "../BypassTransition.h"
#include <cassert>
#include <cmath>
#include <iostream>

int main()
{
    for (double sampleRate : {44100.0, 48000.0, 96000.0, 192000.0})
    {
        phi::BypassTransition ramp;
        ramp.reset(sampleRate, false);
        const int length = static_cast<int>(std::round(sampleRate * 0.010));
        assert(ramp.isFullyWet());
        assert(ramp.setBypassed(true));
        float previous = 1.0f;
        for (int n = 0; n < length; ++n)
        {
            float w = ramp.nextWet();
            assert(w >= 0 && w <= previous && previous - w < 0.003f);
            assert(std::abs(phi::BypassTransition::mix(0.8f, -0.2f, w) - (w - 0.2f)) < 0.00001f);
            assert(std::abs(phi::BypassTransition::mix(0.8f, 0.0f, w) - 0.8f*w) < 0.00001f);
            previous = w;
        }
        assert(ramp.isFullyBypassed() && ramp.nextWet() == 0.0f);
        assert(ramp.setBypassed(false));
        previous = 0.0f;
        for (int n = 0; n < length / 3; ++n)
        {
            float w = ramp.nextWet();
            assert(w >= previous && w - previous < 0.003f);
            previous = w;
        }
        assert(ramp.setBypassed(true));
        float reversed = ramp.nextWet();
        assert(reversed <= previous && previous - reversed < 0.003f);
        for (int n = 1; n < length; ++n) ramp.nextWet();
        assert(ramp.isFullyBypassed());
        assert(ramp.setBypassed(false));
        for (int n = 0; n < length; ++n) ramp.nextWet();
        assert(ramp.isFullyWet() && ramp.nextWet() == 1.0f);
        ramp.reset(sampleRate, true);
        assert(ramp.isFullyBypassed());
        assert(!ramp.setBypassed(true));
        std::cout << "PASS: " << sampleRate << " Hz fade, blend, reversal, reset\n";
    }
}
