/**
 * @file town.h
 *
 * Interface of functionality for rendering the town, towners and calling other render routines.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "engine/clx_sprite.hpp"
#include "interfac.h"
#include "levels/gendung.h"
#include "levels/town_data.h"

namespace devilution {

/**
 * @brief Check if hive can be opened by dropping rune bomb on a tile
 * @param position The position of the tile
 * @return True if the bomb would open hive
 */
bool OpensHive(Point position);

/**
 * @brief Check if grave can be opened by dropping cathedral map on a tile
 * @param position The position of the tile
 * @return True if the map would open the grave
 */
bool OpensGrave(Point position);

/**
 * @brief Initiate opening of hive by sending network messages and updating quest state
 */
void OpenHive();

/**
 * @brief Initiate opening of grave by sending network messages and updating quest state
 */
void OpenGrave();

/**
 * @brief Update the map to show the open hive
 */
void TownOpenHive();

/**
 * @brief Update the map to show the open grave
 */
void TownOpenGrave();

/**
 * @brief Update town to show clean/not poisoned water fountain
 */
void CleanTownFountain();

/**
 * @brief Initialize town level
 * @param entry Method of entry
 */
void CreateTown(lvl_entry entry);

/** @brief The quest of a TownQuestPiece by name ("butcher", "skeletonking", "warlord", "lazarus", "diablo", ...); nullopt if unknown. */
std::optional<int8_t> ParseTownQuestName(std::string_view name);
/** @brief Gives the town's quest squares (TownConfig::questPieces) their piece for quests that are done; part of building a town. */
void ApplyTownQuestPieces(const TownConfig &config);

/**
 * Town lighting (TownConfig::ambientLight, lights, decorations; docs/custom-towns.md "Light"). A town with an ambient light is lit as a dungeon
 * level is (dLight, the light tables, the heroes' and missiles' lights); without one (Tristram) it is drawn fully lit, exactly as before.
 */

/** @brief Called as a level starts loading: whether the level is a town with lights of its own (IsTownLit); forgets the last town's decorations. */
void PrepareTownLighting();
/** @brief Whether the game is in a town that has an ambient light (lit as a dungeon level), as of the last PrepareTownLighting. */
bool IsTownLit();
/**
 * @brief Once the town is built and the heroes are placed: the ambient light on every square, the town's lights (TownConfig::lights whose quest,
 * if any, is done), the local hero's light (again, on a loaded game), the decorations' sprites (not in headless mode). Does nothing for an unlit
 * town without decorations.
 */
void InitTownLighting(lvl_entry lvldir);
/** @brief Each game tick in a town: the flicker of its lights (deterministic: the light, its town and the ticks since the town was entered). */
void ProcessTownLighting();
/** @brief The light level a TownLight shows at game tick ``tick`` (radius, intensity) after its flicker; light ``index`` of town ``townId``. */
std::pair<uint8_t, uint8_t> TownLightAt(const TownLight &light, uint8_t townId, size_t index, uint32_t tick);
/** @brief A decoration of the current town with its sprites (none in headless mode or when the file is missing). */
struct LoadedTownDecoration {
	TownDecoration config;
	std::optional<OwnedClxSpriteList> sprites;
};
/** @brief The current town's decorations (scrollrt DrawDungeon draws those on a square after its pillar). */
const std::vector<LoadedTownDecoration> &GetTownDecorations();
/** @brief The frame a decoration shows now (its frames one after the other, each `delay` game ticks). */
ClxSprite TownDecorationFrame(const LoadedTownDecoration &decoration);
/** @brief Lets go of the decorations' sprites (FreeGameMem). */
void FreeTownDecorations();

} // namespace devilution
