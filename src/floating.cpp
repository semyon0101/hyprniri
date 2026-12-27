#include "floating.hpp"
#include "visibility.hpp"
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowFullscreenPolicy.hpp>
#include <hyprland/src/layout/algorithm/tiled/scrolling/ScrollingAlgorithm.hpp>
#include <hyprland/src/layout/algorithm/tiled/scrolling/ScrollingFullscreenHandler.hpp>
#include <hyprland/src/layout/space/Space.hpp>
#include <hyprland/src/workspace/HLWorkspace.hpp>
#include <hyprland/src/animation/WorkspaceAnimationController.hpp>

namespace hyprniri {
namespace {
using Handler = Fullscreen::ScrollingFullscreenHandler::CScrollingFullscreenHandler;
using Target = std::optional<SP<Layout::ITarget>>;
using Hidden = std::unordered_set<PHLWINDOWREF>;
CFunctionHook* hook = nullptr;
bool enabled = false;

VisibilitySnapshots<Handler, Hidden> snapshots;

void stacking(Handler* handler, Target target) {
    const auto original = reinterpret_cast<decltype(&stacking)>(hook->m_original);
    // Let Hyprland handle transitions, including floating fullscreen, with
    // exactly the same history it would have had without this plugin.
    snapshots.restore(handler);
    original(handler, target);
    if (!enabled) return;

    auto& state = handler->m_fullscreenWindowHidingState;
    auto& hidden = state.hiddenFloatingWindowsUnderFSWindow;
    if (hidden.empty()) return;
    const auto cover = state.lastTiledLayoutManagedFsWindow.lock();
    if (!cover || !cover->m_workspace || cover->isFloating() ||
        Fullscreen::controller()->getFullscreenWindow(cover->m_workspace, true) != cover)
        return;

    // The scrolling consistency check reads this set on every recalculation.
    // Keep it consistent with the permission used for painting and input.
    const std::vector<PHLWINDOWREF> windows(hidden.begin(), hidden.end());
    snapshots.save(handler->m_scrollingAlgorithm->m_scrollingFullscreenHandler, hidden);
    for (const auto& ref : windows) {
        const auto window = ref.lock();
        if (!window || window->m_workspace != cover->m_workspace || !window->isFloating() ||
            (window->m_state & Desktop::View::WINDOW_STATE_PINNED)) continue;
        window->fullscreenPolicy().setAllowedOverFullscreen(true);
        window->updateFullscreenInputState();
    }
}
}

void installFloatingHook(void* handle) {
    for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "setNoMembersAboveFullscreen")) {
        if (!match.demangled.starts_with("Fullscreen::ScrollingFullscreenHandler::CScrollingFullscreenHandler::setNoMembersAboveFullscreen(")) continue;
        hook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&stacking));
        if (hook && hook->hook()) return;
        break;
    }
    throw std::runtime_error("Unable to hook scrolling fullscreen stacking");
}

void setFloatingAbove(bool value) {
    if (enabled == value) return;
    enabled = value;
    // Refresh existing covers once on a setting change, including inactive workspaces.
    for (const auto& window : Desktop::windowState()->windows()) {
        if (!window || !window->mapped() || window->isFloating()) continue;
        const auto ws = window->m_workspace;
        if (!ws || !ws->space() || !ws->space()->algorithm() ||
            Fullscreen::controller()->getFullscreenWindow(ws, true) != window) continue;
        auto* algo = dynamic_cast<Layout::Tiled::CScrollingAlgorithm*>(ws->space()->algorithm()->tiledAlgo().get());
        if (!algo || !Fullscreen::controller()->layoutManagedFS(window)) continue;
        algo->getFSHandler()->setNoMembersAboveFullscreen(window->layoutTarget());
        Animation::Workspace::setFullscreenFadeAnimation(ws, Animation::Workspace::ANIMATION_TYPE_IN);
    }
    if (!enabled) snapshots.restore();
}

void removeFloatingHook() {
    setFloatingAbove(false);
    if (hook) hook->unhook();
    hook = nullptr;
}
}
