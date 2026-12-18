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

#include "DiabloUI/ui_flags.hpp"
#include "engine/clx_sprite.hpp"
#include "engine/lighting_defs.hpp"
#include "engine/rectangle.hpp"
#include "interfac.h"
#include "levels/gendung.h"
#include "levels/town_data.h"

namespace devilution {

struct Item;

namespace hd {
struct DynamicLight;
} // namespace hd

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
 * @brief Puts the town's own solidity over its pieces' (TownConfig::solidity) and its walls between squares (TownConfig::walls); part of
 * building a town (after its sectors and quest pieces). Nothing when the town's added pieces weren't added (its buildings aren't there).
 */
void ApplyTownCollision(const TownConfig &config);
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
/** @brief A lit town's light as it shows now (LitTownLights). */
struct LitTownLight {
	const TownLight *light;
	/** its index in TownConfig::lights */
	size_t index;
	/** its light (Lights) */
	int lightId;
	/** its intensity after the flicker (TownLightAt) */
	uint8_t intensity;
};
/** @brief The current town's lights that are lit (none in a town without ambient light, IsTownLit). */
std::vector<LitTownLight> LitTownLights();
/**
 * @brief The HD layer's dynamic light of a town's light ``index`` showing ``intensity`` now (its flicker, TownLightAt): on its square, as wide
 * as its game light reaches (radius + 1), as bright as its intensity, in its `color` or, without one, by its flicker the colour of a dungeon's
 * torches (fire), of candlelight (candle) or white; the flicker's steps move it by half as much as the game light, under the layer's own
 * smooth flicker. The light lights the HD art on the squares SetDynamicLightRegion gives the layer (TownDynamicLightRegion).
 */
hd::DynamicLight TownHdLight(const TownLight &light, size_t index, uint8_t intensity);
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
/** @brief Whether a decoration should be drawn right now (patron visibility and hideWhenRoofOpen roof check). */
bool TownDecorationShown(const TownDecoration &decoration);
/** @brief The frame index a decoration shows now (quest-driven for quest decorations like Ogden's sign, otherwise tick-driven). */
uint32_t TownDecorationFrameIndex(const TownDecoration &decoration, uint32_t numSprites);
/** @brief The frame a decoration shows now (its frames one after the other, each `delay` game ticks, or quest-driven). */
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
/** @brief Whether what stands on a square is out of the local viewer's sight: an interior's square under its closed roof (never for an
 * open-sided interior: its roof is drawn over what stands there). */
bool IsHiddenByTownRoof(Point position);
/** @brief Whether a square belongs to an open-sided interior (TownInterior::openSided): its roof piece is an overlay over the square. */
bool IsTownRoofOverlayAt(Point position);
/** @brief The light of a square where no light reaches: its interior's ambient, else ``outside``. */
uint8_t TownInteriorAmbientAt(Point position, uint8_t outside);
/**
 * @brief The squares of a lit town (IsTownLit) the HD layer's dynamic lights light in the local view (hd::SetDynamicLightRegion), into
 * ``squares`` (MAXDUNX x MAXDUNY, row y at y * MAXDUNX; 1 = lit by them): every square of a town with an ambient light of its own; in a town in
 * daylight, the squares of a dark inside (TownInterior::ambientLight) while its roof is off (TownRoofStage::Open). False when there are none
 * (a town in daylight with its roofs on, or not a lit town): the dynamic lights then light nothing.
 */
bool TownDynamicLightRegion(uint8_t *squares);

// ---- Live-Item Shelf Shop (TownInterior::shelves) ----

/** @brief A live shop item placed on a shelf square for the current frame. */
struct ShelfDisplayItem {
	Point tile;
	int16_t offsetX = 0;
	int16_t offsetY = 0;
	bool isPremium = false;
	int itemIndex = -1;
	ShelfCategory category = ShelfCategory::Sword;
	ShelfVendor vendor = ShelfVendor::Smith;
	/** When it is drawn (TownShelf::draw), and with which square (``drawTile``) when not over the whole view. */
	ShelfDraw draw = ShelfDraw::Over;
	Point drawTile;
	/** The shelf's own picture folder (TownShelf::sprites; empty: the shared one). Points into the interior's shelf. */
	std::string_view sprites;
};

/** @brief Screen-space hit record for a rendered shelf item. */
struct RenderedShelfItem {
	Rectangle bounds;
	bool isPremium = false;
	int itemIndex = -1;
	ShelfCategory category = ShelfCategory::Sword;
	ShelfVendor vendor = ShelfVendor::Smith;
};

/** @brief One formatted line in a shelf item's hover tooltip. */
struct ShelfTooltipLine {
	std::string text;
	UiFlags color = UiFlags::ColorWhite;
};

/** @brief Complete hover tooltip data (name, stats, price) for a shelf item. */
struct ShelfTooltipData {
	std::string title;
	UiFlags titleColor = UiFlags::ColorWhite;
	std::vector<ShelfTooltipLine> lines;
	int price = 0;
	bool canAfford = true;
};

/** @brief Maps live SmithItems and PremiumItems onto the interior's configured shelf rows (overflowing cleanly so no item is dropped). */
std::vector<ShelfDisplayItem> BuildShelfDisplayItems(const TownInterior &interior);
/** @brief Returns the live Item in SmithItems, PremiumItems, or HealerItems, or nullptr if out of bounds or empty. */
const Item *GetShelfItem(ShelfVendor vendor, int itemIndex);
/** @brief Returns the live Item in PremiumItems or SmithItems, or nullptr if out of bounds or empty. */
const Item *GetShelfItem(bool isPremium, int itemIndex);
/** @brief Clears frame-level shelf hitboxes and hover state (called on level/interior rebuild). */
void ClearTownShelfState();
/** @brief Starts a render frame: clears previous hitboxes and builds live shelf items for all visible interiors. */
void BeginTownShelfFrame();
/** @brief Live shelf display items for the current frame (across all open interiors). */
const std::vector<ShelfDisplayItem> &GetFrameShelfItems();
/** @brief Records the screen-space bounding box of a shelf item drawn this frame. */
void RecordRenderedShelfItem(const Rectangle &screenBounds, bool isPremium, int itemIndex, ShelfCategory category, ShelfVendor vendor = ShelfVendor::Smith);
/** @brief Hit-tests a screen position against this frame's rendered shelf items (front-most wins). */
std::optional<RenderedShelfItem> HitTestShelfItem(Point screenPos);
/** @brief Updates the hovered shelf item from the given screen position. */
void UpdateHoveredShelfItem(Point screenPos);
/** @brief Clears the currently hovered shelf item. */
void ClearHoveredShelfItem();
/** @brief Returns the currently hovered shelf item, if any. */
const std::optional<RenderedShelfItem> &GetHoveredShelfItem();
/** @brief Returns true if the given live shelf item is currently hovered. */
bool IsShelfItemHovered(ShelfVendor vendor, int itemIndex);
/** @brief Returns true if the given live Griswold shelf item is currently hovered. */
bool IsShelfItemHovered(bool isPremium, int itemIndex);
/** @brief Builds the name, stat lines, and price tooltip data for a shelf item. */
ShelfTooltipData BuildShelfTooltipData(const Item &item);

/** @brief Screen-space hit record for a rendered interactive wall ledger. */
struct RenderedTownLedger {
	Rectangle bounds;
	TownLedger config;
};

/** @brief Interactive wall ledgers for the current frame (across all open interiors). */
const std::vector<TownLedger> &GetFrameTownLedgers();
/** @brief Records the screen-space bounding box of a wall ledger drawn this frame. */
void RecordRenderedTownLedger(const Rectangle &screenBounds, const TownLedger &config);
/** @brief Hit-tests a screen position against this frame's rendered wall ledgers. */
std::optional<RenderedTownLedger> HitTestTownLedger(Point screenPos);
/** @brief Updates the hovered wall ledger from the given screen position. */
void UpdateHoveredTownLedger(Point screenPos);
/** @brief Clears the currently hovered wall ledger. */
void ClearHoveredTownLedger();
/** @brief Returns the currently hovered wall ledger, if any. */
const std::optional<RenderedTownLedger> &GetHoveredTownLedger();
/** @brief Returns true if the given wall ledger is currently hovered. */
bool IsTownLedgerHovered(Point square, bool isPremium);

} // namespace devilution
