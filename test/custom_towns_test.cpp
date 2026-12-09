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
#include "game_mode.hpp"
#include "headless_mode.hpp"
#include "init.hpp"
#include "levels/gendung.h"
#include "levels/town.h"
#include "levels/town_data.h"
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
