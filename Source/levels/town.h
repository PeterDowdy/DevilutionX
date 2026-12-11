/**
 * @file town.h
 *
 * Interface of functionality for rendering the town, towners and calling other render routines.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "engine/clx_sprite.hpp"
#include "engine/lighting_defs.hpp"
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
 * @brief In a town, its quest squares again (a quest another player finished while this one stands in the town: a trophy on the tavern's wall
 * in Tristram). The squares' pieces change, never their solidity (a quest piece must keep its square's).
 */
void RefreshTownQuestPieces();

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
/**
 * @brief Whether a patron of class ``heroClass`` (TownDecoration::patron) is drawn: while no active player (Players[i].plractive) plays that
 * class. Read at draw time from this client's Players, so a patron leaves as a hero of its class joins and comes back when it leaves.
 */
bool TownPatronShown(HeroClass heroClass);
/** @brief The frame a decoration shows now (its frames one after the other, each `delay` game ticks). */
ClxSprite TownDecorationFrame(const LoadedTownDecoration &decoration);
/** @brief Lets go of the decorations' sprites (FreeGameMem). */
void FreeTownDecorations();
/**
 * @brief A light colour (TownInterior::tint) as multipliers per light level (256 = unchanged): none at level 0, all of it from level 3;
 * normalised to the brightness of white so it colours without dimming.
 */
std::array<std::array<uint16_t, 3>, NumLightingLevels> TownLightTint(const std::array<uint8_t, 3> &tint);

// ---- Interiors (TownInterior): a building's inside under a roof each player's own view takes away (render only) ----

/** @brief Marks the interiors' squares and reads their roofs (with the town's map: DrlgTPass3). */
void BuildTownInteriors(const TownConfig &config);
/** @brief Whether the level is a town with interiors. */
bool HasTownInteriors();
/** @brief The interior a square belongs to (its index in TownConfig::interiors), -1 for none (or not in a town). */
int TownInteriorAt(Point position);
const TownInterior *GetTownInterior(int index);
/** @brief The closed building's piece of an interior's square, if its roof gives it one. */
std::optional<uint16_t> TownRoofPieceAt(Point position);
/** @brief Whether a hero on ``tile`` (walking to ``future``) is inside the interior ``index`` (each player's view decides for its own hero). */
bool IsInsideTownInterior(int index, Point tile, Point future);
/** @brief Moves each interior's roof toward the local hero's state (called once per drawn frame with the real time). */
void UpdateTownInteriorViews(uint32_t nowMs);
/** @brief The next update sets every roof to its state at once (no fade): on arriving in the town. */
void SettleTownInteriorViews();
/** @brief 0 (closed, the roof) .. 1 (open, the inside) for the interior ``index``; 1 for none. */
float TownInteriorOpenness(int index);
void SetTownInteriorOpennessForTest(int index, float open);
enum class TownRoofStage : uint8_t {
	Closed, ///< the roof is drawn, nothing inside
	Half,   ///< the inside, the roof half see-through over it
	Open,   ///< the inside (and every square outside an interior)
};
/** @brief How a square is drawn for the local viewer (TownRoofStage). */
TownRoofStage TownRoofStageAt(Point position);
/** @brief Whether what stands on a square is out of the local viewer's sight: an interior's square under its closed roof. */
bool IsHiddenByTownRoof(Point position);
/** @brief The light of a square where no light reaches: its interior's ambient, else ``outside``. */
uint8_t TownInteriorAmbientAt(Point position, uint8_t outside);

} // namespace devilution
