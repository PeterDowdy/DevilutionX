#pragma once

#include <expected>
#include <string_view>

#include <function_ref.hpp>
#include <sol/forward.hpp>

#include "utils/attributes.h"

namespace devilution {

void LuaInitialize();
/**
 * Whether the game's own additions to its towns (the Rising Sun built into Tristram, lua/devilutionx/risingsun.lua) are made when the mods are
 * (re)loaded: always in the game. Tests alone switch it off, for Tristram as built in 1997 (the timedemo's recording, the custom-towns tests).
 */
extern DVL_API_FOR_TEST bool BuiltInTownAdditions;

void LuaReloadActiveMods();
void LuaShutdown();

sol::state &GetLuaState();
sol::environment CreateLuaSandbox();
sol::object SafeCallResult(sol::protected_function_result result, bool optional);
sol::table *GetLuaEvents();

/** Adds a handler to be called when mods status changes after the initial startup. */
void AddModsChangedHandler(tl::function_ref<void()> callback);

} // namespace devilution
