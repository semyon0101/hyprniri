#include "motion.hpp"
#include "geometry.hpp"
#include <cassert>
#include <iostream>

using hyprniri::Motion;

static bool near(double a, double b) { return std::abs(a - b) < 1e-6; }

static Motion tape(std::initializer_list<double> widths, double origin) {
    Motion m;
    for (double width : widths) m.edges.push_back(m.edges.back() + width);
    m.origin = m.offset = m.limit(origin);
    return m;
}

int main() {
    using hyprniri::surfaceCoordinate;
    static_assert(surfaceCoordinate(100, 1056, 20, 1056) == 120);
    static_assert(surfaceCoordinate(100, 944, 9, 944) == 109);
    static_assert(surfaceCoordinate(100, 1174, 8, 1174) == 108);
    static_assert(surfaceCoordinate(100, 1920, 0, 1920) == 100);
    // A fixed-size dialog stretched to the compositor's window bounds.
    static_assert(surfaceCoordinate(0, 320, 20, 300) == 20);
    static_assert(surfaceCoordinate(160, 320, 20, 300) == 170);
    static_assert(surfaceCoordinate(320, 320, 20, 300) == 320);
    static_assert(surfaceCoordinate(136, 272, 20, 252) == 146);

    struct Box { double x, y, w, h; };
    const Box available{0, 34, 1920, 1166};
    for (double gap : {0., 10.}) {
        for (double offset : {-1920., -320.5, 0., 952., 1920.}) {
            const Box column{gap + offset, 44, 1920 - 2 * gap, 1146};
            const auto result = hyprniri::maximizedBox(column, available);
            assert(result.x == column.x && result.w == column.w);
            assert(result.y == 34 && result.h == 1166);
            const auto next = hyprniri::maximizedBox(Box{column.x + column.w, 44, column.w, 1146}, available);
            assert(result.x + result.w == next.x);
            if (gap == 0) assert(result.x == offset && result.w == 1920);
        }
    }

    // A normal column to the left of the active maximized window.
    auto m = tape({0.5, 1}, 0.5);
    m.update(-0.15, 10);
    assert(near(m.offset, 0.35));
    m.update(-0.18, 30);
    assert(near(m.offset, 0.17));
    auto left = m.finish(120);
    assert(near(left.offset, 0) && left.column == 0);
    m = tape({0.5, 1}, 0);
    m.update(0.35, 40);
    auto right = m.finish(140);
    assert(near(right.offset, 0.5) && right.column == 1);

    // Fully visible columns allow focus changes without moving the viewport.
    m = tape({0.5, 0.5}, 0);
    m.update(0.2, 20);
    assert(near(m.offset, 0) && m.finish(30).column == 1);
    m.update(-0.4, 45);
    assert(near(m.offset, 0) && m.finish(50).column == 0);

    // A quick flick advances, a pause at the same position snaps back.
    m = tape({1, 1}, 0);
    m.update(0.2, 10);
    assert(near(m.finish(15).offset, 1));
    assert(near(m.finish(150).offset, 0));
    assert(near(m.finish(15, false).offset, 0));
    assert(near(m.finish(15, false, false).offset, 0.2));

    m = tape({0.33, 0.33}, 0);
    assert(near(m.offset, -0.17));
    m.alignLeft = true;
    m.update(0.25, 16);
    assert(near(m.offset, 0) && near(m.finish(32).offset, 0));
    m = tape({0.5, 1}, 0);
    m.alignLeft = true;
    assert(near(m.limit(1), 0.5));

    int cases = 0;
    for (double a : {0.33333, 0.5, 0.66667, 1.0})
    for (double b : {0.33333, 0.5, 0.66667, 1.0})
    for (double c : {0.33333, 0.5, 0.66667, 1.0})
    for (double start : {0.0, 0.5, 1.0, 2.0})
    for (int delta = -20; delta <= 20; ++delta) {
        auto test = tape({a,b,c}, start);
        test.update(delta / 10.0, 16);
        const auto result = test.finish(22);
        assert(near(result.offset, test.limit(result.offset)));
        assert(result.column < 3);
        assert(test.edges[result.column] >= result.offset - 1e-6);
        assert(test.edges[result.column + 1] <= result.offset + 1 + 1e-6);
        bool aligned = false;
        for (auto edge : test.edges)
            aligned |= near(edge, result.offset) || near(edge, result.offset + 1);
        assert(aligned || test.edges.back() < 1);
        ++cases;
    }
    std::cout << cases << " edge and focus cases passed\n";
}
