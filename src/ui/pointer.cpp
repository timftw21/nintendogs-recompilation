#include "ui/pointer.h"

#include <algorithm>
#include <cmath>

namespace ndogs {

float ControllerPointer::speed_for(float deflection) const {
    const float dz = s_.pointer_deadzone;
    if (deflection <= dz) return 0.0f;
    const float t = std::min(1.0f, (deflection - dz) / (1.0f - dz));   // 0 at the edge of the dead zone, 1 at full deflection
    const float base = std::min(s_.pointer_base_speed, s_.pointer_max_speed);
    return base + (s_.pointer_max_speed - base) * std::pow(t, s_.pointer_acceleration);
}

void ControllerPointer::step(float dt, float sx, float sy) {
    moved_ = false;
    if (!(dt > 0) || !std::isfinite(dt) || !std::isfinite(sx) || !std::isfinite(sy)) return;
    const float mag = std::sqrt(sx * sx + sy * sy);
    const float speed = speed_for(std::min(1.0f, mag));
    if (speed <= 0.0f || mag <= 0.0f) return;
    const float nx = x_ + sx / mag * speed * dt, ny = y_ + sy / mag * speed * dt;
    const float cx = std::clamp(nx, 0.0f, 255.999f), cy = std::clamp(ny, 0.0f, 191.999f);
    moved_ = cx != x_ || cy != y_;
    x_ = cx, y_ = cy;
}

}  // namespace ndogs
