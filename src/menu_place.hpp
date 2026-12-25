// Where the panel opens (JJ 2026-12-24): in the direction you face at that moment, but always at the height of the game window. Only the turn counts:
// it comes from the head's RIGHT direction, which stays level while looking up or down, so a look at the floor cannot flip it. It stays put while open.
#pragma once
#include <cmath>
struct MenuPlace {
    bool set = false; float x = 0, z = 0, qy = 0, qw = 1;   // head position and turn when it opened
    void At(float hx, float hz, float ox, float oy, float oz, float ow) {   // head position, head orientation
        const float rx = 1 - 2 * (oy * oy + oz * oz), rz = 2 * (ox * oz - ow * oy), yaw = atan2f(-rz, rx);
        x = hx; z = hz; qy = sinf(yaw * 0.5f); qw = cosf(yaw * 0.5f); set = true;
    }
    void Centre(float dist, float& cx, float& cz) const { cx = x - dist * 2 * qy * qw; cz = z - dist * (1 - 2 * qy * qy); }
};
