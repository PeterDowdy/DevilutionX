/**
 * @file towners.h
 *
 * Interface of functionality for loading and spawning towners.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "engine/clx_sprite.hpp"
#include "items.h"
#include "levels/dun_tile.hpp"
#include "player.h"
#include "quests.h"
#include "utils/attributes.h"

namespace devilution {

enum _talker_id : uint8_t {
	TOWN_SMITH,
	TOWN_HEALER,
	TOWN_DEADGUY,
	TOWN_TAVERN,
	TOWN_STORY,
	TOWN_DRUNK,
	TOWN_WITCH,
	TOWN_BMAID,
	TOWN_PEGBOY,
	TOWN_COW,
	TOWN_FARMER,
	TOWN_GIRL,
	TOWN_COWFARM,
	/** Garda, Ogden's wife, the Rising Sun's cook (towners.tsv puts her nowhere, 0, 0: only a town that places her has her) */
	TOWN_COOK,
	// Note: Enum values are parsed from TSV using magic_enum
	// The actual count is determined dynamically from TSV data
};

// Runtime mappings built from TSV data
extern DVL_API_FOR_TEST std::unordered_map<_talker_id, std::string> TownerLongNames; // Maps towner type enum to display name
extern const std::unordered_map<_talker_id, const char *> TownerShortNames;          // Maps towner type enum to Lua/mod short name

struct TownConfig;
struct TownNpc;
struct TownNpcWalk;
struct TownerDataEntry;

/**
 * @brief Parses a role name ("healer", "smith", "storyteller", ...) used by town NPC definitions.
 * @return The matching towner type, or nullopt for an unknown role.
 */
std::optional<_talker_id> ParseTownerRole(std::string_view role);

/**
 * @brief Maps a mod/Lua short name (e.g. "farnham") to the role string used in town NPC definitions (e.g. "drunk").
 */
std::optional<std::string_view> RoleNameForShortName(std::string_view shortName);

/**
 * @brief Builds the list of towner entries to spawn for a town.
 *
 * Returns the default towners.tsv entries when `config` is null or defines no NPCs. Otherwise returns one
 * entry per NPC definition, based on the first TSV entry of the NPC's role with the provided fields applied.
 * Unknown roles and unknown gossip ids are logged and skipped.
 */
std::vector<TownerDataEntry> ResolveTownerEntries(const TownConfig *config);
void ApplyTownNpcFields(const TownNpc &npc, TownerDataEntry &entry);
/** @brief Applies the NPC moves and removals mods asked for in this town (TownRegistry::PlaceNpc) to its NPC list. */
std::vector<TownerDataEntry> PlaceTownerEntries(std::vector<TownerDataEntry> entries, uint8_t townId);

/**
 * @brief Translated menu name ("Talk to ...") of the towner with this role, or the towners.tsv default if not spawned.
 */
std::string_view GetTownerShortName(_talker_id type);

/**
 * @brief Translated full name of the spawned towner with this role, or the role's default long name if not spawned.
 */
std::string_view GetTownerFullName(_talker_id type);

/**
 * @brief Remembers which towner (index into Towners) the player is talking to, or clears it.
 */
void SetTalkingTowner(std::optional<size_t> index);

struct Towner {
	OptionalOwnedClxSpriteList ownedAnim;
	OptionalClxSpriteList anim;
	/** Specifies the animation frame sequence. */
	std::span<const uint8_t> animOrder;
	void (*talk)(Player &player, Towner &towner);

	std::string_view name;
	/** Name used in menus such as "Talk to ..."; same as `name` when the data has no short name. */
	std::string_view shortName;

	/** Tile position of NPC */
	Point position;
	/** The square whose drawing draws this NPC (TownNpc::drawAfter); `position` for every NPC but a custom town's. */
	Point drawAfter;
	/** Randomly chosen topic for discussion (picked when loading into town) */
	_speech_id gossip;
	uint16_t _tAnimWidth;
	/** Tick length of each frame in the current animation */
	int16_t _tAnimDelay;
	/** Increases by one each game tick, counting how close we are to _pAnimDelay */
	int16_t _tAnimCnt;
	/** Number of frames in current animation */
	uint8_t _tAnimLen;
	/** Current frame of animation. */
	uint8_t _tAnimFrame;
	uint8_t _tAnimFrameCnt;
	_talker_id _ttype;

	/** A walking NPC's round (TownNpcWalk), else null; then `position` is the square it stands on or is stepping onto (ProcessTowners) */
	std::shared_ptr<const TownNpcWalk> walk;
	/** the walk's frames, 8 directions */
	OptionalOwnedClxSpriteSheet walkSprites;
	/** Optional station pause animations indexed parallel to `walk->pauses` (nullopt when a pause uses the standing animation). */
	std::vector<OptionalOwnedClxSpriteList> walkPauseSprites;
	/** its standing animation (`ownedAnim`), shown when it stands, with its frame count, frame time and frame order */
	uint8_t standLen = 0;
	int16_t standDelay = 0;
	std::span<const uint8_t> standOrder;
	/** the square a step leaves (`position` while it stands), ticks into the step, ticks still to stand, the round's square it is on */
	Point walkFrom;
	int16_t walkTick = 0;
	uint16_t walkWait = 0;
	uint16_t walkIndex = 0;
	/** Index into `walk->pauses` of the currently active station pause animation, or nullopt when walking or showing the standing animation. */
	std::optional<size_t> activePauseIndex;
	/** whether the walk sheet is shown (else the standing or station pause animation) */
	bool walkShown = false;

	[[nodiscard]] ClxSprite currentSprite() const
	{
		return (*anim)[_tAnimFrame];
	}
	[[nodiscard]] Displacement getRenderingOffset() const
	{
		return { -CalculateSpriteTileCenterX(_tAnimWidth), 0 };
	}
};

extern DVL_API_FOR_TEST std::vector<Towner> Towners;

/**
 * @brief Returns the number of unique towner types found in TSV data.
 * This is dynamically determined from the loaded towner data.
 */
size_t GetNumTownerTypes();

/**
 * @brief Returns the number of towner instances (actual spawned towners).
 * This is dynamically determined from the loaded towner data.
 */
size_t GetNumTowners();

bool IsTownerPresent(_talker_id npc);

/**
 * @brief The square a walking NPC (Towner::walk) is drawn with: of the two squares of its step, the one drawn later (as a walking hero is
 * drawn); `position` when it stands or for any other NPC.
 */
Point TownerDrawSquare(const Towner &towner);
/** @brief Where a walking NPC is on screen relative to TownerDrawSquare's pillar (its step's progress); none for any other NPC. */
Displacement TownerWalkOffset(const Towner &towner);
/** @brief Game ticks of a walking NPC's step (TownNpcWalk: frames x delay). */
int TownerStepTicks(const Towner &towner);

/** @brief Does a towner draw with this square instead of its own (Towner::drawAfter)? False everywhere in Tristram. */
bool IsTownerDrawSquare(Point tile);
/**
 * @brief The towner that `tile`'s dMonster names (a cow's other squares name it too), or nullptr when it names none of Towners: a square
 * cleared (0) or an index the towners don't have.
 */
Towner *TownerOnSquare(Point tile);
/**
 * @brief Maps from a _talker_id value to a pointer to the Towner object, if they have been initialised
 * @param type enum constant identifying the towner
 * @return Pointer to the Towner or nullptr if they are not available
 */
Towner *GetTowner(_talker_id type);

/**
 * @brief Like GetTowner, but prefers the towner the player is currently talking to when it has this role.
 */
Towner *GetTalkingTowner(_talker_id type);

void InitTowners();
void FreeTownerGFX();
void ProcessTowners();
void TalkToTowner(Player &player, int t);

void UpdateGirlAnimAfterQuestComplete();
void UpdateCowFarmerAnimAfterQuestComplete();

#ifdef _DEBUG
bool DebugTalkToTowner(_talker_id type);
#endif

} // namespace devilution
