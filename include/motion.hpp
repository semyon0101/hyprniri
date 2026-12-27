#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace hyprniri {
// Coordinates are fractions of the viewport, independent of output scale.
struct Landing {
    double offset;
    std::size_t column;
};

struct Motion {
    std::vector<double> edges{0};
    double origin = 0, offset = 0, velocity = 0, displacement = 0;
    double lastTime = 0;
    bool alignLeft = false;

    double limit(double x) const {
        const double end = edges.back() - 1;
        if (end < 0) return alignLeft ? 0 : end / 2;
        return std::clamp(x, 0.0, end);
    }

    void update(double delta, double time) {
        const double next = limit(offset + delta);
        const double dt = time - lastTime;
        if (dt > 0 && dt < 80)
            velocity = 0.6 * velocity + 0.4 * (next - offset) / dt;
        else
            velocity = 0;
        if (next == offset) velocity = 0;
        displacement += delta;
        offset = next;
        lastTime = time;
    }

    Landing finish(double time, bool inertia = true, bool snap = true) const {
        // A short flick has momentum. Holding the fingers still cancels it.
        const double drift = inertia && time >= lastTime && time - lastTime < 70 ? std::clamp(velocity * 110, -0.65, 0.65) : 0;
        const double projected = limit(offset + drift);
        const bool right = displacement > 0;
        double best = snap ? limit(0) : projected;
        // Only align to column edges. Never center a half-width column.
        if (snap) for (double edge : edges) {
            for (double stop : {limit(edge), limit(edge - 1)}) {
                const double distance = std::abs(stop - projected);
                const double previous = std::abs(best - projected);
                if (distance < previous || (distance == previous && (right ? stop > best : stop < best)))
                    best = stop;
            }
        }

        // Focus the newly exposed complete column, including when both fit.
        std::size_t chosen = 0;
        double largest = -1;
        for (std::size_t i = 0; i + 1 < edges.size(); ++i) {
            const double visible = std::min(edges[i+1], best+1) - std::max(edges[i], best);
            if (visible <= 0) continue;
            const double fraction = visible / (edges[i+1] - edges[i]);
            if (fraction > largest + 1e-6 || (right && fraction >= largest - 1e-6)) {
                largest = fraction;
                chosen = i;
            }
        }
        return {best, chosen};
    }
};
}
