#include "../HostedMidiRouting.h"
#include "../SeqwencerBridgeProtocol.h"
#include "../FeedbackReturn.h"
#include "../FeedbackModulePlacement.h"
#include <limits>
#include <array>
#include <cstdlib>
#include <iostream>

namespace
{
    void expect(bool condition, const char* message)
    {
        if (! condition)
        {
            std::cerr << "FAIL: " << message << '\n';
            std::exit(1);
        }

        std::cout << "PASS: " << message << '\n';
    }
}

int main()
{
    using phi::FeedbackModulePosition;
    using phi::findFeedbackModulePosition;
    const auto noOverlap = [](FeedbackModulePosition) { return false; };
    const auto preferred = findFeedbackModulePosition({ 40, 60 }, 5, 400, noOverlap);
    expect(preferred.x == 40 && preferred.y == 60, "feedback module retains a free saved position");
    // Feedback module is 108 x 110. Two existing obstacles represent a hosted
    // module and an earlier feedback module; their occupied areas are half-open.
    const auto overlaps = [](FeedbackModulePosition p)
    {
        const auto hit = [p](int x, int y, int w, int h)
        { return p.x < x + w && p.x + 108 > x && p.y < y + h && p.y + 110 > y; };
        return hit(20, 20, 168, 66) || hit(200, 90, 108, 110);
    };
    const auto adjusted = findFeedbackModulePosition({ 40, 60 }, 5, 400, overlaps);
    expect(! overlaps(adjusted) && adjusted.x >= 0 && adjusted.y >= 0
        && adjusted.x % 5 == 0 && adjusted.y % 5 == 0, "feedback module finds a free snapped position near obstacles");
    const auto crowded = [](FeedbackModulePosition p) { return p.y < 500; };
    const auto fallback = findFeedbackModulePosition({ 0, 0 }, 5, 520, crowded);
    expect(fallback.x == 0 && fallback.y == 520 && ! crowded(fallback), "crowded canvas places feedback below existing modules");
    const auto corner = findFeedbackModulePosition({ 0, 0 }, 5, 400,
        [](FeedbackModulePosition p) { return p.x == 0 && p.y == 0; });
    expect(corner.x >= 0 && corner.y >= 0 && (corner.x != 0 || corner.y != 0), "feedback placement cannot leave canvas at the origin");

    using phi_midi_routing::findLatestReadySourceBefore;
    using phi_midi_routing::isMidiOnlyProcessor;
    using phi_midi_routing::shouldUsePreservedInputForDownstream;

    expect(shouldUsePreservedInputForDownstream(true, false, false),
           "a synth routes its preserved input MIDI downstream");
    expect(! shouldUsePreservedInputForDownstream(true, true, false),
           "an instrument-classified MIDI processor routes its processed output downstream");
    expect(! shouldUsePreservedInputForDownstream(true, false, true),
           "an audio-capable instrument that generated MIDI routes its processed output downstream");
    expect(! shouldUsePreservedInputForDownstream(false, false, false),
           "an FX-classified MIDI processor routes its processed output downstream");

    expect(isMidiOnlyProcessor(false, false, true, 0, 0),
           "a zero-audio MIDI generator is preprocessed regardless of plugin category");
    expect(! isMidiOnlyProcessor(false, false, true, 2, 2),
           "an audio FX is never double-processed");
    expect(! isMidiOnlyProcessor(true, false, true, 0, 0),
           "a bypassed arp does not control a synth");
    expect(! isMidiOnlyProcessor(false, true, true, 0, 0),
           "a quarantined arp is not called again");

    const std::array<bool, 5> routeReady { false, true, false, true, false };
    const auto sourceForThirdTab = findLatestReadySourceBefore(
        2,
        [&routeReady] (int index) { return routeReady[(std::size_t) index]; });
    expect(sourceForThirdTab == 1,
           "a synth receives MIDI from the nearest arp above it");

    const auto sourceForFirstTab = findLatestReadySourceBefore(
        1,
        [&routeReady] (int index) { return routeReady[(std::size_t) index]; });
    expect(sourceForFirstTab == -1,
           "an arp below a synth cannot feed backwards");

    const auto sourceForFifthTab = findLatestReadySourceBefore(
        4,
        [&routeReady] (int index) { return routeReady[(std::size_t) index]; });
    expect(sourceForFifthTab == 3,
           "chained MIDI processors use the latest upstream output");

    const auto lanePacket = seqwencer_bridge::encodeLaneValue (
        seqwencer_bridge::sequencerHLane, true, true, 0.25f, 0x0a);
    auto sourceLane = -1;
    auto bipolar = false;
    auto active = false;
    auto value = 0.0f;
    auto serialPairMask = 0;
    expect(seqwencer_bridge::decodeLaneValue (
               lanePacket.data(), lanePacket.size(), sourceLane, bipolar,
               active, value, serialPairMask),
           "the eight-lane Seqwencer bridge packet decodes");
    expect(sourceLane == seqwencer_bridge::sequencerHLane,
           "the Seqwencer bridge preserves lane H");
    expect(bipolar && active && serialPairMask == 0x0a,
           "the Seqwencer bridge preserves lane and pair state");

    auto legacySerialPacket = lanePacket;
    legacySerialPacket[4] = seqwencer_bridge::legacyProtocolVersion;
    legacySerialPacket[6] = 2;
    legacySerialPacket[7] = 2;
    expect(seqwencer_bridge::decodeLaneValue (
               legacySerialPacket.data(), legacySerialPacket.size(),
               sourceLane, bipolar, active, value, serialPairMask)
               && sourceLane == seqwencer_bridge::serialLane
               && serialPairMask == 1,
           "the original A/B SERIAL bridge remains compatible");

    const auto targetRequest =
        seqwencer_bridge::encodeTargetBrowserRequest (0x0d);
    auto requestPairMask = 0;
    expect(seqwencer_bridge::decodeTargetBrowserRequest (
               targetRequest.data(), targetRequest.size(), requestPairMask)
               && requestPairMask == 0x0d,
           "the target browser preserves all four SERIAL pair states");

    std::cout << "All PHI hosted MIDI routing tests passed\n";

    // Use non-uniform callback sizes; the delay must remain exactly the
    // prepared maximum block size, not the previous callback's size.
    for (const double sr : {44100.0, 48000.0, 96000.0, 192000.0})
    {
        constexpr int delay = 128;
        phi::FeedbackReturn feedback(2, delay, sr, -6.0f);
        std::array<float, 4096> left {}, right {};
        const int warmup = 2048;
        int offset = 0;
        while (offset < static_cast<int>(left.size()))
        {
            const int count = std::min(1 + offset % delay, static_cast<int>(left.size()) - offset);
            feedback.read(count, [&](int ch, int i, float value)
            { (ch == 0 ? left : right)[static_cast<std::size_t>(offset + i)] = value; });
            feedback.capture(count, [&](int ch, int i)
            { return offset + i == warmup ? (ch == 0 ? 0.5f : -0.25f) : 0.0f; });
            offset += count;
        }
        const float gain = std::pow(10.0f, -6.0f / 20.0f);
        bool valid = true;
        for (int i = 0; i < static_cast<int>(left.size()); ++i)
        {
            const bool impulse = i == warmup + delay;
            valid = valid && std::abs(left[static_cast<std::size_t>(i)] - (impulse ? 0.5f * gain : 0.0f)) < 1.0e-6f;
            valid = valid && std::abs(right[static_cast<std::size_t>(i)] - (impulse ? -0.25f * gain : 0.0f)) < 1.0e-6f;
        }
        expect(valid, "feedback return has exact fixed sample delay, stereo isolation and calibrated gain at host rate");
    }
    phi::FeedbackReturn muted(1, 8, 48000.0, -100.0f);
    float peak = 0.0f;
    for (int block = 0; block < 8; ++block)
    {
        muted.read(8, [&](int, int, float value) { peak = std::max(peak, std::abs(value)); });
        muted.capture(8, [](int, int) { return 0.75f; });
    }
    expect(peak == 0.0f, "new feedback at -100 dB is genuinely silent");
    phi::FeedbackReturn smooth(1, 16, 48000.0, -100.0f);
    smooth.read(16, [](int, int, float) {});
    smooth.capture(16, [](int, int) { return 1.0f; });
    smooth.setGainDb(0.0f);
    float previous = 0.0f;
    bool rampValid = true;
    for (int block = 0; block < 30; ++block)
    {
        smooth.read(16, [&](int, int, float value)
        { rampValid = rampValid && value >= previous && value - previous <= 0.0022f; previous = value; });
        smooth.capture(16, [](int, int) { return 1.0f; });
    }
    expect(rampValid && previous == 1.0f, "feedback gain ramps to unity in 10 ms without a step");
    smooth.setGainDb(-100.0f);
    for (int block = 0; block < 30; ++block)
    {
        smooth.read(16, [&](int, int, float value)
        { rampValid = rampValid && value <= previous && previous - value <= 0.0022f; previous = value; });
        smooth.capture(16, [](int, int) { return 1.0f; });
    }
    expect(rampValid && previous == 0.0f, "feedback mute ramps to exact silence");
    phi::FeedbackReturn guarded(1, 4, 100.0, 0.0f);
    guarded.read(4, [](int, int, float) {});
    guarded.capture(4, [](int, int i)
    { return i == 0 ? 100.0f : i == 1 ? -100.0f : i == 2 ? std::numeric_limits<float>::infinity() : std::numeric_limits<float>::quiet_NaN(); });
    const std::array<float, 4> expected {1.0f, -1.0f, 0.0f, 0.0f};
    bool finite = true;
    guarded.read(4, [&](int, int i, float value) { finite = finite && value == expected[static_cast<std::size_t>(i)]; });
    expect(finite, "feedback return bounds extreme samples and rejects infinity and NaN");
    guarded.read(4, [&](int, int, float value) { finite = finite && value == 0.0f; });
    expect(finite, "uncaptured feedback samples cannot replay stale audio");
    phi::FeedbackReturn loop(1, 4, 100.0, -6.0205999f);
    std::array<float, 16> result {};
    for (int offset = 0; offset < 16; offset += 4)
    {
        std::array<float, 4> input {};
        if (offset == 0) input[0] = 0.5f;
        loop.read(4, [&](int, int i, float value) { input[static_cast<std::size_t>(i)] += value; });
        // Unity A -> B; the output takes the forward path immediately.
        for (int i = 0; i < 4; ++i) result[static_cast<std::size_t>(offset + i)] = input[static_cast<std::size_t>(i)];
        loop.capture(4, [&](int, int i) { return input[static_cast<std::size_t>(i)]; });
    }
    bool loopValid = true;
    for (int i = 0; i < 16; ++i)
        loopValid = loopValid && std::abs(result[static_cast<std::size_t>(i)]
            - (i % 4 == 0 ? std::ldexp(0.5f, -i / 4) : 0.0f)) < 1.0e-6f;
    expect(loopValid, "simulated unity FX loop returns decaying echoes without delaying the original impulse");
    std::cout << "All PHI feedback return tests passed\n";
    return 0;
}
