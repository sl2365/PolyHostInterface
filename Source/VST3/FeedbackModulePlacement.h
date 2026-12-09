#pragma once
#include <cstdlib>

namespace phi
{
struct FeedbackModulePosition { int x, y; };

// The caller supplies the exact same collision test used for dragging. The
// fallback row must be below every existing module, including the output rack.
template<class Overlaps>
FeedbackModulePosition findFeedbackModulePosition(FeedbackModulePosition origin,
                                                  int grid, int fallbackY,
                                                  Overlaps overlaps)
{
    if (! overlaps(origin)) return origin;
    for (int radius = 1; radius <= 24; ++radius)
        for (int dy = -radius; dy <= radius; ++dy)
            for (int dx = -radius; dx <= radius; ++dx)
            {
                if (std::abs(dx) != radius && std::abs(dy) != radius) continue;
                const FeedbackModulePosition p { origin.x + dx * grid, origin.y + dy * grid };
                if (p.x >= 0 && p.y >= 0 && ! overlaps(p)) return p;
            }
    return { origin.x, fallbackY };
}
}
