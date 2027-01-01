#include "transitions.hpp"
#include "fadeout.hpp"
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/desktop/view/window/WindowBackend.hpp>
#include <hyprland/src/protocols/core/Compositor.hpp>
#include <wayland-server-core.h>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/desktop/view/window/WindowFullscreenPolicy.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/desktop/rule/windowRule/WindowRuleApplicator.hpp>
#include <hyprland/src/layout/algorithm/Algorithm.hpp>
#include <hyprland/src/layout/algorithm/tiled/scrolling/ScrollingAlgorithm.hpp>
#include <hyprland/src/layout/space/Space.hpp>
#include <hyprland/src/workspace/HLWorkspace.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/render/Framebuffer.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/scene/SceneSelection.hpp>
#include <hyprutils/utils/ScopeGuard.hpp>
#include <dlfcn.h>

namespace hyprniri {
namespace {
using namespace Fullscreen;
CFunctionHook* modeHook = nullptr;
CFunctionHook* unmapHook = nullptr;
CFunctionHook* snapshotHook = nullptr;
CFunctionHook* fadeoutHook = nullptr;
// Hyprland's g_pHyprRenderer is an inline variable. With hidden plugin
// visibility, direct references resolve to a local null copy instead of the
// compositor instance.
UP<Render::IHyprRenderer>* hostRenderer = nullptr;
CHyprSignalListener opening, opened, activated, closed, moved, floated;
PHLWINDOWREF mapping, changing;

struct Closing {
    PHLWINDOWREF window;
    Vector2D pos, size;
    SP<Render::IFramebuffer> snapshot;
    bool captured = false;
    int rounding = 0;
    float roundingPower = 2.F;
};
std::optional<Closing> closing;

bool scrolling(const PHLWORKSPACE& ws) {
    return ws && ws->space() && ws->space()->algorithm() &&
        dynamic_cast<Layout::Tiled::CScrollingAlgorithm*>(ws->space()->algorithm()->tiledAlgo().get());
}

// A workspace has a single floating fullscreen slot. Let Hyprland free it
// without sending the displaced client a spurious request to leave its mode.
struct Suspended {
    PHLWINDOWREF window;
    SFullscreenMode modes;
    bool restoreMaximized;
};
std::vector<Suspended> suspended;
wl_event_source* pending = nullptr;

void forget(const PHLWINDOW& window) {
    std::erase_if(suspended, [&](const auto& item) { return item.window.expired() || item.window == window; });
    if (suspended.empty() && pending) {
        wl_event_source_remove(pending);
        pending = nullptr;
    }
}

void resume(void*) {
    pending = nullptr;
    const auto window = Desktop::focusState()->window();
    if (!window) return;
    const auto it = std::ranges::find_if(suspended, [&](const auto& item) { return item.window == window; });
    if (it == suspended.end()) return;
    const auto saved = *it;
    if (!window->mapped() || window->isHidden() || !window->isFloating() ||
        !scrolling(window->m_workspace)) return;
    suspended.erase(it);
    const auto now = controller()->getFullscreenModes(window);
    if (now.internal != FSMODE_NONE || (now.client != FSMODE_NONE && now.client != saved.modes.client)) return;
    window->fullscreenPolicy().setRestoreClientMaximized(saved.restoreMaximized);
    controller()->setFullscreenMode(window, saved.modes.internal, saved.modes.client);
}

void scheduleResume(const PHLWINDOW& window) {
    if (pending || suspended.empty() || !window || !window->isFloating() ||
        std::ranges::none_of(suspended, [&](const auto& item) { return item.window == window; })) return;
    const auto surface = window->backend().surface();
    if (!surface || !surface->client()) return;
    auto* loop = wl_display_get_event_loop(wl_client_get_display(surface->client()));
    pending = wl_event_loop_add_idle(loop, resume, nullptr);
}

void changeMode(CFullscreenController* controller, PHLWINDOW window, std::optional<eFullscreenMode> internal,
                std::optional<eFullscreenMode> client, std::optional<bool> layoutAware, eFullscreenMutationContext context) {
    const auto original = reinterpret_cast<decltype(&changeMode)>(modeHook->m_original);
    const auto previous = changing.lock();
    auto incoming = mapping.lock();
    if (!incoming || incoming == window) incoming = previous;
    if (window && context == FULLSCREEN_MUTATION_NORMAL && internal == FSMODE_NONE && !client &&
        incoming && incoming != window && incoming->m_workspace == window->m_workspace && scrolling(window->m_workspace)) {
        const auto modes = controller->getFullscreenModes(window);
        // CWindow::onMap clears the covering tile before applying the new
        // window's mode. Scrolling supports a floating cover above that tile.
        if (incoming->isFloating() && !window->isFloating() && controller->layoutManagedFS(window))
            return;
        if (window->isFloating() && modes.internal != FSMODE_NONE && modes.client == modes.internal &&
            window->m_ruleApplicator->syncFullscreen().valueOrDefault() && !(window->m_state & Desktop::View::WINDOW_STATE_PINNED)) {
            forget(window);
            suspended.push_back({window, modes, window->fullscreenPolicy().restoreClientMaximized()});
            context = FULLSCREEN_MUTATION_TRANSFER;
        }
    } else if (window && !suspended.empty() && context == FULLSCREEN_MUTATION_NORMAL) {
        // Moving a suspended window replays its empty internal mode before
        // focus reaches the destination. Explicit client requests still win.
        if (client || internal != FSMODE_NONE || controller->getFullscreenModes(window).internal != FSMODE_NONE)
            forget(window);
    }
    if (client.value_or(internal.value_or(FSMODE_NONE)) != FSMODE_NONE)
        changing = window;
    else
        changing.reset();
    original(controller, window, internal, client, layoutAware, context);
    // Exiting maximized or fullscreen inside unmapWindow resets the window goal
    // to its restored size before CWindowFadeout samples it. Keep the pre-close
    // geometry so the fadeout shrinks from the full window instead of snapping.
    if (closing && closing->window == window && internal == FSMODE_NONE) {
        if (auto& pos = window->positionAnimation())
            pos->setValueAndWarp(closing->pos);
        if (auto& size = window->sizeAnimation())
            size->setValueAndWarp(closing->size);
    }
    changing = previous;
}

SP<Render::IFramebuffer> captureSnapshot(Render::IHyprRenderer* renderer, PHLWINDOW window, Render::eSceneMode mode) {
    const auto original = reinterpret_cast<decltype(&captureSnapshot)>(snapshotHook->m_original);
    if (mode == Render::eSceneMode::MONITOR && closing && closing->window == window && closing->captured) {
        closing->captured = false;
        return closing->snapshot;
    }
    return original(renderer, window, mode);
}

SP<Desktop::CWindowFadeout> createFadeout(PHLWINDOW window, SP<Render::IFramebuffer> snapshot,
                                           float sourceAlpha, SP<Render::IFramebuffer> workspaceSnapshot) {
    const auto original = reinterpret_cast<decltype(&createFadeout)>(fadeoutHook->m_original);
    const bool preserveShape = snapshot && closing && closing->window == window && closing->snapshot == snapshot;
    const int rounding = preserveShape ? closing->rounding : 0;
    const float roundingPower = preserveShape ? closing->roundingPower : 2.F;
    auto fadeout = original(window, std::move(snapshot), sourceAlpha, std::move(workspaceSnapshot));
    if (fadeout && preserveShape)
        setFadeoutRounding(*fadeout, rounding, roundingPower);
    return fadeout;
}

void unmapWindow(Desktop::View::CWindow* window) {
    const auto original = reinterpret_cast<decltype(&unmapWindow)>(unmapHook->m_original);
    const auto w = window ? window->m_self.lock() : nullptr;
    if (!w || !w->mapped() || !scrolling(w->m_workspace) ||
        controller()->getFullscreenModes(w).internal == FSMODE_NONE)
        return original(window);

    auto previous = std::move(closing);
    const Hyprutils::Utils::CScopeGuard restore([&] { closing = std::move(previous); });
    closing = Closing{
        .window = w,
        .pos = w->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT),
        .size = w->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT),
        .snapshot = nullptr,
        .captured = false,
        .rounding = static_cast<int>(w->presentation().rounding()),
        .roundingPower = w->presentation().roundingPower(),
    };
    const bool noAnim = w->m_ruleApplicator && w->m_ruleApplicator->noAnim().valueOrDefault();
    Render::IHyprRenderer* renderer = hostRenderer ? hostRenderer->get() : nullptr;
    if (renderer && !noAnim && renderer->shouldRenderWindow(w)) {
        closing->snapshot = renderer->makeSnapshotFB(w);
        closing->captured = closing->snapshot != nullptr;
    }
    original(window);
}
}

void installTransitions(void* handle) {
    hostRenderer = reinterpret_cast<UP<Render::IHyprRenderer>*>(dlsym(RTLD_DEFAULT, "g_pHyprRenderer"));
    if (!hostRenderer) throw std::runtime_error("Unable to resolve g_pHyprRenderer");
    for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "setFullscreenMode")) {
        if (match.demangled != "Fullscreen::CFullscreenController::setFullscreenMode(Hyprutils::Memory::CSharedPointer<Desktop::View::CWindow>, "
                               "std::optional<Fullscreen::eFullscreenMode>, std::optional<Fullscreen::eFullscreenMode>, std::optional<bool>, Fullscreen::eFullscreenMutationContext)") continue;
        modeHook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&changeMode));
        if (modeHook && modeHook->hook()) break;
        modeHook = nullptr;
    }
    if (!modeHook) throw std::runtime_error("Unable to hook CFullscreenController::setFullscreenMode");
    for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "makeSnapshotFB")) {
        if (match.demangled != "Render::IHyprRenderer::makeSnapshotFB(Hyprutils::Memory::CSharedPointer<Desktop::View::CWindow>, Render::eSceneMode)") continue;
        snapshotHook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&captureSnapshot));
        if (snapshotHook && snapshotHook->hook()) break;
        snapshotHook = nullptr;
    }
    if (!snapshotHook) {
        modeHook->unhook();
        modeHook = nullptr;
        throw std::runtime_error("Unable to hook IHyprRenderer::makeSnapshotFB");
    }
    for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "unmapWindow")) {
        if (match.demangled != "Desktop::View::CWindow::unmapWindow()") continue;
        unmapHook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&unmapWindow));
        if (unmapHook && unmapHook->hook()) break;
        unmapHook = nullptr;
    }
    if (!unmapHook) {
        snapshotHook->unhook();
        snapshotHook = nullptr;
        modeHook->unhook();
        modeHook = nullptr;
        throw std::runtime_error("Unable to hook CWindow::unmapWindow");
    }
    for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "CWindowFadeout6create")) {
        if (match.demangled != "Desktop::CWindowFadeout::create(Hyprutils::Memory::CSharedPointer<Desktop::View::CWindow>, "
                               "Hyprutils::Memory::CSharedPointer<Render::IFramebuffer>, float, "
                               "Hyprutils::Memory::CSharedPointer<Render::IFramebuffer>)") continue;
        fadeoutHook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&createFadeout));
        if (fadeoutHook && fadeoutHook->hook()) break;
        fadeoutHook = nullptr;
    }
    if (!fadeoutHook) {
        removeTransitions();
        throw std::runtime_error("Unable to hook CWindowFadeout::create");
    }
    activated = Event::bus()->m_events.window.active.listen([](const PHLWINDOW& w, Desktop::eFocusReason) {
        scheduleResume(w);
    });
    closed = Event::bus()->m_events.window.close.listen(forget);
    floated = Event::bus()->m_events.window.floating.listen(forget);
    moved = Event::bus()->m_events.window.moveToWorkspace.listen([](const PHLWINDOW& w, const PHLWORKSPACE&) {
        scheduleResume(w);
    });
    opening = Event::bus()->m_events.window.open.listen([](const PHLWINDOW& w) { mapping = w; });
    opened = Event::bus()->m_events.window.openLate.listen([](const PHLWINDOW& w) {
        if (mapping == w) mapping.reset();
        // The fullscreen opening fade can start before pop-in reaches
        // the output edges. Keep the fade at the final fullscreen geometry.
        if (w && w->mapped() && scrolling(w->m_workspace) &&
            controller()->getFullscreenModes(w).internal == FSMODE_FULLSCREEN)
            w->finishAnimation();
    });
}

void removeTransitions() {
    if (pending) wl_event_source_remove(pending);
    pending = nullptr;
    closing.reset();
    auto remaining = std::move(suspended);
    for (const auto& entry : remaining) {
        const auto w = entry.window.lock();
        if (!w || !w->mapped() || !w->m_workspace) continue;
        const auto now = controller()->getFullscreenModes(w);
        if (now.internal == FSMODE_NONE && now.client == entry.modes.client)
            controller()->setFullscreenMode(w, std::nullopt, FSMODE_NONE, std::nullopt, FULLSCREEN_MUTATION_TRANSFER);
    }
    activated.reset();
    closed.reset();
    floated.reset();
    moved.reset();
    opening.reset();
    opened.reset();
    mapping.reset();
    changing.reset();
    if (fadeoutHook) fadeoutHook->unhook();
    fadeoutHook = nullptr;
    if (unmapHook) unmapHook->unhook();
    unmapHook = nullptr;
    if (snapshotHook) snapshotHook->unhook();
    snapshotHook = nullptr;
    if (modeHook) modeHook->unhook();
    modeHook = nullptr;
    hostRenderer = nullptr;
}
}
