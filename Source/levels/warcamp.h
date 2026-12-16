/**
 * @file levels/warcamp.h
 *
 * Fallen One War Camp (Q_LTBANNER variant on Cathedral Level 4) engine mechanics.
 */
#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include "engine/world_tile.hpp"
#include "levels/gendung_defs.hpp"
#include "levels/warcamp_layout.h"
#include "tables/questdat.hpp"
#include "utils/attributes.h"

namespace devilution {

struct Item;
struct Monster;
struct Object;
struct Player;

namespace warcamp {

constexpr uint8_t QuestVar2VariantBit = 0x80;
constexpr int DefaultBarricadeMaxHp = 120;

enum class LeftClickAction : uint8_t {
	Normal,
	Block,
	TalkWarleader,
	OperateProp,
	ProvokeAndAttackMonster,
	ProvokeAndAttackBarricade,
};

enum class BribeResult : uint8_t {
	SuccessGold,
	SuccessTribute,
	SuccessBloodDebt,
	AlreadyAllied,
	Hostile,
	InsufficientPayment,
	InvalidFaction,
};

enum class SabotageBit : uint8_t {
	BongoKegs = 1U << 0,
	BongoMeatrack = 1U << 1,
	PukeratDrum = 1U << 2,
	ShadowcrowBrazier = 1U << 3,
};

struct WarCampState {
	bool active = false;
	/**
	 * Hostility matrix indexed by faction (1..4). Index 0 is unused.
	 * Bit 0 (1U << 0): hostile to players.
	 * Bits 1..4 (1U << f): hostile to clan f (1..4).
	 */
	std::array<uint8_t, 5> hostileMask {};
	/** Bits 1..4: player is allied with clan f. */
	uint8_t alliedMask = 0;
	/** True after first down-stair guard warning. */
	bool stairWarned = false;
	/** Down-stair barricade health & visual state (0 = intact, 1 = damaged, 2 = broken). */
	int barricadeHp = DefaultBarricadeMaxHp;
	int barricadeMaxHp = DefaultBarricadeMaxHp;
	uint8_t barricadeState = 0;
	/** Bits 1..4: clan has given Zhar-style prop warning. */
	uint8_t propWarnedMask = 0;
	/** Bits 3 (Gutshank drumstick) & 4 (Shadowcrow betrayal map): purloined while allied. */
	uint8_t purloinedMask = 0;
	/** Bits 3 & 4: player left that clan's campBounds while carrying the purloined item. */
	uint8_t leftCampWithPurloinedMask = 0;
	/** Bits 3 & 4: purloined evidence delivered to a rival warleader. */
	uint8_t deliveredEvidenceMask = 0;
	/** SabotageBit flags for direct camp sabotage. */
	uint8_t sabotagedMask = 0;
	/** Bits 1..4: player holds Warleader Trophy of killed warleader f. */
	uint8_t warleaderTrophyMask = 0;
	/** True once Ogden's Sign has been claimed from warcamp_sign_rack. */
	bool ogdenSignClaimed = false;
	/** Currently open warleader talk menu faction (1..4, or 0 if closed). */
	uint8_t activeTalkFaction = 0;
	/** Last status / dialogue line (used for UI feedback and unit tests). */
	std::string lastMessage;
};

/** Global state for the active War Camp level. */
extern DVL_API_FOR_TEST WarCampState State;

/** Reset all War Camp state (e.g. when starting a new game or loading level). */
DVL_API_FOR_TEST void ResetState();

/**
 * Force the Q_LTBANNER War Camp variant roll for unit tests.
 * Pass std::nullopt to restore normal deterministic seeded selection.
 */
DVL_API_FOR_TEST void ForceWarCampVariantForTest(std::optional<bool> forced);

/** Perform deterministic seeded variant selection on Q_LTBANNER. */
DVL_API_FOR_TEST void RollWarCampVariant(uint32_t seed, Quest quests[]);

/** True when Q_LTBANNER is active and rolled the War Camp variant. */
DVL_API_FOR_TEST bool IsWarCampVariant();

/** True when currently on Cathedral Level 4 in the War Camp variant. */
DVL_API_FOR_TEST bool IsWarCampLevel();

/** Alias matching design/prompt terminology. */
inline bool IsWarCampActive()
{
	return IsWarCampVariant();
}

/** Load warcamp.dun as Cathedral Level 4 (replacing procedural dlvl 4). */
DVL_API_FOR_TEST std::expected<void, std::string> LoadWarCampDungeon(lvl_entry entry);

/** Ensure War Camp Fallen monster types are registered in LevelMonsterTypes. */
DVL_API_FOR_TEST std::expected<void, std::string> RegisterWarCampMonsterTypes();

/** Spawn all 4 clans (4 Warleaders, 4 Honor Guards, 32 pack warriors), all non-hostile. */
DVL_API_FOR_TEST void SpawnWarCampMonsters();

/** Spawn all 19 warcamp_* props and register their HD sprite names. */
DVL_API_FOR_TEST void SpawnWarCampProps();

/** Free synthetic prop graphics when unloading level objects. */
void FreeWarCampPropGFX();

/** Ensure UpStairsTrigger and DownStairsTrigger are registered for warcamp.dun. */
void InitWarCampTriggers();

// --- Multi-faction hostility helpers ---

DVL_API_FOR_TEST bool IsFactionAllied(uint8_t faction);
DVL_API_FOR_TEST bool IsFactionHostileToPlayer(uint8_t faction);
DVL_API_FOR_TEST bool IsFactionHostileToFaction(uint8_t factionA, uint8_t factionB);
DVL_API_FOR_TEST bool IsMonsterHostileToPlayer(const Monster &monster);
DVL_API_FOR_TEST bool AreMonstersHostile(const Monster &a, const Monster &b);
DVL_API_FOR_TEST bool IsWarleaderTalkable(const Monster &monster);

/** Flip a faction hostile to players (applying Truce-Break Penalty if it was allied). */
DVL_API_FOR_TEST void SetFactionHostileToPlayer(uint8_t faction, bool wakeMonsters = true);

/** Flip mutual hostility between two clans and wake both clans. */
DVL_API_FOR_TEST void SparkClanWar(uint8_t factionA, uint8_t factionB);

/** Called when a player hits or Shift+Clicks a War Camp monster. */
DVL_API_FOR_TEST void OnPlayerHitMonster(Monster &monster);

/** Called when a monster hits another monster (handles Domino Cascade on Honor Guards). */
DVL_API_FOR_TEST void OnMonsterHitByMonster(const Monster &attacker, const Monster &victim);

/** Called when any War Camp monster dies (grants Warleader Trophy, checks peaceful dismantle). */
DVL_API_FOR_TEST void OnMonsterKilled(const Monster &monster);

// --- Shift+Click hostility gate ---

DVL_API_FOR_TEST LeftClickAction EvaluateLeftClick(bool shiftHeld, const Monster *monster, const Object *object);

// --- Barricade & 2-strike down-stair guard ---

DVL_API_FOR_TEST bool IsWarCampProp(const Object &object);
DVL_API_FOR_TEST bool IsBarricade(const Object &object);
DVL_API_FOR_TEST Object *FindBarricadeObject();
DVL_API_FOR_TEST std::string_view GetWarCampPropName(const Object &object);

/**
 * Damage the down-stair barricade (melee, arrow, or spell).
 * Transitions intact (0) -> damaged (1) -> broken (2, walkable).
 * Damaging by player turns all unallied clans hostile.
 */
DVL_API_FOR_TEST bool DamageBarricade(int damage, bool byPlayer);

/** Automatically dismantle barricade if all surviving clans are allied (or none survive). */
DVL_API_FOR_TEST bool CheckPeacefulBarricadeDismantle();

/**
 * Check down-stairs trigger on Cathedral Level 4 War Camp.
 * Returns true if player is allowed to descend to Level 5.
 * While contested: Strike 1 pushes back & warns; Strike 2 flips all unallied clans hostile.
 */
DVL_API_FOR_TEST bool CheckDownStairsTrigger(Player &player);

// --- Warleader talk, high-stakes bribery & blood-debt ---

DVL_API_FOR_TEST int GetGoldBribeCost(uint8_t faction, _difficulty difficulty);
DVL_API_FOR_TEST bool IsQualifyingTribute(const Item &item, uint8_t faction);
DVL_API_FOR_TEST std::optional<int> FindQualifyingTributeInvIndex(const Player &player, uint8_t faction);
DVL_API_FOR_TEST bool HasBloodDebtTrophyFor(uint8_t faction);

/** Attempt to bribe a warleader using Blood-Debt Trophy (0g), qualifying tribute, or gold. */
DVL_API_FOR_TEST BribeResult TryBribeWarleader(Player &player, uint8_t faction, _difficulty difficulty, bool preferTribute = true);

/** Double-Bribe (Mercenary Betrayal): pay 1,000g to an allied warleader to attack their rival. */
DVL_API_FOR_TEST bool TryDoubleBribe(Player &player, uint8_t alliedFaction, uint8_t targetRivalFaction);

/** Open the native 3-row Talk/Bribe/Leave menu for a non-hostile warleader. */
void OpenWarleaderTalkMenu(Player &player, Monster &monster);

/** Deliver purloined evidence (Drumstick / Betrayal Map) to a warleader. Returns true if delivered. */
DVL_API_FOR_TEST bool DeliverEvidenceToWarleader(uint8_t targetFaction);

/** Get dialogue text for the Talk option of a warleader. */
DVL_API_FOR_TEST std::string GetWarleaderTalkLine(uint8_t faction);

// --- Insider-access prop interaction & purloined leave-and-return ---

DVL_API_FOR_TEST void OperateWarCampProp(Player &player, Object &object);

/** Called per tick on War Camp level to track purloined leave-and-return & peaceful dismantle. */
DVL_API_FOR_TEST void UpdatePlayerPosition(WorldTilePosition playerPos);

// --- Multiplayer quest state sync ---

/** Pack War Camp state into Quests[Q_LTBANNER]._qvar1 / _qvar2 and broadcast via NetSendCmdQuest. */
DVL_API_FOR_TEST void SyncWarCampQuestState(bool sendNet = true);

/** Unpack War Camp state from Quests[Q_LTBANNER]._qvar1 / _qvar2. */
DVL_API_FOR_TEST void ApplySyncedQuestState();

} // namespace warcamp
} // namespace devilution
