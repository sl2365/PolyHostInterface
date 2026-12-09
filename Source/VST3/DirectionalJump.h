#pragma once
#include <cmath>

namespace phi
{
// Same lane first; otherwise use the nearest point in the directional sector.
// Inputs are rounded screen pixels, just like the actual cursor position.
struct DirectionalJumpChoice
{
    int index = -1;
    bool inLane = false;
    double distanceSquared = 0.0;

    void consider(int candidate, int x, int y, int originX, int originY,
                  int dx, int dy, float laneTolerance) noexcept
    {
        const double offsetX = double(x) - originX;
        const double offsetY = double(y) - originY;
        const double forward = offsetX * dx + offsetY * dy;
        const double sideways = std::abs(offsetX * dy - offsetY * dx);
        if (forward <= 0.0)
            return;

        const bool aligned = sideways <= laneTolerance;
        if (!aligned && sideways > forward)
            return;

        const double distance = offsetX * offsetX + offsetY * offsetY;
        if (index < 0 || (aligned && !inLane)
            || (aligned == inLane && distance < distanceSquared))
        {
            index = candidate;
            inLane = aligned;
            distanceSquared = distance;
        }
    }
};
}
