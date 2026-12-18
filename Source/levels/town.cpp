#include "levels/town.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>

#include "engine/light_tables.hpp"
#include "engine/load_cl2.hpp"
#include "engine/load_file.hpp"
#include "engine/random.hpp"
#include "engine/render/hd.hpp"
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
#include "stores.h"
#include "utils/endian_swap.hpp"
#include "utils/format.hpp"
#include "utils/format_int.hpp"
#include "utils/language.h"
#include "utils/log.hpp"

namespace devilution {

namespace {

/**
 * @brief Load level data into dPiece
 * @param path Path of dun file
 * @param xi upper left destination
 * @param yy upper left destination
 */
void FillSector(const char *path, int xi, int yy, uint16_t emptyPiece, bool overlay = false)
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
			// (a sector over the town's own: its empty tiles keep what is there, as do its tiles of added pieces that weren't added)
			if (overlay && (tileId < 0 || static_cast<size_t>(tileId) >= TownMegaTileCount())) {
				xx += 2;
				continue;
			}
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
		FillSector(sector.filePath.c_str(), sector.x, sector.y, config->emptyPiece, sector.overlay);
	}
	ApplyTownQuestPieces(*config);
	ApplyTownCollision(*config);
	BuildTownInteriors(*config);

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
		{ "rock", Q_ROCK },
		{ "mushroom", Q_MUSHROOM },
		{ "garbud", Q_GARBUD },
		{ "gharbad", Q_GARBUD },
		{ "zhar", Q_ZHAR },
		{ "veil", Q_VEIL },
		{ "lachdanan", Q_VEIL },
		{ "diablo", Q_DIABLO },
		{ "butcher", Q_BUTCHER },
		{ "ltbanner", Q_LTBANNER },
		{ "snotspill", Q_LTBANNER },
		{ "blind", Q_BLIND },
		{ "blood", Q_BLOOD },
		{ "anvil", Q_ANVIL },
		{ "warlord", Q_WARLORD },
		{ "skeletonking", Q_SKELKING },
		{ "leoric", Q_SKELKING },
		{ "pwater", Q_PWATER },
		{ "schamb", Q_SCHAMB },
		{ "betrayer", Q_BETRAYER },
		{ "lazarus", Q_BETRAYER },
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

void ApplyTownCollision(const TownConfig &config)
{
	if (config.assets.added.has_value() && !AreTownAddedTilesLoaded())
		return; // (the buildings they describe weren't added: a Hellfire Tristram)
	constexpr TileProperties Bits = TileProperties::Solid | TileProperties::BlockLight | TileProperties::BlockMissile;
	for (const TownSolidity &solidity : config.solidity) {
		for (size_t j = 0; j < solidity.rows.size(); j++) {
			const std::string &row = solidity.rows[j];
			for (size_t i = 0; i < row.size(); i++) {
				const Point p = solidity.origin + Displacement { static_cast<int>(i), static_cast<int>(j) };
				switch (row[i]) {
				case '#':
					SetTileOverride(p, Bits, Bits);
					break;
				case '+':
					SetTileOverride(p, Bits, TileProperties::Solid);
					break;
				case '.':
					SetTileOverride(p, Bits, TileProperties::None);
					break;
				default:
					break;
				}
			}
		}
	}
	for (const TownWall &wall : config.walls)
		AddEdgeWall(wall.from, wall.to);
}

void RefreshTownQuestPieces()
{
	if (leveltype != DTYPE_TOWN)
		return;
	if (const TownConfig *config = GetCurrentTownConfig(); config != nullptr)
		ApplyTownQuestPieces(*config);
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
void MakeTownLightTables(const std::string &palettePath, const std::array<std::array<uint16_t, 3>, NumLightingLevels> *tint)
{
	std::array<uint8_t, 768> pal {};
	if (!LoadFileInMemWithStatus(palettePath.c_str(), pal).has_value()) {
		LogError("towns: cannot read the palette {} for the light tables", palettePath);
		return;
	}
	for (size_t level = 1; level < LightTables.size() - 1; level++) {
		const int keep = static_cast<int>(LightsMax - level); // of LightsMax
		// the light's colour (TownLightTint: 256 = the channel as it is)
		const int tr = tint != nullptr ? (*tint)[level][0] : 256, tg = tint != nullptr ? (*tint)[level][1] : 256, tb = tint != nullptr ? (*tint)[level][2] : 256;
		auto &table = LightTables[level];
		table[0] = 0;
		for (int c = 1; c < 256; c++) {
			const int r = std::min(255, pal[c * 3] * keep * tr / (LightsMax * 256)), g = std::min(255, pal[c * 3 + 1] * keep * tg / (LightsMax * 256)),
			          b = std::min(255, pal[c * 3 + 2] * keep * tb / (LightsMax * 256));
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

std::array<std::array<uint16_t, 3>, NumLightingLevels> TownLightTint(const std::array<uint8_t, 3> &tint)
{
	// the colour at the brightness of white (Rec. 601 luma 1), so that the tint colours the light without dimming it further; it comes in
	// with the dark: none on a fully lit square, all of it from level 3 on (a candle's pool is warm, its edge and the dark beyond it too)
	const double r = tint[0] / 255.0, g = tint[1] / 255.0, b = tint[2] / 255.0;
	const double luma = std::max(0.05, 0.299 * r + 0.587 * g + 0.114 * b);
	std::array<std::array<uint16_t, 3>, NumLightingLevels> out {};
	for (size_t level = 0; level < out.size(); level++) {
		const double s = std::min(1.0, static_cast<double>(level) / 3.0);
		const double ch[3] = { r / luma, g / luma, b / luma };
		for (int k = 0; k < 3; k++)
			out[level][k] = static_cast<uint16_t>(std::lround(256.0 * (1.0 + (ch[k] - 1.0) * s)));
	}
	return out;
}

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

void InvalidateTownDynamicLightRegionCache();

void PrepareTownLighting()
{
	const TownConfig *config = leveltype == DTYPE_TOWN ? GetCurrentTownConfig() : nullptr;
	TownLit = config != nullptr && config->ambientLight.has_value();
	// a town with a lit inside (TownInterior::ambientLight or exteriorLightSquares) is lit as a dungeon level too: dark in there, fully lit everywhere else
	for (size_t i = 0; config != nullptr && i < config->interiors.size(); i++)
		TownLit = TownLit || config->interiors[i].ambientLight.has_value() || !config->interiors[i].exteriorLightSquares.empty();
	TownTicks = 0;
	hd::SetLightTint(nullptr);
	TownLightIds.clear();
	TownLightShown.clear();
	FreeTownDecorations();
	InvalidateTownDynamicLightRegionCache();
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

	// the light's colour: the first inside's that names one (the light tables are the level's, all of them)
	static std::array<std::array<uint16_t, 3>, NumLightingLevels> tint;
	bool tinted = false;
	if (config->tint.has_value()) {
		tint = TownLightTint(*config->tint);
		tinted = true;
	}
	for (const TownInterior &interior : config->interiors) {
		if (tinted)
			break;
		if (interior.tint.has_value()) {
			tint = TownLightTint(*interior.tint);
			tinted = true;
			break;
		}
	}
	MakeTownLightTables(GetActiveTownConfigForTileLoad().assets.palettePath, tinted ? &tint : nullptr);
	hd::SetLightTint(tinted ? tint.data()->data() : nullptr);
	const uint8_t ambient = std::min<uint8_t>(config->ambientLight.value_or(0), LightsMax);
	memset(dPreLight, ambient, sizeof(dPreLight));
	// an inside's own light (BuildTownInteriors marked its squares)
	for (int y = 0; y < MAXDUNY; y++) {
		for (int x = 0; x < MAXDUNX; x++)
			dPreLight[x][y] = std::min<uint8_t>(TownInteriorAmbientAt({ x, y }, ambient), LightsMax);
	}
	memcpy(dLight, dPreLight, sizeof(dLight));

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

std::vector<LitTownLight> LitTownLights()
{
	std::vector<LitTownLight> lit;
	const TownConfig *config = IsTownLit() ? GetCurrentTownConfig() : nullptr;
	if (config == nullptr || config->lights.size() != TownLightIds.size() || TownLightShown.size() != TownLightIds.size())
		return lit;
	for (size_t i = 0; i < TownLightIds.size(); i++) {
		if (TownLightIds[i] != NO_LIGHT)
			lit.push_back({ &config->lights[i], i, TownLightIds[i], TownLightShown[i].second });
	}
	return lit;
}

hd::DynamicLight TownHdLight(const TownLight &light, size_t index, uint8_t intensity)
{
	hd::DynamicLight dl;
	dl.wx = static_cast<float>(light.position.x) + 0.5f;
	dl.wy = static_cast<float>(light.position.y) + 0.5f;
	dl.radius = static_cast<float>(std::clamp<uint8_t>(light.radius, 1, LightsMax)) + 1.0f;
	float peak = 1.0f;
	dl.flags = hd::LightFlagWallShadow | hd::LightFlagSpriteShadow | hd::LightFlagStatic;
	switch (light.flicker) {
	case TownLightFlicker::Fire: // (a dungeon's torches and braziers: GatherHdDynamicLighting)
		dl.wz = 0.90f;
		dl.r = 1.00f;
		dl.g = 0.58f;
		dl.b = 0.22f;
		peak = 3.20f;
		dl.flags |= hd::LightFlagFlicker;
		break;
	case TownLightFlicker::Candle:
		dl.wz = 1.00f;
		dl.r = 1.00f;
		dl.g = 0.72f;
		dl.b = 0.40f;
		peak = 2.00f;
		dl.flags |= hd::LightFlagFlicker;
		break;
	case TownLightFlicker::None:
	default:
		dl.wz = 1.25f;
		break;
	}
	if (light.color.has_value()) {
		// sRGB to linear, the brightest channel 1 (the intensity says how bright)
		std::array<float, 3> c;
		for (size_t k = 0; k < c.size(); k++)
			c[k] = std::pow((*light.color)[k] / 255.0f, 2.2f);
		const float top = std::max({ c[0], c[1], c[2], 1e-3f });
		dl.r = c[0] / top;
		dl.g = c[1] / top;
		dl.b = c[2] / top;
	}
	const float declared = static_cast<float>(std::clamp<uint8_t>(light.intensity, 1, LightsMax));
	const float shown = static_cast<float>(std::clamp<uint8_t>(intensity, 1, LightsMax));
	dl.intensity = peak * (declared + shown) / (2.0f * LightsMax);
	dl.id = 0x6000U + static_cast<uint32_t>(index);
	return dl;
}

const std::vector<LoadedTownDecoration> &GetTownDecorations()
{
	return TownDecorations;
}

bool TownPatronShown(HeroClass heroClass)
{
	return std::none_of(Players.begin(), Players.end(), [heroClass](const Player &player) {
		return player.plractive && player._pClass == heroClass;
	});
}

bool TownDecorationShown(const TownDecoration &decoration)
{
	if (decoration.patron && !TownPatronShown(*decoration.patron))
		return false;
	if (decoration.hideWhenRoofOpen && TownRoofStageAt(*decoration.hideWhenRoofOpen) == TownRoofStage::Open)
		return false;
	return true;
}

uint32_t TownDecorationFrameIndex(const TownDecoration &decoration, uint32_t numSprites)
{
	if (numSprites == 0)
		return 0;
	if (decoration.quest && *decoration.quest == Q_LTBANNER && numSprites >= 3) {
		switch (Quests[Q_LTBANNER]._qactive) {
		case QUEST_ACTIVE:
			return 0;
		case QUEST_DONE:
			return 2;
		default:
			return 1;
		}
	}
	return (TownTicks / std::max<uint32_t>(decoration.delay, 1)) % numSprites;
}

ClxSprite TownDecorationFrame(const LoadedTownDecoration &decoration)
{
	const ClxSpriteList list = *decoration.sprites;
	return list[TownDecorationFrameIndex(decoration.config, list.numSprites())];
}

void FreeTownDecorations()
{
	TownDecorations.clear();
}

// ---- Interiors (TownInterior): a building's inside under a roof each player's own view takes away ----

namespace {

/** Which interior (index + 1) each square belongs to; 0: none. Built with the town's map, the same on every client. */
uint8_t dInterior[MAXDUNX][MAXDUNY];
/** The closed building's piece (+ 1) of each square (TownInterior::roof); 0: none. */
uint16_t dRoofPiece[MAXDUNX][MAXDUNY];
/** The interiors of the town the map was built for (a copy: the registry's town may be registered anew meanwhile). */
std::vector<TownInterior> Interiors;

/** How open each interior is in the local player's view: 0 closed (the roof) .. 1 open (the inside); render state only, never sent. */
struct InteriorView {
	float open = 0;
	bool inside = false;
	bool settled = false; ///< set to its state at once (the first view after the town was built: no fade on arrival)
};
std::vector<InteriorView> InteriorViews;
uint32_t InteriorViewsMs = 0;
/** DEVILUTIONX_ROOF_FORCE=0..1 (stills and tests): every interior shown this open, whatever the hero does. */
float ForcedOpenness = -1.F;
bool ForcedOpennessRead = false;

void LoadRoofSector(const TownSector &roof)
{
	if (roof.filePath.empty() || !pMegaTiles)
		return;
	auto dunData = LoadFileInMem<uint16_t>(roof.filePath.c_str());
	if (!dunData)
		return;
	const WorldTileSize size = GetDunSize(dunData.get());
	const uint16_t *tileLayer = &dunData[2];
	for (WorldTileCoord j = 0; j < size.height; j++) {
		for (WorldTileCoord i = 0; i < size.width; i++) {
			const int tileId = Swap16LE(tileLayer[(j * size.width) + i]) - 1;
			if (tileId < 0 || static_cast<size_t>(tileId) >= TownMegaTileCount())
				continue;
			const MegaTile mega = pMegaTiles[tileId];
			const uint16_t pieces[4] = { Swap16LE(mega.micro1), Swap16LE(mega.micro2), Swap16LE(mega.micro3), Swap16LE(mega.micro4) };
			for (int k = 0; k < 4; k++) {
				const Point p { roof.x + 2 * i + (k & 1), roof.y + 2 * j + (k >> 1) };
				if (InDungeonBounds(p) && pieces[k] < MAXTILES)
					dRoofPiece[p.x][p.y] = pieces[k] + 1;
			}
		}
	}
}

} // namespace

void BuildTownInteriors(const TownConfig &config)
{
	ClearTownShelfState();
	InvalidateTownDynamicLightRegionCache();
	memset(dInterior, 0, sizeof(dInterior));
	memset(dRoofPiece, 0, sizeof(dRoofPiece));
	Interiors = config.interiors;
	if (config.assets.added.has_value() && !AreTownAddedTilesLoaded())
		Interiors.clear(); // (its pieces weren't added: a Hellfire Tristram)
	if (Interiors.size() > 254)
		Interiors.resize(254);
	InteriorViews.assign(Interiors.size(), InteriorView {});
	for (size_t i = 0; i < Interiors.size(); i++) {
		for (const TownRect &r : Interiors[i].squares) {
			for (int y = std::max(r.min.y, 0); y <= std::min(r.max.y, MAXDUNY - 1); y++) {
				for (int x = std::max(r.min.x, 0); x <= std::min(r.max.x, MAXDUNX - 1); x++)
					dInterior[x][y] = static_cast<uint8_t>(i + 1);
			}
		}
		LoadRoofSector(Interiors[i].roof);
	}
}

bool HasTownInteriors()
{
	return leveltype == DTYPE_TOWN && !Interiors.empty();
}

int TownInteriorAt(Point position)
{
	if (!HasTownInteriors() || !InDungeonBounds(position))
		return -1;
	return static_cast<int>(dInterior[position.x][position.y]) - 1;
}

std::optional<uint16_t> TownRoofPieceAt(Point position)
{
	if (TownInteriorAt(position) < 0 || dRoofPiece[position.x][position.y] == 0)
		return std::nullopt;
	return static_cast<uint16_t>(dRoofPiece[position.x][position.y] - 1);
}

const TownInterior *GetTownInterior(int index)
{
	if (index < 0 || static_cast<size_t>(index) >= Interiors.size())
		return nullptr;
	return &Interiors[index];
}

bool IsInsideTownInterior(int index, Point tile, Point future)
{
	const TownInterior *interior = GetTownInterior(index);
	return interior != nullptr && (interior->Contains(tile) || interior->Contains(future));
}

void UpdateTownInteriorViews(uint32_t nowMs)
{
	if (!ForcedOpennessRead) {
		ForcedOpennessRead = true;
		if (const char *force = std::getenv("DEVILUTIONX_ROOF_FORCE"); force != nullptr && *force != '\0')
			ForcedOpenness = std::clamp(static_cast<float>(std::atof(force)), 0.F, 1.F);
	}
	const uint32_t elapsed = InteriorViewsMs == 0 ? 0 : nowMs - InteriorViewsMs;
	InteriorViewsMs = nowMs;
	if (!HasTownInteriors())
		return;
	// The local player's hero alone decides (each client for itself): inside while standing on an inside square or walking onto one
	const bool here = MyPlayer != nullptr && MyPlayer->isOnActiveLevel() && !MyPlayer->_pLvlChanging;
	for (size_t i = 0; i < InteriorViews.size(); i++) {
		InteriorView &view = InteriorViews[i];
		view.inside = here && IsInsideTownInterior(static_cast<int>(i), MyPlayer->position.tile, MyPlayer->position.future);
		const float target = ForcedOpenness >= 0 ? ForcedOpenness : (view.inside ? 1.F : 0.F);
		const uint16_t fadeMs = Interiors[i].fadeMs;
		if (!view.settled || ForcedOpenness >= 0 || fadeMs == 0) {
			view.open = target;
			view.settled = true;
			continue;
		}
		const float step = static_cast<float>(std::min<uint32_t>(elapsed, 1000)) / fadeMs;
		view.open = view.open < target ? std::min(target, view.open + step) : std::max(target, view.open - step);
	}
}

void SettleTownInteriorViews()
{
	for (InteriorView &view : InteriorViews)
		view.settled = false;
}

float TownInteriorOpenness(int index)
{
	if (index < 0 || static_cast<size_t>(index) >= InteriorViews.size())
		return 1.F;
	return InteriorViews[index].open;
}

TownRoofStage TownRoofStageAt(Point position)
{
	const int index = TownInteriorAt(position);
	if (index < 0)
		return TownRoofStage::Open;
	const float open = TownInteriorOpenness(index);
	// the three steps of the fade in the 8-bit frame (it has no alpha: opaque, the game's half see-through blend all the while the roof moves,
	// gone); the HD frame draws the middle step with the roof's own share (hd::BlendAlphaScope), a smooth fade
	if (open <= 0.F)
		return TownRoofStage::Closed;
	if (open < 1.F)
		return TownRoofStage::Half;
	return TownRoofStage::Open;
}

bool IsTownRoofOverlayAt(Point position)
{
	const TownInterior *interior = GetTownInterior(TownInteriorAt(position));
	return interior != nullptr && interior->openSided;
}

bool IsHiddenByTownRoof(Point position)
{
	return TownRoofStageAt(position) == TownRoofStage::Closed && !IsTownRoofOverlayAt(position);
}

void SetTownInteriorOpennessForTest(int index, float open)
{
	if (index >= 0 && static_cast<size_t>(index) < InteriorViews.size()) {
		InteriorViews[index].open = open;
		InteriorViews[index].settled = true;
	}
}

uint8_t TownInteriorAmbientAt(Point position, uint8_t outside)
{
	const TownInterior *interior = GetTownInterior(TownInteriorAt(position));
	return interior != nullptr && interior->ambientLight.has_value() ? *interior->ambientLight : outside;
}

namespace {

struct TownDynamicLightRegionCache {
	bool valid = false;
	const TownConfig *config = nullptr;
	uint8_t townId = 0;
	bool townIsDark = false;
	size_t lightCount = 0;
	size_t interiorCount = 0;
	uint64_t openMask = 0;
	bool any = false;
	std::array<uint8_t, MAXDUNX * MAXDUNY> grid {};
};

TownDynamicLightRegionCache DynamicLightRegionCache;

} // namespace

void InvalidateTownDynamicLightRegionCache()
{
	DynamicLightRegionCache.valid = false;
}

bool TownDynamicLightRegion(uint8_t *squares)
{
	const TownConfig *config = IsTownLit() ? GetCurrentTownConfig() : nullptr;
	if (config == nullptr)
		return false;
	const bool townIsDark = config->ambientLight.has_value();
	uint64_t openMask = 0;
	const size_t nInteriors = Interiors.size();
	for (size_t i = 0; i < nInteriors && i < 64; i++) {
		if (TownInteriorOpenness(static_cast<int>(i)) >= 1.F)
			openMask |= (uint64_t { 1 } << i);
	}
	if (DynamicLightRegionCache.valid
	    && nInteriors <= 64
	    && DynamicLightRegionCache.config == config
	    && DynamicLightRegionCache.townId == config->townId
	    && DynamicLightRegionCache.townIsDark == townIsDark
	    && DynamicLightRegionCache.lightCount == config->lights.size()
	    && DynamicLightRegionCache.interiorCount == nInteriors
	    && DynamicLightRegionCache.openMask == openMask) {
		std::memcpy(squares, DynamicLightRegionCache.grid.data(), DynamicLightRegionCache.grid.size());
		return DynamicLightRegionCache.any;
	}

	auto &grid = DynamicLightRegionCache.grid;
	grid.fill(townIsDark ? 1 : 0);

	for (size_t i = 0; i < nInteriors; i++) {
		const TownInterior &in = Interiors[i];
		const bool open = TownInteriorOpenness(static_cast<int>(i)) >= 1.F;
		const uint8_t mode = ((townIsDark || in.ambientLight.has_value()) && open) ? 1 : 0;
		for (const TownRect &r : in.squares) {
			const int y0 = std::max(r.min.y, 0);
			const int y1 = std::min(r.max.y, MAXDUNY - 1);
			const int x0 = std::max(r.min.x, 0);
			const int x1 = std::min(r.max.x, MAXDUNX - 1);
			for (int y = y0; y <= y1; y++) {
				for (int x = x0; x <= x1; x++)
					grid[static_cast<size_t>(y) * MAXDUNX + x] = mode;
			}
		}
	}

	for (const TownInterior &in : Interiors) {
		for (const TownRect &r : in.exteriorLightSquares) {
			const int y0 = std::max(r.min.y, 0);
			const int y1 = std::min(r.max.y, MAXDUNY - 1);
			const int x0 = std::max(r.min.x, 0);
			const int x1 = std::min(r.max.x, MAXDUNX - 1);
			for (int y = y0; y <= y1; y++) {
				for (int x = x0; x <= x1; x++) {
					uint8_t &cell = grid[static_cast<size_t>(y) * MAXDUNX + x];
					if (cell == 0)
						cell = 2; // daylight exterior: additive dynamic light over full daylight (no dark ambient step)
				}
			}
		}
	}

	for (const TownLight &light : config->lights) {
		if (!light.exterior)
			continue;
		const int r = static_cast<int>(light.radius) + 1;
		const int r2 = r * r;
		const int y0 = std::max(light.position.y - r, 0);
		const int y1 = std::min(light.position.y + r, MAXDUNY - 1);
		const int x0 = std::max(light.position.x - r, 0);
		const int x1 = std::min(light.position.x + r, MAXDUNX - 1);
		for (int y = y0; y <= y1; y++) {
			const int dy = y - light.position.y;
			const int dy2 = dy * dy;
			for (int x = x0; x <= x1; x++) {
				const int dx = x - light.position.x;
				if (dx * dx + dy2 <= r2) {
					uint8_t &cell = grid[static_cast<size_t>(y) * MAXDUNX + x];
					if (cell == 0)
						cell = 2;
				}
			}
		}
	}

	bool any = townIsDark;
	if (!any) {
		for (uint8_t cell : grid) {
			if (cell != 0) {
				any = true;
				break;
			}
		}
	}

	DynamicLightRegionCache.valid = nInteriors <= 64;
	DynamicLightRegionCache.config = config;
	DynamicLightRegionCache.townId = config->townId;
	DynamicLightRegionCache.townIsDark = townIsDark;
	DynamicLightRegionCache.lightCount = config->lights.size();
	DynamicLightRegionCache.interiorCount = nInteriors;
	DynamicLightRegionCache.openMask = openMask;
	DynamicLightRegionCache.any = any;

	std::memcpy(squares, grid.data(), grid.size());
	return any;
}

// ---- Live-Item Shelf Shop (TownInterior::shelves) ----

namespace {

std::vector<ShelfDisplayItem> FrameShelfItems;
std::vector<RenderedShelfItem> RenderedShelfItems;
std::optional<RenderedShelfItem> HoveredShelfItem;
std::vector<TownLedger> FrameTownLedgers;
std::vector<RenderedTownLedger> RenderedTownLedgers;
std::optional<RenderedTownLedger> HoveredTownLedger;

bool MatchesBasicShelfCategory(const Item &item, ShelfCategory category)
{
	switch (category) {
	case ShelfCategory::Sword:
		return item._itype == ItemType::Sword;
	case ShelfCategory::Axe:
		return item._itype == ItemType::Axe;
	case ShelfCategory::Mace:
		return item._itype == ItemType::Mace;
	case ShelfCategory::Bow:
		return item._itype == ItemType::Bow;
	case ShelfCategory::Shield:
		return item._itype == ItemType::Shield;
	case ShelfCategory::Helm:
		return item._itype == ItemType::Helm;
	case ShelfCategory::Armor:
		return item._itype == ItemType::LightArmor || item._itype == ItemType::MediumArmor || item._itype == ItemType::HeavyArmor;
	case ShelfCategory::Premium:
	case ShelfCategory::Healing:
	case ShelfCategory::Rejuv:
	case ShelfCategory::Elixir:
	case ShelfCategory::Scroll:
		return false;
	}
	return false;
}

bool MatchesHealerShelfCategory(const Item &item, ShelfCategory category)
{
	switch (category) {
	case ShelfCategory::Healing:
		return item._iMiscId == IMISC_HEAL || item._iMiscId == IMISC_FULLHEAL;
	case ShelfCategory::Rejuv:
		return item._iMiscId == IMISC_REJUV || item._iMiscId == IMISC_FULLREJUV
		    || item._iMiscId == IMISC_MANA || item._iMiscId == IMISC_FULLMANA;
	case ShelfCategory::Elixir:
		return item._iMiscId == IMISC_ELIXSTR || item._iMiscId == IMISC_ELIXMAG
		    || item._iMiscId == IMISC_ELIXDEX || item._iMiscId == IMISC_ELIXVIT;
	case ShelfCategory::Scroll:
		return item._iMiscId == IMISC_SCROLL || item._iMiscId == IMISC_SCROLLT;
	default:
		return false;
	}
}

std::pair<int16_t, int16_t> ShelfSlotOffset(size_t slotIndex, size_t countOnSquare, bool northSouthAxis)
{
	if (countOnSquare <= 1)
		return { 0, 0 };
	if (northSouthAxis) {
		// Isometric +v axis runs (-2, +1): line items cleanly along the N-S velvet counter centerline
		if (countOnSquare == 2) {
			static constexpr std::array<std::pair<int16_t, int16_t>, 2> TwoNS = { { { 10, -5 }, { -10, 5 } } };
			return TwoNS[slotIndex % 2];
		}
		if (countOnSquare == 3) {
			static constexpr std::array<std::pair<int16_t, int16_t>, 3> ThreeNS = { { { 12, -6 }, { 0, 0 }, { -12, 6 } } };
			return ThreeNS[slotIndex % 3];
		}
		static constexpr std::array<std::pair<int16_t, int16_t>, 6> MultiNS = { {
			{ 14, -7 },
			{ 4, -2 },
			{ -6, 3 },
			{ -14, 7 },
			{ 8, -9 },
			{ -8, 1 },
		} };
		return MultiNS[slotIndex % MultiNS.size()];
	}
	// Isometric +u axis runs (+2, +1): line items cleanly along the E-W tabletop centerline
	if (countOnSquare == 2) {
		static constexpr std::array<std::pair<int16_t, int16_t>, 2> TwoEW = { { { -12, -6 }, { 12, 6 } } };
		return TwoEW[slotIndex % 2];
	}
	if (countOnSquare == 3) {
		static constexpr std::array<std::pair<int16_t, int16_t>, 3> ThreeEW = { { { -14, -7 }, { 0, 0 }, { 14, 7 } } };
		return ThreeEW[slotIndex % 3];
	}
	static constexpr std::array<std::pair<int16_t, int16_t>, 6> MultiEW = { {
		{ -14, -7 },
		{ -4, -2 },
		{ 6, 3 },
		{ 14, 7 },
		{ -8, -11 },
		{ 8, -3 },
	} };
	return MultiEW[slotIndex % MultiEW.size()];
}

} // namespace

std::vector<ShelfDisplayItem> BuildShelfDisplayItems(const TownInterior &interior)
{
	std::vector<ShelfDisplayItem> result;
	if (interior.shelves.empty())
		return result;

	constexpr size_t TargetSlotsPerSquare = 3;

	struct AssignedEntry {
		bool isPremium = false;
		int itemIndex = -1;
		ShelfCategory category = ShelfCategory::Sword;
		ShelfVendor vendor = ShelfVendor::Smith;
	};

	const size_t numRows = interior.shelves.size();
	std::vector<std::vector<AssignedEntry>> rowItems(numRows);

	const bool isHealerInterior = std::any_of(interior.shelves.begin(), interior.shelves.end(), [](const TownShelf &s) {
		return IsHealerShelfCategory(s.category);
	});

	if (isHealerInterior) {
		constexpr size_t HealerTargetSlotsPerSquare = 4;
		std::vector<AssignedEntry> overflowHealer;
		const auto healerRowCapacity = [&](size_t r) -> size_t {
			return interior.shelves[r].squares.size() * HealerTargetSlotsPerSquare;
		};
		const auto findLeastLoadedHealerRow = [&](bool requireSpare) -> std::optional<size_t> {
			std::optional<size_t> best;
			double bestLoad = 1e9;
			for (size_t r = 0; r < numRows; r++) {
				const TownShelf &shelf = interior.shelves[r];
				if (shelf.squares.empty() || !IsHealerShelfCategory(shelf.category))
					continue;
				if (requireSpare && rowItems[r].size() >= healerRowCapacity(r))
					continue;
				const double load = static_cast<double>(rowItems[r].size()) / static_cast<double>(shelf.squares.size());
				if (!best.has_value() || load < bestLoad) {
					best = r;
					bestLoad = load;
				}
			}
			return best;
		};

		for (size_t i = 0; i < HealerItems.size(); i++) {
			const Item &item = HealerItems[i];
			if (item.isEmpty())
				continue;
			bool placed = false;
			ShelfCategory matchedCat = ShelfCategory::Healing;
			for (size_t r = 0; r < numRows; r++) {
				const TownShelf &shelf = interior.shelves[r];
				if (shelf.squares.empty() || !IsHealerShelfCategory(shelf.category))
					continue;
				if (MatchesHealerShelfCategory(item, shelf.category)) {
					matchedCat = shelf.category;
					if (rowItems[r].size() < healerRowCapacity(r)) {
						rowItems[r].push_back({ false, static_cast<int>(i), shelf.category, ShelfVendor::Healer });
						placed = true;
						break;
					}
				}
			}
			if (!placed)
				overflowHealer.push_back({ false, static_cast<int>(i), matchedCat, ShelfVendor::Healer });
		}
		for (const AssignedEntry &entry : overflowHealer) {
			std::optional<size_t> target = findLeastLoadedHealerRow(/*requireSpare=*/true);
			if (!target.has_value())
				target = findLeastLoadedHealerRow(/*requireSpare=*/false);
			if (target.has_value())
				rowItems[*target].push_back(entry);
		}
	} else {
		std::vector<AssignedEntry> overflowBasic;
		std::vector<AssignedEntry> overflowPremium;

		const auto rowCapacity = [&](size_t r) -> size_t {
			const TownShelf &shelf = interior.shelves[r];
			return shelf.slots.empty() ? shelf.squares.size() * TargetSlotsPerSquare : shelf.slots.size();
		};

		const auto findLeastLoadedRow = [&](bool wantPremium, bool requireSpare) -> std::optional<size_t> {
			std::optional<size_t> best;
			double bestLoad = 1e9;
			for (size_t r = 0; r < numRows; r++) {
				const TownShelf &shelf = interior.shelves[r];
				if (shelf.squares.empty())
					continue;
				const bool rowIsPremium = shelf.category == ShelfCategory::Premium;
				if (rowIsPremium != wantPremium)
					continue;
				if (requireSpare && rowItems[r].size() >= rowCapacity(r))
					continue;
				// (items per square for rows that spread over squares; a row with slots counts its slots as squares of one)
				const size_t places = shelf.slots.empty() ? shelf.squares.size() : (shelf.slots.size() + TargetSlotsPerSquare - 1) / TargetSlotsPerSquare;
				const double load = static_cast<double>(rowItems[r].size()) / static_cast<double>(std::max<size_t>(places, 1));
				if (!best.has_value() || load < bestLoad) {
					best = r;
					bestLoad = load;
				}
			}
			return best;
		};

		// 1. Place basic SmithItems on their matching class row first (up to 3 per square).
		for (size_t i = 0; i < SmithItems.size(); i++) {
			const Item &item = SmithItems[i];
			if (item.isEmpty())
				continue;
			bool placed = false;
			ShelfCategory matchedCat = ShelfCategory::Sword;
			for (size_t r = 0; r < numRows; r++) {
				const TownShelf &shelf = interior.shelves[r];
				if (shelf.squares.empty() || shelf.category == ShelfCategory::Premium)
					continue;
				if (MatchesBasicShelfCategory(item, shelf.category)) {
					matchedCat = shelf.category;
					if (rowItems[r].size() < rowCapacity(r)) {
						rowItems[r].push_back({ false, static_cast<int>(i), shelf.category, ShelfVendor::Smith });
						placed = true;
						break;
					}
				}
			}
			if (!placed)
				overflowBasic.push_back({ false, static_cast<int>(i), matchedCat, ShelfVendor::Smith });
		}

		// 2. Place PremiumItems on Premium rows first (up to 3 per square).
		for (size_t i = 0; i < PremiumItems.size(); i++) {
			const Item &item = PremiumItems[i];
			if (item.isEmpty())
				continue;
			bool placed = false;
			for (size_t r = 0; r < numRows; r++) {
				const TownShelf &shelf = interior.shelves[r];
				if (shelf.squares.empty() || shelf.category != ShelfCategory::Premium)
					continue;
				if (rowItems[r].size() < rowCapacity(r)) {
					rowItems[r].push_back({ true, static_cast<int>(i), ShelfCategory::Premium, ShelfVendor::SmithPremium });
					placed = true;
					break;
				}
			}
			if (!placed)
				overflowPremium.push_back({ true, static_cast<int>(i), ShelfCategory::Premium, ShelfVendor::SmithPremium });
		}

		// 3. Overflow any excess basic items onto spare slots of other basic rows (or least-loaded row) so zero items are dropped.
		// An item whose own row is furniture (slots: stands, racks) and full goes where it still looks displayed, not on a rack made for
		// other things: a row of the same furniture with room (axes <-> maces on the peg racks), else the counter (the premium row, which
		// has a picture for every kind of item) or a table, before the old least-loaded rule.
		const auto overflowFor = [&](const AssignedEntry &entry) -> std::optional<size_t> {
			const TownShelf *own = nullptr;
			for (const TownShelf &shelf : interior.shelves) {
				if (shelf.category == entry.category && !shelf.squares.empty())
					own = &shelf;
			}
			if (own == nullptr || own->slots.empty())
				return std::nullopt;
			for (size_t r = 0; r < numRows; r++) {
				const TownShelf &shelf = interior.shelves[r];
				if (&shelf != own && !shelf.slots.empty() && !own->sprites.empty() && shelf.sprites == own->sprites
				    && rowItems[r].size() < rowCapacity(r))
					return r;
			}
			std::optional<size_t> best;
			for (size_t r = 0; r < numRows; r++) {
				const TownShelf &shelf = interior.shelves[r];
				if ((shelf.slots.empty() || shelf.category == ShelfCategory::Premium) && !shelf.squares.empty() && rowItems[r].size() < rowCapacity(r)
				    && (!best.has_value() || rowItems[r].size() < rowItems[*best].size()))
					best = r;
			}
			return best;
		};
		for (const AssignedEntry &entry : overflowBasic) {
			std::optional<size_t> target = overflowFor(entry);
			if (!target.has_value())
				target = findLeastLoadedRow(/*wantPremium=*/false, /*requireSpare=*/true);
			if (!target.has_value())
				target = findLeastLoadedRow(/*wantPremium=*/false, /*requireSpare=*/false);
			if (!target.has_value())
				target = findLeastLoadedRow(/*wantPremium=*/true, /*requireSpare=*/false);
			if (target.has_value())
				rowItems[*target].push_back(entry);
		}

		// 4. Overflow any excess premium items onto least-loaded premium row (or any row) so zero items are dropped.
		for (const AssignedEntry &entry : overflowPremium) {
			std::optional<size_t> target = findLeastLoadedRow(/*wantPremium=*/true, /*requireSpare=*/false);
			if (!target.has_value())
				target = findLeastLoadedRow(/*wantPremium=*/false, /*requireSpare=*/false);
			if (target.has_value())
				rowItems[*target].push_back(entry);
		}
	}

	// 5. Distribute each row's items evenly across its squares with isometric axis-aligned offsets.
	for (size_t r = 0; r < numRows; r++) {
		const TownShelf &shelf = interior.shelves[r];
		const auto &entries = rowItems[r];
		if (shelf.squares.empty() || entries.empty())
			continue;
		const auto drawTileOf = [&shelf](Point square) {
			return shelf.draw == ShelfDraw::Front ? square + Displacement { 0, 1 } : square;
		};
		if (!shelf.slots.empty()) {
			// one item per fixed place on the furniture, in the slots' order (more items than slots: the extra ones lean on the first ones)
			const size_t numSlots = shelf.slots.size();
			for (size_t k = 0; k < entries.size(); k++) {
				const TownShelfSlot &slot = shelf.slots[k % numSlots];
				const int16_t extra = static_cast<int16_t>(4 * (k / numSlots));
				result.push_back(ShelfDisplayItem {
				    slot.square,
				    static_cast<int16_t>(slot.offsetX - extra),
				    static_cast<int16_t>(shelf.offsetY + slot.offsetY - extra / 2),
				    entries[k].isPremium,
				    entries[k].itemIndex,
				    entries[k].category,
				    entries[k].vendor,
				    shelf.draw,
				    drawTileOf(slot.square),
				    shelf.sprites,
				});
			}
			continue;
		}
		const bool northSouthAxis = shelf.category == ShelfCategory::Premium
		    || (shelf.squares.size() >= 2 && shelf.squares[0].x == shelf.squares[1].x);
		const size_t numSquares = shelf.squares.size();
		const size_t total = entries.size();
		size_t cursor = 0;
		for (size_t s = 0; s < numSquares && cursor < total; s++) {
			const size_t count = (total / numSquares) + (s < (total % numSquares) ? 1 : 0);
			for (size_t k = 0; k < count && cursor < total; k++, cursor++) {
				auto [dx, dy] = ShelfSlotOffset(k, count, northSouthAxis);
				dx = static_cast<int16_t>(std::lround(dx * shelf.spread));
				dy = static_cast<int16_t>(std::lround(dy * shelf.spread));
				result.push_back(ShelfDisplayItem {
				    shelf.squares[s],
				    dx,
				    static_cast<int16_t>(shelf.offsetY + dy),
				    entries[cursor].isPremium,
				    entries[cursor].itemIndex,
				    entries[cursor].category,
				    entries[cursor].vendor,
				    shelf.draw,
				    drawTileOf(shelf.squares[s]),
				    shelf.sprites,
				});
			}
		}
	}

	return result;
}

const Item *GetShelfItem(ShelfVendor vendor, int itemIndex)
{
	if (itemIndex < 0)
		return nullptr;
	const size_t idx = static_cast<size_t>(itemIndex);
	switch (vendor) {
	case ShelfVendor::SmithPremium:
		if (idx >= PremiumItems.size() || PremiumItems[idx].isEmpty())
			return nullptr;
		return &PremiumItems[idx];
	case ShelfVendor::Healer:
		if (idx >= HealerItems.size() || HealerItems[idx].isEmpty())
			return nullptr;
		return &HealerItems[idx];
	case ShelfVendor::Smith:
	default:
		if (idx >= SmithItems.size() || SmithItems[idx].isEmpty())
			return nullptr;
		return &SmithItems[idx];
	}
}

const Item *GetShelfItem(bool isPremium, int itemIndex)
{
	return GetShelfItem(isPremium ? ShelfVendor::SmithPremium : ShelfVendor::Smith, itemIndex);
}

void ClearTownShelfState()
{
	FrameShelfItems.clear();
	RenderedShelfItems.clear();
	HoveredShelfItem.reset();
	FrameTownLedgers.clear();
	RenderedTownLedgers.clear();
	HoveredTownLedger.reset();
}

void BeginTownShelfFrame()
{
	FrameShelfItems.clear();
	RenderedShelfItems.clear();
	FrameTownLedgers.clear();
	RenderedTownLedgers.clear();
	if (leveltype != DTYPE_TOWN || Interiors.empty()) {
		HoveredShelfItem.reset();
		HoveredTownLedger.reset();
		return;
	}
	for (size_t i = 0; i < Interiors.size(); i++) {
		if (TownInteriorOpenness(static_cast<int>(i)) <= 0.F)
			continue;
		if (!Interiors[i].shelves.empty()) {
			std::vector<ShelfDisplayItem> items = BuildShelfDisplayItems(Interiors[i]);
			FrameShelfItems.insert(FrameShelfItems.end(), items.begin(), items.end());
		}
		if (!Interiors[i].ledgers.empty()) {
			FrameTownLedgers.insert(FrameTownLedgers.end(), Interiors[i].ledgers.begin(), Interiors[i].ledgers.end());
		}
	}
	if (FrameShelfItems.empty())
		HoveredShelfItem.reset();
	if (FrameTownLedgers.empty())
		HoveredTownLedger.reset();
}

const std::vector<ShelfDisplayItem> &GetFrameShelfItems()
{
	return FrameShelfItems;
}

void RecordRenderedShelfItem(const Rectangle &screenBounds, bool isPremium, int itemIndex, ShelfCategory category, ShelfVendor vendor)
{
	const ShelfVendor resolved = (vendor == ShelfVendor::Smith && isPremium) ? ShelfVendor::SmithPremium : vendor;
	RenderedShelfItems.push_back({ screenBounds, isPremium, itemIndex, category, resolved });
}

std::optional<RenderedShelfItem> HitTestShelfItem(Point screenPos)
{
	for (auto it = RenderedShelfItems.rbegin(); it != RenderedShelfItems.rend(); ++it) {
		if (it->bounds.contains(screenPos))
			return *it;
	}
	return std::nullopt;
}

void UpdateHoveredShelfItem(Point screenPos)
{
	HoveredShelfItem = HitTestShelfItem(screenPos);
}

void ClearHoveredShelfItem()
{
	HoveredShelfItem.reset();
}

const std::optional<RenderedShelfItem> &GetHoveredShelfItem()
{
	return HoveredShelfItem;
}

bool IsShelfItemHovered(ShelfVendor vendor, int itemIndex)
{
	return HoveredShelfItem.has_value()
	    && HoveredShelfItem->vendor == vendor
	    && HoveredShelfItem->itemIndex == itemIndex;
}

bool IsShelfItemHovered(bool isPremium, int itemIndex)
{
	return IsShelfItemHovered(isPremium ? ShelfVendor::SmithPremium : ShelfVendor::Smith, itemIndex);
}

ShelfTooltipData BuildShelfTooltipData(const Item &item)
{
	ShelfTooltipData data;
	data.title = std::string(item.getName());
	data.titleColor = item.getTextColor();
	data.price = item._iIdentified ? item._iIvalue : item._ivalue;
	data.canAfford = MyPlayer != nullptr && PlayerCanAfford(data.price);

	// Primary weapon/armor + durability line
	if (item._itype != ItemType::Misc) {
		std::string statLine;
		if (item._iClass == ICLASS_WEAPON)
			statLine = FormatRuntime(_("Damage: {:d}-{:d}"), item._iMinDam, item._iMaxDam);
		else if (item._iClass == ICLASS_ARMOR)
			statLine = FormatRuntime(_("Armor: {:d}"), item._iAC);

		if (item._iMaxDur != DUR_INDESTRUCTIBLE && item._iMaxDur != 0) {
			if (!statLine.empty())
				statLine.append("  ");
			statLine.append(FormatRuntime(_("Dur: {:d}/{:d}"), item._iDurability, item._iMaxDur));
		} else if (item._iClass == ICLASS_WEAPON || item._iClass == ICLASS_ARMOR) {
			if (!statLine.empty())
				statLine.append("  ");
			statLine.append(_("Indestructible"));
		}
		if (!statLine.empty())
			data.lines.push_back({ std::move(statLine), UiFlags::ColorWhite });
	}

	// Requirements line
	if (item._iMinStr != 0 || item._iMinMag != 0 || item._iMinDex != 0) {
		std::string reqLine(_("Required:"));
		if (item._iMinStr != 0)
			reqLine.append(FormatRuntime(_(" {:d} Str"), item._iMinStr));
		if (item._iMinMag != 0)
			reqLine.append(FormatRuntime(_(" {:d} Mag"), item._iMinMag));
		if (item._iMinDex != 0)
			reqLine.append(FormatRuntime(_(" {:d} Dex"), item._iMinDex));
		const bool canUse = MyPlayer == nullptr || MyPlayer->CanUseItem(item);
		data.lines.push_back({ std::move(reqLine), canUse ? UiFlags::ColorWhite : UiFlags::ColorRed });
	}

	// Magic prefix / suffix lines
	if (item._iIdentified) {
		if (item._iMagical != ITEM_QUALITY_UNIQUE && item._iPrePower != -1) {
			std::string power(PrintItemPower(item._iPrePower, item));
			if (!power.empty())
				data.lines.push_back({ std::move(power), UiFlags::ColorBlue });
		}
		if (item._iSufPower != -1) {
			std::string power(PrintItemPower(item._iSufPower, item));
			if (!power.empty())
				data.lines.push_back({ std::move(power), UiFlags::ColorBlue });
		}
	}

	// Staff charges
	if (item._iMiscId == IMISC_STAFF && item._iMaxCharges != 0) {
		data.lines.push_back({ FormatRuntime(_("Charges: {:d}/{:d}"), item._iCharges, item._iMaxCharges), UiFlags::ColorWhite });
	}

	return data;
}

const std::vector<TownLedger> &GetFrameTownLedgers()
{
	return FrameTownLedgers;
}

void RecordRenderedTownLedger(const Rectangle &screenBounds, const TownLedger &config)
{
	RenderedTownLedgers.push_back({ screenBounds, config });
}

std::optional<RenderedTownLedger> HitTestTownLedger(Point screenPos)
{
	for (auto it = RenderedTownLedgers.rbegin(); it != RenderedTownLedgers.rend(); ++it) {
		if (it->bounds.contains(screenPos))
			return *it;
	}
	return std::nullopt;
}

void UpdateHoveredTownLedger(Point screenPos)
{
	HoveredTownLedger = HitTestTownLedger(screenPos);
}

void ClearHoveredTownLedger()
{
	HoveredTownLedger.reset();
}

const std::optional<RenderedTownLedger> &GetHoveredTownLedger()
{
	return HoveredTownLedger;
}

bool IsTownLedgerHovered(Point square, bool isPremium)
{
	return HoveredTownLedger.has_value()
	    && HoveredTownLedger->config.square == square
	    && HoveredTownLedger->config.isPremium == isPremium;
}

} // namespace devilution
