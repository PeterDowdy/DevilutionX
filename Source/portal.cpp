/**
 * @file portal.cpp
 *
 * Implementation of functionality for handling town portals.
 */
#include "portal.h"

#include "levels/town_data.h"
#include "levels/trigs.h"
#include "lighting.h"
#include "missiles.h"
#include "multi.h"
#include "player.h"
#include "tables/misdat.h"
#include "utils/algorithm/container.hpp"

namespace devilution {

static_assert(MAXPORTAL == MAX_PLRS, "one town portal per player");
static_assert(NumTownPortalSlots == MAXPORTAL, "a town has a portal spot per portal");

/** In-game state of portals. */
Portal Portals[MAXPORTAL];

namespace {

/** Current portal number (a portal array index). */
size_t portalindex;

} // namespace

void InitPortals()
{
	for (auto &portal : Portals) {
		portal.open = false;
		portal.townId = TristramTownId;
	}
}

void SetPortalStats(int i, bool o, Point position, int lvl, dungeon_type lvltype, bool isSetLevel, uint8_t townId)
{
	Portals[i].townId = townId;
	Portals[i].open = o;
	Portals[i].position = position;
	Portals[i].level = lvl;
	Portals[i].ltype = lvltype;
	Portals[i].setlvl = isSetLevel;
}

void AddPortalMissile(const Player &player, Point position, bool sync)
{
	auto *missile = AddMissile({ 0, 0 }, position, Direction::South, MissileID::TownPortal, TARGET_MONSTERS, player, 0, 0, /*parent=*/nullptr, SfxID::None);
	if (missile != nullptr) {
		// Don't show portal opening animation if we sync existing portals
		if (sync)
			missile->setFrameGroup<PortalFrame>(PortalFrame::Idle);

		if (leveltype != DTYPE_TOWN)
			missile->_mlid = AddLight(missile->position.tile, 15);
	}
}

void SyncPortals()
{
	for (int i = 0; i < MAXPORTAL; i++) {
		if (!Portals[i].open)
			continue;
		const Player &player = Players[i];
		if (leveltype == DTYPE_TOWN) {
			if (PortalInCurrentTown(i))
				AddPortalMissile(player, GetPortalTownPosition(i), true);
		} else {
			int lvl = currlevel;
			if (setlevel)
				lvl = setlvlnum;
			if (Portals[i].level == lvl && Portals[i].setlvl == setlevel)
				AddPortalMissile(player, Portals[i].position, true);
		}
	}

	// Spawn a looping red portal in the center of the Hell L13 town warp chalk circle (dPiece == 428).
	if (!setlevel && currlevel == 13) {
		for (int i = 0; i < numtrigs; i++) {
			if (trigs[i]._tmsg == WM_DIABTWARPUP) {
				const bool alreadySpawned = c_any_of(Missiles, [&](const Missile &m) {
					return m._mitype == MissileID::RedPortal && m.position.tile == trigs[i].position;
				});
				if (!alreadySpawned) {
					auto *missile = AddMissile(trigs[i].position, trigs[i].position, Direction::South, MissileID::RedPortal, TARGET_MONSTERS, *MyPlayer, 0, 0, /*parent=*/nullptr, SfxID::None);
					if (missile != nullptr) {
						missile->duration = 1;
						missile->setFrameGroup<RedPortalFrame>(RedPortalFrame::Idle);
						missile->_mlid = AddLight(missile->position.tile, 15);
					}
				}
				break;
			}
		}
	}
}

void AddPortalInTown(const Player &player)
{
	AddPortalMissile(player, GetPortalTownPosition(player.getId()), false);
}

void ActivatePortal(const Player &player, Point position, int lvl, dungeon_type dungeonType, bool isSetLevel, uint8_t townId)
{
	Portal &portal = Portals[player.getId()];
	portal.open = true;

	if (lvl != 0) {
		portal.position = position;
		portal.level = lvl;
		portal.ltype = dungeonType;
		portal.setlvl = isSetLevel;
		portal.townId = townId;
	}
}

bool PortalInCurrentTown(size_t portalIndex)
{
	return Portals[portalIndex].townId == GetCurrentTownId();
}

void DeactivatePortal(const Player &player)
{
	Portals[player.getId()].open = false;
}

bool PortalOnLevel(const Player &player)
{
	const Portal &portal = Portals[player.getId()];
	if (portal.setlvl == setlevel && portal.level == (setlevel ? static_cast<int>(setlvlnum) : currlevel))
		return true;

	return leveltype == DTYPE_TOWN && portal.townId == GetCurrentTownId();
}

void RemovePortalMissile(const Player &player)
{
	const size_t id = player.getId();
	Missiles.remove_if([id](Missile &missile) {
		if (missile._mitype == MissileID::TownPortal && missile._misource == static_cast<int>(id)) {
			dFlags[missile.position.tile.x][missile.position.tile.y] &= ~DungeonFlag::Missile;

			if (Portals[id].level != 0)
				AddUnLight(missile._mlid);

			return true;
		}
		return false;
	});
}

void SetCurrentPortal(size_t p)
{
	portalindex = p;
}

void GetPortalLevel()
{
	if (leveltype != DTYPE_TOWN) {
		setlevel = false;
		currlevel = 0;
		MyPlayer->setLevel(0);
		leveltype = DTYPE_TOWN;
		// Arrive in the town the portal was opened from
		const uint8_t townId = GetTownRegistry().HasTown(Portals[portalindex].townId) ? Portals[portalindex].townId : TristramTownId;
		GetTownRegistry().SetCurrentTown(townId);
		MyPlayer->_pCurrentTownId = townId;
		return;
	}

	if (Portals[portalindex].setlvl) {
		setlevel = true;
		setlvlnum = (_setlevels)Portals[portalindex].level;
		currlevel = Portals[portalindex].level;
		MyPlayer->setLevel(setlvlnum);
		setlvltype = leveltype = Portals[portalindex].ltype;
	} else {
		setlevel = false;
		currlevel = Portals[portalindex].level;
		MyPlayer->setLevel(currlevel);
		leveltype = Portals[portalindex].ltype;
	}

	if (portalindex == MyPlayerId) {
		NetSendCmd(true, CMD_DEACTIVATEPORTAL);
		DeactivatePortal(*MyPlayer);
	}
}

void GetPortalLvlPos()
{
	if (leveltype == DTYPE_TOWN) {
		ViewPosition = GetPortalTownPosition(portalindex) + Displacement { 1, 1 };
	} else {
		ViewPosition = Portals[portalindex].position;

		if (portalindex != MyPlayerId) {
			ViewPosition.x++;
			ViewPosition.y++;
		}
	}
}

bool PosOkPortal(int lvl, Point position)
{
	for (auto &portal : Portals) {
		if (portal.open
		    && portal.level == lvl
		    && ((portal.position == position)
		        || (portal.position == position - Displacement { 1, 1 })))
			return true;
	}
	return false;
}

} // namespace devilution
