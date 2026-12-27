#include "visibility.hpp"
#include <cassert>
#include <unordered_set>

using Hidden = std::unordered_set<int>;
struct Handler {
    struct {
        Hidden hiddenFloatingWindowsUnderFSWindow;
    } m_fullscreenWindowHidingState;
};

int main() {
    using Hyprutils::Memory::makeUnique;
    hyprniri::VisibilitySnapshots<Handler, Hidden> snapshots;
    auto first = makeUnique<Handler>();
    auto second = makeUnique<Handler>();
    auto& a = first->m_fullscreenWindowHidingState.hiddenFloatingWindowsUnderFSWindow;
    auto& b = second->m_fullscreenWindowHidingState.hiddenFloatingWindowsUnderFSWindow;
    a = {1, 2};
    b = {3};
    snapshots.save(first, a);
    snapshots.save(second, b);
    assert(a.empty() && b.empty());
    snapshots.restore(first.get());
    assert(a == Hidden({1, 2}) && b.empty());
    for (int i = 0; i < 100; ++i) {
        snapshots.save(first, a);
        snapshots.restore(first.get());
        assert(a == Hidden({1, 2}));
    }
    snapshots.save(first, a);
    first.reset();
    snapshots.restore();
    assert(b == Hidden({3}));
    snapshots.restore();
    assert(b == Hidden({3}));
}
