#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <vector>

namespace phi
{
// Only instantiated for explicit feedback returns. Audio thread owns the ring.
class FeedbackReturn
{
public:
    FeedbackReturn(int channels, int delaySamples, double sampleRate, float gainDb)
        : delay(std::max(1, delaySamples)),
          ring(static_cast<std::size_t>(std::max(1, channels)), std::vector<float>(static_cast<std::size_t>(delay), 0.0f)),
          rampSamples(std::max(1, static_cast<int>(sampleRate * 0.01)))
    {
        setGainDb(gainDb);
    }

    void setGainDb(float db) noexcept
    {
        const float linear = !std::isfinite(db) || db <= -100.0f ? 0.0f
            : std::pow(10.0f, std::min(0.0f, db) / 20.0f);
        target.store(linear, std::memory_order_relaxed);
    }

    // Read all returns before any FX runs; consume and clear slots even when
    // a destination is unavailable. Capture later into those same slots.
    template<class AddSample>
    void read(int samples, AddSample add) noexcept
    {
        blockStart = cursor;
        const float requested = target.load(std::memory_order_relaxed);
        if (requested != rampTarget)
        {
            rampTarget = requested;
            remaining = rampSamples;
            step = (rampTarget - gain) / static_cast<float>(remaining);
        }
        for (int i = 0; i < samples; ++i)
        {
            if (remaining > 0 && --remaining == 0) gain = rampTarget;
            else if (remaining > 0) gain += step;
            for (std::size_t ch = 0; ch < ring.size(); ++ch)
            {
                auto& value = ring[ch][static_cast<std::size_t>(cursor)];
                // Bound each returned sample; invalid source audio becomes silence.
                const float returned = std::isfinite(value)
                    ? std::clamp(value * gain, -1.0f, 1.0f) : 0.0f;
                add(static_cast<int>(ch), i, returned);
                value = 0.0f;
            }
            if (++cursor == delay) cursor = 0;
        }
    }

    template<class GetSample>
    void capture(int samples, GetSample get) noexcept
    {
        int pos = blockStart;
        for (int i = 0; i < samples; ++i)
        {
            for (std::size_t ch = 0; ch < ring.size(); ++ch)
            {
                const float value = get(static_cast<int>(ch), i);
                ring[ch][static_cast<std::size_t>(pos)] = std::isfinite(value) ? value : 0.0f;
            }
            if (++pos == delay) pos = 0;
        }
    }
private:
    const int delay;
    std::vector<std::vector<float>> ring;
    const int rampSamples;
    std::atomic<float> target { 0.0f };
    float gain = 0.0f, rampTarget = 0.0f, step = 0.0f;
    int remaining = 0, cursor = 0, blockStart = 0;
};
}
