#include "levels/town.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>

#include "engine/load_cl2.hpp"
#include "engine/light_tables.hpp"
#include "engine/load_file.hpp"
#include "engine/random.hpp"
#include "engine/world_tile.hpp"
#include "game_mode.hpp"
#include "headless_mode.hpp"
#include "levels/drlg_l1.h"
#include "levels/dun_tile_data.hpp"
#include "levels/town_data.h"
#include "levels/trigs.h"
#include "lighting.h"
#include "multi.h"
#include "player.h"
#include "quests.h"
#include "utils/endian_swap.hpp"
#include "utils/log.hpp"

namespace devilution {

namespace {

/**
 * @brief Load level data into dPiece
 * @param path Path of dun file
 * @param xi upper left destination
 * @param yy upper left destination
 */
void FillSector(const char *path, int xi, int yy, uint16_t emptyPiece)
{
	auto dunData = LoadFileInMem<uint16_t>(path);

	const WorldTileSize size = GetDunSize(dunData.get());
	const uint16_t *tileLayer = &dunData[2];

	for (WorldTileCoord j = 0; j < size.height; j++) {
		int xx = xi;
		for (WorldTileCoord i = 0; i < size.width; i++) {
			int v1 = emptyPiece;
			int v2 = emptyPiece;
			int v3 = emptyPiece;
			int v4 = emptyPiece;

			const int tileId = Swap16LE(tileLayer[(j * size.width) + i]) - 1;
			if (tileId >= 0) {
				const MegaTile mega = pMegaTiles[tileId];
				v1 = Swap16LE(mega.micro1);
				v2 = Swap16LE(mega.micro2);
				v3 = Swap16LE(mega.micro3);
				v4 = Swap16LE(mega.micro4);
			}

			dPiece[xx + 0][yy + 0] = v1;
			dPiece[xx + 1][yy + 0] = v2;
			dPiece[xx + 0][yy + 1] = v3;
			dPiece[xx + 1][yy + 1] = v4;
			xx += 2;
		}
		yy += 2;
	}
}

/**
 * @brief Load a tile in to dPiece
 * @param xx upper left destination
 * @param yy upper left destination
 * @param t tile id
 */
void FillTile(int xx, int yy, int t)
{
	const MegaTile mega = pMegaTiles[t - 1];

	dPiece[xx + 0][yy + 0] = Swap16LE(mega.micro1);
	dPiece[xx + 1][yy + 0] = Swap16LE(mega.micro2);
	dPiece[xx + 0][yy + 1] = Swap16LE(mega.micro3);
	dPiece[xx + 1][yy + 1] = Swap16LE(mega.micro4);
}

/**
 * @brief Update the map to show the closed hive
 */
void TownCloseHive()
{
	dungeon[35][27] = 18;
	dungeon[36][27] = 63;

	dPiece[78][60] = 0x489;
	dPiece[79][60] = 0x4ea;
	dPiece[78][61] = 0x4eb;
	dPiece[79][61] = 0x4ec;
	dPiece[78][62] = 0x4ed;
	dPiece[79][62] = 0x4ee;
	dPiece[78][63] = 0x4ef;
	dPiece[79][63] = 0x4f0;
	dPiece[78][64] = 0x4f1;
	dPiece[79][64] = 0x4f2;
	dPiece[78][65] = 0x4f3;
	dPiece[80][60] = 0x4f4;
	dPiece[81][60] = 0x4f5;
	dPiece[80][61] = 0x4f6;
	dPiece[81][61] = 0x4f7;
	dPiece[82][60] = 0x4f8;
	dPiece[83][60] = 0x4f9;
	dPiece[82][61] = 0x4fa;
	dPiece[83][61] = 0x4fb;
	dPiece[80][62] = 0x4fc;
	dPiece[81][62] = 0x4fd;
	dPiece[80][63] = 0x4fe;
	dPiece[81][63] = 0x4ff;
	dPiece[80][64] = 0x500;
	dPiece[81][64] = 0x501;
	dPiece[80][65] = 0x502;
	dPiece[81][65] = 0x503;
	dPiece[82][64] = 0x508;
	dPiece[83][64] = 0x509;
	dPiece[82][65] = 0x50a;
	dPiece[83][65] = 0x50b;
	dPiece[82][62] = 0x504;
	dPiece[83][62] = 0x505;
	dPiece[82][63] = 0x506;
	dPiece[83][63] = 0x507;
	dPiece[84][61] = 279;
	dPiece[84][62] = 280;
	dPiece[84][63] = 279;
	dPiece[84][64] = 10;
	dPiece[85][60] = 11;
	dPiece[85][61] = 12;
	dPiece[85][62] = 13;
	dPiece[85][63] = 14;
	dPiece[85][64] = 15;
	dPiece[86][60] = 16;
	dPiece[86][61] = 17;
}

/**
 * @brief Update the map to show the closed grave
 */
void TownCloseGrave()
{
	dPiece[36][21] = 0x52a;
	dPiece[37][21] = 0x52b;
	dPiece[36][22] = 0x52c;
	dPiece[37][22] = 0x52d;
	dPiece[36][23] = 0x52e;
	dPiece[37][23] = 0x52f;
	dPiece[36][24] = 0x530;
	dPiece[37][24] = 0x531;
	dPiece[35][21] = 0x53a;
	dPiece[34][21] = 0x53b;
}

void InitTownPieces()
{
	for (int y = 0; y < MAXDUNY; y++) {
		for (int x = 0; x < MAXDUNX; x++) {
			if (dPiece[x][y] == 359) {
				dSpecial[x][y] = 1;
			} else if (dPiece[x][y] == 357) {
				dSpecial[x][y] = 2;
			} else if (dPiece[x][y] == 128) {
				dSpecial[x][y] = 6;
			} else if (dPiece[x][y] == 129) {
				dSpecial[x][y] = 7;
			} else if (dPiece[x][y] == 127) {
				dSpecial[x][y] = 8;
			} else if (dPiece[x][y] == 116) {
				dSpecial[x][y] = 9;
			} else if (dPiece[x][y] == 156) {
				dSpecial[x][y] = 10;
			} else if (dPiece[x][y] == 157) {
				dSpecial[x][y] = 11;
			} else if (dPiece[x][y] == 155) {
				dSpecial[x][y] = 12;
			} else if (dPiece[x][y] == 161) {
				dSpecial[x][y] = 13;
			} else if (dPiece[x][y] == 159) {
				dSpecial[x][y] = 14;
			} else if (dPiece[x][y] == 213) {
				dSpecial[x][y] = 15;
			} else if (dPiece[x][y] == 211) {
				dSpecial[x][y] = 16;
			} else if (dPiece[x][y] == 216) {
				dSpecial[x][y] = 17;
			} else if (dPiece[x][y] == 215) {
				dSpecial[x][y] = 18;
			}
		}
	}
}

/**
 * @brief Initialize all of the levels data
 */
void DrlgTPass3()
{
	const TownConfig *config = GetCurrentTownConfig();
	if (config == nullptr) {
		LogError("DrlgTPass3: current town not registered");
		return;
	}

	for (int yy = 0; yy < MAXDUNY; yy += 2) {
		for (int xx = 0; xx < MAXDUNX; xx += 2) {
			dPiece[xx][yy] = config->fillPiece;
			dPiece[xx + 1][yy] = config->fillPiece;
			dPiece[xx][yy + 1] = config->fillPiece;
			dPiece[xx + 1][yy + 1] = config->fillPiece;
		}
	}

	for (const auto &sector : config->sectors) {
		FillSector(sector.filePath.c_str(), sector.x, sector.y, config->emptyPiece);
	}
	ApplyTownQuestPieces(*config);

	if (!config->automapPath.empty()) {
		auto dunData = LoadFileInMem<uint16_t>(config->automapPath.c_str());
		PlaceDunTiles(dunData.get(), config->automapOrigin);
	}

	const std::optional<uint8_t> currentTown = GetTownRegistry().GetCurrentTown();
	if (currentTown.has_value() && *currentTown == TristramTownId) {
		if (!IsWarpOpen(DTYPE_CATACOMBS)) {
			dungeon[20][7] = 10;
			dungeon[20][6] = 8;
			FillTile(48, 20, 320);
		}
		if (!IsWarpOpen(DTYPE_CAVES)) {
			dungeon[4][30] = 8;
			FillTile(16, 68, 332);
			FillTile(16, 70, 331);
		}
		if (!IsWarpOpen(DTYPE_HELL)) {
			dungeon[15][35] = 7;
			dungeon[16][35] = 7;
			dungeon[17][35] = 7;
			for (int x = 36; x < 46; x++) {
				FillTile(x, 78, PickRandomlyAmong({ 1, 2, 3, 4 }));
			}
		}

		if (gbIsHellfire) {
			if (IsWarpOpen(DTYPE_NEST)) {
				TownOpenHive();
			} else {
				TownCloseHive();
			}
			if (IsWarpOpen(DTYPE_CRYPT))
				TownOpenGrave();
			else
				TownCloseGrave();
		}

		if (Quests[Q_PWATER]._qactive != QUEST_DONE && Quests[Q_PWATER]._qactive != QUEST_NOTAVAIL) {
			FillTile(60, 70, 342);
		} else {
			FillTile(60, 70, 71);
		}
	}

	// The tree-leaf specials belong to Tristram's pieces
	if (config->assets.pieceMinPath == GetTownRegistry().GetTown(TristramTownId).assets.pieceMinPath)
		InitTownPieces();
}

} // namespace

std::optional<int8_t> ParseTownQuestName(std::string_view name)
{
	// Diablo's quests (tables/questdat.hpp quest_id), by the names a mod uses
	static constexpr std::pair<std::string_view, quest_id> Names[] = {
		{ "rock", Q_ROCK }, { "mushroom", Q_MUSHROOM }, { "garbud", Q_GARBUD }, { "gharbad", Q_GARBUD }, { "zhar", Q_ZHAR },
		{ "veil", Q_VEIL }, { "lachdanan", Q_VEIL }, { "diablo", Q_DIABLO }, { "butcher", Q_BUTCHER }, { "ltbanner", Q_LTBANNER },
		{ "snotspill", Q_LTBANNER }, { "blind", Q_BLIND }, { "blood", Q_BLOOD }, { "anvil", Q_ANVIL }, { "warlord", Q_WARLORD },
		{ "skeletonking", Q_SKELKING }, { "leoric", Q_SKELKING }, { "pwater", Q_PWATER }, { "schamb", Q_SCHAMB },
		{ "betrayer", Q_BETRAYER }, { "lazarus", Q_BETRAYER },
	};
	for (const auto &[n, q] : Names) {
		if (n == name)
			return q;
	}
	return std::nullopt;
}

void ApplyTownQuestPieces(const TownConfig &config)
{
	for (const TownQuestPiece &qp : config.questPieces) {
		if (qp.quest < 0 || qp.quest >= MAXQUESTS || !InDungeonBounds(qp.position))
			continue;
		if (Quests[qp.quest]._qactive == QUEST_DONE)
			dPiece[qp.position.x][qp.position.y] = qp.piece;
	}
}

bool OpensHive(Point position)
{
	const int yp = position.y;
	const int xp = position.x;
	return xp >= 79 && xp <= 82 && yp >= 61 && yp <= 64;
}

bool OpensGrave(Point position)
{
	const int yp = position.y;
	const int xp = position.x;
	return xp >= 35 && xp <= 38 && yp >= 20 && yp <= 24;
}

void OpenHive()
{
	NetSendCmd(false, CMD_OPENHIVE);
	auto &quest = Quests[Q_FARMER];
	quest._qactive = QUEST_DONE;
	if (gbIsMultiplayer)
		NetSendCmdQuest(true, quest);
}

void OpenGrave()
{
	NetSendCmd(false, CMD_OPENGRAVE);
	auto &quest = Quests[Q_GRAVE];
	quest._qactive = QUEST_DONE;
	if (gbIsMultiplayer)
		NetSendCmdQuest(true, quest);
}

void TownOpenHive()
{
	dungeon[36][27] = 47;

	dPiece[78][60] = 0x489;
	dPiece[79][60] = 0x48a;
	dPiece[78][61] = 0x48b;
	dPiece[79][61] = 0x50d;
	dPiece[78][62] = 0x4ed;
	dPiece[78][63] = 0x4ef;
	dPiece[79][62] = 0x50f;
	dPiece[79][63] = 0x510;
	dPiece[79][64] = 0x511;
	dPiece[78][64] = 0x119;
	dPiece[78][65] = 0x11b;
	dPiece[79][65] = 0x11c;
	dPiece[80][60] = 0x512;
	dPiece[80][61] = 0x514;
	dPiece[81][61] = 0x515;
	dPiece[82][60] = 0x516;
	dPiece[83][60] = 0x517;
	dPiece[82][61] = 0x518;
	dPiece[83][61] = 0x519;
	dPiece[80][62] = 0x51a;
	dPiece[81][62] = 0x51b;
	dPiece[80][63] = 0x51c;
	dPiece[81][63] = 0x51d;
	dPiece[80][64] = 0x51e;
	dPiece[81][64] = 0x51f;
	dPiece[80][65] = 0x520;
	dPiece[81][65] = 0x521;
	dPiece[82][64] = 0x526;
	dPiece[83][64] = 0x527;
	dPiece[82][65] = 0x528;
	dPiece[83][65] = 0x529;
	dPiece[82][62] = 0x522;
	dPiece[83][62] = 0x523;
	dPiece[82][63] = 0x524;
	dPiece[83][63] = 0x525;
	dPiece[84][61] = 279;
	dPiece[84][62] = 280;
	dPiece[84][63] = 279;
	dPiece[84][64] = 10;
	dPiece[85][60] = 11;
	dPiece[85][61] = 12;
	dPiece[85][62] = 13;
	dPiece[85][63] = 14;
	dPiece[85][64] = 15;
	dPiece[86][60] = 16;
	dPiece[86][61] = 17;
}

void TownOpenGrave()
{
	dungeon[14][8] = 47;
	dungeon[14][7] = 47;

	dPiece[36][21] = 0x532;
	dPiece[37][21] = 0x533;
	dPiece[36][22] = 0x534;
	dPiece[37][22] = 0x535;
	dPiece[36][23] = 0x536;
	dPiece[37][23] = 0x537;
	dPiece[36][24] = 0x538;
	dPiece[37][24] = 0x539;
	dPiece[35][21] = 0x53a;
	dPiece[34][21] = 0x53b;
}

void CleanTownFountain()
{
	if (!pMegaTiles)
		return;
	FillTile(60, 70, 71);
}

void CreateTown(lvl_entry entry)
{
	const TownConfig *config = GetCurrentTownConfig();
	if (config == nullptr) {
		LogError("CreateTown: current town not registered");
		return;
	}
	dminPosition = config->dminPosition;
	dmaxPosition = config->dmaxPosition;
	ViewPosition = config->GetEntryPoint(entry, TWarpFrom);

	DrlgTPass3();
}

namespace {

/** The current town is lit as a dungeon level (TownConfig::ambientLight set). */
bool TownLit = false;
/** Game ticks since the current town was entered: drives the flicker and the decorations' frames, the same on every client. */
uint32_t TownTicks = 0;
/** The light id (Lights) of each of the town's lights, NO_LIGHT for one that isn't lit (its quest isn't done, or no light was free). */
std::vector<int> TownLightIds;
/** The radius and intensity each light was last given, so a flicker only re-lights the level when a light changes. */
std::vector<std::pair<uint8_t, uint8_t>> TownLightShown;
std::vector<LoadedTownDecoration> TownDecorations;

/** A well-mixed 32-bit hash (lowbias32): the flicker's dice, from the light and the tick alone (never the game's random numbers). */
uint32_t FlickerHash(uint32_t x)
{
	x ^= x >> 16;
	x *= 0x7feb352dU;
	x ^= x >> 15;
	x *= 0x846ca68bU;
	x ^= x >> 16;
	return x;
}

/**
 * The light tables of a lit town. The game's (MakeLightTable) step each colour down its 16-colour ramp, which is how a dungeon's palette is
 * laid out; a town's palette (town.pal, and an interior quantised to it) has no such ramps, and stepping along them turns a dim wall red,
 * green or blue. So a lit town's table of level L takes each colour to the palette colour nearest it darkened to (15 - L) / 15 (level 0:
 * itself, level 15: black, as the game's).
 */
void MakeTownLightTables(const std::string &palettePath)
{
	std::array<uint8_t, 768> pal {};
	if (!LoadFileInMemWithStatus(palettePath.c_str(), pal).has_value()) {
		LogError("towns: cannot read the palette {} for the light tables", palettePath);
		return;
	}
	for (size_t level = 1; level < LightTables.size() - 1; level++) {
		const int keep = static_cast<int>(LightsMax - level); // of LightsMax
		auto &table = LightTables[level];
		table[0] = 0;
		for (int c = 1; c < 256; c++) {
			const int r = pal[c * 3] * keep / LightsMax, g = pal[c * 3 + 1] * keep / LightsMax, b = pal[c * 3 + 2] * keep / LightsMax;
			int best = 0, bestDistance = INT_MAX;
			for (int k = 0; k < 255; k++) { // 255 (white) is the game's "never lit" colour: not a target, as in MakeLightTable
				const int dr = pal[k * 3] - r, dg = pal[k * 3 + 1] - g, db = pal[k * 3 + 2] - b;
				const int distance = 3 * dr * dr + 4 * dg * dg + 2 * db * db;
				if (distance < bestDistance) {
					bestDistance = distance;
					best = k;
				}
			}
			table[c] = static_cast<uint8_t>(best);
		}
	}
}

} // namespace

std::pair<uint8_t, uint8_t> TownLightAt(const TownLight &light, uint8_t townId, size_t index, uint32_t tick)
{
	const uint8_t radius = std::clamp<uint8_t>(light.radius, 1, LightsMax);
	const uint8_t intensity = std::clamp<uint8_t>(light.intensity, 1, LightsMax);
	const uint32_t seed = (static_cast<uint32_t>(townId) << 24) ^ (static_cast<uint32_t>(index) * 0x9e3779b1U);
	switch (light.flicker) {
	case TownLightFlicker::Fire: {
		// a new state every 2 ticks (10 a second): 1 to 3 steps dimmer most of the time, now and then a square shorter or longer
		const uint32_t h = FlickerHash(seed ^ (tick / 2));
		const int dim = static_cast<int>((h >> 4) % 4);
		const int reach = (h & 15) == 0 ? -1 : ((h & 15) == 15 ? 1 : 0);
		return { static_cast<uint8_t>(std::clamp<int>(radius + reach, 1, LightsMax)), static_cast<uint8_t>(std::max(1, intensity - dim)) };
	}
	case TownLightFlicker::Candle: {
		// a new state every 3 ticks: steady, a step dimmer about one time in four, two steps one time in sixteen
		const uint32_t h = FlickerHash(seed ^ (tick / 3)) % 16;
		const int dim = h == 0 ? 2 : (h < 4 ? 1 : 0);
		return { radius, static_cast<uint8_t>(std::max(1, intensity - dim)) };
	}
	case TownLightFlicker::None:
	default:
		return { radius, intensity };
	}
}

void PrepareTownLighting()
{
	const TownConfig *config = leveltype == DTYPE_TOWN ? GetCurrentTownConfig() : nullptr;
	TownLit = config != nullptr && config->ambientLight.has_value();
	TownTicks = 0;
	TownLightIds.clear();
	TownLightShown.clear();
	FreeTownDecorations();
}

bool IsTownLit()
{
	return TownLit && leveltype == DTYPE_TOWN;
}

void InitTownLighting(lvl_entry lvldir)
{
	const TownConfig *config = leveltype == DTYPE_TOWN ? GetCurrentTownConfig() : nullptr;
	if (config == nullptr)
		return;

	if (!HeadlessMode) {
		for (const TownDecoration &decoration : config->decorations) {
			LoadedTownDecoration &loaded = TownDecorations.emplace_back();
			loaded.config = decoration;
			if (decoration.spritePath.empty() || !InDungeonBounds(decoration.position))
				continue;
			std::expected<OwnedClxSpriteList, std::string> sprites = LoadCl2WithStatus(decoration.spritePath.c_str(), decoration.width);
			if (sprites.has_value())
				loaded.sprites = std::move(*sprites);
			else
				LogError("towns: decoration {}: {}", decoration.spritePath, sprites.error());
		}
	}

	if (!IsTownLit())
		return;

	MakeTownLightTables(GetActiveTownConfigForTileLoad().assets.palettePath);
	const uint8_t ambient = std::min<uint8_t>(*config->ambientLight, LightsMax);
	memset(dPreLight, ambient, sizeof(dPreLight));
	memset(dLight, ambient, sizeof(dLight));

	// LoadGameLevel cleared the lights (InitLighting); a hero entering the town got his light back in InitPlayer, a loaded game's hero not
	if (lvldir == ENTRY_LOAD && MyPlayer != nullptr)
		MyPlayer->lightId = AddLight(MyPlayer->position.tile, MyPlayer->_pLightRad);

	for (size_t i = 0; i < config->lights.size(); i++) {
		const TownLight &light = config->lights[i];
		int id = NO_LIGHT;
		const bool questDone = !light.quest.has_value() || (*light.quest >= 0 && *light.quest < MAXQUESTS && Quests[*light.quest]._qactive == QUEST_DONE);
		const std::pair<uint8_t, uint8_t> shown = TownLightAt(light, config->townId, i, 0);
		if (questDone && InDungeonBounds(light.position))
			id = AddFixtureLight(light.position, shown.first, shown.second);
		TownLightIds.push_back(id);
		TownLightShown.push_back(shown);
	}
	if (MyPlayer != nullptr)
		ChangeLightXY(MyPlayer->lightId, MyPlayer->position.tile);
	ProcessLightList();
}

void ProcessTownLighting()
{
	TownTicks++;
	if (!IsTownLit())
		return;
	const TownConfig *config = GetCurrentTownConfig();
	if (config == nullptr || config->lights.size() != TownLightIds.size())
		return;
	for (size_t i = 0; i < TownLightIds.size(); i++) {
		if (TownLightIds[i] == NO_LIGHT || config->lights[i].flicker == TownLightFlicker::None)
			continue;
		const std::pair<uint8_t, uint8_t> shown = TownLightAt(config->lights[i], config->townId, i, TownTicks);
		if (shown == TownLightShown[i])
			continue;
		TownLightShown[i] = shown;
		ChangeLightRadiusAndIntensity(TownLightIds[i], shown.first, shown.second);
	}
}

const std::vector<LoadedTownDecoration> &GetTownDecorations()
{
	return TownDecorations;
}

ClxSprite TownDecorationFrame(const LoadedTownDecoration &decoration)
{
	const ClxSpriteList list = *decoration.sprites;
	const uint32_t frame = (TownTicks / std::max<uint32_t>(decoration.config.delay, 1)) % list.numSprites();
	return list[frame];
}

void FreeTownDecorations()
{
	TownDecorations.clear();
}

} // namespace devilution
