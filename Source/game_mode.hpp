#pragma once

#include <cstdint>

#include "levels/gendung_defs.hpp"
#include "utils/attributes.h"

namespace devilution {

enum FriendlyFireMode : uint8_t {
	FriendlyFireOff = 0,
	FriendlyFireAll = 1,
	FriendlyFireAreaOnly = 2,
};

struct GameData {
	int32_t size;
	/**
	 * Whether this is the shareware (spawn) edition. Part of the join-compatibility identity
	 * (edition + version + mod config), unlike `programid` which is now cosmetic branding.
	 */
	uint8_t isSpawn;
	/**
	 * Multiplayer scoring is on in this game (copied by the host from its Gameplay option "Scoring").
	 * Was a reserved byte: 0 means off, which is what builds without scoring send.
	 */
	uint8_t scoring;
	/** The host's [Scoring] point values differ from the defaults (shown in the game list as "custom"). */
	uint8_t scoringCustom;
	/**
	 * Reduce friendly projectile damage by 25% (multiplicative) for each allied player it passes through.
	 * Was a reserved byte: 0 means off, which is what older builds send.
	 */
	uint8_t bAllyPassThroughPenalty;
	/** Branding id (e.g. "DRTL"/"HRTL"/"DXMD") for display only. A mod may change it via its manifest. */
	uint32_t programid;
	uint8_t versionMajor;
	uint8_t versionMinor;
	uint8_t versionPatch;
	_difficulty nDifficulty;
	uint8_t nTickRate;
	uint8_t bRunInTown;
	uint8_t bTheoQuest;
	uint8_t bCowQuest;
	/** FriendlyFireMode: 0 = Off, 1 = All, 2 = Area spells only. */
	uint8_t bFriendlyFire;
	uint8_t fullQuests;
	/** Used to initialise the seed table for dungeon levels so players in multiplayer games generate the same layout */
	uint32_t gameSeed[4];

	void swapLE();
};

extern DVL_API_FOR_TEST GameData sgGameInitInfo;

/* Are we in-game? If false, we're in the main menu. */
extern DVL_API_FOR_TEST bool gbRunGame;
/** Indicate if we are in a multiplayer game */
extern DVL_API_FOR_TEST bool gbIsMultiplayer;
/** Indicate if we only have access to demo data */
extern DVL_API_FOR_TEST bool gbIsSpawn;
/** Indicate if we have loaded the Hellfire expansion data */
extern DVL_API_FOR_TEST bool gbIsHellfire;
/** Indicate if we want vanilla savefiles */
extern DVL_API_FOR_TEST bool gbVanilla;
/** Whether the Hellfire mode is required (forced). */
extern bool forceHellfire;

} // namespace devilution
