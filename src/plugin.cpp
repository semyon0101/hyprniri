#include "bootstrap.hpp"
#include "floating.hpp"
#include "geometry.hpp"
#include "motion.hpp"
#include "transitions.hpp"
#include "wayland.hpp"
#include <hyprland/src/desktop/rule/windowRule/WindowRuleApplicator.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowBackend.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/layout/algorithm/Algorithm.hpp>
#include <hyprland/src/layout/algorithm/tiled/scrolling/ScrollingAlgorithm.hpp>
#include <hyprland/src/layout/space/Space.hpp>
#include <hyprland/src/layout/target/WindowTarget.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/pointer/PointerController.hpp>
#include <hyprland/src/protocols/core/Compositor.hpp>
#include <hyprland/src/workspace/HLWorkspace.hpp>
#include <wayland-server-core.h>

namespace {
using namespace Layout::Tiled;
WP<SScrollingData> active;
hyprniri::Motion motion;
bool inertia = true, snap = true, warp = true, preserveVisibility = false;
std::vector<std::pair<WP<SColumnData>, float>> columnWidths;

CScrollingAlgorithm *
layout(const PHLMONITOR &monitor = Desktop::focusState()->monitor()) {
  if (!monitor)
    return nullptr;
  const auto ws = monitor->m_activeSpecialWorkspace
                      ? monitor->m_activeSpecialWorkspace
                      : monitor->m_activeWorkspace;
  if (!ws || !ws->space() || !ws->space()->algorithm())
    return nullptr;
  return dynamic_cast<CScrollingAlgorithm *>(
      ws->space()->algorithm()->tiledAlgo().get());
}

bool alignLeft = false;
CFunctionHook *cameraHook = nullptr;

double cameraOffset(CScrollTapeController *tape, const CBox &area,
                    bool fullscreenOnOne) {
  const auto original =
      reinterpret_cast<decltype(&cameraOffset)>(cameraHook->m_original);
  const double offset = original(tape, area, fullscreenOnOne);
  // Keep Hyprland's offset for overflowing layouts and active drags.
  if (!alignLeft || offset >= 0 || tape->getDirection() != SCROLL_DIR_RIGHT ||
      tape->getScrollInhibitor().isInhibited ||
      tape->calculateMaxExtent(area, fullscreenOnOne) > area.w)
    return offset;
  tape->setOffset(0);
  return 0;
}

void installCameraHook(HANDLE handle) {
  for (const auto &match :
       HyprlandAPI::findFunctionsByName(handle, "calculateCameraOffset")) {
    if (match.demangled !=
        "Layout::Tiled::CScrollTapeController::calculateCameraOffset(Hyprutils:"
        ":Math::CBox const&, bool)")
      continue;
    cameraHook = HyprlandAPI::createFunctionHook(
        handle, match.address, reinterpret_cast<void *>(&cameraOffset));
    if (cameraHook && cameraHook->hook())
      return;
    break;
  }
  throw std::runtime_error(
      "Unable to hook CScrollTapeController::calculateCameraOffset");
}

// Keep the scrolling tape and its logical coordinates intact. Only replace
// the inset visual box of a layout-managed maximized tile.
CFunctionHook *positionHook = nullptr;
void positionTile(Layout::CWindowTarget *target, const Layout::STargetBox &box,
                  uint8_t flags) {
  const auto original =
      reinterpret_cast<decltype(&positionTile)>(positionHook->m_original);
  const auto window = target->window();
  const auto space = target->space();
  if (window && space && !target->floating() && space->algorithm() &&
      Fullscreen::controller()->getFullscreenModes(window).internal ==
          Fullscreen::FSMODE_MAXIMIZED &&
      Fullscreen::controller()->layoutManagedFS(window) &&
      dynamic_cast<CScrollingAlgorithm *>(
          space->algorithm()->tiledAlgo().get())) {
    if (const auto monitor = window->m_monitor.lock()) {
      auto adjusted = box;
      adjusted.visualBox = hyprniri::maximizedBox(
          box.logicalBox, monitor->logicalBoxMinusReserved());
      return original(target, adjusted, flags);
    }
  }
  original(target, box, flags);
}

void installPositionHook(HANDLE handle) {
  for (const auto &match :
       HyprlandAPI::findFunctionsByName(handle, "setPositionGlobal")) {
    if (match.demangled != "Layout::CWindowTarget::setPositionGlobal(Layout::"
                           "STargetBox const&, unsigned char)")
      continue;
    positionHook = HyprlandAPI::createFunctionHook(
        handle, match.address, reinterpret_cast<void *>(&positionTile));
    if (positionHook && positionHook->hook())
      return;
    break;
  }
  throw std::runtime_error("Unable to hook CWindowTarget::setPositionGlobal");
}

// Hyprland starts hiding neighboring tiles as soon as the target geometry
// covers the screen, even while their current geometry is still in view.
// Override only this channel for the duration of the window render pass.
CHyprSignalListener renderListener;
std::vector<std::pair<PHLWINDOWREF, float>> savedAlpha;

void restoreAlpha() {
  for (const auto &[ref, value] : savedAlpha) {
    if (auto window = ref.lock()) {
      auto &alpha =
          window->presentation().alpha(Desktop::View::WINDOW_ALPHA_FULLSCREEN);
      if (alpha)
        alpha->value() = value;
    }
  }
  savedAlpha.clear();
}

void onRender(const Event::SRenderStageEvent &event) {
  if (event.stage == RENDER_POST_WINDOWS || event.stage == RENDER_POST) {
    restoreAlpha();
    return;
  }
  if (!preserveVisibility || event.stage != RENDER_PRE_WINDOWS)
    return;
  restoreAlpha();
  const auto &monitor = event.monitor;
  auto *algo = layout(monitor);
  if (!algo)
    return;
  const auto ws = monitor->m_activeSpecialWorkspace
                      ? monitor->m_activeSpecialWorkspace
                      : monitor->m_activeWorkspace;
  const auto cover = Fullscreen::controller()->getFullscreenWindow(ws, true);
  if (cover && (cover->isFloating() ||
                !Fullscreen::controller()->layoutManagedFS(cover)))
    return;
  const auto center = algo->getColumnAtViewportCenter();
  const auto data = center ? center->scrollingData.lock() : nullptr;
  if (!data)
    return;
  for (const auto &column : data->columns) {
    for (const auto &item : column->targetDatas) {
      const auto target = item->target.lock();
      const auto window = target ? target->window() : nullptr;
      if (!window || window->m_workspace != ws || !window->mapped() ||
          window->isHidden() || window->isFloating())
        continue;
      auto &presentation = window->presentation();
      auto &alpha = presentation.alpha(Desktop::View::WINDOW_ALPHA_FULLSCREEN);
      if (!alpha || alpha->value() == 1.F ||
          !presentation.visibleOnMonitor(monitor))
        continue;
      savedAlpha.emplace_back(window, alpha->value());
      alpha->value() = 1.F;
    }
  }
}

void release() {
  if (auto data = active.lock())
    data->controller->getScrollInhibitor().isInhibited = false;
  active.reset();
}

int start(lua_State *L) {
  release();
  auto *algo = layout();
  if (!algo || algo->primaryViewportSize() <= 0)
    return 0;
  auto col = algo->getColumnAtViewportCenter();
  auto data = col ? col->scrollingData.lock() : nullptr;
  if (!data || !data->controller->isPrimaryHorizontal() ||
      data->controller->isReversed() || data->columns.size() < 2 ||
      data->controller->getScrollInhibitor().isInhibited)
    return 0;

  motion = {};
  motion.alignLeft = alignLeft;
  for (const auto &c : data->columns)
    motion.edges.push_back(motion.edges.back() + c->getColumnWidth());
  motion.origin = motion.offset = motion.limit(algo->normalizedTapeOffset());
  motion.lastTime = lua_tonumber(L, 1);
  active = data;
  return 0;
}

int update(lua_State *L) {
  auto data = active.lock();
  if (!data)
    return 0;
  auto *algo = layout();
  if (!algo || data->algorithm != algo ||
      data->columns.size() + 1 != motion.edges.size() ||
      algo->primaryViewportSize() <= 0) {
    release();
    return 0;
  }
  motion.update(-lua_tonumber(L, 1), lua_tonumber(L, 2));
  // Keep focus-driven recalculations at the gesture position even when a
  // maximized window stops covering the viewport and changes the work area.
  auto &lock = data->controller->getScrollInhibitor();
  lock.offsetWhenInhibited = motion.offset * algo->primaryViewportSize();
  lock.isInhibited = true;
  data->controller->setOffset(lock.offsetWhenInhibited);
  data->recalculate(true);
  return 0;
}

int finish(lua_State *L) {
  auto data = active.lock();
  release();
  if (!data)
    return 0;
  auto *algo = layout();
  if (!algo || data->algorithm != algo ||
      data->columns.size() + 1 != motion.edges.size())
    return 0;
  const auto landing = motion.finish(lua_tonumber(L, 1), inertia, snap);
  const bool cancel =
      lua_toboolean(L, 2) || std::abs(motion.displacement) < 0.01;
  const auto target = data->columns[landing.column];
  data->controller->setOffset((cancel ? motion.origin : landing.offset) *
                              algo->primaryViewportSize());
  data->recalculate();
  if (!cancel && layout() == algo) {
    algo->focusColumn(target);
    if (const auto w = Desktop::focusState()->window(); warp && w)
      Pointer::pointerController()->warpTo(w->middle());
  }
  return 0;
}

// A column is shared by all its stacked windows. Keep its saved width even
// when focus changes within the stack, without keeping a removed column alive.
int maximizeColumn(lua_State *) {
  auto *algo = layout();
  auto column = algo ? algo->currentColumn() : nullptr;
  auto data = column ? column->scrollingData.lock() : nullptr;
  if (!data || active.lock())
    return 0;
  std::erase_if(columnWidths,
                [](const auto &entry) { return !entry.first.lock(); });
  auto it = std::ranges::find_if(columnWidths, [&](const auto &entry) {
    return entry.first.lock() == column;
  });
  const auto width = column->getColumnWidth();
  if (it != columnWidths.end() && std::abs(width - 1.F) < 1e-5F) {
    column->setColumnWidth(it->second);
    columnWidths.erase(it);
  } else {
    if (it != columnWidths.end())
      columnWidths.erase(it);
    columnWidths.emplace_back(column, width);
    column->setColumnWidth(1.F);
  }
  data->centerOrFitCol(column);
  data->recalculate();
  return 0;
}

CHyprSignalListener workspaceListener;
wl_event_source *pendingFocus = nullptr;
PHLWORKSPACEREF focusTarget;

void cancelPendingFocus() {
  if (pendingFocus)
    wl_event_source_remove(pendingFocus);
  pendingFocus = nullptr;
  focusTarget.reset();
}

CHyprSignalListener activeWindowListener, moveWindowListener;
struct {
  PHLWINDOWREF window;
  PHLWORKSPACEREF ws;
  size_t col = 0;
} lastActive;
std::vector<std::pair<PHLWORKSPACEREF, PHLWINDOWREF>> pendingLeftFocus;
void onWindowActive(const PHLWINDOW &w, Desktop::eFocusReason) {
  if (!w || !w->mapped() || !w->m_workspace)
    return;
  auto *algo =
      w->m_workspace->space() && w->m_workspace->space()->algorithm()
          ? dynamic_cast<CScrollingAlgorithm *>(
                w->m_workspace->space()->algorithm()->tiledAlgo().get())
          : nullptr;
  const auto center = algo ? algo->getColumnAtViewportCenter() : nullptr;
  const auto data = center ? center->scrollingData.lock() : nullptr;
  if (!data)
    return;
  for (size_t c = 0; c < data->columns.size(); ++c) {
    for (const auto &item : data->columns[c]->targetDatas) {
      if (const auto t = item->target.lock(); t && t->window() == w) {
        lastActive = {w, w->m_workspace, c};
        return;
      }
    }
  }
}

void onWindowMove(const PHLWINDOW &w, const PHLWORKSPACE &targetWs) {
  if (!w || lastActive.window.lock() != w)
    return;
  const auto srcWs = lastActive.ws.lock();
  if (!srcWs || srcWs == targetWs)
    return;

  PHLWINDOW left = nullptr;
  if (lastActive.col > 0 && srcWs->space() && srcWs->space()->algorithm()) {
    if (auto *algo = dynamic_cast<CScrollingAlgorithm *>(
            srcWs->space()->algorithm()->tiledAlgo().get())) {
      const auto center = algo->getColumnAtViewportCenter();
      const auto data = center ? center->scrollingData.lock() : nullptr;
      if (data && lastActive.col - 1 < data->columns.size()) {
        const auto &items = data->columns[lastActive.col - 1]->targetDatas;
        if (!items.empty()) {
          if (const auto t = items.front()->target.lock()) {
            const auto candidate = t->window();
            if (candidate && candidate->mapped() && !candidate->isHidden() &&
                candidate->m_workspace == srcWs)
              left = candidate;
          }
        }
      }
    }
  }
  srcWs->rememberFocusedWindow(left);
  std::erase_if(pendingLeftFocus, [&](const auto &e) {
    return e.first.expired() || e.first.lock() == srcWs;
  });
  if (left)
    pendingLeftFocus.emplace_back(srcWs, left);
}

// Native swipes refocus under the pointer after workspace.active. Wait for
// that pass and leave existing window and layer focus untouched.
void restoreWorkspaceFocus(void *) {
  pendingFocus = nullptr;
  const auto ws = focusTarget.lock();
  focusTarget.reset();
  const auto focus = Desktop::focusState();
  const auto monitor = focus->monitor();
  if (!ws || !monitor || monitor->m_activeWorkspace != ws ||
      monitor->m_activeSpecialWorkspace || !layout(monitor))
    return;

  std::erase_if(pendingLeftFocus,
                [](const auto &e) { return e.first.expired(); });
  if (auto it = std::ranges::find_if(
          pendingLeftFocus,
          [&](const auto &e) { return e.first.lock() == ws; });
      it != pendingLeftFocus.end()) {
    const auto left = it->second.lock();
    pendingLeftFocus.erase(it);
    if (left && left->mapped() && !left->isHidden() &&
        left->m_workspace == ws) {
      focus->fullWindowFocus(left, Desktop::FOCUS_REASON_WORKSPACE_CHANGE);
      return;
    }
  }

  if (focus->window() || focus->surface())
    return;
  const auto window = ws->getLastFocusedWindow();
  if (window && window->mapped() && !window->isHidden() &&
      window->m_workspace == ws)
    focus->fullWindowFocus(window, Desktop::FOCUS_REASON_WORKSPACE_CHANGE);
}

void onWorkspace(const PHLWORKSPACE &workspace) {
  cancelPendingFocus();
  auto window = workspace ? workspace->getLastFocusedWindow() : nullptr;
  if (!window || !window->mapped()) {
    if (auto it = std::ranges::find_if(
            pendingLeftFocus,
            [&](const auto &e) { return e.first.lock() == workspace; });
        it != pendingLeftFocus.end())
      window = it->second.lock();
  }
  if (!window || !window->mapped())
    return;
  const auto surface = window->backend().surface();
  if (!surface || !surface->client())
    return;
  auto *loop =
      wl_display_get_event_loop(wl_client_get_display(surface->client()));
  focusTarget = workspace;
  pendingFocus = wl_event_loop_add_idle(loop, restoreWorkspaceFocus, nullptr);
}

int toggleFullscreen(lua_State *) {
  const auto window = Desktop::focusState()->window();
  if (!window || !window->mapped() || !window->m_workspace)
    return 0;

  const auto &controller = Fullscreen::controller();
  const auto modes = controller->getFullscreenModes(window);
  const auto next = modes.internal == Fullscreen::FSMODE_FULLSCREEN
                        ? Fullscreen::FSMODE_NONE
                        : Fullscreen::FSMODE_FULLSCREEN;
  // The client request path saves and restores maximization per window.
  // Keep internal-only changes for windows with independent client state.
  if (window->m_ruleApplicator->syncFullscreen().valueOrDefault() &&
      modes.internal == modes.client)
    controller->setFullscreenMode(window, std::nullopt, next);
  else
    controller->setFullscreenMode(window, next);
  return 0;
}

int configure(lua_State *L) {
  release();
  if (!workspaceListener)
    workspaceListener =
        Event::bus()->m_events.workspace.active.listen(onWorkspace);
  if (!activeWindowListener)
    activeWindowListener =
        Event::bus()->m_events.window.active.listen(onWindowActive);
  if (!moveWindowListener)
    moveWindowListener =
        Event::bus()->m_events.window.moveToWorkspace.listen(onWindowMove);
  inertia = lua_toboolean(L, 1);
  snap = lua_toboolean(L, 2);
  warp = lua_toboolean(L, 3);
  preserveVisibility = lua_toboolean(L, 4);
  hyprniri::setFloatingAbove(lua_toboolean(L, 5));
  alignLeft = lua_toboolean(L, 7);
  hyprniri::setMaximizedSync(lua_toboolean(L, 6));
  return 0;
}
} // namespace

APICALL EXPORT std::string PLUGIN_API_VERSION() { return HYPRLAND_API_VERSION; }

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
  if (std::string(__hyprland_api_get_hash()) !=
      __hyprland_api_get_client_hash())
    throw std::runtime_error(
        "Rebuild hyprniri with the running Hyprland headers");
  for (const auto &[name, callback] :
       std::initializer_list<std::pair<const char *, lua_CFunction>>{
           {"setup", hyprniri::setup},
           {"toggle_fullscreen", toggleFullscreen},
           {"_configure", configure},
           {"_start", start},
           {"_update", update},
           {"_finish", finish},
           {"_maximize_column", maximizeColumn}}) {
    if (!HyprlandAPI::addLuaFunction(handle, "hyprniri", name, callback))
      throw std::runtime_error("Unable to register hyprniri Lua callbacks");
  }
  installCameraHook(handle);
  installPositionHook(handle);
  hyprniri::installFloatingHook(handle);
  hyprniri::installWaylandHooks(handle);
  hyprniri::installTransitions(handle);
  renderListener = Event::bus()->m_events.render.stage.listen(onRender);
  return {"hyprniri", "Scrolling gestures and column controls",
          "hyprniri contributors", PLUGIN_VERSION};
}

APICALL EXPORT void PLUGIN_EXIT() {
  workspaceListener.reset();
  cancelPendingFocus();
  hyprniri::setMaximizedSync(false);
  hyprniri::removeTransitions();
  hyprniri::removeWaylandHooks();
  hyprniri::removeFloatingHook();
  if (positionHook)
    positionHook->unhook();
  if (cameraHook)
    cameraHook->unhook();
  renderListener.reset();
  restoreAlpha();
  release();
  columnWidths.clear();
  activeWindowListener.reset();
  moveWindowListener.reset();
  lastActive = {};
  pendingLeftFocus.clear();
}
