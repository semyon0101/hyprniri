#include "wayland.hpp"
#include "geometry.hpp"
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/desktop/view/window/WindowFullscreenPolicy.hpp>
#include <wayland-server-core.h>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/state/ViewHitTester.hpp>
#include <hyprland/src/desktop/view/window/WindowBackend.hpp>
#include <hyprland/src/protocols/core/Compositor.hpp>
#include <hyprland/src/protocols/XDGShell.hpp>
#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/ElementRenderer.hpp>
#include <list>

namespace hyprniri {
namespace {
CHyprSignalListener created, opened, destroyed, closed, titleChanged, fullscreenChanged, rulesChanged;
bool syncMaximized = false;
CFunctionHook* geometryHook = nullptr;
CFunctionHook* inputHook = nullptr;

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
std::vector<PHLWINDOWREF> opening;

void stopObserving(const PHLWINDOWREF& window) {
    std::erase_if(opening, [&](const auto& ref) { return ref == window || ref.expired(); });
    if (opening.empty() && initialRequests) {
        wl_protocol_logger_destroy(initialRequests);
        initialRequests = nullptr;
    }
}

// Hyprland 0.57.2 ignores set_maximized before mapping. Use the same
// pending policy as native fullscreen so that window rules still apply.
void initialModeRequest(void*, wl_protocol_logger_type direction, const wl_protocol_logger_message* msg) {
    if (direction != WL_PROTOCOL_LOGGER_REQUEST) return;
    const std::string_view name = msg->message->name;
    if (name != "set_maximized" && name != "unset_maximized") return;
    if (std::string_view{wl_resource_get_class(msg->resource)} != "xdg_toplevel" ||
        !wl_resource_get_user_data(msg->resource)) return;
    const auto top = CXDGToplevelResource::fromResource(msg->resource);
    if (!top || !top->m_owner || top->m_owner->m_mapped) return;
    const auto window = top->m_window.lock();
    if (!window || window->mapped()) return;
    auto& policy = window->fullscreenPolicy();
    if (name == "unset_maximized") {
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
    opening.emplace_back(window);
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
    const bool maximized = !syncMaximized ||
        Fullscreen::controller()->getFullscreenModes(window).client == Fullscreen::FSMODE_MAXIMIZED;
    xdg->m_toplevel->setMaximized(maximized);
}

// Vivaldi may restore a half-width browser view inside a fullscreen buffer.
// Give it the final geometry first, then deliver fullscreen when its UI is
// ready. The compositor keeps its native fullscreen mode throughout.
struct PendingFullscreen {
    PHLWINDOWREF window;
    wl_event_source* timer = nullptr;
    ~PendingFullscreen() { if (timer) wl_event_source_remove(timer); }
};
std::list<PendingFullscreen> pending;

void finishFullscreen(PHLWINDOW window, bool notify = true) {
    const auto it = std::ranges::find_if(pending, [&](const auto& item) { return item.window == window; });
    if (it == pending.end()) return;
    pending.erase(it);
    if (notify && window && window->mapped() && window->m_workspace &&
        Fullscreen::controller()->getFullscreenModes(window).client == Fullscreen::FSMODE_FULLSCREEN)
        window->backend().setFullscreen(true);
}

void onOpen(const PHLWINDOW& window) {
    stopObserving(window);
    updateMaximized(window);
    if (!window || !window->mapped() || !window->m_workspace || window->isFloating() ||
        window->backend().type() != Desktop::View::eBackendType::WINDOW_BACKEND_WAYLAND) return;
    const auto& app = window->metadata().appID();
    if (app != "vivaldi-stable" && app != "vivaldi" && app != "vivaldi-snapshot") return;
    const auto modes = Fullscreen::controller()->getFullscreenModes(window);
    if (modes.internal != Fullscreen::FSMODE_FULLSCREEN || modes.client != Fullscreen::FSMODE_FULLSCREEN) return;

    const auto surface = window->backend().surface();
    if (!surface || !surface->client()) return;
    auto* loop = wl_display_get_event_loop(wl_client_get_display(surface->client()));
    auto& item = pending.emplace_back();
    item.window = window;
    // Some profiles start without a title change. Bound the wait in that case.
    item.timer = wl_event_loop_add_timer(loop, [](void* data) {
        auto* entry = static_cast<PendingFullscreen*>(data);
        auto w = entry->window.lock();
        if (w) finishFullscreen(w);
        else pending.remove_if([entry](const auto& p) { return &p == entry; });
        return 0;
    }, &item);
    if (!item.timer || wl_event_source_timer_update(item.timer, 5000) < 0) {
        pending.pop_back();
        return;
    }
    window->backend().setFullscreen(false);
}
}

void installGeometryHook(void* handle) {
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

void removeGeometryHook() {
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
        closed = Event::bus()->m_events.window.close.listen([](const PHLWINDOW& w) { finishFullscreen(w, false); });
        titleChanged = Event::bus()->m_events.window.title.listen([](const PHLWINDOW& w) {
            if (!pending.empty() && w && !w->metadata().title().empty()) finishFullscreen(w);
        });
        fullscreenChanged = Event::bus()->m_events.window.fullscreen.listen([](const PHLWINDOW& w) {
            finishFullscreen(w, false);
            updateMaximized(w);
        });
        rulesChanged = Event::bus()->m_events.window.updateRules.listen(updateMaximized);
    } else {
        if (initialRequests) wl_protocol_logger_destroy(initialRequests);
        initialRequests = nullptr;
        opening.clear();
        while (!pending.empty()) {
            auto w = pending.front().window.lock();
            if (w) finishFullscreen(w);
            else pending.pop_front();
        }
        destroyed.reset();
        closed.reset();
        titleChanged.reset();
        created.reset();
        opened.reset();
        fullscreenChanged.reset();
        rulesChanged.reset();
    }
    for (const auto& window : Desktop::windowState()->windows()) updateMaximized(window);
}
}
