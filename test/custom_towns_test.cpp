/**
 * @file custom_towns_test.cpp
 *
 * Custom towns (docs/custom-towns.md): mod additions to towns, arrival points, NPC placement, the multiplayer level id of a town,
 * portals' towns, and a save / load round trip (an old save loads in Tristram; a hero saved in another town comes back there),
 * interiors (a building inside a town under a per-viewer roof), and the example mod (mods/risingsun): the Rising Sun in Tristram.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <queue>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <sol/sol.hpp>

#ifdef USE_SDL3
#include <SDL3/SDL.h>
#else
#include <SDL.h>
#endif

#include "cursor.h"
#include "diablo.h"
#include "engine/assets.hpp"
#include "engine/light_tables.hpp"
#include "engine/load_cl2.hpp"
#include "engine/path.h"
#include "engine/render/hd.hpp"
#include "game_mode.hpp"
#include "headless_mode.hpp"
#include "init.hpp"
#include "levels/dun_tile_data.hpp"
#include "levels/gendung.h"
#include "levels/tile_properties.hpp"
#include "levels/town.h"
#include "levels/town_data.h"
#include "lighting.h"
#include "loadsave.h"
#include "lua/lua_global.hpp"
#include "menu.h"
#include "minitext.h"
#include "msg.h"
#include "multi.h"
#include "options.h"
#include "pfile.h"
#include "player.h"
#include "portal.h"
#include "qol/stash.h"
#include "qol/visual_store.h"
#include "quests.h"
#include "stores.h"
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

TEST_F(CustomTowns, NpcAnimationOverride)
{
	LoadTownerData();
	TownConfig tavern = MakeTavern();
	TownNpc ogden;
	ogden.role = "tavern";
	ogden.position = { 31, 34 };
	ogden.animPath = "towners\\twnf\\twnflean";
	ogden.animFrames = 16;
	ogden.animDelay = 3;
	ogden.animOrder = std::vector<uint8_t> { 0, 1, 2, 1 };
	ogden.drawAfter = Point { 31, 35 };
	TownNpc pepin;
	pepin.role = "healer";
	pepin.position = { 36, 36 };
	tavern.npcs = { ogden, pepin };

	const std::vector<TownerDataEntry> entries = ResolveTownerEntries(&tavern);
	ASSERT_EQ(entries.size(), 2U);
	EXPECT_EQ(entries[0].animPath, "towners\\twnf\\twnflean");
	EXPECT_EQ(entries[0].animFrames, 16);
	EXPECT_EQ(entries[0].animDelay, 3);
	EXPECT_EQ(entries[0].animOrder, (std::vector<uint8_t> { 0, 1, 2, 1 }));
	EXPECT_EQ(entries[0].drawAfter, std::optional<Point>(Point(31, 35)));
	EXPECT_EQ(entries[0].animWidth, 96);
	// without overrides: Tristram's sprite, frame order and drawing
	EXPECT_EQ(entries[1].animPath, "towners\\healer\\healer");
	EXPECT_FALSE(entries[1].animOrder.empty());
	EXPECT_FALSE(entries[1].drawAfter.has_value());

	// a new sprite without an order plays its frames in order (the base order belongs to the stock sprite)
	tavern.npcs[0].animOrder = std::nullopt;
	EXPECT_TRUE(ResolveTownerEntries(&tavern)[0].animOrder.empty());
	// Tristram's own NPCs are never drawn with another square
	for (const TownerDataEntry &e : ResolveTownerEntries(nullptr))
		EXPECT_FALSE(e.drawAfter.has_value());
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
		BuiltInTownAdditions = false; // Tristram as built in 1997; the Rising Sun's tests run its script themselves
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
			BuiltInTownAdditions = true;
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

// ------------------------------------------------------------------ light (a town lit as a dungeon level: ambient, placed lights, flicker)

/** A town on Tristram's pieces with an ambient light, two lights (one flickering like a fire) and a decoration. */
TownConfig MakeLitTavern()
{
	TownConfig tavern = GetTownRegistry().GetTown(TristramTownId);
	tavern.townId = TavernId;
	tavern.name = "The Rising Sun";
	tavern.ambientLight = 10;
	tavern.lights = {
		{ { 60, 60 }, 6, 15, TownLightFlicker::Fire, std::nullopt },
		{ { 70, 70 }, 3, 9, TownLightFlicker::Candle, std::nullopt },
		{ { 50, 50 }, 4, 15, TownLightFlicker::None, Q_BUTCHER }, // lit once the Butcher is dead
	};
	tavern.decorations = { { { 60, 60 }, "levels\\risingsun\\fire", 96, 2, { -32, 0 }, false } };
	return tavern;
}

std::vector<uint8_t> LightMap()
{
	return std::vector<uint8_t>(&dLight[0][0], &dLight[0][0] + sizeof(dLight));
}

TEST(CustomTownLights, FlickerIsAFunctionOfTheLightAndTheTick)
{
	const TownLight fire { { 1, 1 }, 9, 15, TownLightFlicker::Fire, std::nullopt };
	const TownLight candle { { 1, 1 }, 3, 9, TownLightFlicker::Candle, std::nullopt };
	const TownLight steady { { 1, 1 }, 4, 12, TownLightFlicker::None, std::nullopt };
	std::set<std::pair<uint8_t, uint8_t>> fireStates;
	std::set<uint8_t> candleIntensities;
	for (uint32_t tick = 0; tick < 400; tick++) {
		const auto f = TownLightAt(fire, 1, 0, tick);
		EXPECT_EQ(f, TownLightAt(fire, 1, 0, tick)) << "same light, same tick: same light on every client";
		EXPECT_GE(f.first, 8);
		EXPECT_LE(f.first, 10);
		EXPECT_GE(f.second, 12);
		EXPECT_LE(f.second, 15);
		fireStates.insert(f);
		const auto c = TownLightAt(candle, 1, 1, tick);
		EXPECT_EQ(c.first, 3) << "a candle keeps its reach";
		EXPECT_GE(c.second, 7);
		EXPECT_LE(c.second, 9);
		candleIntensities.insert(c.second);
		EXPECT_EQ(TownLightAt(steady, 1, 2, tick), std::make_pair(uint8_t { 4 }, uint8_t { 12 }));
	}
	EXPECT_GT(fireStates.size(), 4U) << "a fire flickers";
	EXPECT_GT(candleIntensities.size(), 1U) << "a candle flickers";
	// two candles side by side don't flicker in step
	int differ = 0;
	for (uint32_t tick = 0; tick < 300; tick += 3)
		differ += TownLightAt(candle, 1, 1, tick) != TownLightAt(candle, 1, 2, tick) ? 1 : 0;
	EXPECT_GT(differ, 0);
}

TEST(CustomTownLights, DimmerLightLiftsLevelsLess)
{
	MakeLightTable();
	memset(dLight, 10, sizeof(dLight));
	DoLighting({ 40, 40 }, 5, {});
	EXPECT_EQ(dLight[40][40], 0) << "a full light lights its own square fully, as a dungeon light";
	const uint8_t fullAt2 = dLight[42][40];
	memset(dLight, 10, sizeof(dLight));
	DoLighting({ 40, 40 }, 5, {}, 9);
	EXPECT_EQ(dLight[40][40], 15 - 9);
	EXPECT_GT(dLight[42][40], fullAt2);
	EXPECT_EQ(dLight[60][60], 10) << "out of reach: the ambient level stays";
}

TEST(CustomTownLights, HdLightIsTheLightsOwnColourAndReach)
{
	TownLight fire;
	fire.position = { 54, 57 };
	fire.radius = 7;
	fire.intensity = 15;
	fire.flicker = TownLightFlicker::Fire;
	const hd::DynamicLight lit = TownHdLight(fire, 0, 15);
	EXPECT_FLOAT_EQ(lit.wx, 54.5f) << "on its square";
	EXPECT_FLOAT_EQ(lit.wy, 57.5f);
	EXPECT_FLOAT_EQ(lit.radius, 8.0f) << "as far as its game light reaches (radius + 1)";
	EXPECT_NE(lit.flags & hd::LightFlagFlicker, 0);
	EXPECT_NE(lit.flags & hd::LightFlagStatic, 0) << "it never moves: its walls' shadows are worked out once";
	EXPECT_GT(lit.r, lit.g) << "firelight";
	EXPECT_GT(lit.g, lit.b);
	// its flicker's steps move it, by half as much as they move the game light
	const hd::DynamicLight dimmer = TownHdLight(fire, 0, 12);
	EXPECT_LT(dimmer.intensity, lit.intensity);
	EXPECT_NEAR(dimmer.intensity / lit.intensity, (15.0f + 12.0f) / 30.0f, 1e-5f);

	TownLight candle = fire;
	candle.flicker = TownLightFlicker::Candle;
	candle.intensity = 11;
	const hd::DynamicLight candlelight = TownHdLight(candle, 1, 11);
	EXPECT_NE(candlelight.flags & hd::LightFlagFlicker, 0);
	EXPECT_GT(candlelight.r, candlelight.b);
	EXPECT_LT(candlelight.intensity, lit.intensity) << "a dimmer light";
	EXPECT_NE(candlelight.id, lit.id);

	TownLight door;
	door.position = { 53, 64 };
	door.radius = 3;
	door.intensity = 8;
	const hd::DynamicLight day = TownHdLight(door, 5, 8);
	EXPECT_EQ(day.flags & hd::LightFlagFlicker, 0) << "a light without flicker is steady";
	EXPECT_FLOAT_EQ(day.r, 1.0f) << "white";
	EXPECT_FLOAT_EQ(day.g, 1.0f);
	EXPECT_FLOAT_EQ(day.b, 1.0f);
	door.color = std::array<uint8_t, 3> { 255, 128, 0 };
	const hd::DynamicLight coloured = TownHdLight(door, 5, 8);
	EXPECT_FLOAT_EQ(coloured.r, 1.0f) << "its own colour, linear, the brightest channel 1";
	EXPECT_NEAR(coloured.g, std::pow(128.0f / 255.0f, 2.2f), 1e-4f);
	EXPECT_FLOAT_EQ(coloured.b, 0.0f);
	EXPECT_FLOAT_EQ(coloured.intensity, day.intensity) << "the colour leaves its brightness";
}

#ifdef DEVILUTIONX_RISINGSUN_DIR
TEST_F(CustomTownSaves, RisingSunLightsItsInsideAndTristramStaysFullyLit)
{
	sol::environment sandbox = CreateLuaSandbox();
	const sol::protected_function_result result = GetLuaState().safe_script_file(DEVILUTIONX_RISINGSUN_DIR "/lua/devilutionx/risingsun.lua", sandbox);
	ASSERT_TRUE(result.valid());
	EXPECT_FALSE(GetTownRegistry().HasTown(1)) << "the separate room is retired";
	EXPECT_FALSE(GetTownRegistry().HasTown(2)) << "the loft is not built yet";
	// Tristram (registered with what mods added as each game starts): fully lit outside, its tavern's inside lit by its own lights
	InitializeTristram();
	const TownConfig &tristram = GetTownRegistry().GetTown(TristramTownId);
	EXPECT_FALSE(tristram.ambientLight.has_value()) << "Tristram stays fully lit";
	ASSERT_EQ(tristram.interiors.size(), 4U);
	const TownInterior &inside = tristram.interiors[0];
	const TownInterior &smithy = tristram.interiors[1];
	const TownInterior &clinic = tristram.interiors[2];
	EXPECT_EQ(inside.name, "The Rising Sun");
	EXPECT_EQ(smithy.name, "Griswold's Smithy");
	EXPECT_EQ(smithy.shelves.size(), 8U);
	EXPECT_EQ(clinic.name, "Pepin's Clinic");
	EXPECT_EQ(clinic.shelves.size(), 4U);
	ASSERT_TRUE(inside.ambientLight.has_value());
	EXPECT_GE(*inside.ambientLight, 6) << "the tavern is dark";
	EXPECT_TRUE(inside.tint.has_value()) << "firelight";
	ASSERT_TRUE(smithy.ambientLight.has_value());
	EXPECT_TRUE(smithy.tint.has_value());
	ASSERT_TRUE(clinic.ambientLight.has_value());
	EXPECT_TRUE(clinic.tint.has_value());
	EXPECT_EQ(tristram.lights.size(), 27U) << "6 tavern + 8 smithy + 6 clinic + 7 watch-brazier lights";
	int fires = 0;
	for (const TownLight &light : tristram.lights) {
		EXPECT_TRUE(inside.Contains(light.position) || smithy.Contains(light.position) || clinic.Contains(light.position)
		    || light.position == Point(62, 60) || light.position == Point(55, 78) || light.exterior)
		    << light.position;
		fires += light.flicker == TownLightFlicker::Fire ? 1 : 0;
	}
	EXPECT_EQ(fires, 12) << "tavern/smithy fires (4) + clinic hearth (1) + watch-braziers (7)";
	ASSERT_EQ(tristram.decorations.size(), 14U) << "tavern (5) + ogden sign (1) + smithy fire (1) + 7 watch-brazier flames";
	EXPECT_EQ(tristram.decorations[0].position, Point(54, 57)) << "the flames, on the fire's square";
	EXPECT_EQ(tristram.decorations[0].spritePath, "levels\\risingsun\\firetown") << "the flames in town.pal's colours";
	EXPECT_EQ(tristram.decorations[0].width, 96);
	EXPECT_EQ(tristram.decorations[0].offset, Displacement(-32, 0));
	EXPECT_FALSE(tristram.decorations[0].lit);
	// the kitchen hearth's fire and the stew pot's steam (the steam is the HD art's effect layer)
	EXPECT_EQ(tristram.decorations[1].position, Point(46, 61));
	EXPECT_EQ(tristram.decorations[1].spritePath, "levels\\risingsun\\kitchen");
	EXPECT_EQ(tristram.decorations[1].width, 64);
	EXPECT_EQ(tristram.decorations[1].offset, Displacement(0, 0));
	EXPECT_FALSE(tristram.decorations[1].lit);
	EXPECT_FALSE(tristram.decorations[0].patron.has_value());
	// the patrons: one of each Diablo class on a table's far bench, each square a table's (solid: no hero stands in a patron)
	const std::array<std::pair<HeroClass, Point>, 3> seats { { { HeroClass::Warrior, { 52, 59 } }, { HeroClass::Rogue, { 55, 60 } }, { HeroClass::Sorcerer, { 52, 60 } } } };
	for (size_t i = 0; i < seats.size(); i++) {
		const TownDecoration &patron = tristram.decorations[i + 2];
		EXPECT_EQ(patron.patron, std::optional<HeroClass>(seats[i].first));
		EXPECT_EQ(patron.position, seats[i].second);
		EXPECT_TRUE(inside.Contains(patron.position)) << "a patron sits inside the tavern";
		EXPECT_EQ(patron.width, 96);
		EXPECT_EQ(patron.offset, Displacement(-16, 0));
		EXPECT_TRUE(patron.lit) << "lit by the room";
		std::string rel = patron.spritePath;
		std::replace(rel.begin(), rel.end(), '\\', '/');
		EXPECT_EQ(rel.rfind("levels/risingsun/patrons/", 0), 0U) << rel;
		std::ifstream cl2(DEVILUTIONX_RISINGSUN_DIR "/" + rel + ".cl2", std::ios::binary);
		EXPECT_TRUE(cl2.good()) << rel << ".cl2 is built into the game (CMake/Assets.cmake)";
	}
}
#endif

TEST_F(CustomTownSaves, BadLightsAreLeftOut)
{
	sol::environment sandbox = CreateLuaSandbox();
	const sol::protected_function_result result = GetLuaState().safe_script(R"(
		local towns = require("devilutionx.towns")
		towns.register({ townId = 3, ambient = 9, lights = {
			{ x = 40, y = 40, radius = 4 },
			{ x = 41, y = 40, radius = 0 },
			{ x = 42, y = 40, radius = 4, flicker = "strobe" },
			{ x = 43, y = 40, radius = 4, quest = "nakrul" },
			{ x = 44, y = 40, radius = 5, intensity = 30, flicker = "fire", quest = "butcher" },
		}, decorations = { { x = 40, y = 40, sprite = "a\b" }, { x = 40, y = 40, sprite = "a\b", width = 64, lit = true } } })
	)",
	    sandbox);
	ASSERT_TRUE(result.valid());
	const TownConfig &town = GetTownRegistry().GetTown(3);
	EXPECT_EQ(town.ambientLight, std::optional<uint8_t>(9));
	ASSERT_EQ(town.lights.size(), 2U);
	EXPECT_EQ(town.lights[0].intensity, 15);
	EXPECT_EQ(town.lights[0].flicker, TownLightFlicker::None);
	EXPECT_EQ(town.lights[1].intensity, 15) << "clamped";
	EXPECT_EQ(town.lights[1].flicker, TownLightFlicker::Fire);
	EXPECT_EQ(town.lights[1].quest, std::optional<int8_t>(Q_BUTCHER));
	ASSERT_EQ(town.decorations.size(), 1U) << "a decoration needs its width";
	EXPECT_TRUE(town.decorations[0].lit);
	EXPECT_EQ(town.decorations[0].delay, 2);
}

TEST_F(CustomTownSaves, PatronDecorationsNameAHeroClass)
{
	sol::environment sandbox = CreateLuaSandbox();
	const sol::protected_function_result result = GetLuaState().safe_script(R"(
		local towns = require("devilutionx.towns")
		towns.register({ townId = 3, ambient = 9, decorations = {
			{ x = 40, y = 40, sprite = "pa", width = 96, lit = true, patron = "warrior" },
			{ x = 41, y = 40, sprite = "pb", width = 96, lit = true, patron = "sorcerer" },
			{ x = 42, y = 40, sprite = "pc", width = 96, patron = "jester" },
			{ x = 43, y = 40, sprite = "pd", width = 96 },
		} })
	)",
	    sandbox);
	ASSERT_TRUE(result.valid());
	const TownConfig &town = GetTownRegistry().GetTown(3);
	ASSERT_EQ(town.decorations.size(), 3U) << "a patron that is not a hero class is left out";
	EXPECT_EQ(town.decorations[0].patron, std::optional<HeroClass>(HeroClass::Warrior));
	EXPECT_EQ(town.decorations[1].patron, std::optional<HeroClass>(HeroClass::Sorcerer));
	EXPECT_FALSE(town.decorations[2].patron.has_value()) << "a decoration without patron is always drawn";
}

TEST(CustomTownPatrons, ShownWhileNoActivePlayerPlaysTheClass)
{
	Players.clear();
	Players.resize(MAX_PLRS);
	for (Player &player : Players)
		player.plractive = false;
	EXPECT_TRUE(TownPatronShown(HeroClass::Warrior)) << "nobody in the game";
	// single player, a sorcerer: the warrior and the rogue sit, the sorcerer's seat is empty
	Players[0].plractive = true;
	Players[0]._pClass = HeroClass::Sorcerer;
	EXPECT_TRUE(TownPatronShown(HeroClass::Warrior));
	EXPECT_TRUE(TownPatronShown(HeroClass::Rogue));
	EXPECT_FALSE(TownPatronShown(HeroClass::Sorcerer));
	// a slot that is not in the game doesn't count, whatever class it last held
	Players[5]._pClass = HeroClass::Rogue;
	EXPECT_TRUE(TownPatronShown(HeroClass::Rogue));
	// a rogue joins (wherever she is: in town or in the dungeon), then leaves
	Players[5].plractive = true;
	EXPECT_FALSE(TownPatronShown(HeroClass::Rogue));
	Players[5].plractive = false;
	EXPECT_TRUE(TownPatronShown(HeroClass::Rogue));
	// all three classes in the game: the tables are empty
	Players[1].plractive = true;
	Players[1]._pClass = HeroClass::Warrior;
	Players[2].plractive = true;
	Players[2]._pClass = HeroClass::Rogue;
	EXPECT_FALSE(TownPatronShown(HeroClass::Warrior));
	EXPECT_FALSE(TownPatronShown(HeroClass::Rogue));
	EXPECT_FALSE(TownPatronShown(HeroClass::Sorcerer));
	Players.clear();
	Players.resize(1);
}

TEST_F(CustomTownSaves, LitTownIsLitAndTristramStaysFullyLit)
{
	ASSERT_TRUE(LoadGame(true).has_value()); // the fixture's hero is in the dungeon; Tristram is his town
	auto enter = [](uint8_t townId) {
		FreeGameMem();
		GetTownRegistry().SetCurrentTown(townId);
		MyPlayer->_pCurrentTownId = townId;
		setlevel = false;
		currlevel = 0;
		leveltype = DTYPE_TOWN;
		MyPlayer->setLevel(0);
		return LoadGameLevel(false, ENTRY_TOWNSWITCH).has_value();
	};
	ASSERT_TRUE(enter(TristramTownId));
	EXPECT_FALSE(IsTownLit());
	const std::vector<uint8_t> tristram = LightMap();
	for (const uint8_t level : tristram)
		ASSERT_EQ(level, 0) << "Tristram is drawn fully lit";
	const auto tristramTables = LightTables;

	GetTownRegistry().RegisterTown(MakeLitTavern());
	const auto savedButcher = Quests[Q_BUTCHER]._qactive;
	Quests[Q_BUTCHER]._qactive = QUEST_ACTIVE;
	ASSERT_TRUE(enter(TavernId));
	EXPECT_TRUE(IsTownLit());
	EXPECT_EQ(dLight[12][80], 10) << "far from every light: the ambient level";
	EXPECT_LT(dLight[60][60], 10) << "the fire";
	EXPECT_LT(dLight[70][70], 10) << "the candle";
	EXPECT_EQ(dLight[50][50], 10) << "its quest isn't done: not lit";
	ASSERT_NE(MyPlayer->lightId, NO_LIGHT);
	const Point hero = MyPlayer->position.tile;
	EXPECT_EQ(dLight[hero.x][hero.y], 0) << "the hero's own light";
	const std::vector<uint8_t> first = LightMap();

	// the same town entered again (as another client enters it): the same light on every square
	// its light tables darken each colour to the palette's nearest (town.pal has no shading ramps)
	for (int c = 0; c < 255; c++) // (255 is never drawn lit: the game's table takes it to black too)
		EXPECT_EQ(LightTables[0][c], c);
	for (int c = 0; c < 256; c++)
		EXPECT_EQ(LightTables[15][c], 0);
	EXPECT_NE(LightTables[8], tristramTables[8]);

	ASSERT_TRUE(enter(TristramTownId));
	EXPECT_FALSE(IsTownLit());
	EXPECT_EQ(LightMap(), tristram) << "back in Tristram: fully lit again";
	EXPECT_EQ(LightTables, tristramTables) << "and its light tables the game's own";
	ASSERT_TRUE(enter(TavernId));
	EXPECT_EQ(LightMap(), first);

	// the flicker moves the fire's light but never past its reach, and is the same tick for tick
	std::vector<std::vector<uint8_t>> run;
	for (int tick = 0; tick < 40; tick++) {
		ProcessTownLighting();
		ProcessLightList();
		run.push_back(LightMap());
		EXPECT_EQ(dLight[12][80], 10);
	}
	ASSERT_TRUE(enter(TavernId));
	for (int tick = 0; tick < 40; tick++) {
		ProcessTownLighting();
		ProcessLightList();
		EXPECT_EQ(LightMap(), run[tick]) << "tick " << tick;
	}
	EXPECT_NE(run.front(), run.back());

	// once the quest is done its light is lit when the town is built
	Quests[Q_BUTCHER]._qactive = QUEST_DONE;
	ASSERT_TRUE(enter(TavernId));
	EXPECT_LT(dLight[50][50], 10);
	Quests[Q_BUTCHER]._qactive = savedButcher;

	// a game saved in the lit town loads with its lights (none of them is saved)
	SaveGame();
	GetTownRegistry().SetCurrentTown(TristramTownId);
	MyPlayer->_pCurrentTownId = TristramTownId;
	ASSERT_TRUE(LoadGame(true).has_value());
	EXPECT_EQ(GetCurrentTownId(), TavernId);
	EXPECT_TRUE(IsTownLit());
	EXPECT_LT(dLight[60][60], 10);
	EXPECT_EQ(dLight[12][80], 10);
	ASSERT_NE(MyPlayer->lightId, NO_LIGHT);
	EXPECT_EQ(dLight[MyPlayer->position.tile.x][MyPlayer->position.tile.y], 0);
}

// ------------------------------------------------------------------ quest pieces (a trophy on a wall once its quest is done)

TEST(CustomTownQuestPieces, QuestNames)
{
	EXPECT_EQ(ParseTownQuestName("butcher"), std::optional<int8_t>(Q_BUTCHER));
	EXPECT_EQ(ParseTownQuestName("skeletonking"), std::optional<int8_t>(Q_SKELKING));
	EXPECT_EQ(ParseTownQuestName("leoric"), std::optional<int8_t>(Q_SKELKING));
	EXPECT_EQ(ParseTownQuestName("warlord"), std::optional<int8_t>(Q_WARLORD));
	EXPECT_EQ(ParseTownQuestName("lazarus"), std::optional<int8_t>(Q_BETRAYER));
	EXPECT_EQ(ParseTownQuestName("diablo"), std::optional<int8_t>(Q_DIABLO));
	EXPECT_FALSE(ParseTownQuestName("nakrul").has_value()); // Hellfire's are not offered
}

TEST(CustomTownQuestPieces, PieceChangesOnlyOnceTheQuestIsDone)
{
	TownConfig config;
	config.questPieces = { { { 33, 29 }, 109, Q_BUTCHER }, { { 33, 30 }, 110, Q_SKELKING } };
	const auto savedButcher = Quests[Q_BUTCHER]._qactive;
	const auto savedKing = Quests[Q_SKELKING]._qactive;
	dPiece[33][29] = 7;
	dPiece[33][30] = 8;
	Quests[Q_BUTCHER]._qactive = QUEST_ACTIVE;
	Quests[Q_SKELKING]._qactive = QUEST_NOTAVAIL;
	ApplyTownQuestPieces(config);
	EXPECT_EQ(dPiece[33][29], 7);
	EXPECT_EQ(dPiece[33][30], 8);
	Quests[Q_BUTCHER]._qactive = QUEST_DONE;
	ApplyTownQuestPieces(config);
	EXPECT_EQ(dPiece[33][29], 109);
	EXPECT_EQ(dPiece[33][30], 8);
	Quests[Q_BUTCHER]._qactive = savedButcher;
	Quests[Q_SKELKING]._qactive = savedKing;
}

// ------------------------------------------------------------------ interiors (a building's inside in a town, under a per-viewer roof)

TEST(CustomTownInteriors, LevelFramesHaveThirteenBits)
{
	LevelCelBlock block { static_cast<uint16_t>(0x1000 | 4095) }; // type 1, the last 12-bit frame: as every 1997 .min has it
	EXPECT_EQ(block.frame(), 4095);
	EXPECT_EQ(block.type(), TileType::TransparentSquare);
	block.setFrame(5000);
	EXPECT_EQ(block.frame(), 5000);
	EXPECT_EQ(block.type(), TileType::TransparentSquare) << "the type is kept";
	block.setFrame(8191);
	EXPECT_EQ(block.frame(), 8191);
	block.setFrame(12);
	EXPECT_EQ(block.data, 0x1000 | 12);
}

TEST_F(CustomTowns, TristramAdditionsSurviveItsRegistrationAndSkipHellfire)
{
	TownInterior inside;
	inside.name = "The Rising Sun";
	inside.squares = { { { 51, 50 }, { 56, 65 } } };
	inside.ambientLight = 12;
	TownAssets assets = GetTownRegistry().GetTown(TristramTownId).assets;
	assets.added = TownAssets::Added { "a.cel", "a.min", "a.sol", "a.til", 1258, 342 };
	GetTownRegistry().SetAssets(TristramTownId, assets);
	GetTownRegistry().AddSector(TristramTownId, { "t.dun", 44, 46, true });
	GetTownRegistry().AddInterior(TristramTownId, inside, { { { 54, 50 }, 7, 15, TownLightFlicker::Fire, std::nullopt } }, {},
	    { { { 51, 53 }, 1366, Q_BUTCHER } });
	InitializeTristram(); // every new game and loaded game
	{
		const TownConfig &tristram = GetTownRegistry().GetTown(TristramTownId);
		ASSERT_EQ(tristram.interiors.size(), 1U);
		EXPECT_TRUE(tristram.interiors[0].Contains({ 53, 65 }));
		EXPECT_FALSE(tristram.interiors[0].Contains({ 53, 66 }));
		EXPECT_EQ(tristram.sectors.size(), 5U) << "Tristram's four and the overlay";
		EXPECT_TRUE(tristram.sectors.back().overlay);
		ASSERT_TRUE(tristram.assets.added.has_value());
		EXPECT_EQ(tristram.assets.pieceMinPath, GetTownRegistry().GetTown(TristramTownId).assets.pieceMinPath);
		EXPECT_EQ(tristram.lights.size(), 1U);
		EXPECT_EQ(tristram.questPieces.size(), 1U);
		EXPECT_FALSE(tristram.ambientLight.has_value()) << "the town itself stays fully lit";
	}
	gbIsHellfire = true;
	InitializeTristram();
	{
		const TownConfig &tristram = GetTownRegistry().GetTown(TristramTownId);
		EXPECT_TRUE(tristram.interiors.empty()) << "a Hellfire Tristram has other pieces: nothing that needs Diablo's is applied";
		EXPECT_EQ(tristram.sectors.size(), 4U);
		EXPECT_FALSE(tristram.assets.added.has_value());
		EXPECT_TRUE(tristram.lights.empty());
	}
	gbIsHellfire = false;
	InitializeTristram();
	EXPECT_EQ(GetTownRegistry().GetTown(TristramTownId).interiors.size(), 1U);
}

/** A town with one interior (squares 20..24 x 30..39, no roof file): what each client's own view of it does. */
class CustomTownInteriorView : public ::testing::Test {
protected:
	TownConfig town;
	std::vector<uint16_t> pieces;

	void SetUp() override
	{
		town.townId = 5;
		TownInterior inside;
		inside.squares = { { { 20, 30 }, { 24, 39 } } };
		inside.fadeMs = 250;
		town.interiors = { inside };
		leveltype = DTYPE_TOWN;
		currlevel = 0;
		setlevel = false;
		for (int x = 0; x < MAXDUNX; x++)
			for (int y = 0; y < MAXDUNY; y++)
				dPiece[x][y] = static_cast<uint16_t>((x * 7 + y) % 300);
		pieces.assign(&dPiece[0][0], &dPiece[0][0] + MAXDUNX * MAXDUNY);
		BuildTownInteriors(town);
		Players.resize(1);
		MyPlayerId = 0;
		MyPlayer = &Players[0];
		*MyPlayer = {};
		MyPlayer->setLevel(0);
		Stand({ 22, 45 });
		UpdateTownInteriorViews(1000); // (the first view: set at once, no fade on arrival)
	}

	void TearDown() override
	{
		BuildTownInteriors(TownConfig {});
	}

	static void Stand(Point p)
	{
		MyPlayer->position.tile = p;
		MyPlayer->position.future = p;
	}
};

TEST_F(CustomTownInteriorView, SquaresBelongToTheirInterior)
{
	EXPECT_TRUE(HasTownInteriors());
	EXPECT_EQ(TownInteriorAt({ 20, 30 }), 0);
	EXPECT_EQ(TownInteriorAt({ 24, 39 }), 0);
	EXPECT_EQ(TownInteriorAt({ 25, 39 }), -1);
	EXPECT_EQ(TownInteriorAt({ 22, 40 }), -1);
	EXPECT_FALSE(TownRoofPieceAt({ 22, 35 }).has_value()) << "no roof file: no closed pieces";
	EXPECT_TRUE(IsInsideTownInterior(0, { 22, 40 }, { 22, 39 })) << "walking in counts";
	EXPECT_FALSE(IsInsideTownInterior(0, { 22, 41 }, { 22, 40 }));
}

TEST_F(CustomTownInteriorView, RoofFadesForTheLocalHeroAloneAndNeverTouchesTheMap)
{
	EXPECT_EQ(TownInteriorOpenness(0), 0.F) << "outside: closed";
	EXPECT_TRUE(IsHiddenByTownRoof({ 22, 35 }));
	EXPECT_FALSE(IsHiddenByTownRoof({ 22, 45 })) << "the street is never hidden";
	EXPECT_EQ(TownRoofStageAt({ 22, 45 }), TownRoofStage::Open);

	// the hero steps onto the doorway: the roof opens over 250 ms of real time (the 8-bit frame in three steps: closed, half, open)
	MyPlayer->position.future = { 22, 39 };
	UpdateTownInteriorViews(1000);
	EXPECT_EQ(TownRoofStageAt({ 22, 35 }), TownRoofStage::Closed) << "no time has passed";
	UpdateTownInteriorViews(1050);
	EXPECT_NEAR(TownInteriorOpenness(0), 0.2F, 1e-4);
	EXPECT_EQ(TownRoofStageAt({ 22, 35 }), TownRoofStage::Half);
	EXPECT_FALSE(IsHiddenByTownRoof({ 22, 35 })) << "as it fades, people inside are seen";
	UpdateTownInteriorViews(1125);
	EXPECT_EQ(TownRoofStageAt({ 22, 35 }), TownRoofStage::Half);
	UpdateTownInteriorViews(1250);
	EXPECT_EQ(TownInteriorOpenness(0), 1.F);
	EXPECT_EQ(TownRoofStageAt({ 22, 35 }), TownRoofStage::Open);
	Stand({ 22, 35 });
	UpdateTownInteriorViews(5000);
	EXPECT_EQ(TownInteriorOpenness(0), 1.F) << "stays open while inside";

	// out again: it closes the same way
	Stand({ 22, 41 });
	UpdateTownInteriorViews(5100);
	EXPECT_NEAR(TownInteriorOpenness(0), 0.6F, 1e-4);
	UpdateTownInteriorViews(5400);
	EXPECT_EQ(TownInteriorOpenness(0), 0.F);
	EXPECT_TRUE(IsHiddenByTownRoof({ 20, 30 }));

	const std::vector<uint16_t> now(&dPiece[0][0], &dPiece[0][0] + MAXDUNX * MAXDUNY);
	EXPECT_EQ(now, pieces) << "render only: the map is every client's, whatever its view";
}

TEST_F(CustomTownInteriorView, AnotherPlayerInsideDoesNotOpenIt)
{
	Players.resize(2);
	MyPlayer = &Players[0];
	Players[1] = {};
	Players[1].setLevel(0);
	Players[1].position.tile = { 22, 35 };
	Players[1].position.future = { 22, 35 };
	UpdateTownInteriorViews(2000);
	EXPECT_EQ(TownInteriorOpenness(0), 0.F) << "each client decides by its own hero";
	EXPECT_TRUE(IsHiddenByTownRoof(Players[1].position.tile)) << "and from the street the other player is out of sight";
	Players.resize(1);
	MyPlayer = &Players[0];
}

TEST(CustomTownInteriors, TintColoursTheDarkWithoutDimmingIt)
{
	const auto tint = TownLightTint({ 255, 196, 140 });
	for (int k = 0; k < 3; k++)
		EXPECT_EQ(tint[0][k], 256) << "a fully lit square keeps its colours";
	for (size_t level = 3; level < tint.size(); level++) {
		const double luma = 0.299 * tint[level][0] + 0.587 * tint[level][1] + 0.114 * tint[level][2];
		EXPECT_NEAR(luma, 256.0, 2.0) << "level " << level << ": as bright as white light";
		EXPECT_GT(tint[level][0], tint[level][2]) << "warm";
	}
	EXPECT_EQ(tint[3], tint[15]) << "all of it from level 3 on";
	EXPECT_LT(tint[1][0], tint[3][0]);
}

// ------------------------------------------------------------------ the example mod (mods/risingsun, from the source tree)

#ifdef DEVILUTIONX_RISINGSUN_DIR
/** The sprite Ogden leans on the bar with (init.lua npcs anim): a CEL of 16 frames, each a whole 96 x 96 frame. */
TEST(RisingSunMod, OgdenLeanSpriteIsAWholeCel)
{
	std::ifstream in(DEVILUTIONX_RISINGSUN_DIR "/towners/twnf/twnflean.cel", std::ios::binary);
	const std::vector<uint8_t> cel((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	ASSERT_GE(cel.size(), 8U);
	auto le32 = [&](size_t at) { return static_cast<uint32_t>(cel[at] | (cel[at + 1] << 8) | (cel[at + 2] << 16) | (cel[at + 3] << 24)); };
	const uint32_t frames = le32(0);
	ASSERT_EQ(frames, 16U);
	ASSERT_EQ(le32(4 * (frames + 1)), cel.size());
	for (uint32_t f = 0; f < frames; f++) {
		size_t at = le32(4 * (f + 1));
		const size_t end = le32(4 * (f + 2));
		ASSERT_EQ(cel[at] | (cel[at + 1] << 8), 10) << "frame header, frame " << f;
		at += 10;
		int rows = 0;
		while (at < end) {
			for (int left = 96; left > 0;) {
				ASSERT_LT(at, end) << "frame " << f;
				const uint8_t v = cel[at++];
				const int width = v >= 0x80 ? 256 - v : v;
				if (v < 0x80)
					at += v;
				left -= width;
				ASSERT_GE(left, 0) << "a run crosses a row end, frame " << f;
			}
			rows++;
		}
		EXPECT_EQ(rows, 96) << "frame " << f;
	}
}

/**
 * The example mod as the game runs it, in Tristram: its added pieces load after Tristram's own, the building stands where init.lua says,
 * its inside is walkable as built (the tables, the aisle, the bar, the ladder), the old inns' squares are open ground, the trophies keep
 * their squares' solidity, the roof covers every inside square, and the inside is lit while Tristram stays fully lit.
 */
TEST_F(CustomTownSaves, RisingSunStandsInTristram)
{
	sol::environment sandbox = CreateLuaSandbox();
	ASSERT_TRUE(GetLuaState().safe_script_file(DEVILUTIONX_RISINGSUN_DIR "/lua/devilutionx/risingsun.lua", sandbox).valid());
	ASSERT_TRUE(LoadGame(true).has_value());
	FreeGameMem();
	GetTownRegistry().SetCurrentTown(TristramTownId);
	MyPlayer->_pCurrentTownId = TristramTownId;
	setlevel = false;
	currlevel = 0;
	leveltype = DTYPE_TOWN;
	MyPlayer->setLevel(0);
	ASSERT_TRUE(LoadGameLevel(false, ENTRY_MAIN).has_value());
	ASSERT_TRUE(AreTownAddedTilesLoaded()) << "Tristram's own tileset is the one the mod counts on (1258 pieces, 342 megatiles)";
	ASSERT_TRUE(HasTownInteriors());

	const auto solid = [](Point p) { return TileHasAny(p, TileProperties::Solid); };
	const Point door { 53, 63 }, street { 53, 64 }, ogden { 49, 61 }, ladder { 45, 63 }, garda { 45, 62 };
	// (12-10) the wing runs on west as the kitchen: its squares are inside too, the hearth (the stew pot), the dresser and the work table
	// solid, Garda's square left free in the map (she stands there); (12-11) the foyer went: the hall's front is y 63, the wing y 61..63
	for (int x = 45; x <= 50; x++) {
		for (int y = 61; y <= 63; y++) {
			EXPECT_GE(dPiece[x][y], 1258) << Point(x, y);
			EXPECT_TRUE(TownRoofPieceAt({ x, y }).has_value()) << Point(x, y);
			EXPECT_GE(TownInteriorAt({ x, y }), 0) << Point(x, y);
		}
	}
	for (const Point p : { Point { 45, 61 }, Point { 46, 61 }, Point { 47, 61 } })
		EXPECT_TRUE(solid(p)) << "the kitchen's back row " << p;
	for (const Point p : { garda, Point { 46, 62 }, Point { 47, 62 }, Point { 46, 63 }, Point { 47, 63 }, Point { 48, 63 } })
		EXPECT_FALSE(solid(p)) << p;
	// the foyer's ground (y 64, 65) and the wing's old front rows are outside again, open ground
	for (int x = 45; x <= 56; x++) {
		for (int y = 64; y <= 65; y++) {
			EXPECT_LT(TownInteriorAt({ x, y }), 0) << Point(x, y);
			EXPECT_FALSE(TownRoofPieceAt({ x, y }).has_value()) << Point(x, y);
		}
	}
	// the inside: its squares are the added pieces, each with a closed building piece over it
	for (int x = 51; x <= 56; x++) {
		for (int y = 57; y <= 63; y++) {
			EXPECT_GE(dPiece[x][y], 1258) << Point(x, y);
			EXPECT_TRUE(TownRoofPieceAt({ x, y }).has_value()) << Point(x, y);
		}
	}
	// two tables of four (two squares long, a bench on each side: eight seats) with a two-square aisle, the fireplace row solid, the bar
	// and the keg
	for (int y = 59; y <= 60; y++) {
		EXPECT_TRUE(solid({ 52, y })) << y;
		EXPECT_TRUE(solid({ 55, y })) << y;
		EXPECT_FALSE(solid({ 53, y })) << y;
		EXPECT_FALSE(solid({ 54, y })) << y;
	}
	// every seat usable (12-11): the square beside each bench free; the aisle behind the tables free; clutter elsewhere
	for (int y = 59; y <= 60; y++) {
		for (const int x : { 51, 53, 54, 56 })
			EXPECT_FALSE(solid({ x, y })) << "beside a bench " << Point(x, y);
	}
	for (int x = 52; x <= 55; x++)
		EXPECT_FALSE(solid({ x, 58 })) << "behind the tables " << x;
	for (const Point p : { Point { 51, 58 }, Point { 56, 58 }, Point { 52, 62 }, Point { 55, 62 }, Point { 56, 62 } })
		EXPECT_TRUE(solid(p)) << "clutter: firewood, the dog's bed, stools, a standing table " << p;
	for (int x = 51; x <= 56; x++)
		EXPECT_TRUE(solid({ x, 57 })) << "the fireplace row " << x;
	EXPECT_TRUE(solid({ 48, 62 }));
	EXPECT_TRUE(solid({ 49, 62 }));
	EXPECT_TRUE(solid({ 48, 61 }));
	EXPECT_FALSE(solid(door));
	EXPECT_FALSE(solid(street));
	EXPECT_FALSE(solid(ladder));
	// the 1997 inn is gone: its solid squares outside the new building are open ground now (the tree at 47, 52 stays); so is the ground
	// the 16-long hall and its wing stood on until 12-10 (its fireplace row, its tables, its bar)
	for (const Point p : { Point { 46, 56 }, Point { 47, 60 }, Point { 50, 55 }, Point { 52, 64 }, Point { 57, 62 } })
		EXPECT_FALSE(solid(p)) << p;
	for (const Point p : { Point { 51, 50 }, Point { 54, 50 }, Point { 52, 52 }, Point { 55, 55 }, Point { 48, 58 }, Point { 49, 59 } }) {
		EXPECT_FALSE(solid(p)) << p;
		EXPECT_LT(TownInteriorAt(p), 0) << p;
		EXPECT_FALSE(TownRoofPieceAt(p).has_value()) << p;
	}
	EXPECT_TRUE(solid({ 47, 52 })) << "the tree that stays";

	// everything inside is reached from the street through the door alone
	std::set<std::pair<int, int>> seen { { street.x, street.y } };
	std::vector<Point> todo { street };
	const auto free = [&](Point p) { return InDungeonBounds(p) && !solid(p) && p != ogden && p != garda; };
	while (!todo.empty()) {
		const Point p = todo.back();
		todo.pop_back();
		for (int dx = -1; dx <= 1; dx++) {
			for (int dy = -1; dy <= 1; dy++) {
				const Point n = p + Displacement { dx, dy };
				if ((dx == 0 && dy == 0) || !free(n) || seen.count({ n.x, n.y }) != 0)
					continue;
				if (dx != 0 && dy != 0 && !(free(p + Displacement { dx, 0 }) && free(p + Displacement { 0, dy })))
					continue;
				if (std::abs(n.x - 53) > 20 || std::abs(n.y - 58) > 20)
					continue; // (around the building is enough)
				seen.insert({ n.x, n.y });
				todo.push_back(n);
			}
		}
	}
	for (int x = 45; x <= 56; x++) {
		for (int y = 50; y <= 65; y++) {
			const Point p { x, y };
			if (TownInteriorAt(p) >= 0 && free(p)) {
				EXPECT_EQ(seen.count({ x, y }), 1U) << "cut off: " << p;
			}
		}
	}
	EXPECT_EQ(seen.count({ ladder.x, ladder.y }), 1U);
	int besideOgden = 0;
	for (int dx = -1; dx <= 1; dx++)
		for (int dy = -1; dy <= 1; dy++)
			besideOgden += (dx != 0 || dy != 0) && seen.count({ ogden.x + dx, ogden.y + dy }) != 0 ? 1 : 0;
	EXPECT_GT(besideOgden, 0) << "Ogden can be talked to";
	int besideGarda = 0;
	for (int dx = -1; dx <= 1; dx++)
		for (int dy = -1; dy <= 1; dy++)
			besideGarda += (dx != 0 || dy != 0) && seen.count({ garda.x + dx, garda.y + dy }) != 0 ? 1 : 0;
	EXPECT_GT(besideGarda, 0) << "Garda can be talked to";
	// the ladder in the kitchen is only drawn for now (the loft isn't built): no trigger on it; nothing leads to the retired towns
	for (const TownTrigger &trigger : GetTownRegistry().GetTown(TristramTownId).triggers) {
		EXPECT_NE(trigger.position, ladder);
		EXPECT_NE(trigger.msg, WM_DIABTOWNSWITCH);
	}
	EXPECT_FALSE(GetTownRegistry().HasTown(1));
	EXPECT_FALSE(GetTownRegistry().HasTown(2));

	// Ogden behind his bar
	bool foundOgden = false;
	for (const Towner &towner : Towners) {
		if (towner._ttype != TOWN_TAVERN)
			continue;
		foundOgden = true;
		EXPECT_EQ(towner.position, ogden);
		EXPECT_EQ(towner.drawAfter, Point(49, 62));
	}
	EXPECT_TRUE(foundOgden);
	// he is drawn with the bar's end only while his square names him (dMonster): one cleared (a showcase's "town" clears every monster
	// square; it read Towners[-1] and crashed) or naming an NPC the town doesn't have names none
	Towner *const tavernOwner = GetTowner(TOWN_TAVERN);
	ASSERT_NE(tavernOwner, nullptr);
	EXPECT_EQ(TownerOnSquare(ogden), tavernOwner);
	const auto ogdenSquare = dMonster[ogden.x][ogden.y];
	dMonster[ogden.x][ogden.y] = 0;
	EXPECT_EQ(TownerOnSquare(ogden), nullptr);
	dMonster[ogden.x][ogden.y] = static_cast<int16_t>(Towners.size() + 1);
	EXPECT_EQ(TownerOnSquare(ogden), nullptr);
	dMonster[ogden.x][ogden.y] = ogdenSquare;
	EXPECT_EQ(TownerOnSquare(Point { -1, 0 }), nullptr);

	// Garda at her pot in the kitchen, facing the hearth
	Towner *const cook = GetTowner(TOWN_COOK);
	ASSERT_NE(cook, nullptr);
	EXPECT_EQ(cook->position, garda);
	EXPECT_EQ(TownerOnSquare(garda), cook);
	EXPECT_EQ(cook->walk, nullptr);
	EXPECT_EQ(cook->shortName, "Garda");

	// Gillian walks her round of the tavern; her stand in the town square is empty (no NPC there, nothing drawn with it)
	Towner *const barmaid = GetTowner(TOWN_BMAID);
	ASSERT_NE(barmaid, nullptr);
	ASSERT_NE(barmaid->walk, nullptr);
	for (const Towner &towner : Towners) {
		EXPECT_NE(towner.position, Point(43, 66)) << towner.name;
		EXPECT_NE(TownerDrawSquare(towner), Point(43, 66)) << towner.name;
	}
	EXPECT_EQ(TownerOnSquare({ 43, 66 }), nullptr);
	const std::vector<Point> &round = barmaid->walk->path;
	ASSERT_GE(round.size(), 20U);
	EXPECT_EQ(barmaid->position, round[0]);
	for (size_t i = 0; i < round.size(); i++) {
		const Point a = round[i], b = round[(i + 1) % round.size()];
		EXPECT_GE(TownInteriorAt(a), 0) << "she stays inside: " << a;
		EXPECT_TRUE(free(a)) << "a free square: " << a;
		EXPECT_EQ(seen.count({ a.x, a.y }), 1U) << a;
		EXPECT_EQ(a.WalkingDistance(b), 1) << a << " to " << b;
		EXPECT_TRUE(free({ a.x, b.y }) && free({ b.x, a.y })) << "no corner cut from " << a << " to " << b;
		EXPECT_NE(a, door) << "she doesn't walk out";
	}
	// a walker is on no square for anyone's path (dMonster), so no client's heroes ever walk round her differently
	for (const Point p : round)
		EXPECT_NE(TownerOnSquare(p), barmaid) << p;
	// her round is the same every time (a function of the game ticks since the town was built, never of the game's random numbers): she
	// stands a while at her first pause, then walks the round square by square, one step = frames x delay ticks
	const size_t gill = static_cast<size_t>(barmaid - Towners.data());
	pcursmonst = -1;
	qtextflag = false;
	MyPlayer->destAction = ACTION_NONE;
	const int step = TownerStepTicks(*barmaid);
	EXPECT_EQ(step, 24) << "8 frames of 3 ticks a square: a square in 1.2 seconds, a stroll";
	size_t at = 0;
	int ticks = 0;
	Point last = barmaid->position;
	std::vector<Point> visited { last };
	while (visited.size() <= round.size() && ticks < 20000) {
		ProcessTowners();
		ticks++;
		ASSERT_LE(barmaid->walkFrom.WalkingDistance(barmaid->position), 1);
		if (barmaid->position != last) {
			at = (at + 1) % round.size();
			EXPECT_EQ(barmaid->position, round[at]) << "tick " << ticks;
			last = barmaid->position;
			visited.push_back(last);
		}
	}
	EXPECT_EQ(visited.size(), round.size() + 1) << "she came back round to where she started";
	EXPECT_EQ(visited.back(), round[0]);
	// the local player pointing at her holds her still (once she has finished her step), so she can be talked to
	for (int t = 0; t < 2000 && barmaid->walkFrom == barmaid->position; t++)
		ProcessTowners();
	pcursmonst = static_cast<int>(gill);
	for (int t = 0; t < step; t++)
		ProcessTowners();
	const Point held = barmaid->position;
	EXPECT_EQ(barmaid->walkFrom, held);
	for (int t = 0; t < 400; t++)
		ProcessTowners();
	EXPECT_EQ(barmaid->position, held);
	EXPECT_EQ(TownerWalkOffset(*barmaid), Displacement {});
	pcursmonst = -1;

	// light: Tristram fully lit, the inside dark but for its lights
	EXPECT_TRUE(IsTownLit());
	EXPECT_EQ(dLight[75][68], 0) << "the town square";
	EXPECT_EQ(dLight[50][56], 0) << "the old inn's yard";
	EXPECT_EQ(dLight[57][60], 0) << "just outside the east wall";
	EXPECT_GT(dLight[51][62], 0) << "inside, away from the fire";
	EXPECT_LT(dLight[54][58], dLight[51][62]) << "by the fire";
	EXPECT_EQ(LightTables[0][100], 100);

	// the trophy wall: each filled piece blocks what its slot does
	const TownConfig &tristram = GetTownRegistry().GetTown(TristramTownId);
	ASSERT_EQ(tristram.questPieces.size(), 5U);
	for (const TownQuestPiece &qp : tristram.questPieces) {
		ASSERT_LT(qp.piece, MAXTILES);
		EXPECT_EQ(SOLData[qp.piece], SOLData[dPiece[qp.position.x][qp.position.y]]) << qp.position;
		EXPECT_EQ(TownInteriorAt(qp.position), 0);
	}

	// the automap: the hall's outline (cells 21..24 x 24..27: squares x = 2 c + 8, y = 2 r + 8) where the old inn's was, and the wing's
	// (cells 18..20 x 26..27: the kitchen and the bar)
	EXPECT_EQ(dungeon[21][24], 5) << "the hall's back-left corner";
	EXPECT_EQ(dungeon[18][26], 5) << "the kitchen's back-left corner";
	EXPECT_EQ(dungeon[18][27], 13) << "the kitchen's front-left corner";
	EXPECT_EQ(dungeon[24][27], 12) << "the front-right corner";
	EXPECT_EQ(dungeon[22][26], 8) << "inside";
	EXPECT_EQ(dungeon[19][23], 7) << "the old inn's corner is open ground";

	// a game saved on a square the tavern made solid (a table: open ground in the 1997 Tristram) loads on the nearest free square
	MyPlayer->position.tile = MyPlayer->position.future = MyPlayer->position.old = { 52, 59 };
	ASSERT_TRUE(solid(MyPlayer->position.tile));
	SaveGame();
	ASSERT_TRUE(LoadGame(true).has_value());
	EXPECT_EQ(GetCurrentTownId(), TristramTownId);
	EXPECT_FALSE(solid(MyPlayer->position.tile)) << MyPlayer->position.tile;
	EXPECT_LE(Point(MyPlayer->position.tile).WalkingDistance(Point { 52, 59 }), 2);

	// a game saved in one of the mod's retired towns (1: the separate room, 2: the loft) loads in Tristram, at the tavern's door
	for (const uint8_t retired : { uint8_t { 1 }, uint8_t { 2 } }) {
		MyPlayer->position.tile = MyPlayer->position.future = MyPlayer->position.old = { 35, 40 }; // (the separate room's door)
		MyPlayer->_pCurrentTownId = retired;
		SaveGame();
		ASSERT_TRUE(LoadGame(true).has_value());
		EXPECT_EQ(GetCurrentTownId(), TristramTownId);
		EXPECT_EQ(MyPlayer->_pCurrentTownId, TristramTownId);
		EXPECT_EQ(Point(MyPlayer->position.tile), Point(53, 64)) << "town " << static_cast<int>(retired);
	}
}

/**
 * Peter (12-11): "The character models seem un-lit; can they get dynamic lighting from the different sources?" The tavern's own lights (its
 * fires, candles and lantern) are the HD layer's dynamic lights while the local hero is inside, and light the art on the inside's squares
 * alone (Ogden, Garda, Gillian, the patrons, the heroes, the room); on the street the roofs are on and Tristram stays in daylight.
 */
TEST_F(CustomTownSaves, RisingSunsInsideIsLitByItsOwnLightsInHd)
{
	sol::environment sandbox = CreateLuaSandbox();
	ASSERT_TRUE(GetLuaState().safe_script_file(DEVILUTIONX_RISINGSUN_DIR "/lua/devilutionx/risingsun.lua", sandbox).valid());
	ASSERT_TRUE(LoadGame(true).has_value());
	FreeGameMem();
	GetTownRegistry().SetCurrentTown(TristramTownId);
	MyPlayer->_pCurrentTownId = TristramTownId;
	setlevel = false;
	currlevel = 0;
	leveltype = DTYPE_TOWN;
	MyPlayer->setLevel(0);
	ASSERT_TRUE(LoadGameLevel(false, ENTRY_MAIN).has_value());
	ASSERT_TRUE(IsTownLit()) << "the tavern's inside is dark";
	const TownConfig &tristram = GetTownRegistry().GetTown(TristramTownId);
	ASSERT_EQ(tristram.interiors.size(), 4U);
	const TownInterior &inside = tristram.interiors[0];
	const TownInterior &smithy = tristram.interiors[1];
	const TownInterior &clinic = tristram.interiors[2];
	const auto stand = [](Point p, uint32_t nowMs) {
		MyPlayer->position.tile = MyPlayer->position.future = MyPlayer->position.old = p;
		SettleTownInteriorViews();
		UpdateTownInteriorViews(nowMs);
	};
	std::vector<uint8_t> region(static_cast<size_t>(MAXDUNX) * MAXDUNY, 7);

	const auto inExteriorLight = [&](Point p) {
		for (const TownInterior &in : tristram.interiors) {
			for (const TownRect &r : in.exteriorLightSquares) {
				if (r.Contains(p))
					return true;
			}
		}
		for (const TownLight &l : tristram.lights) {
			if (!l.exterior)
				continue;
			const int dx = p.x - l.position.x;
			const int dy = p.y - l.position.y;
			const int r = static_cast<int>(l.radius) + 1;
			if (dx * dx + dy * dy <= r * r)
				return true;
		}
		return false;
	};

	stand({ 53, 68 }, 1000);
	ASSERT_FALSE(inside.Contains(MyPlayer->position.tile));
	EXPECT_TRUE(TownDynamicLightRegion(region.data())) << "from the street, only the open-air forge yard receives additive daylight forge firelight";
	for (int y = 0; y < MAXDUNY; y++) {
		for (int x = 0; x < MAXDUNX; x++)
			ASSERT_EQ(region[static_cast<size_t>(y) * MAXDUNX + x], inExteriorLight({ x, y }) ? 2 : 0) << Point(x, y);
	}

	stand({ 53, 62 }, 2000);
	ASSERT_TRUE(inside.Contains(MyPlayer->position.tile));
	ASSERT_TRUE(TownDynamicLightRegion(region.data()));
	for (int y = 0; y < MAXDUNY; y++) {
		for (int x = 0; x < MAXDUNX; x++) {
			const uint8_t expected = inside.Contains({ x, y }) ? 1 : (inExteriorLight({ x, y }) ? 2 : 0);
			ASSERT_EQ(region[static_cast<size_t>(y) * MAXDUNX + x], expected) << Point(x, y);
		}
	}

	// its lights: each on a square of the inside, the fires flickering in firelight
	const std::vector<LitTownLight> lit = LitTownLights();
	EXPECT_EQ(lit.size(), tristram.lights.size()) << "every one of them lit (none waits for a quest)";
	int fires = 0;
	for (const LitTownLight &light : lit) {
		EXPECT_TRUE(inside.Contains(light.light->position) || smithy.Contains(light.light->position) || clinic.Contains(light.light->position)
		    || light.light->position == Point(62, 60) || light.light->position == Point(55, 78) || light.light->exterior)
		    << light.light->position;
		EXPECT_NE(light.lightId, NO_LIGHT);
		const hd::DynamicLight dl = TownHdLight(*light.light, light.index, light.intensity);
		EXPECT_GE(dl.radius, light.light->radius + 1.0f);
		if (light.light->flicker == TownLightFlicker::Fire) {
			fires++;
			EXPECT_NE(dl.flags & hd::LightFlagFlicker, 0);
			EXPECT_GT(dl.r, dl.b) << "firelight";
		}
	}
	EXPECT_GE(fires, 1) << "the fireplace";

	// back in the dungeon: no town lights
	FreeGameMem();
	currlevel = 1;
	leveltype = DTYPE_CATHEDRAL;
	PrepareTownLighting();
	EXPECT_TRUE(LitTownLights().empty());
	EXPECT_FALSE(TownDynamicLightRegion(region.data()));
	currlevel = 0;
	leveltype = DTYPE_TOWN;
}

/** init.lua as the game runs it: Ogden leans on his bar in Tristram's tavern (his own sprite, drawn with the bar's end); the separate room keeps its own. */
TEST(RisingSunMod, OgdenLeansAtHisBarInTristram)
{
	LoadCoreArchives();
	BuiltInTownAdditions = false; // (the script runs below, once)
	LuaInitialize();
	GetTownRegistry().ResetModTowns();
	InitializeTristram();
	LoadTownerData();
	const std::vector<TownerDataEntry> tristramBefore = ResolveTownerEntries(&GetTownRegistry().GetTown(TristramTownId));

	std::ifstream in(DEVILUTIONX_RISINGSUN_DIR "/lua/devilutionx/risingsun.lua", std::ios::binary);
	const std::string src((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	ASSERT_FALSE(src.empty());
	SafeCallResult(GetLuaState().safe_script(src, CreateLuaSandbox()), /*optional=*/false);
	InitializeTristram(); // as every game does

	// Tristram: Ogden behind his bar (49, 61), leaning (towners\twnf\twnflean, drawn with the bar's end square 49, 62); the others as before
	const std::vector<TownerDataEntry> tristram = PlaceTownerEntries(ResolveTownerEntries(&GetTownRegistry().GetTown(TristramTownId)), TristramTownId);
	ASSERT_EQ(tristram.size(), tristramBefore.size()) << "nobody added or taken away (Garda, nowhere before, is placed)";
	int ogdens = 0;
	for (size_t i = 0; i < tristram.size(); i++) {
		const TownerDataEntry &e = tristram[i];
		if (e.type == TOWN_BMAID) { // (12-10) Gillian walks a round of the tavern from the kitchen; her own stand animation
			EXPECT_EQ(e.position, Point(46, 62));
			EXPECT_EQ(e.animPath, tristramBefore[i].animPath);
			ASSERT_NE(e.walk, nullptr);
			EXPECT_EQ(e.walk->animPath, "towners\\townwmn1\\wmnw");
			EXPECT_EQ(e.walk->path.front(), e.position);
			continue;
		}
		if (e.type == TOWN_COOK) { // Garda, only where the tavern places her
			EXPECT_EQ(tristramBefore[i].position, Point(0, 0));
			EXPECT_EQ(e.position, Point(45, 62));
			EXPECT_EQ(e.animPath, "towners\\garda\\garda");
			EXPECT_EQ(e.walk, nullptr);
			continue;
		}
		if (e.type == TOWN_SMITH) { // Griswold works his 5-station Forge Yard routine (hammer, rest, quench, nails, bellows)
			EXPECT_EQ(e.position, Point(62, 62));
			EXPECT_EQ(e.animPath, tristramBefore[i].animPath);
			EXPECT_FALSE(e.drawAfter.has_value());
			ASSERT_NE(e.walk, nullptr);
			EXPECT_EQ(e.walk->animPath, "towners\\smith\\smithw");
			EXPECT_EQ(e.walk->path.front(), e.position);
			EXPECT_EQ(e.walk->pauses.size(), 5U);
			continue;
		}
		EXPECT_EQ(e.walk, nullptr);
		if (e.type != TOWN_TAVERN) {
			EXPECT_EQ(e.position, tristramBefore[i].position);
			EXPECT_EQ(e.animPath, tristramBefore[i].animPath);
			EXPECT_FALSE(e.drawAfter.has_value());
			continue;
		}
		ogdens++;
		EXPECT_EQ(e.position, Point(49, 61));
		EXPECT_EQ(e.animPath, "towners\\twnf\\twnflean");
		EXPECT_EQ(e.animFrames, 16);
		EXPECT_EQ(e.animDelay, 3);
		ASSERT_EQ(e.animOrder.size(), 32U);
		for (const uint8_t f : e.animOrder)
			EXPECT_LT(f, 16);
		EXPECT_EQ(e.drawAfter, std::optional<Point>(Point(49, 62)));
	}
	EXPECT_EQ(ogdens, 1);

	// in a Hellfire game Tristram has no such building: Ogden stays at his door with his own sprite
	gbIsHellfire = true;
	for (const TownerDataEntry &e : PlaceTownerEntries(ResolveTownerEntries(&GetTownRegistry().GetTown(TristramTownId)), TristramTownId)) {
		if (e.type == TOWN_TAVERN) {
			EXPECT_EQ(e.animPath, "towners\\twnf\\twnfn");
			EXPECT_FALSE(e.drawAfter.has_value());
		}
		EXPECT_NE(e.type, TOWN_COOK) << "no kitchen, no Garda";
		if (e.type == TOWN_BMAID) {
			EXPECT_EQ(e.position, Point(43, 66)) << "Gillian at her stand in the square";
			EXPECT_EQ(e.walk, nullptr);
		}
	}
	gbIsHellfire = false;

	GetTownRegistry().ResetModTowns();
	InitializeTristram();
	LuaShutdown();
	BuiltInTownAdditions = true;
}

/** setNpc's walk (TownNpcWalk): a round must go square by square (8-way), the last square one step from the first; else it is left out. */
TEST(RisingSunMod, WalkRoundGoesSquareBySquare)
{
	LoadCoreArchives();
	BuiltInTownAdditions = false;
	LuaInitialize();
	GetTownRegistry().ResetModTowns();
	InitializeTristram();
	LoadTownerData();
	const auto walkOf = [](const char *script) -> std::shared_ptr<const TownNpcWalk> {
		GetTownRegistry().ResetModTowns();
		SafeCallResult(GetLuaState().safe_script(script, CreateLuaSandbox()), /*optional=*/false);
		InitializeTristram();
		for (const TownerDataEntry &e : PlaceTownerEntries(ResolveTownerEntries(&GetTownRegistry().GetTown(TristramTownId)), TristramTownId)) {
			if (e.type == TOWN_BMAID)
				return e.walk;
		}
		return nullptr;
	};
	const std::shared_ptr<const TownNpcWalk> good = walkOf(R"(local towns = require("devilutionx.towns")
towns.setNpc(0, { role = "barmaid", x = 60, y = 60, walk = { anim = "towners\\townwmn1\\wmnw", frames = 8, delay = 3,
  path = { { 60, 60 }, { 61, 60 }, { x = 61, y = 61 }, { 60, 61 } }, pauses = { { 61, 61, 40 } } } }))");
	ASSERT_NE(good, nullptr);
	EXPECT_EQ(good->animPath, "towners\\townwmn1\\wmnw");
	EXPECT_EQ(good->animFrames, 8);
	EXPECT_EQ(good->animDelay, 3);
	EXPECT_EQ(good->path, (std::vector<Point> { { 60, 60 }, { 61, 60 }, { 61, 61 }, { 60, 61 } }));
	ASSERT_EQ(good->pauses.size(), 1U);
	EXPECT_EQ(good->pauses[0].position, Point(61, 61));
	EXPECT_EQ(good->pauses[0].ticks, 40);
	EXPECT_FALSE(good->pauses[0].animPath.has_value());
	EXPECT_FALSE(good->pauses[0].animFrames.has_value());
	EXPECT_FALSE(good->pauses[0].animDelay.has_value());
	EXPECT_FALSE(good->pauses[0].animOrder.has_value());
	EXPECT_EQ(good->pauses[0].offset, Displacement(0, 0));

	// Named and hybrid pause tables with station-specific animations, frame order, and offsets
	const std::shared_ptr<const TownNpcWalk> stations = walkOf(R"(local towns = require("devilutionx.towns")
towns.setNpc(0, { role = "barmaid", x = 60, y = 60, walk = { anim = "towners\\townwmn1\\wmnw", frames = 8, delay = 2,
  path = { { 60, 60 }, { 61, 60 }, { 61, 61 }, { 60, 61 } },
  pauses = {
    { 60, 60, 30 },
    { x = 61, y = 60, ticks = 120, anim = "towners\\smith\\smith_bellows", frames = 16, delay = 3, order = { 0, 2, 4, 2 }, offsetX = -4, offsetY = 6 },
    { 61, 61, 80, anim = "towners\\smith\\smith_hammer", frames = 12, delay = 2 },
  } } }))");
	ASSERT_NE(stations, nullptr);
	ASSERT_EQ(stations->pauses.size(), 3U);
	EXPECT_EQ(stations->pauses[0].position, Point(60, 60));
	EXPECT_EQ(stations->pauses[0].ticks, 30);
	EXPECT_FALSE(stations->pauses[0].animPath.has_value());

	EXPECT_EQ(stations->pauses[1].position, Point(61, 60));
	EXPECT_EQ(stations->pauses[1].ticks, 120);
	EXPECT_EQ(stations->pauses[1].animPath, std::optional<std::string>("towners\\smith\\smith_bellows"));
	EXPECT_EQ(stations->pauses[1].animFrames, std::optional<uint8_t>(16));
	EXPECT_EQ(stations->pauses[1].animDelay, std::optional<int16_t>(3));
	EXPECT_EQ(stations->pauses[1].animOrder, (std::optional<std::vector<uint8_t>>({ 0, 2, 4, 2 })));
	EXPECT_EQ(stations->pauses[1].offset, Displacement(-4, 6));

	EXPECT_EQ(stations->pauses[2].position, Point(61, 61));
	EXPECT_EQ(stations->pauses[2].ticks, 80);
	EXPECT_EQ(stations->pauses[2].animPath, std::optional<std::string>("towners\\smith\\smith_hammer"));
	EXPECT_EQ(stations->pauses[2].animFrames, std::optional<uint8_t>(12));
	EXPECT_EQ(stations->pauses[2].animDelay, std::optional<int16_t>(2));
	EXPECT_FALSE(stations->pauses[2].animOrder.has_value());
	EXPECT_EQ(stations->pauses[2].offset, Displacement(0, 0));
	// a jump of two squares, or a last square not next to the first: no walk (the NPC stands where it is placed)
	EXPECT_EQ(walkOf(R"(require("devilutionx.towns").setNpc(0, { role = "barmaid", x = 60, y = 60,
  walk = { anim = "w", path = { { 60, 60 }, { 62, 60 } } } }))"),
	    nullptr);
	EXPECT_EQ(walkOf(R"(require("devilutionx.towns").setNpc(0, { role = "barmaid", x = 60, y = 60,
  walk = { anim = "w", path = { { 60, 60 }, { 61, 60 }, { 62, 60 } } } }))"),
	    nullptr);
	EXPECT_EQ(walkOf(R"(require("devilutionx.towns").setNpc(0, { role = "barmaid", x = 60, y = 60, walk = { path = { { 60, 60 }, { 61, 60 } } } }))"), nullptr);

	GetTownRegistry().ResetModTowns();
	InitializeTristram();
	LuaShutdown();
	BuiltInTownAdditions = true;
}

TEST_F(CustomTownSaves, WalkPauseStationTransitionsAndHoldBehavior)
{
	sol::environment sandbox = CreateLuaSandbox();
	const char *script = R"(
local towns = require("devilutionx.towns")
local ok = towns.setNpc(0, {
  role = "smith",
  x = 60,
  y = 60,
  walk = {
    anim = "towners\\townwmn1\\wmnw",
    frames = 8,
    delay = 2,
    path = { { 60, 60 }, { 61, 60 }, { 61, 61 }, { 60, 61 } },
    pauses = {
      { x = 61, y = 60, ticks = 12, anim = "towners\\twnf\\twnflean", frames = 16, delay = 2, order = { 2, 5, 8 }, offsetX = -3, offsetY = 5 },
      { 61, 61, 8, anim = "levels\\risingsun\\firetown", frames = 8, delay = 2 },
      { 60, 61, 6 },
    },
  },
})
assert(ok)
)";
	ASSERT_TRUE(GetLuaState().safe_script(script, sandbox).valid());
	ASSERT_TRUE(LoadGame(true).has_value());
	FreeGameMem();
	GetTownRegistry().SetCurrentTown(TristramTownId);
	MyPlayer->_pCurrentTownId = TristramTownId;
	setlevel = false;
	currlevel = 0;
	leveltype = DTYPE_TOWN;
	MyPlayer->setLevel(0);
	ASSERT_TRUE(LoadGameLevel(false, ENTRY_MAIN).has_value());

	Towner *const smith = GetTowner(TOWN_SMITH);
	ASSERT_NE(smith, nullptr);
	ASSERT_NE(smith->walk, nullptr);
	ASSERT_EQ(smith->walkPauseSprites.size(), 3U);
	EXPECT_TRUE(smith->walkPauseSprites[0].has_value()) << ".cel station pause loaded";
	EXPECT_TRUE(smith->walkPauseSprites[1].has_value()) << ".cl2 station pause loaded";
	EXPECT_FALSE(smith->walkPauseSprites[2].has_value()) << "idle pause uses standing anim";

	const size_t smithIdx = static_cast<size_t>(smith - Towners.data());
	pcursmonst = -1;
	qtextflag = false;
	SetTalkingTowner(std::nullopt);
	MyPlayer->destAction = ACTION_NONE;
	// Ensure no player blocks the 4-square test loop
	MyPlayer->position.tile = { 75, 68 };
	memset(dPlayer, 0, sizeof(dPlayer));

	const int step = TownerStepTicks(*smith);
	EXPECT_EQ(step, 16);

	// 1. First tick begins walking from (60, 60) -> (61, 60)
	ProcessTowners();
	EXPECT_EQ(smith->position, Point(61, 60));
	EXPECT_EQ(smith->walkFrom, Point(60, 60));
	EXPECT_TRUE(smith->walkShown);
	EXPECT_FALSE(smith->activePauseIndex.has_value());

	// 2. Complete the step to (61, 60): enters station pause 0 (.cel, order = {2, 5, 8}, delay = 2)
	for (int t = 1; t <= step; t++)
		ProcessTowners();
	EXPECT_EQ(smith->position, Point(61, 60));
	EXPECT_EQ(smith->walkFrom, Point(61, 60));
	EXPECT_FALSE(smith->walkShown);
	EXPECT_EQ(smith->activePauseIndex, std::optional<size_t>(0));
	EXPECT_EQ(smith->_tAnimLen, 16);
	EXPECT_EQ(smith->_tAnimDelay, 2);
	EXPECT_EQ(TownerWalkOffset(*smith), Displacement(-3, 5));
	EXPECT_EQ(smith->_tAnimFrame, 2);
	EXPECT_EQ(smith->walkWait, 11);

	// Advance 1 more tick: _tAnimCnt hits delay (2) -> advances to order[1] == 5
	ProcessTowners();
	EXPECT_EQ(smith->_tAnimFrame, 5);
	EXPECT_EQ(smith->walkWait, 10);

	// 3. Hovering during station pause freezes walkWait and keeps station animation (no hover-flicker)
	pcursmonst = static_cast<int>(smithIdx);
	for (int t = 0; t < 5; t++)
		ProcessTowners();
	EXPECT_EQ(smith->activePauseIndex, std::optional<size_t>(0));
	EXPECT_EQ(smith->walkWait, 10);
	EXPECT_EQ(TownerWalkOffset(*smith), Displacement(-3, 5));

	// 4. Actively talking during station pause freezes walkWait and switches to standing idle animation
	SetTalkingTowner(smithIdx);
	qtextflag = true;
	ProcessTowners();
	EXPECT_FALSE(smith->walkShown);
	EXPECT_FALSE(smith->activePauseIndex.has_value());
	EXPECT_EQ(smith->_tAnimLen, smith->standLen);
	EXPECT_EQ(smith->_tAnimDelay, smith->standDelay);
	EXPECT_EQ(TownerWalkOffset(*smith), Displacement(0, 0));
	EXPECT_EQ(smith->walkWait, 10);

	// 5. Ending talk resumes station pause 0 for remaining ticks
	qtextflag = false;
	SetTalkingTowner(std::nullopt);
	pcursmonst = -1;
	ProcessTowners();
	EXPECT_EQ(smith->activePauseIndex, std::optional<size_t>(0));
	EXPECT_EQ(TownerWalkOffset(*smith), Displacement(-3, 5));
	EXPECT_EQ(smith->walkWait, 9);

	// Finish remaining 9 ticks of station pause 0, then 1 tick to start walking to (61, 61)
	for (int t = 0; t < 9; t++)
		ProcessTowners();
	EXPECT_EQ(smith->walkWait, 0);
	EXPECT_EQ(smith->activePauseIndex, std::optional<size_t>(0));

	ProcessTowners();
	EXPECT_EQ(smith->position, Point(61, 61));
	EXPECT_EQ(smith->walkFrom, Point(61, 60));
	EXPECT_TRUE(smith->walkShown);
	EXPECT_FALSE(smith->activePauseIndex.has_value());

	// 6. Complete step to (61, 61): enters station pause 1 (.cl2)
	for (int t = 1; t <= step; t++)
		ProcessTowners();
	EXPECT_EQ(smith->position, Point(61, 61));
	EXPECT_EQ(smith->walkFrom, Point(61, 61));
	EXPECT_FALSE(smith->walkShown);
	EXPECT_EQ(smith->activePauseIndex, std::optional<size_t>(1));
	EXPECT_EQ(smith->_tAnimLen, 8);
	EXPECT_EQ(smith->_tAnimDelay, 2);
	EXPECT_TRUE(smith->animOrder.empty());
	EXPECT_EQ(TownerWalkOffset(*smith), Displacement(0, 0));
	EXPECT_EQ(smith->walkWait, 7);

	// 7. Finish pause 1 and walk to (60, 61): enters idle pause 2 (no station anim)
	for (int t = 0; t < 7 + 1 + step; t++)
		ProcessTowners();
	EXPECT_EQ(smith->position, Point(60, 61));
	EXPECT_EQ(smith->walkFrom, Point(60, 61));
	EXPECT_FALSE(smith->walkShown);
	EXPECT_FALSE(smith->activePauseIndex.has_value());
	EXPECT_EQ(smith->_tAnimLen, smith->standLen);
	EXPECT_EQ(smith->_tAnimDelay, smith->standDelay);
	EXPECT_EQ(TownerWalkOffset(*smith), Displacement(0, 0));
	EXPECT_EQ(smith->walkWait, 5);

	// 8. Finish idle pause 2 and resume walking back toward (60, 60)
	for (int t = 0; t < 5 + 1; t++)
		ProcessTowners();
	EXPECT_EQ(smith->position, Point(60, 60));
	EXPECT_EQ(smith->walkFrom, Point(60, 61));
	EXPECT_TRUE(smith->walkShown);
	EXPECT_FALSE(smith->activePauseIndex.has_value());
}

/** The Rising Sun is part of the game: every (re)load of the mods builds it into Tristram, whatever mods are on. */
TEST(RisingSunMod, TheGameAlwaysBuildsTheTavernIntoTristram)
{
	LoadCoreArchives();
	ASSERT_TRUE(BuiltInTownAdditions);
	LuaInitialize();
	InitializeTristram(); // as every game does
	const TownConfig &tristram = GetTownRegistry().GetTown(TristramTownId);
	ASSERT_EQ(tristram.interiors.size(), 4U);
	EXPECT_EQ(tristram.interiors[0].name, "The Rising Sun");
	EXPECT_EQ(tristram.interiors[1].name, "Griswold's Smithy");
	EXPECT_EQ(tristram.interiors[1].shelves.size(), 8U);
	EXPECT_EQ(tristram.interiors[2].name, "Pepin's Clinic");
	EXPECT_EQ(tristram.interiors[2].shelves.size(), 4U);
	ASSERT_EQ(tristram.interiors[2].ledgers.size(), 1U);
	EXPECT_EQ(tristram.interiors[2].ledgers[0].vendor, ShelfVendor::Healer);
	EXPECT_EQ(tristram.interiors[3].name, "Griswold's Forge");
	EXPECT_TRUE(tristram.interiors[3].openSided) << "the forge's lean-to is drawn over the yard, it hides nobody";
	EXPECT_FALSE(tristram.interiors[1].openSided);
	ASSERT_TRUE(tristram.assets.added.has_value());
	EXPECT_EQ(tristram.assets.added->firstPiece, 1258);
	LuaReloadActiveMods(); // (the mods' list changed): once again, not twice
	InitializeTristram();
	EXPECT_EQ(GetTownRegistry().GetTown(TristramTownId).interiors.size(), 4U);
	GetTownRegistry().ResetModTowns();
	InitializeTristram();
	LuaShutdown();
}
#endif

// ------------------------------------------------------------------ live-item shelf shop (TownInterior::shelves)

namespace {

Item MakeTestShelfItem(ItemType type, item_class cls, const char *name, int price, int minDam = 0, int maxDam = 0, int ac = 0, int maxDur = 40, _item_indexes idIdx = IDI_WARRIOR)
{
	Item item = {};
	item.IDidx = idIdx;
	item._itype = type;
	item._iClass = cls;
	item._iLoc = ILOC_ONEHAND;
	item._iCurs = ICURS_LONG_SWORD;
	std::strncpy(item._iName, name, sizeof(item._iName) - 1);
	std::strncpy(item._iIName, name, sizeof(item._iIName) - 1);
	item._iIdentified = true;
	item._ivalue = price;
	item._iIvalue = price;
	item._iMinDam = minDam;
	item._iMaxDam = maxDam;
	item._iAC = ac;
	item._iDurability = maxDur;
	item._iMaxDur = maxDur;
	item._iStatFlag = true;
	item._iMagical = ITEM_QUALITY_NORMAL;
	item._iPrePower = IPL_INVALID;
	item._iSufPower = IPL_INVALID;
	return item;
}

TownInterior MakeSmithyInterior()
{
	TownInterior interior;
	interior.name = "Griswold's Smithy";
	interior.squares = { { { 64, 55 }, { 72, 63 } } };
	interior.shelves = {
		{ ShelfCategory::Armor, { { 65, 56 }, { 66, 56 }, { 67, 56 }, { 68, 56 } }, -14 },
		{ ShelfCategory::Sword, { { 69, 56 }, { 70, 56 } }, -14 },
		{ ShelfCategory::Axe, { { 66, 58 }, { 67, 58 } }, -10 },
		{ ShelfCategory::Mace, { { 69, 58 }, { 70, 58 } }, -10 },
		{ ShelfCategory::Bow, { { 66, 60 }, { 67, 60 } }, -10 },
		{ ShelfCategory::Shield, { { 69, 60 }, { 70, 60 } }, -10 },
		{ ShelfCategory::Helm, { { 68, 62 }, { 69, 62 } }, -10 },
		{ ShelfCategory::Premium, { { 71, 57 }, { 71, 58 }, { 71, 59 } }, -10 },
	};
	return interior;
}

} // namespace

TEST_F(CustomTowns, LuaAddInteriorParsesAllEightShelfCategories)
{
	BuiltInTownAdditions = false;
	LuaInitialize();
	GetTownRegistry().ResetModTowns();
	InitializeTristram();

	{
		sol::environment sandbox = CreateLuaSandbox();
		const char *script = R"(
local towns = require("devilutionx.towns")
local ok = towns.addInterior(0, {
  name = "Griswold's Smithy",
  squares = { { x0 = 64, y0 = 55, x1 = 72, y1 = 63 } },
  shelves = {
    { category = "armor",   squares = { { 65, 56 }, { 66, 56 }, { 67, 56 }, { 68, 56 } }, offsetY = -14 },
    { category = "sword",   squares = { { 69, 56 }, { 70, 56 } }, offsetY = -14 },
    { category = "axe",     squares = { { 66, 58 }, { 67, 58 } }, offsetY = -10 },
    { category = "mace",    squares = { { 69, 58 }, { 70, 58 } }, offsetY = -10 },
    { category = "bow",     squares = { { 66, 60 }, { 67, 60 } }, offsetY = -10 },
    { category = "shield",  squares = { { 69, 60 }, { 70, 60 } }, offsetY = -10 },
    { category = "helm",    squares = { { 68, 62 }, { 69, 62 } }, offsetY = -10 },
    { category = "premium", squares = { { 71, 57 }, { 71, 58 }, { 71, 59 } }, offsetY = -12 },
    { category = "unknown_bogus", squares = { { 65, 57 } } },
  },
})
assert(ok)
)";
		ASSERT_TRUE(GetLuaState().safe_script(script, sandbox).valid());
	}
	InitializeTristram();

	const TownConfig &tristram = GetTownRegistry().GetTown(TristramTownId);
	ASSERT_EQ(tristram.interiors.size(), 1U);
	const auto &shelves = tristram.interiors[0].shelves;
	ASSERT_EQ(shelves.size(), 8U) << "all 8 valid categories parsed, unknown ignored";
	EXPECT_EQ(shelves[0].category, ShelfCategory::Armor);
	EXPECT_EQ(shelves[0].squares.size(), 4U);
	EXPECT_EQ(shelves[0].offsetY, -14);
	EXPECT_EQ(shelves[1].category, ShelfCategory::Sword);
	EXPECT_EQ(shelves[2].category, ShelfCategory::Axe);
	EXPECT_EQ(shelves[3].category, ShelfCategory::Mace);
	EXPECT_EQ(shelves[4].category, ShelfCategory::Bow);
	EXPECT_EQ(shelves[5].category, ShelfCategory::Shield);
	EXPECT_EQ(shelves[6].category, ShelfCategory::Helm);
	EXPECT_EQ(shelves[7].category, ShelfCategory::Premium);
	EXPECT_EQ(shelves[7].squares.size(), 3U);
	EXPECT_EQ(shelves[7].offsetY, -12);

	GetTownRegistry().ResetModTowns();
	InitializeTristram();
	LuaShutdown();
	BuiltInTownAdditions = true;
}

TEST_F(CustomTowns, ShelfSlotsHoldOneItemEachAtTheirPlaceAndDrawWithTheirSquare)
{
	BuiltInTownAdditions = false;
	LuaInitialize();
	GetTownRegistry().ResetModTowns();
	InitializeTristram();

	{
		sol::environment sandbox = CreateLuaSandbox();
		const char *script = R"(
local towns = require("devilutionx.towns")
local ok = towns.addInterior(0, {
  name = "Griswold's Smithy",
  squares = { { x0 = 64, y0 = 55, x1 = 72, y1 = 63 } },
  shelves = {
    { category = "armor", offsetY = 0, draw = "front", sprites = "sprite/shelf/armorstand",
      slots = { { 66.00, 56.62 }, { 68.00, 56.62 } } },
    { category = "axe", offsetY = 0, draw = "square", sprites = "sprite/shelf/pegrack", slots = { { 66.50, 58.55 } } },
    { category = "premium", squares = { { 71, 57 } }, offsetY = -30 },
  },
})
assert(ok)
)";
		ASSERT_TRUE(GetLuaState().safe_script(script, sandbox).valid());
	}
	InitializeTristram();

	const TownConfig &tristram = GetTownRegistry().GetTown(TristramTownId);
	ASSERT_EQ(tristram.interiors.size(), 1U);
	const TownInterior &interior = tristram.interiors[0];
	ASSERT_EQ(interior.shelves.size(), 3U);
	const TownShelf &stands = interior.shelves[0];
	ASSERT_EQ(stands.slots.size(), 2U);
	EXPECT_EQ(stands.draw, ShelfDraw::Front);
	EXPECT_EQ(stands.sprites, "sprite/shelf/armorstand");
	ASSERT_EQ(stands.squares.size(), 2U) << "the slots' squares";
	// 66.00, 56.62 = square 66, 56, half a square left and 0.12 down of its centre: (32 (-0.5 - 0.12), 16 (-0.5 + 0.12)) px
	EXPECT_EQ(stands.slots[0].square, Point(66, 56));
	EXPECT_EQ(stands.slots[0].offsetX, -20);
	EXPECT_EQ(stands.slots[0].offsetY, -6);
	EXPECT_EQ(interior.shelves[1].draw, ShelfDraw::Square);
	EXPECT_EQ(interior.shelves[2].draw, ShelfDraw::Over);
	EXPECT_TRUE(interior.shelves[2].slots.empty());

	InitStores();
	SmithItems.push_back(MakeTestShelfItem(ItemType::LightArmor, ICLASS_ARMOR, "Quilted Armor", 200, 0, 0, 7));
	SmithItems.push_back(MakeTestShelfItem(ItemType::MediumArmor, ICLASS_ARMOR, "Chain Mail", 1250, 0, 0, 20));
	SmithItems.push_back(MakeTestShelfItem(ItemType::HeavyArmor, ICLASS_ARMOR, "Plate Mail", 4600, 0, 0, 45));
	SmithItems.push_back(MakeTestShelfItem(ItemType::Axe, ICLASS_WEAPON, "Axe", 450, 4, 12));
	const std::vector<ShelfDisplayItem> placed = BuildShelfDisplayItems(interior);
	ASSERT_EQ(placed.size(), 4U) << "no item dropped";
	int onStands = 0;
	for (const ShelfDisplayItem &entry : placed) {
		if (entry.sprites == "sprite/shelf/armorstand") {
			onStands++;
			EXPECT_EQ(entry.category, ShelfCategory::Armor);
			EXPECT_EQ(entry.draw, ShelfDraw::Front);
			EXPECT_EQ(entry.drawTile, (entry.tile + Displacement { 0, 1 })) << "drawn with the square in front of the stand";
			EXPECT_EQ(entry.sprites, "sprite/shelf/armorstand");
		}
		if (entry.category == ShelfCategory::Axe && entry.itemIndex == 3) {
			EXPECT_EQ(entry.tile, Point(66, 58));
			EXPECT_EQ(entry.drawTile, entry.tile);
			EXPECT_EQ(entry.offsetX, -2) << "66.50, 58.55: 0.05 below the centre = (32 (-0.05), 16 (0.05)) px";
			EXPECT_EQ(entry.offsetY, 1);
		}
	}
	EXPECT_EQ(onStands, 2) << "two stands hold two armours";
	const auto extra = std::find_if(placed.begin(), placed.end(), [](const ShelfDisplayItem &e) {
		return e.category == ShelfCategory::Armor && e.sprites != "sprite/shelf/armorstand";
	});
	ASSERT_NE(extra, placed.end());
	EXPECT_EQ(extra->tile, Point(71, 57)) << "the third goes on the counter (a row without slots), not on the axe rack";
	EXPECT_EQ(extra->draw, ShelfDraw::Over);
	EXPECT_EQ(placed[0].tile, Point(66, 56)) << "first slot first";
	EXPECT_EQ(placed[1].tile, Point(68, 56));
	InitStores();

	GetTownRegistry().ResetModTowns();
	InitializeTristram();
	LuaShutdown();
	BuiltInTownAdditions = true;
}

TEST(LiveItemShelfShop, MapsAllClassesAndKeepsAll26ItemsWithZeroDrops)
{
	InitStores();
	const TownInterior interior = MakeSmithyInterior();

	// First check: 4 armors get 1 centered slot on each of the 4 North-wall armor squares.
	SmithItems.push_back(MakeTestShelfItem(ItemType::LightArmor, ICLASS_ARMOR, "Quilted Armor", 200, 0, 0, 7));
	SmithItems.push_back(MakeTestShelfItem(ItemType::MediumArmor, ICLASS_ARMOR, "Chain Mail", 1250, 0, 0, 20));
	SmithItems.push_back(MakeTestShelfItem(ItemType::HeavyArmor, ICLASS_ARMOR, "Plate Mail", 4600, 0, 0, 45));
	SmithItems.push_back(MakeTestShelfItem(ItemType::HeavyArmor, ICLASS_ARMOR, "Field Plate", 5800, 0, 0, 42));
	{
		const std::vector<ShelfDisplayItem> placed = BuildShelfDisplayItems(interior);
		ASSERT_EQ(placed.size(), 4U);
		for (size_t i = 0; i < 4; i++) {
			EXPECT_EQ(placed[i].tile, Point(65 + static_cast<int>(i), 56));
			EXPECT_EQ(placed[i].offsetX, 0) << "each armor centered on its own 64px square";
			EXPECT_EQ(placed[i].category, ShelfCategory::Armor);
		}
	}

	// Now fill Griswold with 20 basic items (including 7 armors + 7 swords + 1 each of axe/mace/bow/shield/helm + 1 extra)
	// AND 6 premium items = 26 items total.
	SmithItems.clear();
	for (int i = 0; i < 7; i++) {
		const ItemType t = i < 2 ? ItemType::LightArmor : (i < 4 ? ItemType::MediumArmor : ItemType::HeavyArmor);
		SmithItems.push_back(MakeTestShelfItem(t, ICLASS_ARMOR, "Armor", 500 + i * 100, 0, 0, 15 + i));
	}
	for (int i = 0; i < 7; i++) {
		SmithItems.push_back(MakeTestShelfItem(ItemType::Sword, ICLASS_WEAPON, "Sword", 300 + i * 50, 2, 10 + i));
	}
	SmithItems.push_back(MakeTestShelfItem(ItemType::Axe, ICLASS_WEAPON, "Axe", 450, 4, 12));
	SmithItems.push_back(MakeTestShelfItem(ItemType::Mace, ICLASS_WEAPON, "Mace", 350, 3, 9));
	SmithItems.push_back(MakeTestShelfItem(ItemType::Bow, ICLASS_WEAPON, "Bow", 400, 2, 8));
	SmithItems.push_back(MakeTestShelfItem(ItemType::Shield, ICLASS_ARMOR, "Shield", 300, 0, 0, 8));
	SmithItems.push_back(MakeTestShelfItem(ItemType::Helm, ICLASS_ARMOR, "Helm", 250, 0, 0, 6));
	SmithItems.push_back(MakeTestShelfItem(ItemType::Mace, ICLASS_WEAPON, "Morning Star", 600, 4, 14));
	ASSERT_EQ(SmithItems.size(), 20U);

	for (int i = 0; i < 6; i++) {
		Item prem = MakeTestShelfItem(ItemType::Ring, ICLASS_MISC, "Magic Ring", 2500 + i * 500);
		prem._iMagical = ITEM_QUALITY_MAGIC;
		PremiumItems.push_back(prem);
	}
	ASSERT_EQ(PremiumItems.size(), 6U);

	const std::vector<ShelfDisplayItem> placed = BuildShelfDisplayItems(interior);
	ASSERT_EQ(placed.size(), 26U) << "ALL 20 basic + 6 premium items must be placed with zero drops";

	std::set<int> basicSeen;
	std::set<int> premiumSeen;
	for (const ShelfDisplayItem &entry : placed) {
		if (entry.isPremium) {
			premiumSeen.insert(entry.itemIndex);
			EXPECT_EQ(entry.tile.x, 71) << "premium items sit on the premium column";
		} else {
			basicSeen.insert(entry.itemIndex);
		}
	}
	EXPECT_EQ(basicSeen.size(), 20U);
	EXPECT_EQ(premiumSeen.size(), 6U);
	InitStores();
}

TEST(LiveItemShelfShop, HoverHitTestAndTooltipProduceNameStatsAndPrice)
{
	LoadCoreArchives();
	LoadItemData();
	InitStores();
	Players.resize(1);
	MyPlayerId = 0;
	MyPlayer = &Players[0];
	*MyPlayer = {};
	MyPlayer->_pStrength = 30;
	MyPlayer->_pDexterity = 20;
	MyPlayer->_pMagic = 15;
	MyPlayer->_pGold = 1000;
	Stash.gold = 0;

	Item sword = MakeTestShelfItem(ItemType::Sword, ICLASS_WEAPON, "Short Sword", 2500, 6, 15, 0, 60, IDI_WARRIOR);
	sword._iMagical = ITEM_QUALITY_MAGIC;
	sword._iMinStr = 50; // exceeds player's 30 Str
	sword._iPrePower = IPL_TOHIT;
	sword._iPLToHit = 25;
	SmithItems.push_back(sword);

	Item shield = MakeTestShelfItem(ItemType::Shield, ICLASS_ARMOR, "Buckler", 400, 0, 0, 12, 40, IDI_WARRSHLD);
	SmithItems.push_back(shield);

	// Tooltip checks for unaffordable magic sword with unmet Str requirement
	const ShelfTooltipData swordTip = BuildShelfTooltipData(SmithItems[0]);
	EXPECT_FALSE(swordTip.title.empty());
	EXPECT_EQ(swordTip.titleColor, UiFlags::ColorBlue);
	EXPECT_EQ(swordTip.price, 2500);
	EXPECT_FALSE(swordTip.canAfford);
	bool sawDamage = false;
	bool sawRequiredRed = false;
	bool sawMagicLine = false;
	for (const ShelfTooltipLine &line : swordTip.lines) {
		if (line.text.find("Damage: 6-15") != std::string::npos && line.text.find("Dur: 60/60") != std::string::npos)
			sawDamage = true;
		if (line.text.find("Required:") != std::string::npos && line.text.find("50 Str") != std::string::npos && line.color == UiFlags::ColorRed)
			sawRequiredRed = true;
		if (line.color == UiFlags::ColorBlue && !line.text.empty())
			sawMagicLine = true;
	}
	EXPECT_TRUE(sawDamage);
	EXPECT_TRUE(sawRequiredRed);
	EXPECT_TRUE(sawMagicLine);

	// Tooltip checks for affordable shield
	const ShelfTooltipData shieldTip = BuildShelfTooltipData(SmithItems[1]);
	EXPECT_FALSE(shieldTip.title.empty());
	EXPECT_EQ(shieldTip.price, 400);
	EXPECT_TRUE(shieldTip.canAfford);
	ASSERT_FALSE(shieldTip.lines.empty());
	EXPECT_NE(shieldTip.lines[0].text.find("Armor: 12"), std::string::npos);

	// Hit-testing (front-most drawn wins on overlap)
	ClearTownShelfState();
	RecordRenderedShelfItem({ { 100, 100 }, { 28, 56 } }, false, 0, ShelfCategory::Sword);
	RecordRenderedShelfItem({ { 110, 100 }, { 28, 56 } }, false, 1, ShelfCategory::Shield);
	const auto hitLeft = HitTestShelfItem({ 105, 120 });
	ASSERT_TRUE(hitLeft.has_value());
	EXPECT_EQ(hitLeft->itemIndex, 0);
	const auto hitOverlap = HitTestShelfItem({ 115, 120 });
	ASSERT_TRUE(hitOverlap.has_value());
	EXPECT_EQ(hitOverlap->itemIndex, 1) << "front-most item wins overlap";
	EXPECT_FALSE(HitTestShelfItem({ 200, 200 }).has_value());

	UpdateHoveredShelfItem({ 105, 120 });
	EXPECT_TRUE(IsShelfItemHovered(false, 0));
	EXPECT_FALSE(IsShelfItemHovered(false, 1));
	ClearTownShelfState();
	InitStores();
}

TEST(LiveItemShelfShop, ClickToBuyConfirmApproveRejectAndNoMoney)
{
	HeadlessMode = true;
	LoadCoreArchives();
	LoadItemData();
	InitStores();
	Players.resize(1);
	MyPlayerId = 0;
	MyPlayer = &Players[0];
	*MyPlayer = {};
	MyPlayer->_pClass = HeroClass::Warrior;
	MyPlayer->_pStrength = 50;
	MyPlayer->_pDexterity = 50;
	MyPlayer->_pMagic = 50;
	MyPlayer->_pGold = 0;
	Stash.gold = 2000;

	SmithItems.push_back(MakeTestShelfItem(ItemType::Sword, ICLASS_WEAPON, "Short Sword", 750, 4, 12, 0, 50, IDI_WARRIOR));
	SmithItems.push_back(MakeTestShelfItem(ItemType::Mace, ICLASS_WEAPON, "Club", 5000, 10, 25, 0, 60, IDI_WARRCLUB));

	// 1. Unaffordable item opens TalkID::NoMoney and leaves gold/shelf unchanged
	ASSERT_TRUE(OpenShelfBuyConfirm(false, 1));
	EXPECT_EQ(ActiveStore, TalkID::NoMoney);
	StoreEnter();
	EXPECT_EQ(ActiveStore, TalkID::None);
	EXPECT_EQ(Stash.gold, 2000);
	EXPECT_EQ(SmithItems.size(), 2U);

	// 2. Affordable item opens TalkID::Confirm; choosing No leaves gold/shelf unchanged and closes store
	ASSERT_TRUE(OpenShelfBuyConfirm(false, 0));
	EXPECT_EQ(ActiveStore, TalkID::Confirm);
	EXPECT_EQ(TempItem.IDidx, IDI_WARRIOR);
	EXPECT_EQ(TempItem._iIvalue, 750);
	CurrentTextLine = 20; // No
	StoreEnter();
	EXPECT_EQ(ActiveStore, TalkID::None);
	EXPECT_EQ(Stash.gold, 2000);
	EXPECT_EQ(SmithItems.size(), 2U);
	EXPECT_EQ(MyPlayer->_pNumInv, 0);

	// 3. Approving Confirm deducts gold, places item in player inventory (or equipment), removes from SmithItems, closes store
	ASSERT_TRUE(OpenShelfBuyConfirm(false, 0));
	EXPECT_EQ(ActiveStore, TalkID::Confirm);
	CurrentTextLine = 18; // Yes
	StoreEnter();
	EXPECT_EQ(ActiveStore, TalkID::None);
	EXPECT_EQ(Stash.gold, 1250);
	EXPECT_EQ(SmithItems.size(), 1U) << "purchased basic item removed from shelf";
	EXPECT_EQ(SmithItems[0].IDidx, IDI_WARRCLUB);
	const bool hasItem = MyPlayer->_pNumInv > 0 || !MyPlayer->InvBody[INVLOC_HAND_LEFT].isEmpty();
	EXPECT_TRUE(hasItem) << "purchased item placed in player inventory or hand";

	InitStores();
	Stash.gold = 0;
}

TEST(LiveItemShelfShop, GriswoldMenuHasTalkRepairSellReturnAndNoBuy)
{
	HeadlessMode = true;
	LoadCoreArchives();
	InitStores();
	Players.resize(1);
	MyPlayerId = 0;
	MyPlayer = &Players[0];
	*MyPlayer = {};

	StartStore(TalkID::Smith);
	EXPECT_EQ(ActiveStore, TalkID::Smith);
	EXPECT_EQ(GetStoreLineTextForTest(10), "Talk to Griswold");
	EXPECT_EQ(GetStoreLineTextForTest(12), "Repair items");
	EXPECT_EQ(GetStoreLineTextForTest(14), "Sell items");
	EXPECT_EQ(GetStoreLineTextForTest(16), "Return item");
	EXPECT_EQ(GetStoreLineTextForTest(18), "Leave the shop");

	for (int line = 0; line < NumStoreLines; line++) {
		const std::string_view text = GetStoreLineTextForTest(line);
		EXPECT_EQ(text.find("Buy"), std::string_view::npos) << "purchases belong on shelves, not in Griswold's menu";
		EXPECT_EQ(text.find("Trade"), std::string_view::npos) << "purchases belong on shelves, not in Griswold's menu";
	}

	InitStores();
}

TEST(LiveItemShelfShop, ReturnItemRefunds100PercentUntilDungeonEntry)
{
	HeadlessMode = true;
	LoadCoreArchives();
	LoadItemData();
	InitStores();
	Players.resize(1);
	MyPlayerId = 0;
	MyPlayer = &Players[0];
	*MyPlayer = {};
	MyPlayer->_pClass = HeroClass::Warrior;
	MyPlayer->_pStrength = 50;
	MyPlayer->_pDexterity = 50;
	MyPlayer->_pMagic = 50;
	MyPlayer->_pGold = 0;
	Stash.gold = 2000;

	Item sword = MakeTestShelfItem(ItemType::Sword, ICLASS_WEAPON, "Short Sword", 750, 4, 12, 0, 50, IDI_WARRIOR);
	sword._iSeed = 123456;
	sword._iCreateInfo = 6 | CF_SMITH;
	SmithItems.push_back(sword);

	// 1. Buy the sword from the shelf -> recorded in return ledger
	ASSERT_TRUE(OpenShelfBuyConfirm(false, 0));
	CurrentTextLine = 18; // Yes
	StoreEnter();
	EXPECT_EQ(ActiveStore, TalkID::None);
	EXPECT_EQ(MyPlayer->_pGold + Stash.gold, 1250);
	EXPECT_EQ(SmithItems.size(), 0U);
	EXPECT_EQ(GetSmithReturnLedgerSize(), 1U);

	// 2. Open Griswold's Return item menu -> shows the bought sword at 100% refund price (750)
	StartStore(TalkID::SmithReturn);
	EXPECT_EQ(ActiveStore, TalkID::SmithReturn);
	EXPECT_EQ(CurrentItemIndex, 1);
	EXPECT_EQ(PlayerItems[0]._iIvalue, 750);

	// 3. Select the item -> opens Confirm; confirm Yes -> 100% refund, removed from player, restored to shelf
	StoreEnter();
	EXPECT_EQ(ActiveStore, TalkID::Confirm);
	CurrentTextLine = 18; // Yes
	StoreEnter();
	EXPECT_EQ(MyPlayer->_pGold + Stash.gold, 2000) << "100% refund restored";
	EXPECT_EQ(GetSmithReturnLedgerSize(), 0U);
	EXPECT_EQ(SmithItems.size(), 1U) << "returned item restored to Griswold's shelf";
	EXPECT_EQ(SmithItems[0]._iSeed, 123456);
	EXPECT_TRUE(MyPlayer->InvBody[INVLOC_HAND_LEFT].isEmpty());
	for (int i = 0; i < MyPlayer->_pNumInv; i++) {
		EXPECT_EQ(MyPlayer->InvList[i]._itype, ItemType::Gold) << "only the refunded gold pile remains in inventory";
	}

	// 4. Buy again, then enter the dungeon -> return ledger cleared, nothing left to return
	StartStore(TalkID::None);
	ASSERT_TRUE(OpenShelfBuyConfirm(false, 0));
	CurrentTextLine = 18; // Yes
	StoreEnter();
	EXPECT_EQ(GetSmithReturnLedgerSize(), 1U);

	ClearSmithReturnLedger();
	EXPECT_EQ(GetSmithReturnLedgerSize(), 0U);
	StartStore(TalkID::SmithReturn);
	EXPECT_EQ(GetStoreLineTextForTest(1), "You have nothing to return.");

	InitStores();
	Stash.gold = 0;
}

TEST(LiveItemShelfShop, WallLedgersParseHoverClickOpenVisualStoreAndRecordReturns)
{
	HeadlessMode = true;
	LoadCoreArchives();
	LoadItemData();
	BuiltInTownAdditions = false;
	LuaInitialize();
	GetTownRegistry().ResetModTowns();
	InitializeTristram();

	{
		sol::environment sandbox = CreateLuaSandbox();
		const char *script = R"(
local towns = require("devilutionx.towns")
local ok = towns.addInterior(0, {
  name = "Griswold's Smithy",
  squares = { { x0 = 64, y0 = 55, x1 = 72, y1 = 63 } },
  ledgers = {
    { x = 64, y = 56, offsetX = 6,  offsetY = -44, premium = false, sprite = "sprite/shelf/parchment_basic.png",
      title = "Griswold's Stock Ledger",   hint = "Click to browse regular items" },
    { x = 71, y = 56, offsetX = -4, offsetY = -44, premium = true,  sprite = "sprite/shelf/parchment_premium.png",
      title = "Griswold's Premium Ledger", hint = "Click to browse premium items" },
  },
})
assert(ok)
)";
		ASSERT_TRUE(GetLuaState().safe_script(script, sandbox).valid());
	}
	InitializeTristram();

	const TownConfig &tristram = GetTownRegistry().GetTown(TristramTownId);
	ASSERT_EQ(tristram.interiors.size(), 1U);
	const auto &ledgers = tristram.interiors[0].ledgers;
	ASSERT_EQ(ledgers.size(), 2U);
	EXPECT_EQ(ledgers[0].square, Point(64, 56));
	EXPECT_FALSE(ledgers[0].isPremium);
	EXPECT_EQ(ledgers[0].sprite, "sprite/shelf/parchment_basic.png");
	EXPECT_EQ(ledgers[0].title, "Griswold's Stock Ledger");
	EXPECT_EQ(ledgers[1].square, Point(71, 56));
	EXPECT_TRUE(ledgers[1].isPremium);
	EXPECT_EQ(ledgers[1].sprite, "sprite/shelf/parchment_premium.png");
	EXPECT_EQ(ledgers[1].title, "Griswold's Premium Ledger");

	// Set up active town interior, player, and rendered ledger hitboxes
	leveltype = DTYPE_TOWN;
	BuildTownInteriors(tristram);
	SetTownInteriorOpennessForTest(0, 1.F);
	InitStores();
	Players.resize(1);
	MyPlayerId = 0;
	MyPlayer = &Players[0];
	*MyPlayer = {};
	MyPlayer->_pClass = HeroClass::Warrior;
	pcurs = CURSOR_HAND;
	qtextflag = false;
	IsStashOpen = false;
	CloseVisualStore();

	ClearTownShelfState();
	RecordRenderedTownLedger({ { 120, 80 }, { 40, 56 } }, ledgers[0]);
	RecordRenderedTownLedger({ { 420, 80 }, { 40, 56 } }, ledgers[1]);

	// Hover hit-test
	UpdateHoveredTownLedger({ 135, 100 });
	EXPECT_TRUE(IsTownLedgerHovered({ 64, 56 }, false));
	EXPECT_FALSE(IsTownLedgerHovered({ 71, 56 }, true));

	// Click regular parchment -> opens Visual Store on Smith Basic tab
	ASSERT_TRUE(TryClickShelfItem({ 135, 100 }));
	EXPECT_TRUE(IsVisualStoreOpen);
	EXPECT_EQ(VisualStore.vendor, VisualStoreVendor::Smith);
	EXPECT_EQ(VisualStore.activeTab, VisualStoreTab::Basic);
	CloseVisualStore();

	// Click premium parchment -> opens Visual Store on Smith Premium tab
	ASSERT_TRUE(TryClickShelfItem({ 435, 100 }));
	EXPECT_TRUE(IsVisualStoreOpen);
	EXPECT_EQ(VisualStore.vendor, VisualStoreVendor::Smith);
	EXPECT_EQ(VisualStore.activeTab, VisualStoreTab::Premium);
	CloseVisualStore();

	// Recording a Visual Store purchase adds to Griswold's Return item ledger
	Item bought = MakeTestShelfItem(ItemType::Sword, ICLASS_WEAPON, "Short Sword", 900, 4, 12, 0, 50, IDI_WARRIOR);
	bought._iSeed = 777;
	RecordSmithReturnPurchase(bought, 900, true);
	EXPECT_EQ(GetSmithReturnLedgerSize(), 1U);

	ClearTownShelfState();
	InitStores();
	BuildTownInteriors(TownConfig {});
	GetTownRegistry().ResetModTowns();
	InitializeTristram();
	LuaShutdown();
	BuiltInTownAdditions = true;
}

TEST_F(CustomTownSaves, RisingSunWave2OgdenSignThreeStatesAndRoofHide)
{
	sol::environment sandbox = CreateLuaSandbox();
	ASSERT_TRUE(GetLuaState().safe_script_file(DEVILUTIONX_RISINGSUN_DIR "/lua/devilutionx/risingsun.lua", sandbox).valid());
	InitializeTristram();

	const TownConfig &tristram = GetTownRegistry().GetTown(TristramTownId);
	const TownDecoration *sign = nullptr;
	for (const TownDecoration &d : tristram.decorations) {
		if (d.spritePath == "levels\\risingsun\\ogden_tavern_sign") {
			sign = &d;
			break;
		}
	}
	ASSERT_NE(sign, nullptr);
	EXPECT_EQ(sign->position, Point(54, 64));
	ASSERT_TRUE(sign->quest.has_value());
	EXPECT_EQ(*sign->quest, Q_LTBANNER);
	ASSERT_TRUE(sign->hideWhenRoofOpen.has_value());
	EXPECT_EQ(*sign->hideWhenRoofOpen, Point(54, 63));

	// Verify 3-frame CL2 asset loads cleanly (LoadCl2WithStatus appends .cl2)
	std::expected<OwnedClxSpriteList, std::string> signClx = LoadCl2WithStatus(sign->spritePath.c_str(), sign->width);
	ASSERT_TRUE(signClx.has_value()) << signClx.error();
	EXPECT_EQ(signClx->numSprites(), 3U);

	// Verify 3-state quest frame selection
	Quests[Q_LTBANNER]._qactive = QUEST_ACTIVE;
	EXPECT_EQ(TownDecorationFrameIndex(*sign, 3U), 0U);
	Quests[Q_LTBANNER]._qactive = QUEST_NOTAVAIL;
	EXPECT_EQ(TownDecorationFrameIndex(*sign, 3U), 1U);
	Quests[Q_LTBANNER]._qactive = QUEST_INIT;
	EXPECT_EQ(TownDecorationFrameIndex(*sign, 3U), 1U);
	Quests[Q_LTBANNER]._qactive = QUEST_DONE;
	EXPECT_EQ(TownDecorationFrameIndex(*sign, 3U), 2U);

	// Verify sign hides when tavern roof is open and shows when closed
	gbIsSpawn = false;
	currlevel = 0;
	leveltype = DTYPE_TOWN;
	MyPlayer->setLevel(0);
	ASSERT_TRUE(LoadGameLevel(false, ENTRY_MAIN).has_value());
	SetTownInteriorOpennessForTest(0, 0.F);
	EXPECT_TRUE(TownDecorationShown(*sign));
	SetTownInteriorOpennessForTest(0, 1.F);
	EXPECT_FALSE(TownDecorationShown(*sign));

	FreeGameMem();
}

TEST_F(CustomTownSaves, RisingSunWave2PepinClinicShelfShopAndLedger)
{
	sol::environment sandbox = CreateLuaSandbox();
	ASSERT_TRUE(GetLuaState().safe_script_file(DEVILUTIONX_RISINGSUN_DIR "/lua/devilutionx/risingsun.lua", sandbox).valid());
	InitializeTristram();

	const TownConfig &tristram = GetTownRegistry().GetTown(TristramTownId);
	ASSERT_GE(tristram.interiors.size(), 3U);
	const TownInterior &clinic = tristram.interiors[2];
	EXPECT_EQ(clinic.name, "Pepin's Clinic");
	ASSERT_EQ(clinic.shelves.size(), 4U);
	ASSERT_EQ(clinic.ledgers.size(), 1U);
	EXPECT_EQ(clinic.ledgers[0].square, Point(54, 73));
	EXPECT_EQ(clinic.ledgers[0].vendor, ShelfVendor::Healer);

	// Load Tristram so added tiles and interiors are active, then populate deterministic HealerItems
	LoadItemData();
	InitCursor();
	gbIsSpawn = false;
	currlevel = 0;
	leveltype = DTYPE_TOWN;
	MyPlayer->setLevel(0);
	ASSERT_TRUE(LoadGameLevel(false, ENTRY_MAIN).has_value());
	SetTownInteriorOpennessForTest(2, 1.F);

	// Populate HealerItems: 2 pinned (Heal, Full Heal) + 3 non-pinned (Rejuv, Elixir, Scroll)
	InitStores();
	HealerItems.clear();
	auto makeMisc = [](item_misc_id misc, const char *name, int price) {
		Item item = MakeTestShelfItem(ItemType::Misc, ICLASS_MISC, name, price);
		item._iMiscId = misc;
		item._iCurs = ICURS_POTION_OF_HEALING;
		return item;
	};
	HealerItems.push_back(makeMisc(IMISC_HEAL, "Potion of Healing", 50));
	HealerItems.push_back(makeMisc(IMISC_FULLHEAL, "Potion of Full Healing", 150));
	HealerItems.push_back(makeMisc(IMISC_REJUV, "Potion of Rejuvenation", 120));
	HealerItems.push_back(makeMisc(IMISC_ELIXSTR, "Elixir of Strength", 5000));
	HealerItems.push_back(makeMisc(IMISC_SCROLL, "Scroll of Healing", 100));

	const std::vector<ShelfDisplayItem> items = BuildShelfDisplayItems(clinic);
	ASSERT_EQ(items.size(), 5U);
	for (const ShelfDisplayItem &d : items) {
		EXPECT_EQ(d.vendor, ShelfVendor::Healer);
		EXPECT_NE(GetShelfItem(d.vendor, d.itemIndex), nullptr);
	}

	// Verify category -> square placement
	auto tileFor = [&](int idx) -> Point {
		for (const ShelfDisplayItem &d : items) {
			if (d.itemIndex == idx)
				return d.tile;
		}
		return { -1, -1 };
	};
	EXPECT_EQ(tileFor(0), Point(51, 73)); // Healing
	EXPECT_EQ(tileFor(1), Point(51, 73)); // Full Healing
	EXPECT_EQ(tileFor(2), Point(52, 73)); // Rejuv
	EXPECT_EQ(tileFor(3), Point(53, 73)); // Elixir
	EXPECT_TRUE(tileFor(4) == Point(52, 76) || tileFor(4) == Point(52, 77)); // Scroll

	// Set up player with gold and verify shelf click -> confirm -> buy removes non-pinned item
	*MyPlayer = {};
	MyPlayer->_pClass = HeroClass::Warrior;
	MyPlayer->HoldItem.clear();
	MyPlayer->_pGold = 0;
	Stash.gold = 10000;
	pcurs = CURSOR_HAND;
	qtextflag = false;
	IsStashOpen = false;
	gbIsMultiplayer = false;
	CloseVisualStore();
	StartStore(TalkID::None);

	// Click non-pinned Rejuvenation Potion (index 2) -> opens Confirm dialog with Pepin's Clinic header
	ClearTownShelfState();
	RecordRenderedShelfItem({ { 200, 140 }, { 32, 32 } }, false, 2, ShelfCategory::Rejuv, ShelfVendor::Healer);
	ASSERT_TRUE(TryClickShelfItem({ 210, 150 }));
	EXPECT_EQ(ActiveStore, TalkID::Confirm);
	EXPECT_EQ(GetStoreLineTextForTest(1), "Pepin's Clinic");

	// Confirm purchase (line 18 = Yes): removes non-pinned index 2 from HealerItems
	CurrentTextLine = 18;
	StoreEnter();
	EXPECT_EQ(HealerItems.size(), 4U);
	EXPECT_EQ(Stash.gold, 10000 - 120);

	// Buying a pinned item (index 0 = Potion of Healing) keeps it in HealerItems!
	ClearTownShelfState();
	RecordRenderedShelfItem({ { 200, 140 }, { 32, 32 } }, false, 0, ShelfCategory::Healing, ShelfVendor::Healer);
	ASSERT_TRUE(TryClickShelfItem({ 210, 150 }));
	EXPECT_EQ(ActiveStore, TalkID::Confirm);
	CurrentTextLine = 18;
	StoreEnter();
	EXPECT_EQ(HealerItems.size(), 4U);
	EXPECT_EQ(Stash.gold, 10000 - 120 - 50);

	// Click Wall Inventory Parchment -> opens Visual Store on Healer vendor
	ClearTownShelfState();
	RecordRenderedTownLedger({ { 320, 90 }, { 40, 56 } }, clinic.ledgers[0]);
	ASSERT_TRUE(TryClickShelfItem({ 335, 110 }));
	EXPECT_TRUE(IsVisualStoreOpen);
	EXPECT_EQ(VisualStore.vendor, VisualStoreVendor::Healer);
	CloseVisualStore();

	ClearTownShelfState();
	InitStores();
	FreeCursor();
	FreeGameMem();
}

TEST_F(CustomTownSaves, RisingSunWave2TristramMergedTilesetAndFullBfsWalkability)
{
	sol::environment sandbox = CreateLuaSandbox();
	ASSERT_TRUE(GetLuaState().safe_script_file(DEVILUTIONX_RISINGSUN_DIR "/lua/devilutionx/risingsun.lua", sandbox).valid());
	InitializeTristram();

	const TownConfig &tristram = GetTownRegistry().GetTown(TristramTownId);
	// Verify all 4 sectors (tavern, smithy, pepin, ruins_nw) and 7 exterior watch-braziers are registered
	EXPECT_GE(tristram.sectors.size(), 4U);
	int exteriorBraziers = 0;
	for (const TownLight &l : tristram.lights) {
		if (l.exterior)
			exteriorBraziers++;
	}
	EXPECT_EQ(exteriorBraziers, 7);

	// Build Tristram map with merged tavern_add (2045 pieces) and all 4 sectors
	gbIsSpawn = false;
	gbIsHellfire = false;
	gbIsMultiplayer = false;
	currlevel = 0;
	leveltype = DTYPE_TOWN;
	MyPlayer->setLevel(0);
	ASSERT_TRUE(LoadGameLevel(false, ENTRY_MAIN).has_value());

	auto isWalkable = [](Point p) -> bool {
		if (!InDungeonBounds(p))
			return false;
		const int piece = dPiece[p.x][p.y];
		if (piece <= 0 || piece >= MAXTILES)
			return false;
		return !TileHasAny(p, TileProperties::Solid);
	};

	// Pepin spawn (55, 79), quest drop (55, 80), and clinic interior must be walkable
	EXPECT_TRUE(isWalkable({ 55, 79 })) << "Pepin spawn (55, 79) must be walkable";
	EXPECT_TRUE(isWalkable({ 55, 80 })) << "Pepin quest-drop tile (55, 80) must be walkable";
	EXPECT_TRUE(isWalkable({ 54, 78 })) << "Pepin main doorway D1 (54, 78) must be walkable";
	EXPECT_TRUE(isWalkable({ 51, 77 })) << "Pepin clinic interior (51, 77) must be walkable";

	// Full BFS from town spawn (75, 68)
	std::array<std::array<bool, MAXDUNY>, MAXDUNX> visited {};
	std::queue<Point> q;
	const Point start { 75, 68 };
	ASSERT_TRUE(isWalkable(start));
	visited[start.x][start.y] = true;
	q.push(start);
	static constexpr std::array<Displacement, 8> Dirs = { {
		{ -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
		{ -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, 1 },
	} };
	while (!q.empty()) {
		const Point cur = q.front();
		q.pop();
		for (const Displacement &d : Dirs) {
			const Point nxt = cur + d;
			if (!InDungeonBounds(nxt) || visited[nxt.x][nxt.y] || !isWalkable(nxt))
				continue;
			// Prevent diagonal corner-cutting through solid walls
			if (d.deltaX != 0 && d.deltaY != 0) {
				if (!isWalkable({ cur.x + d.deltaX, cur.y }) || !isWalkable({ cur.x, cur.y + d.deltaY }))
					continue;
			}
			visited[nxt.x][nxt.y] = true;
			q.push(nxt);
		}
	}

	EXPECT_TRUE(visited[25][29]) << "Cathedral stairs (25, 29) unreachable";
	EXPECT_TRUE(visited[12][53]) << "Wirt approach (12, 53) unreachable";
	EXPECT_TRUE(visited[18][69]) << "Caves approach (18, 69) unreachable";
	EXPECT_TRUE(visited[49][22]) << "Catacombs Mausoleum (49, 22) unreachable";
	EXPECT_TRUE(visited[53][64]) << "Ogden Tavern door (53, 64) unreachable";
	EXPECT_TRUE(visited[62][62]) << "Griswold Smithy (62, 62) unreachable";
	EXPECT_TRUE(visited[55][79]) << "Pepin Clinic spawn (55, 79) unreachable";
	EXPECT_TRUE(visited[51][77]) << "Pepin Clinic interior (51, 77) unreachable";

	FreeGameMem();
}

// ------------------------------------------------------------------ walls between squares and per-square solidity (12-18)

TEST(TownWalls, EdgeWallsBlockStepsAcrossThemAndPastTheirCorners)
{
	ClearTileOverrides();
	const TileProperties floor = SOLData[0];
	SOLData[0] = TileProperties::None;
	for (auto &column : dPiece)
		std::fill(std::begin(column), std::end(column), 0);
	// a wall on the line x = 10 from y = 10 to 13 (between the squares 9, y and 10, y for y 10..12), and one on y = 20 from x = 30 to 32
	AddEdgeWall({ 10, 10 }, { 10, 13 });
	AddEdgeWall({ 32, 20 }, { 30, 20 });
	EXPECT_FALSE(CanStep({ 9, 11 }, { 10, 11 }));
	EXPECT_FALSE(CanStep({ 10, 12 }, { 9, 12 }));
	EXPECT_TRUE(CanStep({ 9, 9 }, { 10, 9 })) << "past its end";
	EXPECT_TRUE(CanStep({ 9, 13 }, { 10, 13 })) << "past its end";
	EXPECT_TRUE(CanStep({ 10, 11 }, { 10, 12 })) << "along it";
	EXPECT_FALSE(CanStep({ 9, 9 }, { 10, 10 })) << "diagonally past the corner it starts at";
	EXPECT_FALSE(CanStep({ 9, 12 }, { 10, 13 })) << "diagonally past the corner it ends at";
	EXPECT_TRUE(CanStep({ 9, 13 }, { 10, 14 })) << "a corner it doesn't touch";
	EXPECT_FALSE(CanStep({ 31, 19 }, { 31, 20 }));
	EXPECT_TRUE(CanStep({ 32, 19 }, { 32, 20 }));
	EXPECT_FALSE(CanStep({ 32, 19 }, { 31, 20 }));
	// the squares themselves stay walkable floor, and a path goes round the wall
	EXPECT_FALSE(IsTileSolid({ 9, 11 }));
	EXPECT_FALSE(IsTileSolid({ 10, 11 }));
	int8_t path[MaxPathLengthPlayer];
	const int steps = FindPath(CanStep, [](Point p) { return IsTileNotSolid(p); }, { 9, 11 }, { 10, 11 }, path, MaxPathLengthPlayer);
	EXPECT_GE(steps, 5) << "round the end of the wall, not through it";
	// per-square overrides: the bits named are the override's, the others the piece's
	SetTileOverride({ 5, 5 }, TileProperties::Solid | TileProperties::BlockLight | TileProperties::BlockMissile, TileProperties::Solid);
	EXPECT_TRUE(TileHasAny({ 5, 5 }, TileProperties::Solid));
	EXPECT_FALSE(TileHasAny({ 5, 5 }, TileProperties::BlockLight));
	SOLData[0] = TileProperties::Solid | TileProperties::BlockMissile;
	SetTileOverride({ 6, 6 }, TileProperties::Solid, TileProperties::None);
	EXPECT_FALSE(TileHasAny({ 6, 6 }, TileProperties::Solid));
	EXPECT_TRUE(TileHasAny({ 6, 6 }, TileProperties::BlockMissile)) << "a bit the override doesn't name";
	ClearTileOverrides();
	EXPECT_TRUE(TileHasAny({ 6, 6 }, TileProperties::Solid));
	EXPECT_TRUE(CanStep({ 9, 11 }, { 10, 11 }));
	SOLData[0] = floor;
}

namespace {

/** Builds Tristram with the Rising Sun as the game does (the script, then the town). */
void BuildRisingSunTristram()
{
	sol::environment sandbox = CreateLuaSandbox();
	ASSERT_TRUE(GetLuaState().safe_script_file(DEVILUTIONX_RISINGSUN_DIR "/lua/devilutionx/risingsun.lua", sandbox).valid());
	InitializeTristram();
	gbIsSpawn = false;
	gbIsHellfire = false;
	gbIsMultiplayer = false;
	GetTownRegistry().SetCurrentTown(TristramTownId);
	MyPlayer->_pCurrentTownId = TristramTownId;
	setlevel = false;
	currlevel = 0;
	leveltype = DTYPE_TOWN;
	MyPlayer->setLevel(0);
	ASSERT_TRUE(LoadGameLevel(false, ENTRY_MAIN).has_value());
	ASSERT_TRUE(AreTownAddedTilesLoaded());
	ASSERT_TRUE(HasTownInteriors());
}

/** Every square a hero reaches from the town's spawn by the game's own rules (solidity, walls, corners). */
std::set<std::pair<int, int>> ReachableFromSpawn()
{
	const Point start { 75, 68 };
	std::set<std::pair<int, int>> seen { { start.x, start.y } };
	std::queue<Point> todo;
	todo.push(start);
	while (!todo.empty()) {
		const Point p = todo.front();
		todo.pop();
		for (int dx = -1; dx <= 1; dx++) {
			for (int dy = -1; dy <= 1; dy++) {
				const Point n = p + Displacement { dx, dy };
				if ((dx == 0 && dy == 0) || !InDungeonBounds(n) || IsTileSolid(n) || seen.count({ n.x, n.y }) != 0 || !CanStep(p, n))
					continue;
				seen.insert({ n.x, n.y });
				todo.push(n);
			}
		}
	}
	return seen;
}

} // namespace

TEST_F(CustomTownSaves, RisingSunBuildingsAreEnteredThroughTheirDoorsOnly)
{
	BuildRisingSunTristram();
	if (HasFailure())
		return;
	const std::set<std::pair<int, int>> reached = ReachableFromSpawn();
	// the doors: the square inside, the square outside it
	struct Door {
		const char *name;
		Point inside;
		Point outside;
	};
	const Door doors[] = {
		{ "the Rising Sun's street door", { 53, 63 }, { 53, 64 } },
		{ "the smithy's yard door (D1)", { 65, 61 }, { 64, 61 } },
		{ "the smithy's street door (D2)", { 67, 62 }, { 67, 63 } },
		{ "the clinic's door (D1)", { 54, 78 }, { 55, 78 } },
	};
	for (const Door &door : doors) {
		EXPECT_FALSE(IsTileSolid(door.inside)) << door.name;
		EXPECT_FALSE(IsTileSolid(door.outside)) << door.name;
		EXPECT_TRUE(CanStep(door.outside, door.inside)) << door.name;
		EXPECT_EQ(reached.count({ door.outside.x, door.outside.y }), 1U) << door.name << " is reached from the town";
		EXPECT_GE(TownInteriorAt(door.inside), 0) << door.name << ": stepping in opens the roof";
		EXPECT_LT(TownInteriorAt(door.outside), 0) << door.name;
		int8_t path[MaxPathLengthPlayer];
		EXPECT_GT(FindPath(CanStep, [](Point p) { return IsTileNotSolid(p); }, door.outside + Displacement { 0, 0 }, door.inside, path, MaxPathLengthPlayer), 0) << door.name;
	}
	// no other step leads from outside into a building: its walls are whole
	int crossings = 0;
	for (int x = 1; x < MAXDUNX - 1; x++) {
		for (int y = 1; y < MAXDUNY - 1; y++) {
			const Point p { x, y };
			if (TownInteriorAt(p) >= 0 || IsTileSolid(p))
				continue;
			for (int dx = -1; dx <= 1; dx++) {
				for (int dy = -1; dy <= 1; dy++) {
					const Point n = p + Displacement { dx, dy };
					if (TownInteriorAt(n) < 0 || IsTileSolid(n) || !CanStep(p, n))
						continue;
					if (GetTownInterior(TownInteriorAt(n))->openSided)
						continue; // an open-sided shelter (the forge's lean-to) is walked into from every side
					const bool isDoor = std::any_of(std::begin(doors), std::end(doors), [&](const Door &d) { return d.inside == n && d.outside == p; });
					EXPECT_TRUE(isDoor) << "a way in through a wall: " << p << " -> " << n;
					crossings += isDoor ? 1 : 0;
				}
			}
		}
	}
	EXPECT_EQ(crossings, 4);
	// Griswold's forge yard (12-18): an open-sided lean-to over the hearth and the anvil is its own interior ("Griswold's Forge"): its
	// squares 60..63 x 60..62 open the lean-to only, never the smithy's roof; the yard's edge (x 64, row 63) stays open air; the quarters
	// behind the forge (its chimney, its roof) keep their closed piece while the hero works the yard (12-17: the smithy's roof opened
	// whenever the hero cut through the yard's wall into 63..64, 59)
	const int smithyIndex = TownInteriorAt({ 66, 58 });
	const int forgeIndex = TownInteriorAt({ 62, 61 });
	ASSERT_GE(smithyIndex, 0);
	ASSERT_GE(forgeIndex, 0);
	ASSERT_NE(forgeIndex, smithyIndex);
	EXPECT_EQ(GetTownInterior(forgeIndex)->name, "Griswold's Forge");
	EXPECT_TRUE(GetTownInterior(forgeIndex)->openSided);
	for (int x = 60; x <= 64; x++) {
		for (int y = 60; y <= 63; y++) {
			if (x <= 63 && y <= 62) {
				EXPECT_EQ(TownInteriorAt({ x, y }), forgeIndex) << Point(x, y);
				EXPECT_TRUE(TownRoofPieceAt({ x, y }).has_value()) << "the lean-to over " << Point(x, y);
			} else {
				EXPECT_LT(TownInteriorAt({ x, y }), 0) << Point(x, y);
			}
		}
	}
	// under the lean-to: it alone opens; from the street it is closed, yet Griswold under it stays in sight (and the smithy's inside does not)
	const auto stand = [](Point p, uint32_t nowMs) {
		MyPlayer->position.tile = MyPlayer->position.future = MyPlayer->position.old = p;
		SettleTownInteriorViews();
		UpdateTownInteriorViews(nowMs);
	};
	const Point heroAt = MyPlayer->position.tile;
	stand({ 62, 61 }, 1000);
	EXPECT_EQ(TownInteriorOpenness(forgeIndex), 1.F) << "walking under the lean-to fades it";
	EXPECT_EQ(TownInteriorOpenness(smithyIndex), 0.F) << "the yard never opens the smithy's roof";
	stand({ 62, 64 }, 2000);
	EXPECT_EQ(TownInteriorOpenness(forgeIndex), 0.F);
	EXPECT_FALSE(IsHiddenByTownRoof({ 62, 62 })) << "Griswold stays in sight and clickable under the closed lean-to";
	EXPECT_TRUE(IsHiddenByTownRoof({ 66, 58 }));
	stand(heroAt, 3000);
	for (int x = 60; x <= 63; x++) {
		for (int y = 56; y <= 59; y++)
			EXPECT_TRUE(TownRoofPieceAt({ x, y }).has_value()) << Point(x, y);
	}
	// the walls Peter walked through (12-17): the smithy's west wall, its yard wall, its east wall, the clinic's east and south walls
	for (const auto &[from, to] : { std::pair<Point, Point> { { 59, 58 }, { 60, 58 } }, { { 64, 60 }, { 64, 59 } }, { { 72, 61 }, { 71, 61 } },
	         { { 70, 63 }, { 70, 62 } }, { { 55, 75 }, { 54, 75 } }, { { 48, 81 }, { 48, 80 } }, { { 50, 72 }, { 50, 73 } }, { { 50, 64 }, { 50, 63 } } })
		EXPECT_FALSE(CanStep(from, to)) << from << " -> " << to;
	// inside, everything walkable is reached (through the doors), and the people who sell are within reach (71, 56: the armory's corner
	// behind the premium counter and the sword table, the premium ledger's wall, is walled in by them)
	for (int x = 0; x < MAXDUNX; x++) {
		for (int y = 0; y < MAXDUNY; y++) {
			if (TownInteriorAt({ x, y }) >= 0 && !IsTileSolid({ x, y }) && Point(x, y) != Point(71, 56))
				EXPECT_EQ(reached.count({ x, y }), 1U) << "cut off inside: " << Point(x, y);
		}
	}
	for (const auto &[role, at] : { std::pair<const char *, Point> { "Griswold", { 62, 62 } }, { "Pepin", { 55, 79 } }, { "Ogden", { 49, 61 } } }) {
		int beside = 0;
		for (int dx = -1; dx <= 1; dx++)
			for (int dy = -1; dy <= 1; dy++)
				beside += (dx != 0 || dy != 0) && reached.count({ at.x + dx, at.y + dy }) != 0 && CanStep(at + Displacement { dx, dy }, at) ? 1 : 0;
		EXPECT_GT(beside, 0) << role << " can be walked up to";
	}
	FreeGameMem();
}

TEST_F(CustomTownSaves, RisingSunSolidityFollowsTheDrawnArt)
{
	BuildRisingSunTristram();
	if (HasFailure())
		return;
	// the blocks rs_solidity.py wrote into the script: the engine applies each character
	std::ifstream in(DEVILUTIONX_RISINGSUN_DIR "/lua/devilutionx/risingsun.lua", std::ios::binary);
	std::string line;
	std::optional<Point> origin;
	int row = 0, checked = 0;
	while (std::getline(in, line)) {
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		int x = 0, y = 0;
		if (std::sscanf(line.c_str(), "towns.setSolidity(0, { x = %d, y = %d", &x, &y) == 2) {
			origin = Point { x, y };
			row = 0;
			continue;
		}
		if (!origin.has_value())
			continue;
		if (line.rfind("} })", 0) == 0) {
			origin = std::nullopt;
			continue;
		}
		const size_t open = line.find('"'), close = line.rfind('"');
		if (open == std::string::npos || close <= open)
			continue;
		const std::string chars = line.substr(open + 1, close - open - 1);
		for (size_t i = 0; i < chars.size(); i++) {
			const Point p = *origin + Displacement { static_cast<int>(i), row };
			switch (chars[i]) {
			case '#':
				EXPECT_TRUE(TileHasAny(p, TileProperties::Solid) && TileHasAny(p, TileProperties::BlockLight) && TileHasAny(p, TileProperties::BlockMissile)) << p;
				checked++;
				break;
			case '+':
				EXPECT_TRUE(TileHasAny(p, TileProperties::Solid)) << p;
				EXPECT_FALSE(TileHasAny(p, TileProperties::BlockLight)) << p;
				checked++;
				break;
			case '.':
				EXPECT_FALSE(TileHasAny(p, TileProperties::Solid | TileProperties::BlockLight | TileProperties::BlockMissile)) << p;
				checked++;
				break;
			default:
				break;
			}
		}
		row++;
	}
	EXPECT_GT(checked, 300);
	// (which squares the huts block follows their art, re-generated after each re-slice: checked character by character above, not here)
	// the gaps in the wall stay open
	for (int x = 24; x <= 26; x++)
		EXPECT_FALSE(IsTileSolid({ x, 41 })) << "the Cathedral gate";
	for (int x = 53; x <= 58; x++)
		EXPECT_FALSE(IsTileSolid({ x, 34 })) << "the NE watch-gap";
	const std::set<std::pair<int, int>> reached = ReachableFromSpawn();
	for (const Point p : { Point { 25, 29 }, Point { 12, 53 }, Point { 18, 69 }, Point { 49, 22 }, Point { 55, 34 }, Point { 25, 43 } })
		EXPECT_EQ(reached.count({ p.x, p.y }), 1U) << "reached: " << p;
	FreeGameMem();
}

} // namespace
