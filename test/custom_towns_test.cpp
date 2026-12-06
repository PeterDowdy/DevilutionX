/**
 * @file custom_towns_test.cpp
 *
 * Custom towns (docs/custom-towns.md): mod additions to towns, arrival points, NPC placement, the multiplayer level id of a town,
 * portals' towns, and a save / load round trip (an old save loads in Tristram; a hero saved in another town comes back there).
 */
#include <filesystem>
#include <optional>
#include <string>

#include <gtest/gtest.h>

#ifdef USE_SDL3
#include <SDL3/SDL.h>
#else
#include <SDL.h>
#endif

#include "diablo.h"
#include "engine/assets.hpp"
#include "game_mode.hpp"
#include "headless_mode.hpp"
#include "init.hpp"
#include "levels/gendung.h"
#include "levels/town_data.h"
#include "loadsave.h"
#include "lua/lua_global.hpp"
#include "menu.h"
#include "msg.h"
#include "options.h"
#include "pfile.h"
#include "player.h"
#include "portal.h"
#include "tables/itemdat.h"
#include "tables/misdat.h"
#include "tables/monstdat.h"
#include "tables/objdat.h"
#include "tables/playerdat.hpp"
#include "tables/spelldat.h"
#include "tables/townerdat.hpp"
#include "towners.h"
#include "utils/paths.h"

using namespace devilution;

namespace {

constexpr uint8_t TavernId = 1;

TownConfig MakeTavern()
{
	TownConfig tavern;
	tavern.name = "The Rising Sun";
	tavern.townId = TavernId;
	tavern.entries = {
		{ ENTRY_MAIN, { 35, 38 }, -1 },
		{ ENTRY_TOWNSWITCH, { 35, 38 }, -1 },
	};
	tavern.triggers = { { { 35, 39 }, WM_DIABTOWNSWITCH, TristramTownId, std::nullopt, "Out to Tristram" } };
	return tavern;
}

class CustomTowns : public ::testing::Test {
protected:
	void SetUp() override
	{
		GetTownRegistry().ResetModTowns();
		InitializeTristram();
		GetTownRegistry().SetCurrentTown(TristramTownId);
	}
	void TearDown() override
	{
		GetTownRegistry().ResetModTowns();
		GetTownRegistry().SetCurrentTown(TristramTownId);
	}
};

TEST_F(CustomTowns, AddedTriggerSurvivesTristramRegisteredAgain)
{
	TownTrigger link { { 55, 62 }, WM_DIABTOWNSWITCH, TavernId, std::nullopt, "Enter the Rising Sun" };
	GetTownRegistry().AddTrigger(TristramTownId, link);
	EXPECT_EQ(GetTownRegistry().GetTown(TristramTownId).triggers.size(), 7U);
	InitializeTristram(); // every new game and loaded game
	const TownConfig &tristram = GetTownRegistry().GetTown(TristramTownId);
	ASSERT_EQ(tristram.triggers.size(), 7U);
	EXPECT_EQ(tristram.triggers.back().position, Point(55, 62));
	EXPECT_EQ(tristram.triggers.back().msg, WM_DIABTOWNSWITCH);
	EXPECT_EQ(tristram.triggers.back().level, TavernId);
}

TEST_F(CustomTowns, TriggerAddedBeforeTheTownIsRegisteredApplies)
{
	GetTownRegistry().AddTrigger(TavernId, { { 36, 39 }, WM_DIABTOWNSWITCH, TristramTownId, std::nullopt, {} });
	GetTownRegistry().RegisterTown(MakeTavern());
	EXPECT_EQ(GetTownRegistry().GetTown(TavernId).triggers.size(), 2U);
}

TEST_F(CustomTowns, ResetModTownsForgetsModTownsAndAdditions)
{
	GetTownRegistry().RegisterTown(MakeTavern());
	GetTownRegistry().AddTrigger(TristramTownId, { { 55, 62 }, WM_DIABTOWNSWITCH, TavernId, std::nullopt, {} });
	GetTownRegistry().SetCurrentTown(TavernId);
	GetTownRegistry().ResetModTowns();
	EXPECT_FALSE(GetTownRegistry().HasTown(TavernId));
	ASSERT_TRUE(GetTownRegistry().HasTown(TristramTownId));
	EXPECT_EQ(GetTownRegistry().GetTown(TristramTownId).triggers.size(), 6U);
	EXPECT_EQ(GetCurrentTownId(), TristramTownId);
}

TEST_F(CustomTowns, TownIdsAreSorted)
{
	TownConfig far = MakeTavern();
	far.townId = 9;
	GetTownRegistry().RegisterTown(far);
	GetTownRegistry().RegisterTown(MakeTavern());
	EXPECT_EQ(GetTownRegistry().GetTownIds(), (std::vector<uint8_t> { 0, 1, 9 }));
}

TEST_F(CustomTowns, ArrivalFromATownUsesItsEntry)
{
	GetTownRegistry().AddEntry(TristramTownId, { ENTRY_TOWNSWITCH, { 55, 63 }, TavernId });
	const TownConfig &tristram = GetTownRegistry().GetTown(TristramTownId);
	EXPECT_EQ(tristram.GetEntryPoint(ENTRY_TOWNSWITCH, TavernId), Point(55, 63));
	// from another town: Tristram's own townswitch entry (no fromTown)
	EXPECT_EQ(tristram.GetEntryPoint(ENTRY_TOWNSWITCH, 7), Point(75, 68));
}

TEST(CustomTownEntries, WithoutAMatchTheMainEntry)
{
	TownConfig town;
	town.entries = { { ENTRY_MAIN, { 40, 41 }, -1 } };
	EXPECT_EQ(town.GetEntryPoint(ENTRY_PREV), Point(40, 41));
	EXPECT_EQ(town.GetEntryPoint(ENTRY_TWARPUP, 9), Point(40, 41));
	EXPECT_EQ(town.GetEntryPoint(ENTRY_TOWNSWITCH, 0), Point(40, 41));
}

TEST_F(CustomTowns, NpcCanBeMovedOrRemoved)
{
	std::vector<TownerDataEntry> entries;
	TownerDataEntry ogden;
	ogden.type = TOWN_TAVERN;
	ogden.position = { 55, 62 };
	TownerDataEntry griswold;
	griswold.type = TOWN_SMITH;
	griswold.position = { 62, 63 };
	entries = { ogden, griswold };

	GetTownRegistry().PlaceNpc(TristramTownId, "tavern", std::nullopt);
	GetTownRegistry().PlaceNpc(TristramTownId, "smith", Point { 60, 60 });
	const std::vector<TownerDataEntry> placed = PlaceTownerEntries(entries, TristramTownId);
	ASSERT_EQ(placed.size(), 1U);
	EXPECT_EQ(placed[0].type, TOWN_SMITH);
	EXPECT_EQ(placed[0].position, Point(60, 60));
	// another town is untouched
	EXPECT_EQ(PlaceTownerEntries(entries, TavernId).size(), 2U);
}

TEST_F(CustomTowns, PlayersInDifferentTownsAreOnDifferentLevels)
{
	GetTownRegistry().RegisterTown(MakeTavern());
	Player inside {};
	inside.setLevel(0);
	inside._pCurrentTownId = TavernId;
	Player outside {};
	outside.setLevel(0);
	outside._pCurrentTownId = TristramTownId;
	Player below {};
	below.setLevel(5);
	below._pCurrentTownId = TavernId; // the town they return to: no effect in the dungeon

	EXPECT_EQ(GetLevelForMultiplayer(outside), 0);
	EXPECT_EQ(GetLevelForMultiplayer(inside), TownMultiplayerLevelBase + TavernId);
	EXPECT_EQ(GetLevelForMultiplayer(below), 5);
	EXPECT_TRUE(IsValidLevelForMultiplayer(TownMultiplayerLevelBase + TavernId));
	EXPECT_FALSE(IsValidLevelForMultiplayer(TownMultiplayerLevelBase));

	setlevel = false;
	currlevel = 0;
	GetTownRegistry().SetCurrentTown(TavernId);
	EXPECT_TRUE(inside.isOnActiveLevel());
	EXPECT_FALSE(outside.isOnActiveLevel());
	GetTownRegistry().SetCurrentTown(TristramTownId);
	EXPECT_FALSE(inside.isOnActiveLevel());
	EXPECT_TRUE(outside.isOnActiveLevel());
	currlevel = 5;
	EXPECT_TRUE(below.isOnActiveLevel());
	currlevel = 0;
}

TEST_F(CustomTowns, PortalOpensInTheTownItCameFrom)
{
	GetTownRegistry().RegisterTown(MakeTavern());
	Players.resize(1);
	MyPlayerId = 0;
	MyPlayer = &Players[0];
	InitPortals();
	ActivatePortal(Players[0], { 30, 30 }, 3, DTYPE_CATHEDRAL, false, TavernId);
	EXPECT_EQ(Portals[0].townId, TavernId);
	GetTownRegistry().SetCurrentTown(TristramTownId);
	EXPECT_FALSE(PortalInCurrentTown(0));
	GetTownRegistry().SetCurrentTown(TavernId);
	EXPECT_TRUE(PortalInCurrentTown(0));
	// a town's spots are its own
	EXPECT_EQ(GetPortalTownPosition(0), GetTownRegistry().GetTown(TavernId).portalPositions[0]);
	InitPortals();
	EXPECT_EQ(Portals[0].townId, TristramTownId);
}

// ------------------------------------------------------------------ saves (need spawn.mpq or DIABDAT.MPQ)

class CustomTownSaves : public ::testing::Test {
protected:
	std::string dir;

	void SetUp() override
	{
		LoadCoreArchives();
		LoadGameArchives();
		if (!HaveMainData())
			GTEST_SKIP() << "MPQ assets (spawn.mpq or DIABDAT.MPQ) not found - skipping test";
		dir = paths::BasePath() + "custom_towns_test_saves/";
		std::filesystem::remove_all(dir);
		std::filesystem::create_directories(dir);
		std::filesystem::copy_file(paths::BasePath() + "test/fixtures/timedemo/WarriorLevel1to2/spawn_0.sv", dir + "spawn_0.sv");
		paths::SetPrefPath(dir);
		paths::SetConfigPath(dir);
		LoadOptions();
		LuaInitialize();
		Players.resize(1);
		MyPlayerId = 0;
		MyPlayer = &Players[0];
		*MyPlayer = {};
		gbIsSpawn = true;
		gbIsHellfire = false;
		gbIsMultiplayer = false;
		gbMusicOn = false;
		gbSoundOn = false;
		HeadlessMode = true;
		gSaveNumber = 0;
		giNumberOfLevels = 17;
		LoadSpellData();
		LoadPlayerDataFiles();
		LoadMissileData();
		LoadMonsterData();
		LoadItemData();
		LoadObjectData();
		GetTownRegistry().ResetModTowns();
	}

	void TearDown() override
	{
		if (!dir.empty()) {
			FreeGameMem();
			GetTownRegistry().ResetModTowns();
			GetTownRegistry().SetCurrentTown(TristramTownId);
			LuaShutdown();
			std::filesystem::remove_all(dir);
		}
	}
};

TEST_F(CustomTownSaves, OldSaveLoadsInTristramAndATownRoundTrips)
{
	// A save from before towns: Tristram
	ASSERT_TRUE(LoadGame(true).has_value());
	EXPECT_EQ(GetCurrentTownId(), TristramTownId);
	EXPECT_EQ(MyPlayer->_pCurrentTownId, TristramTownId);

	// Register a second town on Tristram's pieces, go there with an open portal, save
	TownConfig tavern = GetTownRegistry().GetTown(TristramTownId);
	tavern.townId = TavernId;
	tavern.name = "The Rising Sun";
	GetTownRegistry().RegisterTown(tavern);
	FreeGameMem();
	GetTownRegistry().SetCurrentTown(TavernId);
	MyPlayer->_pCurrentTownId = TavernId;
	setlevel = false;
	currlevel = 0;
	leveltype = DTYPE_TOWN;
	ASSERT_TRUE(LoadGameLevel(false, ENTRY_TOWNSWITCH).has_value());
	SetPortalStats(0, true, { 40, 40 }, 2, DTYPE_CATHEDRAL, false, TavernId);
	pfile_save_level(); // as when the hero leaves the town: its state goes under its own name
	SaveGame();
	{
		std::optional<SaveReader> archive = OpenSaveArchive(gSaveNumber);
		ASSERT_TRUE(archive.has_value());
		EXPECT_TRUE(archive->HasFile("permt01")); // the town's own level state (Tristram's is perml00)
		EXPECT_FALSE(archive->HasFile("tempt01"));
	}

	// Load it again
	GetTownRegistry().SetCurrentTown(TristramTownId);
	MyPlayer->_pCurrentTownId = TristramTownId;
	InitPortals();
	ASSERT_TRUE(LoadGame(true).has_value());
	EXPECT_EQ(GetCurrentTownId(), TavernId);
	EXPECT_EQ(MyPlayer->_pCurrentTownId, TavernId);
	EXPECT_TRUE(Portals[0].open);
	EXPECT_EQ(Portals[0].level, 2);
	EXPECT_EQ(Portals[0].townId, TavernId);

	// Without the mod's town, the same save loads in Tristram
	GetTownRegistry().ResetModTowns();
	ASSERT_TRUE(LoadGame(true).has_value());
	EXPECT_EQ(GetCurrentTownId(), TristramTownId);
	EXPECT_EQ(MyPlayer->_pCurrentTownId, TristramTownId);
}

} // namespace
