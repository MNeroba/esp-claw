#pragma once

/* Minimal cap_lua surface for the Lua storage syntax check. */
#include "esp_err.h"
#include "lua.h"

esp_err_t cap_lua_register_module(const char *name, lua_CFunction function);
