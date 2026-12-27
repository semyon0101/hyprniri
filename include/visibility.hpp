#pragma once

#include <hyprutils/memory/WeakPtr.hpp>
#include <vector>

namespace hyprniri {
// Handlers belong to the layout via CUniquePointer. A weak observer can
// identify a live handler on the compositor thread, but cannot lock it.
template<class Handler, class Hidden>
class VisibilitySnapshots {
    struct Entry {
        Hyprutils::Memory::CWeakPointer<Handler> handler;
        Hidden hidden;
    };
    std::vector<Entry> entries;

  public:
    void save(Hyprutils::Memory::CWeakPointer<Handler> handler, Hidden& hidden) {
        if (handler.expired() || hidden.empty()) return;
        entries.push_back({handler, {}});
        entries.back().hidden.swap(hidden);
    }

    // Restore one handler before its next transition, or all on shutdown.
    void restore(Handler* selected = nullptr) {
        std::erase_if(entries, [selected](Entry& entry) {
            if (entry.handler.expired()) return true;
            auto* owner = entry.handler.get();
            if (selected && owner != selected) return false;
            owner->m_fullscreenWindowHidingState.hiddenFloatingWindowsUnderFSWindow.swap(entry.hidden);
            return true;
        });
    }
};
}
