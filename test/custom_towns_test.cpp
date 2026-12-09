/**
 * @file custom_towns_test.cpp
 *
 * Custom towns (docs/custom-towns.md): mod additions to towns, arrival points, NPC placement, the multiplayer level id of a town,
 * portals' towns, and a save / load round trip (an old save loads in Tristram; a hero saved in another town comes back there),
 * and the example mod's room (mods/risingsun): every square the hero can stand on is reachable from the door.
 */
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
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

#include "diablo.h"
#include "engine/assets.hpp"
#include "engine/light_tables.hpp"
#include "game_mode.hpp"
#include "headless_mode.hpp"
#include "init.hpp"
#include "levels/dun_tile_data.hpp"
#include "levels/gendung.h"
#include "levels/town.h"
#include "levels/town_data.h"
#include "lighting.h"
#include "loadsave.h"
#include "lua/lua_global.hpp"
#include "menu.h"
#include "msg.h"
#include "options.h"
#include "pfile.h"
#include "player.h"
#include "portal.h"
#include "quests.h"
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

#ifdef DEVILUTIONX_RISINGSUN_DIR
TEST_F(CustomTownSaves, RisingSunRegistersItsLights)
{
	sol::environment sandbox = CreateLuaSandbox();
	const sol::protected_function_result result = GetLuaState().safe_script_file(DEVILUTIONX_RISINGSUN_DIR "/lua/mods/risingsun/init.lua", sandbox);
	ASSERT_TRUE(result.valid());
	ASSERT_TRUE(GetTownRegistry().HasTown(TavernId));
	const TownConfig &tavern = GetTownRegistry().GetTown(TavernId);
	ASSERT_TRUE(tavern.ambientLight.has_value());
	EXPECT_GE(*tavern.ambientLight, 6) << "the room is dark";
	EXPECT_EQ(tavern.lights.size(), 13U) << "the fire, ten candle pairs, the bar lantern, the sconce";
	int fires = 0, candles = 0;
	for (const TownLight &light : tavern.lights) {
		EXPECT_TRUE(light.position.x >= 30 && light.position.x <= 38 && light.position.y >= 26 && light.position.y <= 41) << light.position;
		fires += light.flicker == TownLightFlicker::Fire ? 1 : 0;
		candles += light.flicker == TownLightFlicker::Candle ? 1 : 0;
	}
	EXPECT_EQ(fires, 1);
	EXPECT_EQ(candles, 12);
	ASSERT_EQ(tavern.decorations.size(), 1U);
	EXPECT_EQ(tavern.decorations[0].position, Point(36, 26)) << "the flames on the fire's square";
	EXPECT_EQ(tavern.decorations[0].spritePath, "levels\\risingsun\\fire");
	EXPECT_EQ(tavern.decorations[0].width, 96);
	EXPECT_EQ(tavern.decorations[0].offset, Displacement(-32, 0));
	EXPECT_FALSE(tavern.decorations[0].lit);
	// Tristram (registered with what mods added as each game starts): fully lit outside, its tavern's inside lit by its own lights
	InitializeTristram();
	const TownConfig &tristram = GetTownRegistry().GetTown(TristramTownId);
	EXPECT_FALSE(tristram.ambientLight.has_value()) << "Tristram stays fully lit";
	ASSERT_EQ(tristram.interiors.size(), 1U);
	const TownInterior &inside = tristram.interiors[0];
	ASSERT_TRUE(inside.ambientLight.has_value());
	EXPECT_GE(*inside.ambientLight, 6) << "the tavern is dark";
	EXPECT_TRUE(inside.tint.has_value()) << "firelight";
	EXPECT_EQ(tristram.lights.size(), 14U) << "the fire, ten candle pairs, the bar lantern, the sconce, the daylight at the door";
	for (const TownLight &light : tristram.lights)
		EXPECT_TRUE(inside.Contains(light.position)) << light.position;
	ASSERT_EQ(tristram.decorations.size(), 1U);
	EXPECT_EQ(tristram.decorations[0].position, Point(54, 50)) << "the flames, on the fire's square moved into Tristram";
	EXPECT_EQ(tristram.decorations[0].spritePath, "levels\\risingsun\\firetown") << "the flames in town.pal's colours";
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
	)", sandbox);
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

// ------------------------------------------------------------------ the example mod's room (mods/risingsun, from the source tree)

#ifdef DEVILUTIONX_RISINGSUN_DIR
std::vector<uint16_t> ReadWords(const std::string &path)
{
	std::ifstream in(path, std::ios::binary);
	std::vector<uint16_t> words;
	uint8_t b[2];
	while (in.read(reinterpret_cast<char *>(b), 2))
		words.push_back(static_cast<uint16_t>(b[0] | (b[1] << 8)));
	return words;
}

/** The room as the game sees it: the .dun's megatiles at its sector (init.lua: x 30, y 26), pieces from the .til, solidity from the .sol. */
class RisingSunRoom : public ::testing::Test {
protected:
	static constexpr Point Origin = { 30, 26 };
	// these mirror mods/risingsun/lua/mods/risingsun/init.lua
	static constexpr Point Arrival = { 35, 40 };
	static constexpr Point Door = { 35, 41 };
	static constexpr Point Ogden = { 31, 34 };
	static constexpr Point Ladder = { 30, 36 };
	static constexpr std::array<Point, 4> PortalSpots = { { { 33, 39 }, { 34, 39 }, { 37, 39 }, { 38, 39 } } };

	std::vector<uint16_t> dun, til;
	std::vector<uint8_t> sol;

	void SetUp() override
	{
		const std::string dir = DEVILUTIONX_RISINGSUN_DIR "/levels/risingsun/";
		dun = ReadWords(dir + "tavern.dun");
		til = ReadWords(dir + "tavern.til");
		std::ifstream in(dir + "tavern.sol", std::ios::binary);
		sol.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
		ASSERT_GE(dun.size(), 2U);
		ASSERT_EQ(dun.size(), 2U + dun[0] * dun[1]);
	}

	int Piece(Point p) const
	{
		const int dx = p.x - Origin.x, dy = p.y - Origin.y;
		if (dx < 0 || dy < 0 || dx >= 2 * dun[0] || dy >= 2 * dun[1])
			return 0;
		const int mega = dun[2 + (dy / 2) * dun[0] + dx / 2];
		if (mega == 0)
			return 0; // emptyPiece
		return til[(mega - 1) * 4 + (dy % 2) * 2 + (dx % 2)];
	}

	bool Floor(Point p) const
	{
		const int piece = Piece(p);
		return piece != 0 && static_cast<size_t>(piece) < sol.size() && (sol[piece] & 1) == 0;
	}

	/** Squares reached from `start` with the game's moves: 8 ways, a diagonal step needs both squares beside it free; NPC squares are taken. */
	std::set<std::pair<int, int>> Reach(Point start) const
	{
		std::set<std::pair<int, int>> seen { { start.x, start.y } };
		std::vector<Point> todo { start };
		auto free = [&](Point p) { return Floor(p) && p != Ogden; };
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
					seen.insert({ n.x, n.y });
					todo.push_back(n);
				}
			}
		}
		return seen;
	}
};

TEST_F(RisingSunRoom, PiecesAndSolidityAgree)
{
	ASSERT_FALSE(til.empty());
	for (const uint16_t piece : til)
		EXPECT_LT(piece, sol.size());
	EXPECT_NE(sol[0] & 1, 0) << "piece 0 (outside the room) must be solid";
}

TEST_F(RisingSunRoom, EverythingIsReachableFromTheDoor)
{
	EXPECT_TRUE(Floor(Arrival));
	EXPECT_NE(Arrival, Door) << "the arrival square must not be the trigger";
	const auto reached = Reach(Arrival);
	EXPECT_EQ(reached.count({ Door.x, Door.y }), 1U) << "the way out";
	EXPECT_EQ(reached.count({ Ladder.x, Ladder.y }), 1U) << "the ladder's foot";
	for (const Point spot : PortalSpots)
		EXPECT_TRUE(Floor(spot)) << spot;
	int floors = 0;
	for (int x = 0; x < 2 * dun[0]; x++) {
		for (int y = 0; y < 2 * dun[1]; y++) {
			const Point p = Origin + Displacement { x, y };
			if (Floor(p) && p != Ogden) {
				floors++;
				EXPECT_EQ(reached.count({ p.x, p.y }), 1U) << "floor square cut off: " << p;
			}
		}
	}
	EXPECT_GT(floors, 60);
}

TEST_F(RisingSunRoom, OgdenStandsOnFloorAndCanBeTalkedTo)
{
	EXPECT_TRUE(Floor(Ogden));
	const auto reached = Reach(Arrival);
	int beside = 0;
	for (int dx = -1; dx <= 1; dx++)
		for (int dy = -1; dy <= 1; dy++)
			if ((dx != 0 || dy != 0) && reached.count({ Ogden.x + dx, Ogden.y + dy }) != 0)
				beside++;
	EXPECT_GT(beside, 0);
}

TEST_F(RisingSunRoom, TrophySlotsHaveFilledPiecesLikeTheirSquares)
{
	// init.lua questPieces: the trophy wall's slots (33, 29..33) and their filled pieces 109..113
	std::ifstream in(DEVILUTIONX_RISINGSUN_DIR "/levels/risingsun/tavern.min", std::ios::binary | std::ios::ate);
	const size_t pieces = static_cast<size_t>(in.tellg()) / (16 * 2);
	ASSERT_EQ(pieces, sol.size());
	for (int k = 0; k < 5; k++) {
		const Point slot = { 33, 29 + k };
		const int filled = 109 + k;
		ASSERT_LT(static_cast<size_t>(filled), pieces);
		EXPECT_TRUE(Floor(slot)) << "the slots are the side aisle's squares";
		EXPECT_EQ(sol[filled], sol[Piece(slot)]) << "a trophy must not change what the square blocks";
	}
}

TEST_F(RisingSunRoom, TwoLongTablesWithATwoSquareAisle)
{
	for (int y = 28; y <= 37; y++) {
		EXPECT_FALSE(Floor({ 34, y })) << "west table at y " << y;
		EXPECT_FALSE(Floor({ 37, y })) << "east table at y " << y;
		EXPECT_TRUE(Floor({ 35, y })) << "aisle at y " << y;
		EXPECT_TRUE(Floor({ 36, y })) << "aisle at y " << y;
	}
}

/** The loft (town 2, init.lua): its room as the game builds it from loft.dun at 32, 26; the hatch takes the hero down, he arrives beside it. */
TEST(RisingSunLoft, EveryFloorSquareIsReachedFromTheHatch)
{
	const std::string dir = DEVILUTIONX_RISINGSUN_DIR "/levels/risingsun/";
	const std::vector<uint16_t> dun = ReadWords(dir + "loft.dun"), til = ReadWords(dir + "loft.til");
	std::ifstream in(dir + "loft.sol", std::ios::binary);
	const std::vector<uint8_t> sol((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	ASSERT_GE(dun.size(), 2U);
	ASSERT_EQ(dun.size(), 2U + dun[0] * dun[1]);
	const Point origin { 32, 26 }, hatch { 34, 37 }, arrival { 35, 37 };
	const auto piece = [&](Point p) {
		const int dx = p.x - origin.x, dy = p.y - origin.y;
		if (dx < 0 || dy < 0 || dx >= 2 * dun[0] || dy >= 2 * dun[1]) return 0;
		const int mega = dun[2 + (dy / 2) * dun[0] + dx / 2];
		return mega == 0 ? 0 : static_cast<int>(til[(mega - 1) * 4 + (dy % 2) * 2 + (dx % 2)]);
	};
	const auto floor = [&](Point p) { const int q = piece(p); return q != 0 && static_cast<size_t>(q) < sol.size() && (sol[q] & 1) == 0; };
	EXPECT_NE(sol[0] & 1, 0) << "piece 0 (outside the room) is solid";
	EXPECT_TRUE(floor(hatch));
	EXPECT_TRUE(floor(arrival));
	std::set<std::pair<int, int>> seen { { arrival.x, arrival.y } };
	std::vector<Point> todo { arrival };
	while (!todo.empty()) {
		const Point p = todo.back();
		todo.pop_back();
		for (int dx = -1; dx <= 1; dx++) {
			for (int dy = -1; dy <= 1; dy++) {
				const Point n = p + Displacement { dx, dy };
				if ((dx == 0 && dy == 0) || !floor(n) || seen.count({ n.x, n.y }) != 0) continue;
				if (dx != 0 && dy != 0 && !(floor(p + Displacement { dx, 0 }) && floor(p + Displacement { 0, dy }))) continue;
				seen.insert({ n.x, n.y });
				todo.push_back(n);
			}
		}
	}
	EXPECT_EQ(seen.count({ hatch.x, hatch.y }), 1U);
	int floors = 0;
	for (int x = origin.x; x < origin.x + 2 * dun[0]; x++) {
		for (int y = origin.y; y < origin.y + 2 * dun[1]; y++) {
			if (!floor({ x, y })) continue;
			floors++;
			EXPECT_EQ(seen.count({ x, y }), 1U) << "cut off: " << Point(x, y);
		}
	}
	EXPECT_GT(floors, 30);
}

/** The sprite Ogden leans on the bar with (init.lua npcs anim): a CEL of 16 frames, each a whole 96 x 96 frame. */
TEST_F(RisingSunRoom, OgdenLeanSpriteIsAWholeCel)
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
 * its inside is walkable as built (the tables, the aisle, the bar, the ladder), the old inn's squares are open ground, the trophies keep
 * their squares' solidity, the roof covers every inside square, and the inside is lit while Tristram stays fully lit.
 */
TEST_F(CustomTownSaves, RisingSunStandsInTristram)
{
	std::filesystem::create_directories(dir + "mods");
	std::filesystem::create_directory_symlink(DEVILUTIONX_RISINGSUN_DIR, dir + "mods/risingsun");
	const std::array<std::string_view, 1> mods { "risingsun" };
	LoadModArchives(mods);
	sol::environment sandbox = CreateLuaSandbox();
	ASSERT_TRUE(GetLuaState().safe_script_file(DEVILUTIONX_RISINGSUN_DIR "/lua/mods/risingsun/init.lua", sandbox).valid());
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
	const Point door { 53, 65 }, street { 53, 66 }, ogden { 49, 58 }, ladder { 48, 60 };
	// the inside: its squares are the added pieces, each with a closed building piece over it
	for (int x = 51; x <= 56; x++) {
		for (int y = 50; y <= 65; y++) {
			EXPECT_GE(dPiece[x][y], 1258) << Point(x, y);
			EXPECT_TRUE(TownRoofPieceAt({ x, y }).has_value()) << Point(x, y);
		}
	}
	// two long tables with a two-square aisle, the fireplace row solid, the bar and the keg
	for (int y = 52; y <= 61; y++) {
		EXPECT_TRUE(solid({ 52, y })) << y;
		EXPECT_TRUE(solid({ 55, y })) << y;
		EXPECT_FALSE(solid({ 53, y })) << y;
		EXPECT_FALSE(solid({ 54, y })) << y;
	}
	for (int x = 51; x <= 56; x++)
		EXPECT_TRUE(solid({ x, 50 })) << "the fireplace row " << x;
	EXPECT_TRUE(solid({ 48, 59 }));
	EXPECT_TRUE(solid({ 49, 59 }));
	EXPECT_TRUE(solid({ 48, 58 }));
	EXPECT_FALSE(solid(door));
	EXPECT_FALSE(solid(street));
	EXPECT_FALSE(solid(ladder));
	// the 1997 inn is gone: its solid squares outside the new building are open ground now (the tree at 47, 52 stays)
	for (const Point p : { Point { 46, 56 }, Point { 47, 60 }, Point { 50, 55 }, Point { 49, 63 }, Point { 52, 63 }, Point { 57, 62 } })
		EXPECT_FALSE(solid(p)) << p;
	EXPECT_TRUE(solid({ 47, 52 })) << "the tree that stays";

	// everything inside is reached from the street through the door alone
	std::set<std::pair<int, int>> seen { { street.x, street.y } };
	std::vector<Point> todo { street };
	const auto free = [&](Point p) { return InDungeonBounds(p) && !solid(p) && p != ogden; };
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
	for (int x = 48; x <= 56; x++) {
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
	// the ladder takes the hero up to the loft (town 2, a town of its own without people), and back down beside it
	bool upTheLadder = false;
	for (const TownTrigger &trigger : GetTownRegistry().GetTown(TristramTownId).triggers)
		upTheLadder = upTheLadder || (trigger.position == ladder && trigger.msg == WM_DIABTOWNSWITCH && trigger.level == 2);
	EXPECT_TRUE(upTheLadder);
	EXPECT_EQ(GetTownRegistry().GetTown(TristramTownId).GetEntryPoint(ENTRY_TOWNSWITCH, 2), Point(49, 60));
	ASSERT_TRUE(GetTownRegistry().HasTown(2));
	EXPECT_TRUE(GetTownRegistry().GetTown(2).ownNpcs);
	EXPECT_TRUE(ResolveTownerEntries(&GetTownRegistry().GetTown(2)).empty()) << "nobody lives in the loft";

	// Ogden behind his bar
	bool foundOgden = false;
	for (const Towner &towner : Towners) {
		if (towner._ttype != TOWN_TAVERN)
			continue;
		foundOgden = true;
		EXPECT_EQ(towner.position, ogden);
		EXPECT_EQ(towner.drawAfter, Point(49, 59));
	}
	EXPECT_TRUE(foundOgden);

	// light: Tristram fully lit, the inside dark but for its lights
	EXPECT_TRUE(IsTownLit());
	EXPECT_EQ(dLight[75][68], 0) << "the town square";
	EXPECT_EQ(dLight[50][56], 0) << "the old inn's yard";
	EXPECT_EQ(dLight[57][60], 0) << "just outside the east wall";
	EXPECT_GT(dLight[51][64], 0) << "inside, away from the fire";
	EXPECT_LT(dLight[54][51], dLight[51][64]) << "by the fire";
	EXPECT_EQ(LightTables[0][100], 100);

	// the trophy wall: each filled piece blocks what its slot does
	const TownConfig &tristram = GetTownRegistry().GetTown(TristramTownId);
	ASSERT_EQ(tristram.questPieces.size(), 5U);
	for (const TownQuestPiece &qp : tristram.questPieces) {
		ASSERT_LT(qp.piece, MAXTILES);
		EXPECT_EQ(SOLData[qp.piece], SOLData[dPiece[qp.position.x][qp.position.y]]) << qp.position;
		EXPECT_EQ(TownInteriorAt(qp.position), 0);
	}

	// the automap: the hall's outline (cells 21..24 x 21..28: squares x = 2 c + 8, y = 2 r + 8) where the old inn's was
	EXPECT_EQ(dungeon[21][21], 5) << "the hall's back-left corner";
	EXPECT_EQ(dungeon[24][28], 12) << "the front-right corner";
	EXPECT_EQ(dungeon[22][24], 8) << "inside";
	EXPECT_EQ(dungeon[19][23], 7) << "the old inn's corner is open ground";

	// a game saved on a square the tavern made solid (a table: open ground in the 1997 Tristram) loads on the nearest free square
	dPlayer[MyPlayer->position.tile.x][MyPlayer->position.tile.y] = 0;
	MyPlayer->position.tile = MyPlayer->position.future = MyPlayer->position.old = { 52, 56 };
	ASSERT_TRUE(solid(MyPlayer->position.tile));
	SaveGame();
	ASSERT_TRUE(LoadGame(true).has_value());
	EXPECT_EQ(GetCurrentTownId(), TristramTownId);
	EXPECT_FALSE(solid(MyPlayer->position.tile)) << MyPlayer->position.tile;
	EXPECT_LE(Point(MyPlayer->position.tile).WalkingDistance(Point { 52, 56 }), 2);
}

/** init.lua as the game runs it: Ogden leans on his bar in Tristram's tavern (his own sprite, drawn with the bar's end); the separate room keeps its own. */
TEST(RisingSunMod, OgdenLeansAtHisBarInTristram)
{
	LoadCoreArchives();
	LuaInitialize();
	GetTownRegistry().ResetModTowns();
	InitializeTristram();
	LoadTownerData();
	const std::vector<TownerDataEntry> tristramBefore = ResolveTownerEntries(&GetTownRegistry().GetTown(TristramTownId));

	std::ifstream in(DEVILUTIONX_RISINGSUN_DIR "/lua/mods/risingsun/init.lua", std::ios::binary);
	const std::string src((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	ASSERT_FALSE(src.empty());
	SafeCallResult(GetLuaState().safe_script(src, CreateLuaSandbox()), /*optional=*/false);
	InitializeTristram(); // as every game does

	// Tristram: Ogden behind his bar (49, 58), leaning (towners\twnf\twnflean, drawn with the bar's end square 49, 59); the others as before
	const std::vector<TownerDataEntry> tristram = PlaceTownerEntries(ResolveTownerEntries(&GetTownRegistry().GetTown(TristramTownId)), TristramTownId);
	ASSERT_EQ(tristram.size(), tristramBefore.size()) << "nobody added or taken away";
	int ogdens = 0;
	for (size_t i = 0; i < tristram.size(); i++) {
		const TownerDataEntry &e = tristram[i];
		if (e.type != TOWN_TAVERN) {
			EXPECT_EQ(e.position, tristramBefore[i].position);
			EXPECT_EQ(e.animPath, tristramBefore[i].animPath);
			EXPECT_FALSE(e.drawAfter.has_value());
			continue;
		}
		ogdens++;
		EXPECT_EQ(e.position, Point(49, 58));
		EXPECT_EQ(e.animPath, "towners\\twnf\\twnflean");
		EXPECT_EQ(e.animFrames, 16);
		EXPECT_EQ(e.animDelay, 3);
		ASSERT_EQ(e.animOrder.size(), 32U);
		for (const uint8_t f : e.animOrder)
			EXPECT_LT(f, 16);
		EXPECT_EQ(e.drawAfter, std::optional<Point>(Point(49, 59)));
	}
	EXPECT_EQ(ogdens, 1);

	// in a Hellfire game Tristram has no such building: Ogden stays at his door with his own sprite
	gbIsHellfire = true;
	for (const TownerDataEntry &e : PlaceTownerEntries(ResolveTownerEntries(&GetTownRegistry().GetTown(TristramTownId)), TristramTownId)) {
		if (e.type == TOWN_TAVERN) {
			EXPECT_EQ(e.animPath, "towners\\twnf\\twnfn");
			EXPECT_FALSE(e.drawAfter.has_value());
		}
	}
	gbIsHellfire = false;

	// the separate room (unlinked since the tavern stands in Tristram) keeps its own Ogden
	const TownConfig &room = GetTownRegistry().GetTown(TavernId);
	ASSERT_EQ(room.npcs.size(), 1U);
	EXPECT_EQ(room.npcs[0].position, Point(31, 34));
	for (const TownTrigger &trigger : GetTownRegistry().GetTown(TristramTownId).triggers)
		EXPECT_FALSE(trigger.msg == WM_DIABTOWNSWITCH && trigger.level == TavernId) << "nothing in Tristram leads to the separate room";

	GetTownRegistry().ResetModTowns();
	InitializeTristram();
	LuaShutdown();
}
#endif

} // namespace
