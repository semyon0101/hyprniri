#include "bootstrap.hpp"
#include <cstdio>

int main() {
    auto* L = luaL_newstate();
    if (!L) return 1;
    luaL_openlibs(L);
    lua_pushcfunction(L, hyprniri::setup);
    lua_setglobal(L, "setup");
    const int status = luaL_dofile(L, "tests/api.lua");
    if (status != LUA_OK) std::fprintf(stderr, "%s\n", lua_tostring(L, -1));
    lua_close(L);
    return status == LUA_OK ? 0 : 1;
}
