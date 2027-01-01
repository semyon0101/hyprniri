#pragma once

namespace hyprniri {
void installWaylandHooks(void* handle);
void removeWaylandHooks();
void setMaximizedSync(bool enable);
}
