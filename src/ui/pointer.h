#pragma once
// The controller-driven stylus (DESIGN.txt section 14): the right stick moves a pointer over the bottom screen with acceleration, a trigger presses, a click recentres. Pure, in screen
// pixels, so it feeds the same stylus track as the mouse; the host steps it once per loop.

#include "common/bytes.h"
#include "ui/settings.h"

namespace ndogs {

class ControllerPointer {
public:
    explicit ControllerPointer(const Settings& s) : s_(s) {}
    void configure(const Settings& s) { s_ = s; }
    void centre() { x_ = 128.0f, y_ = 96.0f; }
    // `dt` seconds since the last step; the stick in -1..1 on both axes (y down).
    void step(float dt, float stick_x, float stick_y);
    // The pointer speed in pixels a second for a deflection (0..1).
    float speed_for(float deflection) const;
    float x() const { return x_; }
    float y() const { return y_; }
    bool moved() const { return moved_; }   // the last step moved it

private:
    Settings s_;
    float x_ = 128.0f, y_ = 96.0f;
    bool moved_ = false;
};

}  // namespace ndogs
