#pragma once
#include <lua.hpp>
#include "api.hpp"

namespace hyprniri {
inline int setup(lua_State* L) {
    lua_settop(L, 1);
    if (luaL_loadbufferx(L, HYPRNIRI_SOURCE, sizeof(HYPRNIRI_SOURCE)-1, "@hyprniri/api.lua", "t") != LUA_OK)
        return lua_error(L);
    lua_getglobal(L, "hl");
    lua_getfield(L, -1, "plugin");
    lua_getfield(L, -1, "hyprniri");
    lua_remove(L, -2);
    lua_remove(L, -2);
    lua_pushvalue(L, 1);
    lua_call(L, 2, 1);
    return 1;
}
}
