#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "engine/point.hpp"
#include "interfac.h"
#include "levels/gendung_defs.hpp"

namespace devilution {

enum class HeroClass : uint8_t; // tables/playerdat.hpp

/** @brief Town id reserved for Tristram. */
inline constexpr uint8_t TristramTownId = 0;

/**
 * @brief Inclusive range of town ids mods may register.
 *
 * 99 at most: a town's level state is saved under a two-digit name ("tempt07", see loadsave.cpp) and multiplayer keys a
 * town's level as TownMultiplayerLevelBase + id (msg.cpp), both of which need the id to stay small.
 */
inline constexpr int MinModTownId = 1;
inline constexpr int MaxTownId = 99;

/** @brief Town portal spell anchor slots; must match MAXPORTAL in portal.h (one per player, MAX_PLRS 8). */
inline constexpr size_t NumTownPortalSlots = 8;

/**
 * @brief Tristram's town portal spots (one per player slot): players 1-4 on the original row (57..63, 40), players 5-8 three
 * rows further south (57..63, 43), where the squares and the arrival squares one down and right are open floor.
 */
inline constexpr std::array<Point, NumTownPortalSlots> DefaultTristramPortalPositions = { {
	Point { 57, 40 },
	Point { 59, 40 },
	Point { 61, 40 },
	Point { 63, 40 },
	Point { 57, 43 },
	Point { 59, 43 },
	Point { 61, 43 },
	Point { 63, 43 },
} };

/**
 * @brief World position for the town portal missile / portal entry for player slot `portalIndex`.
 */
Point GetPortalTownPosition(size_t portalIndex);

/**
 * @brief Represents a town sector (map piece)
 */
struct TownSector {
	std::string filePath;
	int x, y;
	/** placed over what is there already (TownRegistry::AddSector): its empty (0) tiles leave their squares as they are */
	bool overlay = false;
};

/**
 * @brief Represents a town entry/spawn point
 */
struct TownEntryPoint {
	lvl_entry entryType;
	Point viewPosition;
	/** Source level for ENTRY_TWARPUP; for ENTRY_TOWNSWITCH the town id travelled from; -1 for any. */
	int warpFromLevel;
};

/**
 * @brief An NPC placed in a town.
 *
 * `role` selects the built-in behavior (see ParseTownerRole in towners.h). Optional fields that are
 * left unset fall back to the Tristram towners.tsv row for that role.
 */
struct TownNpc;

/**
 * @brief A mod's change to where a town's NPC of a role stands (TownRegistry::PlaceNpc): a new square, or none (removed); with `npc`, also
 * its own animation and draw square there (TownRegistry::SetNpc: Ogden leaning on his bar in Tristram's tavern).
 */
struct TownNpcPlacement {
	std::string role;
	std::optional<Point> position;
	/** what TownNpc's optional fields say for this NPC in this town (name, anim, frames, delay, order, drawAfter, gossip); unset: as before */
	std::shared_ptr<const TownNpc> npc;
};

/**
 * @brief An NPC who walks a round of a town (TownNpc::walk; the Rising Sun's barmaid between its bar, tables and kitchen): a closed loop
 * of squares, each one step (8-way) from the one before, the last one step from the first; it stops a while on the pause squares.
 * Cosmetic and local to each client, never game state: the walker is in no square's dMonster (heroes' paths never meet it, so no two
 * clients can disagree about one), nothing about it is saved or sent; it waits for a hero standing on its next square and stands still
 * while the local player points at it, walks up to talk to it or talks to it (ProcessTowners). Each client walks it from the start of
 * the round when the town is built (entering it, a loaded game).
 */
struct TownNpcWalk {
	/**
	 * @brief A square of the round where the NPC pauses for `ticks` game ticks.
	 *
	 * Without `animPath`, the NPC shows its standing animation. With `animPath`, it switches to that
	 * station-specific single-direction `.cel` or `.cl2` animation for the duration of the pause.
	 */
	struct Pause {
		Point position;
		uint16_t ticks = 0;
		/** Optional station animation path without extension (`.cel` or `.cl2`), e.g. "towners\\smith\\smith_bellows". */
		std::optional<std::string> animPath;
		/** Optional frame count for the station animation (defaults to loaded sprite count). */
		std::optional<uint8_t> animFrames;
		/** Optional ticks per frame for the station animation (defaults to NPC's standing delay). */
		std::optional<int16_t> animDelay;
		/** Optional 0-based frame sequence for the station animation (empty/unset plays 0..frames-1). */
		std::optional<std::vector<uint8_t>> animOrder;
		/** Optional screen pixel offset applied while this station animation is active. */
		Displacement offset = { 0, 0 };
	};

	/** the walk: a sprite sheet of 8 directions (Direction order, as a monster's walk), e.g. "towners\\townwmn1\\wmnw" */
	std::string animPath;
	/** frames per direction: one loop of them is one step (a square, as a hero's walk) */
	uint8_t animFrames = 8;
	/** game ticks a frame shows: a step takes animFrames x animDelay ticks */
	int16_t animDelay = 2;
	/** the round (at least 2 squares) */
	std::vector<Point> path;
	/** squares of the round where the NPC pauses (standing or playing a station animation) for some game ticks */
	std::vector<Pause> pauses;
};

struct TownNpc {
	std::string role; // e.g. "healer", "smith", "storyteller"
	Point position;
	std::optional<std::string> name;
	std::optional<std::string> animPath;
	std::optional<uint8_t> animFrames;
	std::optional<int16_t> animDelay;
	/** Frame sequence of the animation (0-based frames), like towners.tsv's animOrder; without it the frames play in order. */
	std::optional<std::vector<uint8_t>> animOrder;
	/**
	 * Draw the NPC's sprite when this (later) square is drawn instead of its own, at its own place on screen, so that it can overlap
	 * what stands there (forearms on a counter). The sprite must leave out what that square's pillar hides (the counter's front).
	 */
	std::optional<Point> drawAfter;
	/** Speech ids by enum name, e.g. "TEXT_PEPIN2". */
	std::optional<std::vector<std::string>> gossip;
	/** a round the NPC walks (TownNpcWalk); none: it stands on its square */
	std::shared_ptr<const TownNpcWalk> walk;
};

/**
 * @brief A square whose piece changes with a quest: once the quest is done (Quests[quest]._qactive == QUEST_DONE) the square
 * gets `piece` instead of what the sectors gave it, when the town is built (a trophy on a wall, a mended fence). Quest state is
 * what single player saves and multiplayer already syncs, so every player in a game sees the same squares; no message of its own.
 */
struct TownQuestPiece {
	Point position;
	/** 0-based .min entry of the town's own tileset */
	uint16_t piece;
	/** quest_id (tables/questdat.hpp) */
	int8_t quest;
};

/** @brief How a town's placed light flickers (TownLight). */
enum class TownLightFlicker : uint8_t {
	None,
	/** a candle or a lamp: now and then a step dimmer */
	Candle,
	/** an open fire: its brightness and reach move all the time */
	Fire,
};

/**
 * @brief A light placed in a town (TownConfig::lights): lights the squares around it as a dungeon's light does, over the town's ambient light.
 * Level data: every client places the same lights and flickers them the same way (a function of the light and the town's game ticks), so
 * no message of its own.
 */
struct TownLight {
	Point position;
	/** 1..15: as a dungeon light's (the hero's is 10); the light fades to dark over radius + 1 squares */
	uint8_t radius = 5;
	/** 1..15: 15 lights its own square fully, a dimmer light lifts the levels it reaches less */
	uint8_t intensity = 15;
	TownLightFlicker flicker = TownLightFlicker::None;
	/** quest_id: the light is lit only once this quest is done (evaluated when the town is built, as questPieces); none: always */
	std::optional<int8_t> quest;
	/** the colour of its light in the HD layer's dynamic lights (sRGB, TownHdLight); none: by its flicker (firelight, candlelight, white) */
	std::optional<std::array<uint8_t, 3>> color;
	/** exterior daylight light (e.g. watch-brazier): casts additive HD dynamic light around its square even outside interiors */
	bool exterior = false;
};

/**
 * @brief An animated sprite a town draws on a square (a fire in a hearth): the frames of a CL2 file, one after the other, drawn after the
 * square's pillar and before what stands on it, as a level's object is. Not an object: nothing to click, nothing in the game state.
 */
struct TownDecoration {
	Point position;
	/** the CL2 file without ".cl2" (a mod's own, e.g. "levels\\risingsun\\fire"); its HD art is sprite/<path>/0.<frame>.png */
	std::string spritePath;
	/** the frames' width in pixels (CL2 frames don't say) */
	uint16_t width = 64;
	/** game ticks a frame shows (20 ticks a second) */
	uint8_t delay = 2;
	/** from the bottom-left of the square's pillar (as an object's sprite is placed) to the bottom-left of the frame */
	Displacement offset = { 0, 0 };
	/** drawn through the square's light (a lantern's metal) or fully lit (a flame: it is the light) */
	bool lit = false;
	/**
	 * a patron of a tavern, a hero of this class sitting at a table: drawn only while no player in the game plays that class (TownPatronShown).
	 * Each client decides from its own Players at draw time: nothing about it is saved, sent or random.
	 */
	std::optional<HeroClass> patron;
	/** quest_id: when set (e.g. Q_LTBANNER for Ogden's tavern sign), frame index is driven by quest state rather than animation ticks */
	std::optional<int8_t> quest;
	/** if set, the decoration is hidden when TownRoofStageAt(*hideWhenRoofOpen) == TownRoofStage::Open */
	std::optional<Point> hideWhenRoofOpen;
};

/**
 * @brief A wall on the grid lines between squares (a building's outline, a partition inside it), from vertex `from` to vertex `to` (vertex
 * (x, y) is the top-left corner of square (x, y)); horizontal or vertical. Nobody steps across it, nor diagonally past a corner it touches.
 * For buildings whose walls are drawn as thin slabs on the edges of their squares (the Rising Sun's smithy and clinic): the squares on
 * both sides stay walkable floor. A door is a gap between two walls. Level data, the same on every client (pathing is computed by each).
 */
struct TownWall {
	Point from;
	Point to;
};

/**
 * @brief Per-square solidity a town sets over what its pieces' SOL says (TownRegistry::AddSolidity), so that what blocks the way follows the
 * drawn art whatever pieces the art was sliced into. `rows` from the square `origin` on, one character a square:
 *   '#' solid, blocks light and missiles (a wall, a hut, a tall prop)   '+' solid only (low furniture, rubble, fences: seen and shot over)
 *   '.' open (walkable, nothing blocked)                                ' ' (or any other) as the piece says
 */
struct TownSolidity {
	Point origin;
	std::vector<std::string> rows;
};

/** @brief An inclusive rectangle of squares (TownInterior::squares). */
struct TownRect {
	Point min;
	Point max;
	[[nodiscard]] bool Contains(Point p) const { return p.x >= min.x && p.x <= max.x && p.y >= min.y && p.y <= max.y; }
};

/** @brief Which vendor's live inventory backs a shelf item or wall ledger. */
enum class ShelfVendor : uint8_t {
	Smith,
	SmithPremium,
	Healer,
};

/** @brief Item class displayed on a live shop shelf row (TownShelf). */
enum class ShelfCategory : uint8_t {
	Sword,
	Axe,
	Mace,
	Bow,
	Shield,
	Helm,
	Armor,
	Premium,
	Healing,
	Rejuv,
	Elixir,
	Scroll,
};

constexpr bool IsHealerShelfCategory(ShelfCategory category)
{
	return category == ShelfCategory::Healing
	    || category == ShelfCategory::Rejuv
	    || category == ShelfCategory::Elixir
	    || category == ShelfCategory::Scroll;
}

/**
 * @brief A fixed place on a shelf's furniture (one armour stand, one slot of a sword rack): its square and where on it, in screen pixels from
 * the square's centre (TownShelf::offsetY added). Items fill a shelf's slots in order, one item each.
 */
struct TownShelfSlot {
	Point square;
	int16_t offsetX = 0;
	int16_t offsetY = 0;
};

/** @brief When a shelf's items are drawn (TownShelf::draw). */
enum class ShelfDraw : uint8_t {
	/** After the whole view (over everything but the roofs): items lying on tables and counters. */
	Over,
	/** With their square, in the game's back-to-front order, before what stands on it: what stands on its own in the room (a rack). */
	Square,
	/** With the square in front (+y) of theirs, before what stands there: tall things against a wall at the back (the later wall pieces
	 * stay behind them, a hero in front stays in front). */
	Front,
};

/**
 * @brief A row of display shelf squares inside a town interior (Griswold's showroom):
 * live items from SmithItems (by class) or PremiumItems are drawn on these squares,
 * hoverable for name/stats/price, and clickable to purchase with confirmation.
 */
struct TownShelf {
	ShelfCategory category = ShelfCategory::Sword;
	std::vector<Point> squares;
	int16_t offsetY = -10;
	/** @brief Scales the per-square slot offsets (< 1 packs a row's items closer to the square centre, e.g. onto a narrow table top). */
	float spread = 1.F;
	/** Fixed places on the furniture (Lua ``slots``): when there are any, the shelf holds one item per slot, each at its slot. */
	std::vector<TownShelfSlot> slots;
	/** Pack folder of the shelf's own item pictures (Lua ``sprites``): "<sprites>/c<curs>.png" when the pack has it, else the shared
	 * "sprite/shelf/c<curs>.png" (an item that overflowed from another row). */
	std::string sprites;
	ShelfDraw draw = ShelfDraw::Over;
};

/**
 * @brief An interactive hanging wall parchment/ledger inside a town interior (Griswold's Stock / Premium Ledger):
 * rendered in world space with dynamic lighting, hoverable for title/hint, and clickable to open the Visual Store.
 */
struct TownLedger {
	Point square;
	int16_t offsetX = 0;
	int16_t offsetY = -36;
	bool isPremium = false;
	ShelfVendor vendor = ShelfVendor::Smith;
	std::string sprite;
	std::string title;
	std::string hint;
};

/**
 * @brief A building's inside within a town (the tavern in Tristram): squares that are part of the town's map like any other (its pieces,
 * solidity, paths, NPCs and items are the same for every player), with a roof each player's view puts over them or takes away.
 *
 * Render only, decided by each client for itself and never saved or sent: while the local hero is outside, the squares draw their `roof`
 * piece (the closed building as seen from the street, lit as outside) instead of their own, and nothing that stands on them is drawn or
 * picked by the cursor (other players, NPCs, items, missiles, corpses). When the hero stands on one of the squares, or walks onto one, the
 * roof fades out over `fadeMs` (three steps: opaque, half see-through, gone) and the inside is drawn, lit by `ambient` and the town's lights.
 */
struct TownInterior {
	std::string name;
	/** the inside's squares */
	std::vector<TownRect> squares;
	/** a .dun of megatiles of the town's own tileset (its .til): the closed building's piece of each square (0 in the .dun: no roof there) */
	TownSector roof;
	/** how long the roof takes to fade in or out (real time) */
	uint16_t fadeMs = 250;
	/** 0 (fully lit) .. 15 (dark): the inside's light where no light reaches; unset: lit as the town around it */
	std::optional<uint8_t> ambientLight;
	/** the colour of the inside's light (its fires and candles), applied as its squares get darker; unset: neutral */
	std::optional<std::array<uint8_t, 3>> tint;
	/** live shop shelves displaying Griswold's SmithItems/PremiumItems on their squares */
	std::vector<TownShelf> shelves;
	/** interactive hanging wall parchments/ledgers opening Griswold's Visual Store (regular or premium tab) */
	std::vector<TownLedger> ledgers;
	/** exterior squares around this building that always receive dynamic HD light (e.g. open-air forge yard) */
	std::vector<TownRect> exteriorLightSquares;
	/**
	 * An open-sided shelter (Griswold's forge lean-to): its `roof` pieces are only the roof (transparent elsewhere) and are drawn OVER the
	 * squares' own pieces and what stands on them, in the squares' drawing order, instead of replacing them. While closed nothing is hidden or
	 * unpickable (people and items under it stay visible) and its squares' lights stay lit; it fades like any roof when the hero walks under it.
	 */
	bool openSided = false;

	[[nodiscard]] bool Contains(Point p) const
	{
		for (const TownRect &r : squares) {
			if (r.Contains(p))
				return true;
		}
		return false;
	}
};

/**
 * @brief Dungeon entrance / town warp trigger (see InitTownTriggers)
 */
struct TownTrigger {
	Point position;
	interface_mode msg;
	/** For WM_DIABTOWNWARP the dungeon level; for WM_DIABTOWNSWITCH the destination town id; unused for other message types */
	int level = 0;
	/** If set, trigger is only active when IsWarpOpen(*warpGate) */
	std::optional<dungeon_type> warpGate;
	/** Text shown when the cursor is over the trigger (outside Tristram's own stairs); empty picks a default ("To <town>"). */
	std::string label;
};

/**
 * @brief Paths for town tile graphics: dungeon CEL, mega TIL, special CELs, SOL, and palette.
 *
 * Defaults match Tristram (Hellfire `nlevels\\` where applicable). On load failure, the engine
 * retries Tristram’s defaults, then the retail (vanilla Diablo) fallbacks via
 * LoadTownAssetWithFallback. Lua `assets` only sets the instance fields; the retail
 * chain is not configurable.
 */
struct TownAssets {
	std::string dungeonCelPath = R"(nlevels\towndata\town.cel)";
	std::string megaTilePath = R"(nlevels\towndata\town.til)";
	/** @brief Piece/min data for SetDungeonMicros (mega-tile → micro CEL frames). */
	std::string pieceMinPath = R"(nlevels\towndata\town.min)";
	std::string specialCelsPath = R"(levels\towndata\towns)";
	std::string solPath = R"(nlevels\towndata\town.sol)";
	std::string palettePath = R"(levels\towndata\town.pal)";
	/**
	 * @brief Sub-tile count per mega-tile for SetDungeonMicros.
	 * Must match the CEL and MIN format: 16 for town.cel/min, 10 for L1/l2/l3/l6, 12 for L4.
	 */
	uint_fast8_t microTileLen = 16;
	/**
	 * @brief The town's own loading screen, without extension: `<path>.cel` (640x480) and
	 * `<path>.pal`, and optionally `<path>w.clx` for widescreen. Empty uses the stock screens.
	 */
	std::string loadingScreenPath;
	/**
	 * @brief The HD pack's name for this town's tileset: its pillars are `tile/<hdTileset>/<pillar>.png` and its props
	 * `prop/<hdTileset>/...` (see engine/render/hd.hpp). Empty: "town"/"hftown" as for Tristram when the town uses
	 * Tristram's pieces (pieceMinPath unchanged), else "town<id>" (e.g. "town7").
	 */
	std::string hdTileset;

	/**
	 * @brief Pieces a mod adds after the town's own (a building in Tristram), so that the mod ships only what it adds and never the game's
	 * tiles: a .cel of its frames, a .min of its pieces (frame numbers 1.. into its own .cel; the engine moves them after the town's frames,
	 * up to 8191 in all), a .sol (one byte a piece) and a .til of its megatiles (piece numbers as in the combined tileset: the town's
	 * 0..firstPiece-1, the added firstPiece..). The town's tileset must have exactly firstPiece pieces and firstMegaTile megatiles (Diablo's
	 * Tristram: 1258 and 342); otherwise nothing is added (a Hellfire Tristram), and the town's sectors and interiors that use them are left out.
	 * A sector's megatile numbers count on from the town's (firstMegaTile + 1 is the first added one, 1-based as in any .dun).
	 */
	struct Added {
		std::string celPath;
		std::string minPath;
		std::string solPath;
		std::string tilPath;
		uint16_t firstPiece = 0;
		uint16_t firstMegaTile = 0;
	};
	std::optional<Added> added;

	/** @brief Retail (DIABDAT.MPQ) fallback paths for vanilla Diablo (no Hellfire nlevels). */
	static constexpr char RetailDungeonCel[] = R"(levels\towndata\town.cel)";
	static constexpr char RetailMegaTile[] = R"(levels\towndata\town.til)";
	static constexpr char RetailPieceMin[] = R"(levels\towndata\town.min)";
	static constexpr char RetailSol[] = R"(levels\towndata\town.sol)";
};

/**
 * @brief Loads a town asset with a 3-tier fallback: activePath → hellfireFallback → retailFallback.
 *
 * Skips hellfireFallback if it matches activePath. Skips retailFallback if nullptr.
 * The `load` callable must accept `const char*` and return a type with `.has_value()`.
 */
template <typename LoadFn>
auto LoadTownAssetWithFallback(
    const std::string &activePath,
    const char *hellfireFallback,
    const char *retailFallback,
    LoadFn &&load) -> decltype(load(static_cast<const char *>(nullptr)))
{
	auto result = load(activePath.c_str());
	if (result.has_value())
		return result;
	if (activePath != hellfireFallback) {
		result = load(hellfireFallback);
		if (result.has_value())
			return result;
	}
	if (retailFallback != nullptr)
		return load(retailFallback);
	return result;
}

/**
 * @brief Complete configuration for a town
 */
struct TownConfig {
	std::string name;
	/** @brief Stable town id. Each value maps to one town. 0 is Tristram. */
	uint8_t townId = TristramTownId;
	Point dminPosition = { 10, 10 };
	Point dmaxPosition = { 84, 84 };
	TownAssets assets;
	std::vector<TownSector> sectors;
	std::vector<TownEntryPoint> entries;
	std::vector<TownTrigger> triggers;
	/** When empty, the default towners.tsv NPCs are used (unless ownNpcs). */
	std::vector<TownNpc> npcs;
	/** The town names its NPCs itself (a mod's `npcs`, even an empty list: a town without people), not Tristram's. */
	bool ownNpcs = false;
	std::array<Point, NumTownPortalSlots> portalPositions = DefaultTristramPortalPositions;
	/**
	 * @brief A .dun whose tile layer is the automap's walls and roads (as levels\towndata\automap.dun is for Tristram),
	 * placed with its top-left at automapOrigin (in automap squares, 0..39). Empty: no automap lines for this town.
	 */
	std::string automapPath;
	Point automapOrigin = { 0, 0 };
	/** @brief The town's music (a .wav/.ogg path in the game data or a mod); empty plays the stock town track. */
	std::string musicPath;
	/** @brief The piece (0-based .min entry) every square outside the sectors gets; Tristram's 426 is solid ground. */
	uint16_t fillPiece = 426;
	/** @brief The piece a sector's empty (0) tile gets; Tristram's 218. */
	uint16_t emptyPiece = 218;
	/** @brief Squares that take another piece once a quest is done (see TownQuestPiece). */
	std::vector<TownQuestPiece> questPieces;
	/**
	 * @brief The town's light where no light reaches, 0 (fully lit, as Tristram) .. 15 (dark). Set, the town is lit as a dungeon level is:
	 * its own lights (lights), the heroes', a portal's. Unset: drawn fully lit (dLight 0 everywhere) and its lights unused, as before.
	 */
	std::optional<uint8_t> ambientLight;
	/** @brief The colour of the town's light (as TownInterior::tint: firelight), applied as its squares get darker; unset: neutral. */
	std::optional<std::array<uint8_t, 3>> tint;
	/** @brief The town's placed lights (see TownLight); used while ambientLight is set. */
	std::vector<TownLight> lights;
	/** @brief Animated sprites on squares (see TownDecoration). */
	std::vector<TownDecoration> decorations;
	/** @brief Buildings whose inside is part of the town, under a roof each player's view takes away (see TownInterior). */
	std::vector<TownInterior> interiors;
	/** @brief Walls on the lines between squares (see TownWall). */
	std::vector<TownWall> walls;
	/** @brief Squares whose solidity the town sets itself (see TownSolidity), applied in order after the sectors and quest pieces. */
	std::vector<TownSolidity> solidity;

	/**
	 * @brief Gets the spawn point for a given entry type and warp source (the dungeon level for ENTRY_TWARPUP, the
	 * town travelled from for ENTRY_TOWNSWITCH). Without a matching entry: the town's ENTRY_MAIN, else (75, 68).
	 */
	Point GetEntryPoint(lvl_entry entry, int warpFrom = -1) const;
};

/**
 * @brief Registry for managing multiple town configurations
 */
class TownRegistry {
private:
	/** @brief What mods added to a town (AddTrigger/AddEntry); applied again whenever that town is registered anew. */
	struct Additions {
		std::vector<TownTrigger> triggers;
		std::vector<TownEntryPoint> entries;
		std::vector<TownNpcPlacement> npcPlacements;
		/** SetAssets: the town's tileset replaced (a Tristram with pieces added) */
		std::optional<TownAssets> assets;
		/** AddSector: placed over the town's own sectors, in call order */
		std::vector<TownSector> sectors;
		std::vector<TownQuestPiece> questPieces;
		std::vector<TownLight> lights;
		std::vector<TownDecoration> decorations;
		std::vector<TownInterior> interiors;
		std::vector<TownWall> walls;
		std::vector<TownSolidity> solidity;
		std::optional<std::string> automapPath;
		Point automapOrigin = { 0, 0 };
		void ApplyAdditions(TownConfig &town) const;
	};
	std::unordered_map<uint8_t, TownConfig> towns;
	std::unordered_map<uint8_t, Additions> additions;
	std::optional<uint8_t> currentTownId;

public:
	/** @brief Registers or replaces the town stored at config.townId (with what mods added to that id). */
	void RegisterTown(const TownConfig &config);
	/**
	 * @brief Adds a trigger to a town, also to one registered later or again (Tristram is registered anew for every game):
	 * how a mod links its town to Tristram.
	 */
	void AddTrigger(uint8_t townId, const TownTrigger &trigger);
	/** @brief Adds an entry point to a town, kept as AddTrigger keeps triggers. */
	void AddEntry(uint8_t townId, const TownEntryPoint &entry);
	/**
	 * @brief Moves the town's NPC of this role to `position`, or removes it (nullopt); applies to the town's own NPCs and to the
	 * default ones (towners.tsv). How a mod moves Ogden into his tavern. The last call for a role wins.
	 */
	void PlaceNpc(uint8_t townId, std::string_view role, std::optional<Point> position);
	/**
	 * @brief As PlaceNpc, and the NPC there takes `npc`'s optional fields (its animation, frame order, draw square): Ogden leaning on the bar
	 * of Tristram's tavern. `npc.role` names the NPC, `npc.position` is its square.
	 */
	void SetNpc(uint8_t townId, const TownNpc &npc);
	/**
	 * @brief Replaces a town's tileset (its pieces, megatiles, solidity), also for a town registered later or again: how a mod adds pieces to
	 * Tristram's own (the 1997 pieces must stay where they are, the new ones after them). Not applied in a Hellfire game, whose Tristram has
	 * pieces of its own (the hive, the crypt) that a Diablo-based tileset would replace.
	 */
	void SetAssets(uint8_t townId, const TownAssets &assets);
	/** @brief Adds a sector (.dun) placed over the town's own, also to a town registered later or again (not in a Hellfire game, as SetAssets). */
	void AddSector(uint8_t townId, const TownSector &sector);
	/** @brief Replaces the town's automap .dun (as SetAssets: kept, not in a Hellfire game). */
	void SetAutomap(uint8_t townId, std::string path, Point origin);
	/**
	 * @brief Adds a building's inside (see TownInterior) with its lights, decorations and quest pieces, kept as AddTrigger keeps triggers (not in a
	 * Hellfire game, as SetAssets).
	 */
	void AddInterior(uint8_t townId, const TownInterior &interior, const std::vector<TownLight> &lights,
	    const std::vector<TownDecoration> &decorations, const std::vector<TownQuestPiece> &questPieces);
	/** @brief Adds a light to a town (not in a Hellfire game, as SetAssets). */
	void AddLight(uint8_t townId, const TownLight &light);
	/** @brief Adds a decoration to a town (not in a Hellfire game, as SetAssets). */
	void AddDecoration(uint8_t townId, const TownDecoration &decoration);
	/** @brief Adds walls between squares to a town (see TownWall; not in a Hellfire game, as SetAssets). */
	void AddWalls(uint8_t townId, const std::vector<TownWall> &walls);
	/** @brief Adds a per-square solidity override to a town (see TownSolidity; not in a Hellfire game, as SetAssets). */
	void AddSolidity(uint8_t townId, const TownSolidity &solidity);
	/** @brief The NPC placements mods asked for in this town (PlaceNpc), in call order. */
	const std::vector<TownNpcPlacement> &GetNpcPlacements(uint8_t townId) const;
	/** @brief Forgets every mod town and what mods added (before the active mods run again); Tristram stays, as built in. */
	void ResetModTowns();
	const TownConfig &GetTown(uint8_t townId) const;
	TownConfig &GetTown(uint8_t townId);
	bool HasTown(uint8_t townId) const;
	/** @brief The ids of the registered towns, in increasing order. */
	std::vector<uint8_t> GetTownIds() const;
	void SetCurrentTown(uint8_t townId);
	const std::optional<uint8_t> &GetCurrentTown() const;
};

TownRegistry &GetTownRegistry();

/**
 * @brief Returns the current town config, or nullptr if no town is set / registered.
 */
const TownConfig *GetCurrentTownConfig();

/**
 * @brief Town used for DTYPE_TOWN tile loading (CEL/TIL/SOL/palette): current town if registered, else Tristram.
 */
const TownConfig &GetActiveTownConfigForTileLoad();

/** @brief The id of the town the game is in or returns to (the current town, Tristram when none is set). */
uint8_t GetCurrentTownId();

/** @brief The display name of a town ("Tristram" for an unknown id). */
std::string_view GetTownName(uint8_t townId);

void InitializeTristram();

} // namespace devilution
