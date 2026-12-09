/**
 * @file portal.h
 *
 * Interface of functionality for handling town portals.
 */
#pragma once

#include <cstddef>

#include "engine/point.hpp"
#include "levels/gendung.h"
#include "utils/attributes.h"

namespace devilution {

// Defined in player.h, forward declared here to allow for functions which operate in the context of a player.
struct Player;

/** One town portal per player: equals MAX_PLRS (checked in portal.cpp). Saves keep four records (loadsave.cpp). */
#define MAXPORTAL 8

struct Portal {
	bool open;
	Point position;
	int level;
	dungeon_type ltype;
	bool setlvl;
	/** The town the portal's town end stands in (the town the hero came from when opening it); 0 is Tristram. */
	uint8_t townId;
};

extern DVL_API_FOR_TEST Portal Portals[MAXPORTAL];

void InitPortals();
void SetPortalStats(int i, bool o, Point position, int lvl, dungeon_type lvltype, bool isSetLevel, uint8_t townId = 0);
void AddPortalMissile(const Player &player, Point position, bool sync);
void SyncPortals();
void AddPortalInTown(const Player &player);
void ActivatePortal(const Player &player, Point position, int lvl, dungeon_type lvltype, bool sp, uint8_t townId = 0);
/** @brief Whether a player's open portal has its town end in the town the game is in. */
bool PortalInCurrentTown(size_t portalIndex);
void DeactivatePortal(const Player &player);
bool PortalOnLevel(const Player &player);
void RemovePortalMissile(const Player &player);
void SetCurrentPortal(size_t p);
void GetPortalLevel();
void GetPortalLvlPos();
bool PosOkPortal(int lvl, Point position);

} // namespace devilution
