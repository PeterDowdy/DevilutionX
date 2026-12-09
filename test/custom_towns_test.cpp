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
	EXPECT_FALSE(GetTownRegistry().GetTown(TristramTownId).ambientLight.has_value()) << "Tristram stays fully lit";
	EXPECT_TRUE(GetTownRegistry().GetTown(TristramTownId).lights.empty());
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

/** init.lua as the game runs it: Ogden leans in the tavern (his own sprite, drawn with the bar's end), Tristram is not changed. */
TEST(RisingSunMod, OgdenLeansInTheTavernOnly)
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

	const TownConfig &tavern = GetTownRegistry().GetTown(TavernId);
	ASSERT_EQ(tavern.npcs.size(), 1U);
	const TownNpc &npc = tavern.npcs[0];
	EXPECT_EQ(npc.role, "tavern");
	EXPECT_EQ(npc.position, Point(31, 34));
	EXPECT_EQ(npc.animPath, std::optional<std::string>("towners\\twnf\\twnflean"));
	EXPECT_EQ(npc.animFrames, std::optional<uint8_t>(16));
	EXPECT_EQ(npc.animDelay, std::optional<int16_t>(3));
	ASSERT_TRUE(npc.animOrder.has_value());
	EXPECT_EQ(npc.animOrder->size(), 32U);
	for (const uint8_t f : *npc.animOrder)
		EXPECT_LT(f, 16);
	EXPECT_EQ(npc.animOrder->front(), 0);
	EXPECT_EQ(npc.animOrder->back(), 15);
	EXPECT_EQ(npc.drawAfter, std::optional<Point>(Point(31, 35)));

	const std::vector<TownerDataEntry> inside = ResolveTownerEntries(&tavern);
	ASSERT_EQ(inside.size(), 1U);
	EXPECT_EQ(inside[0].type, TOWN_TAVERN);
	EXPECT_EQ(inside[0].animPath, "towners\\twnf\\twnflean");
	EXPECT_EQ(inside[0].animFrames, 16);
	EXPECT_EQ(inside[0].animDelay, 3);
	EXPECT_EQ(inside[0].animOrder, *npc.animOrder);
	EXPECT_EQ(inside[0].drawAfter, std::optional<Point>(Point(31, 35)));

	// Tristram: the same entries as before the mod (Ogden only moved out, by removeNpc), none drawn with another square
	const std::vector<TownerDataEntry> tristram = ResolveTownerEntries(&GetTownRegistry().GetTown(TristramTownId));
	ASSERT_EQ(tristram.size(), tristramBefore.size());
	for (size_t i = 0; i < tristram.size(); i++) {
		EXPECT_EQ(tristram[i].animPath, tristramBefore[i].animPath);
		EXPECT_EQ(tristram[i].animOrder, tristramBefore[i].animOrder);
		EXPECT_FALSE(tristram[i].drawAfter.has_value());
	}
	for (const TownerDataEntry &e : tristram) {
		if (e.type == TOWN_TAVERN)
			EXPECT_EQ(e.animPath, "towners\\twnf\\twnfn");
	}

	GetTownRegistry().ResetModTowns();
	InitializeTristram();
	LuaShutdown();
}
#endif

} // namespace
