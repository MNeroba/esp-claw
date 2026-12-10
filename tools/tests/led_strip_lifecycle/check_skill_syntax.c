/* SPDX-License-Identifier: Apache-2.0 */
/* Compile-only check for the bundled light_switch LED skill script. It is not
 * executed because the device runtime supplies args/arg_schema and hardware. */
#include <stdio.h>

#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <script.lua>\n", argv[0]);
        return 2;
    }
    lua_State *L = luaL_newstate();
    if (!L) return 2;
    luaL_openlibs(L);
    int status = luaL_loadfile(L, argv[1]);
    if (status != LUA_OK) {
        fprintf(stderr, "Lua syntax error: %s\n", lua_tostring(L, -1));
    }
    lua_close(L);
    return status == LUA_OK ? 0 : 1;
}
