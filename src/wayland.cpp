#include "wayland.hpp"
#include "geometry.hpp"
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/desktop/view/window/WindowFullscreenPolicy.hpp>
#include <wayland-server-core.h>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/desktop/state/ViewHitTester.hpp>
#include <hyprland/src/desktop/view/window/WindowBackend.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/protocols/core/Compositor.hpp>
#include <hyprland/src/protocols/core/Output.hpp>
#include <hyprland/src/protocols/XDGShell.hpp>
#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/ElementRenderer.hpp>

namespace hyprniri {
namespace {
CHyprSignalListener created, opened, closed, destroyed, fullscreenChanged, rulesChanged;
bool syncMaximized = false;
CFunctionHook* geometryHook = nullptr;
CFunctionHook* inputHook = nullptr;
CFunctionHook* requestHook = nullptr;
CFunctionHook* commitHook = nullptr;
CFunctionHook* scheduleHook = nullptr;
struct QueuedXdgState {
    WP<SSurfaceState> state;
    WP<CXDGSurfaceResource> xdg;
    CBox geometry;
    decltype(CXDGToplevelResource::m_pending) limits;
};
std::vector<QueuedXdgState> queuedXdgStates;

SP<CXDGSurfaceResource> xdgSurface(CWLSurfaceResource* surface) {
    if (!surface->m_role || surface->m_role->role() != SURFACE_ROLE_XDG_SHELL) return nullptr;
    return static_cast<CXDGSurfaceRole*>(surface->m_role.get())->m_xdgSurface.lock();
}

void scheduleSurface(CWLSurfaceResource* surface, WP<SSurfaceState> state) {
    const auto original = reinterpret_cast<decltype(&scheduleSurface)>(scheduleHook->m_original);
    if (syncMaximized && state) {
        if (const auto xdg = xdgSurface(surface); xdg && xdg->m_toplevel) {
            std::erase_if(queuedXdgStates, [](const auto& entry) { return entry.state.expired() || entry.xdg.expired(); });
            queuedXdgStates.push_back({state, xdg, xdg->m_pending.geometry, xdg->m_toplevel->m_pending});
        }
    }
    original(surface, std::move(state));
}

// Hyprland 0.57.2 converts both xdg maximize requests into a toggle.
// The original value is still available during the synchronous state event.
void clientRequest(Desktop::View::CWindow* window, const Desktop::View::SClientFullscreenRequest& request) {
    const auto original = reinterpret_cast<decltype(&clientRequest)>(requestHook->m_original);
    if (!syncMaximized || !window->mapped() || !request.maximized.has_value() ||
        request.origin != Desktop::View::SClientFullscreenRequest::ORIGIN_BACKEND ||
        window->backend().type() != Desktop::View::eBackendType::WINDOW_BACKEND_WAYLAND)
        return original(window, request);

    const auto surface = window->backend().surface();
    if (!surface || !surface->m_role || surface->m_role->role() != SURFACE_ROLE_XDG_SHELL)
        return original(window, request);
    const auto xdg = static_cast<CXDGSurfaceRole*>(surface->m_role.get())->m_xdgSurface.lock();
    if (!xdg || !xdg->m_toplevel || !xdg->m_toplevel->m_state.requestsMaximize.has_value())
        return original(window, request);

    auto corrected = request;
    corrected.maximized = xdg->m_toplevel->m_state.requestsMaximize;
    // Native echo suppression assumes a toggle. With the explicit xdg value,
    // a repeated request is idempotent and a new maximize after exit is valid.
    window->fullscreenPolicy().clearExpectedMaximizeEcho();
    // A fullscreen client can change its restore mode without changing
    // the currently advertised fullscreen state.
    const auto w = xdg->m_toplevel->m_window.lock();
    if (w && w->m_workspace && !window->fullscreenPolicy().requestSuppression().maximize &&
        Fullscreen::controller()->getFullscreenModes(w).client == Fullscreen::FSMODE_FULLSCREEN &&
        !request.fullscreen.has_value()) {
        window->fullscreenPolicy().setRestoreClientMaximized(*corrected.maximized);
        xdg->scheduleConfigure();
        return;
    }
    original(window, corrected);
}

// Rendering and input must use the same rectangle in logical surface units.
std::optional<CBox> visibleGeometry(const PHLWINDOW& window, const SP<CWLSurfaceResource>& surface) {
    if (!syncMaximized || !window || !surface || window->backend().surface() != surface ||
        window->backend().type() != Desktop::View::eBackendType::WINDOW_BACKEND_WAYLAND) return std::nullopt;

    const auto& state = surface->m_current;
    const auto box = window->backend().geometry().box;
    const auto end = box.pos() + box.size();
    if (state.transform != WL_OUTPUT_TRANSFORM_NORMAL || box.pos() == Vector2D{} ||
        box.x < 0 || box.y < 0 || box.w <= 0 || box.h <= 0 ||
        end.x > state.size.x || end.y > state.size.y ||
        (state.viewport.hasSource && (state.bufferSize.x <= 0 || state.bufferSize.y <= 0))) return std::nullopt;
    return box;
}

// Hyprland 0.57.2 already adds the xdg origin in surfaceLocalAt, but
// windowSurfaceAt tests the main surface at the unadjusted window position.
SP<CWLSurfaceResource> windowSurfaceAt(const Desktop::CViewHitTester* tester, const Vector2D& pos,
                                     PHLWINDOW window, Vector2D& local) {
    const auto original = reinterpret_cast<decltype(&windowSurfaceAt)>(inputHook->m_original);
    auto hit = original(tester, pos, window, local);
    if (!syncMaximized || !window || !window->mapped()) return hit;
    const auto main = window->backend().surface();
    if (hit && hit != main) return hit; // Keep native popup and subsurface coordinates.
    const auto crop = visibleGeometry(window, main);
    if (!crop) return hit;

    // A shadow may exclude the first few pixels from the input region.
    // Retry even if the original hit test missed the surface at an edge.
    const auto displayed = window->geometricBox(Desktop::View::IGeometric::GEOMETRIC_GOAL);
    if (displayed.w <= 0 || displayed.h <= 0) return hit;
    const Vector2D point{surfaceCoordinate(pos.x - displayed.x, displayed.w, crop->x, crop->w),
                         surfaceCoordinate(pos.y - displayed.y, displayed.h, crop->y, crop->h)};
    auto [surface, coords] = main->at(point, true);
    if (surface) local = coords;
    return surface;
}

// Hyprland 0.57.2 assumes maximized clients have no shadow insets.
// Sample the visible xdg rectangle within the client's viewport instead
// of cropping the entire excess from the right and bottom edges.
void surfaceUV(Render::IElementRenderer* renderer, Render::CRenderContext& ctx, PHLWINDOW window,
               SP<CWLSurfaceResource> surface, PHLMONITOR monitor, bool main, const Vector2D& projected,
               const Vector2D& unscaled, bool fixScale) {
    const auto original = reinterpret_cast<decltype(&surfaceUV)>(geometryHook->m_original);
    original(renderer, ctx, window, surface, monitor, main, projected, unscaled, fixScale);
    if (!main) return;
    const auto crop = visibleGeometry(window, surface);
    if (!crop) return;
    const auto& state = surface->m_current;
    const auto& box = *crop;
    const auto end = box.pos() + box.size();
    Vector2D origin, extent{1, 1};
    if (state.viewport.hasSource) {
        const auto scale = Vector2D{1, 1} * state.scale / state.bufferSize;
        origin = state.viewport.source.pos() * scale;
        extent = state.viewport.source.size() * scale;
    }
    ctx.m_data.primarySurfaceUVTopLeft = origin + extent * box.pos() / state.size;
    ctx.m_data.primarySurfaceUVBottomRight = origin + extent * end / state.size;
}

wl_protocol_logger* initialRequests = nullptr;
struct FirstFrameReadiness {
    std::optional<Fullscreen::eFullscreenMode> paintedMode;
    std::optional<Fullscreen::eFullscreenMode> requiredMode;

    bool readyFor(Fullscreen::eFullscreenMode mode) const {
        return paintedMode == mode;
    }
};

struct Opening {
    PHLWINDOWREF window;
    bool maximized = false;
    CHyprSignalListener initialCommit;
    std::optional<Vector2D> beforeFullscreen;
    std::vector<std::pair<uint32_t, Fullscreen::eFullscreenMode>> configures;
    Fullscreen::eFullscreenMode sent = Fullscreen::FSMODE_NONE;
    Fullscreen::eFullscreenMode acknowledged = Fullscreen::FSMODE_NONE;
    FirstFrameReadiness firstFrame;
    CHyprSignalListener queuedCommit;
    std::vector<std::pair<WP<SSurfaceState>, Fullscreen::eFullscreenMode>> commits;
    std::optional<float> openingFade;
};
std::vector<Opening> opening;

void releaseOpeningFade(Opening& entry) {
    if (!entry.openingFade) return;
    if (const auto w = entry.window.lock(); w && w->mapped()) {
        auto& fade = w->presentation().alpha(Desktop::View::WINDOW_ALPHA_FADE);
        if (fade) *fade = *entry.openingFade;
        if (const auto monitor = w->m_monitor.lock()) monitor->scheduleFrame();
    }
    entry.openingFade.reset();
}

void stopObserving(const PHLWINDOWREF& window) {
    std::erase_if(opening, [&](auto& entry) {
        if (entry.window != window && !entry.window.expired()) return false;
        releaseOpeningFade(entry);
        return true;
    });
    if (opening.empty() && initialRequests) {
        wl_protocol_logger_destroy(initialRequests);
        initialRequests = nullptr;
    }
}

std::optional<Vector2D> configureInitialMode(const SP<CXDGSurfaceResource>& xdg, Fullscreen::eFullscreenMode mode,
                                              std::optional<MONITORID> requestedMonitor) {
    if (!xdg || !xdg->m_toplevel) return std::nullopt;
    const auto top = xdg->m_toplevel.lock();
    const auto w = top->m_window.lock();
    const auto monitor = Desktop::focusState()->monitor();
    if (!w || w->mapped() || !w->m_ruleApplicator || !monitor ||
        (requestedMonitor && *requestedMonitor != monitor->m_id)) return std::nullopt;

    const auto& suppression = w->fullscreenPolicy().requestSuppression();
    const auto& rules = w->m_ruleApplicator->static_;
    const bool tiled = !rules.floating.value_or(false) && !w->suggestsFloat(true);
    const bool standaloneTile = tiled && !top->m_parent && rules.monitor.empty() && rules.workspace.empty() &&
        !rules.size && !rules.fullscreenStateClient && !rules.fullscreenStateInternal;
    const auto previousSize = top->m_pendingApply.size;
    if (mode == Fullscreen::FSMODE_MAXIMIZED && !suppression.maximize && tiled &&
        !std::ranges::contains(rules.suppressEvent, "maximize")) {
        top->setSize(monitor->logicalBoxMinusReserved().size().round());
        top->setMaximized(true);
    } else if (mode == Fullscreen::FSMODE_FULLSCREEN && !suppression.fullscreen &&
               !std::ranges::contains(rules.suppressEvent, "fullscreen") &&
               (standaloneTile || (top->m_parent && previousSize == Vector2D{}))) {
        // Standalone tiles negotiate the output size first. The first
        // visible commit must still acknowledge the native fullscreen mode.
        top->setSize(monitor->logicalBox().size().round());
        if (top->m_parent)
            top->setFullscreen(true);
    } else {
        return std::nullopt;
    }
    return previousSize;
}

void commitSurface(CWLSurfaceResource* surface, SSurfaceState& state) {
    const auto original = reinterpret_cast<decltype(&commitSurface)>(commitHook->m_original);
    if (!syncMaximized) return original(surface, state);
    const auto xdg = xdgSurface(surface);
    if (!xdg || !xdg->m_toplevel) return original(surface, state);

    const auto apply = [&] {
        const auto snapshot = std::ranges::find_if(queuedXdgStates, [&](const auto& item) {
            return item.state.get() == &state && item.xdg == xdg;
        });
        if (snapshot == queuedXdgStates.end()) return original(surface, state);
        const auto top = xdg->m_toplevel.lock();
        const auto pendingGeometry = xdg->m_pending.geometry;
        const auto pendingLimits = top->m_pending;
        xdg->m_pending.geometry = snapshot->geometry;
        top->m_pending = snapshot->limits;
        queuedXdgStates.erase(snapshot);
        // Hyprland promotes the pending XDG fields during its commit signal.
        original(surface, state);
        xdg->m_pending.geometry = pendingGeometry;
        top->m_pending = pendingLimits;
    };
    const auto w = xdg && xdg->m_toplevel ? xdg->m_toplevel->m_window.lock() : nullptr;
    auto entry = std::ranges::find(opening, w, &Opening::window);
    if (!w || entry == opening.end()) return apply();
    const auto queued = std::ranges::find_if(entry->commits, [&](const auto& item) { return item.first.get() == &state; });
    if (queued != entry->commits.end()) {
        // A geometry-only commit may retain a DMA-BUF containing the old
        // frame. Match the configure to a new attachment or actual repaint.
        const bool attachesBuffer = state.updated.bits.buffer && state.buffer;
        const bool repaintsCurrentBuffer = state.updated.bits.damage && !state.updated.bits.buffer && surface->m_current.texture &&
            (!state.damage.empty() || !state.bufferDamage.empty());
        if (attachesBuffer || repaintsCurrentBuffer)
            entry->firstFrame.paintedMode = queued->second;
        entry->commits.erase(entry->commits.begin(), std::next(queued));
    }
    apply();
    entry = std::ranges::find(opening, w, &Opening::window);
    if (entry == opening.end() || !entry->firstFrame.requiredMode) return;
    if (entry->firstFrame.readyFor(*entry->firstFrame.requiredMode)) {
        stopObserving(w);
    } else if (w->mapped()) {
        // Keep frame callbacks flowing while the first visible frame waits
        // for its configure. The client can draw without being onscreen.
        surface->frame(Time::steadyNow());
    }
}

void observeConfigure(const wl_protocol_logger_message* msg, wl_protocol_logger_type direction) {
    const auto xdg = CXDGSurfaceResource::fromResource(msg->resource);
    const auto w = xdg && xdg->m_toplevel ? xdg->m_toplevel->m_window.lock() : nullptr;
    if (!w) return;
    const auto entry = std::ranges::find(opening, w, &Opening::window);
    if (entry == opening.end()) return;
    const std::string_view name = msg->message->name;
    if (direction == WL_PROTOCOL_LOGGER_EVENT && name == "configure") {
        entry->configures.emplace_back(msg->arguments[0].u, entry->sent);
    } else if (direction == WL_PROTOCOL_LOGGER_REQUEST && name == "ack_configure") {
        const auto configured = std::ranges::find(entry->configures, msg->arguments[0].u,
                                                 &std::pair<uint32_t, Fullscreen::eFullscreenMode>::first);
        if (configured == entry->configures.end()) return;
        entry->acknowledged = configured->second;
        entry->configures.erase(entry->configures.begin(), std::next(configured));
    }
}

// Hyprland 0.57.2 ignores set_maximized before mapping. Use the same
// pending policy as native fullscreen so that window rules still apply.
void initialModeRequest(void*, wl_protocol_logger_type direction, const wl_protocol_logger_message* msg) {
    const std::string_view resource = wl_resource_get_class(msg->resource);
    const std::string_view name = msg->message->name;
    if (name != "configure" && name != "ack_configure" && name != "set_fullscreen" &&
        name != "set_maximized" && name != "unset_maximized" && name != "unset_fullscreen") return;
    if (!wl_resource_get_user_data(msg->resource)) return;
    if (resource == "xdg_surface") {
        observeConfigure(msg, direction);
        return;
    }
    if (resource != "xdg_toplevel") return;
    const auto top = CXDGToplevelResource::fromResource(msg->resource);
    if (direction == WL_PROTOCOL_LOGGER_EVENT) {
        if (name != "configure" || !top || msg->arguments_count != 3 || !msg->arguments[2].a) return;
        const auto w = top->m_window.lock();
        if (!w) return;
        const auto entry = std::ranges::find(opening, w, &Opening::window);
        if (entry == opening.end()) return;
        const auto* flags = static_cast<const uint32_t*>(msg->arguments[2].a->data);
        const auto count = msg->arguments[2].a->size / sizeof(*flags);
        entry->sent = Fullscreen::FSMODE_NONE;
        for (size_t i = 0; i < count; ++i) {
            if (flags[i] == XDG_TOPLEVEL_STATE_FULLSCREEN) {
                entry->sent = Fullscreen::FSMODE_FULLSCREEN;
                break;
            }
            if (flags[i] == XDG_TOPLEVEL_STATE_MAXIMIZED) entry->sent = Fullscreen::FSMODE_MAXIMIZED;
        }
        return;
    }
    if (!top || !top->m_owner || top->m_owner->m_mapped) return;
    const auto window = top->m_window.lock();
    if (!window || window->mapped()) return;
    auto& policy = window->fullscreenPolicy();
    const auto it = std::ranges::find(opening, window, &Opening::window);
    if (it == opening.end()) return;
    if ((name == "set_fullscreen" || name == "set_maximized") && top->m_owner->m_initialCommit && !it->initialCommit) {
        // Wait for the initial commit so static rules and the final request
        // are known before the client paints its first buffer.
        it->initialCommit = top->m_owner->m_events.commit.listen([owner = top->m_owner] {
            const auto xdg = owner.lock();
            if (!xdg || !xdg->m_initialCommit || !xdg->m_toplevel) return;
            const auto w = xdg->m_toplevel->m_window.lock();
            if (!w) return;
            const auto& request = w->fullscreenPolicy().pendingClientRequest();
            if (!request.mode) return;
            const auto originalSize = configureInitialMode(xdg, *request.mode, request.monitor);
            if (*request.mode == Fullscreen::FSMODE_FULLSCREEN && originalSize) {
                const auto entry = std::ranges::find(opening, w, &Opening::window);
                if (entry != opening.end()) entry->beforeFullscreen = originalSize;
            }
        });
    }
    if (name == "set_fullscreen") {
        // Restored sessions may request fullscreen just after the empty
        // commit, while the initial configure is still queued for delivery.
        if (!top->m_owner->m_initialCommit && !it->beforeFullscreen && msg->arguments_count > 0) {
            std::optional<MONITORID> requestedMonitor;
            if (msg->arguments[0].o) {
                const auto output = CWLOutputResource::fromResource(reinterpret_cast<wl_resource*>(msg->arguments[0].o));
                const auto monitor = output ? output->m_monitor.lock() : nullptr;
                if (!monitor) return;
                requestedMonitor = monitor->m_id;
            }
            it->beforeFullscreen = configureInitialMode(top->m_owner.lock(), Fullscreen::FSMODE_FULLSCREEN, requestedMonitor);
        }
        return;
    }
    if (name == "unset_fullscreen") {
        if (it->beforeFullscreen) {
            top->setSize(*it->beforeFullscreen);
            if (top->m_parent) top->setFullscreen(false);
            it->beforeFullscreen.reset();
        }
        if (it->maximized) {
            policy.setPendingClientRequest(Fullscreen::FSMODE_MAXIMIZED);
            if (!top->m_owner->m_initialCommit)
                configureInitialMode(top->m_owner.lock(), Fullscreen::FSMODE_MAXIMIZED, std::nullopt);
        }
        return;
    }
    it->maximized = name == "set_maximized";
    if (!it->maximized) {
        policy.clearPendingClientMode(Fullscreen::FSMODE_MAXIMIZED);
        return;
    }
    if (!policy.pendingClientRequest().mode)
        policy.setPendingClientRequest(Fullscreen::FSMODE_MAXIMIZED);
}

void observeInitialRequests(const PHLWINDOW& window) {
    if (!window || window->backend().type() != Desktop::View::eBackendType::WINDOW_BACKEND_WAYLAND) return;
    const auto surface = window->backend().surface();
    if (!surface || !surface->client()) return;
    Opening entry{};
    entry.window = window;
    entry.queuedCommit = surface->m_events.stateCommit.listen([ref = PHLWINDOWREF{window}](const WP<SSurfaceState>& state) {
        const auto current = std::ranges::find(opening, ref, &Opening::window);
        if (current == opening.end()) return;
        std::erase_if(current->commits, [](const auto& item) { return item.first.expired(); });
        current->commits.emplace_back(state, current->acknowledged);
    });
    opening.push_back(std::move(entry));
    if (!initialRequests)
        initialRequests = wl_display_add_protocol_logger(wl_client_get_display(surface->client()), initialModeRequest, nullptr);
}

void updateMaximized(const PHLWINDOW& window) {
    if (!window || !window->mapped() || !window->m_workspace ||
        window->backend().type() != Desktop::View::eBackendType::WINDOW_BACKEND_WAYLAND) return;
    const auto surface = window->backend().surface();
    if (!surface || !surface->m_role || surface->m_role->role() != SURFACE_ROLE_XDG_SHELL) return;
    const auto xdg = static_cast<CXDGSurfaceRole*>(surface->m_role.get())->m_xdgSurface.lock();
    if (!xdg || !xdg->m_mapped || !xdg->m_toplevel) return;

    // Hyprland 0.57.2 sets this bit unconditionally on map. Respect explicit
    // client/internal mode differences and leave all other xdg states intact.
    const auto client = Fullscreen::controller()->getFullscreenModes(window).client;
    const bool maximized = !syncMaximized || client == Fullscreen::FSMODE_MAXIMIZED;
    xdg->m_toplevel->setMaximized(maximized);
}

void onOpen(const PHLWINDOW& window) {
    // The native pending request has room for only one mode.
    const auto it = std::ranges::find(opening, window, &Opening::window);
    if (it != opening.end() && it->maximized && window->mapped() && window->m_workspace &&
        !window->fullscreenPolicy().requestSuppression().maximize &&
        Fullscreen::controller()->getFullscreenModes(window).client == Fullscreen::FSMODE_FULLSCREEN)
        window->fullscreenPolicy().setRestoreClientMaximized(true);
    updateMaximized(window);
    if (it != opening.end() && window->mapped() && window->m_workspace) {
        const auto modes = Fullscreen::controller()->getFullscreenModes(window);
        if (modes.internal == modes.client && modes.client != Fullscreen::FSMODE_NONE && !it->firstFrame.readyFor(modes.client)) {
            auto& fade = window->presentation().alpha(Desktop::View::WINDOW_ALPHA_FADE);
            if (fade) {
                it->firstFrame.requiredMode = modes.client;
                it->openingFade = fade->goal();
                fade->setValueAndWarp(0.F);
                return;
            }
        }
    }
    stopObserving(window);
}
}

void installWaylandHooks(void* handle) {
    for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "requestClientFullscreen")) {
        if (match.demangled != "Desktop::View::CWindow::requestClientFullscreen(Desktop::View::SClientFullscreenRequest const&)") continue;
        requestHook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&clientRequest));
        if (requestHook && requestHook->hook()) break;
        requestHook = nullptr;
    }
    if (!requestHook) throw std::runtime_error("Unable to hook CWindow::requestClientFullscreen");
    for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "commitState")) {
        if (match.demangled != "CWLSurfaceResource::commitState(SSurfaceState&)") continue;
        commitHook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&commitSurface));
        if (commitHook && commitHook->hook()) break;
        commitHook = nullptr;
    }
    if (!commitHook) {
        removeWaylandHooks();
        throw std::runtime_error("Unable to hook CWLSurfaceResource::commitState");
    }
    for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "scheduleState")) {
        if (match.demangled != "CWLSurfaceResource::scheduleState(Hyprutils::Memory::CWeakPointer<SSurfaceState>)") continue;
        scheduleHook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&scheduleSurface));
        if (scheduleHook && scheduleHook->hook()) break;
        scheduleHook = nullptr;
    }
    if (!scheduleHook) {
        removeWaylandHooks();
        throw std::runtime_error("Unable to hook CWLSurfaceResource::scheduleState");
    }
    for (const auto& match : HyprlandAPI::findFunctionsByName(handle, "calculateUVForSurface")) {
        if (!match.demangled.starts_with("Render::IElementRenderer::calculateUVForSurface(")) continue;
        geometryHook = HyprlandAPI::createFunctionHook(handle, match.address, reinterpret_cast<void*>(&surfaceUV));
        if (!geometryHook || !geometryHook->hook()) break;
        for (const auto& candidate : HyprlandAPI::findFunctionsByName(handle, "windowSurfaceAt")) {
            if (candidate.demangled != "Desktop::CViewHitTester::windowSurfaceAt(Hyprutils::Math::Vector2D const&, "
                                        "Hyprutils::Memory::CSharedPointer<Desktop::View::CWindow>, Hyprutils::Math::Vector2D&) const") continue;
            inputHook = HyprlandAPI::createFunctionHook(handle, candidate.address, reinterpret_cast<void*>(&windowSurfaceAt));
            if (inputHook && inputHook->hook()) return;
            break;
        }
        geometryHook->unhook();
        geometryHook = nullptr;
        throw std::runtime_error("Unable to hook CViewHitTester::windowSurfaceAt");
    }
    throw std::runtime_error("Unable to hook IElementRenderer::calculateUVForSurface");
}

void removeWaylandHooks() {
    if (scheduleHook) scheduleHook->unhook();
    scheduleHook = nullptr;
    if (commitHook) commitHook->unhook();
    commitHook = nullptr;
    if (requestHook) requestHook->unhook();
    requestHook = nullptr;
    if (inputHook) inputHook->unhook();
    inputHook = nullptr;
    if (geometryHook) geometryHook->unhook();
    geometryHook = nullptr;
}

void setMaximizedSync(bool enable) {
    if (syncMaximized == enable) return;
    syncMaximized = enable;
    if (enable) {
        created = Event::bus()->m_events.window.create.listen(observeInitialRequests);
        opened = Event::bus()->m_events.window.openLate.listen(onOpen);
        destroyed = Event::bus()->m_events.window.destroy.listen(stopObserving);
        closed = Event::bus()->m_events.window.close.listen(stopObserving);
        fullscreenChanged = Event::bus()->m_events.window.fullscreen.listen([](const PHLWINDOW& w) {
            updateMaximized(w);
            const auto entry = std::ranges::find(opening, w, &Opening::window);
            if (entry != opening.end() && entry->firstFrame.requiredMode &&
                Fullscreen::controller()->getFullscreenModes(w).client != *entry->firstFrame.requiredMode)
                stopObserving(w);
        });
        rulesChanged = Event::bus()->m_events.window.updateRules.listen(updateMaximized);
    } else {
        if (initialRequests) wl_protocol_logger_destroy(initialRequests);
        initialRequests = nullptr;
        for (auto& entry : opening) releaseOpeningFade(entry);
        opening.clear();
        queuedXdgStates.clear();
        destroyed.reset();
        closed.reset();
        created.reset();
        opened.reset();
        fullscreenChanged.reset();
        rulesChanged.reset();
    }
    for (const auto& window : Desktop::windowState()->windows()) updateMaximized(window);
}
}
