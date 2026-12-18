#include "levels/dun_tile_data.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <ankerl/unordered_dense.h>

#include "engine/assets.hpp"
#include "engine/clx_sprite.hpp"
#include "engine/load_file.hpp"
#include "engine/point.hpp"
#include "engine/render/hd.hpp"
#include "engine/world_tile.hpp"
#include "levels/dun_tile.hpp"
#include "levels/gendung_defs.hpp"
#include "levels/reencode_dun_cels.hpp"
#include "levels/town_data.h"
#include "utils/algorithm/container.hpp"
#include "utils/bitset2d.hpp"
#include "utils/endian_swap.hpp"
#include "utils/log.hpp"
#include "utils/status_macros.hpp"
#include "utils/str_cat.hpp"

namespace devilution {

uint8_t currlevel;
bool setlevel;

Bitset2d<DMAXX, DMAXY> DungeonMask;
uint8_t dungeon[DMAXX][DMAXY];
uint8_t pdungeon[DMAXX][DMAXY];
Bitset2d<DMAXX, DMAXY> Protected;
WorldTileRectangle SetPieceRoom;
WorldTileRectangle SetPiece;
OptionalOwnedClxSpriteList pSpecialCels;
std::unique_ptr<MegaTile[]> pMegaTiles;
std::unique_ptr<std::byte[]> pDungeonCels;
TileProperties SOLData[MAXTILES];
TileOverrides LevelTileOverrides;
WorldTilePosition dminPosition;
WorldTilePosition dmaxPosition;
dungeon_type leveltype;
_setlevels setlvlnum;
dungeon_type setlvltype;
Point ViewPosition;
uint_fast8_t MicroTileLen;
int8_t TransVal;
std::array<bool, 256> TransList;
uint16_t dPiece[MAXDUNX][MAXDUNY];
MICROS DPieceMicros[MAXTILES];
int8_t dTransVal[MAXDUNX][MAXDUNY];
uint8_t dLight[MAXDUNX][MAXDUNY];
uint8_t dPreLight[MAXDUNX][MAXDUNY];
DungeonFlag dFlags[MAXDUNX][MAXDUNY];
int8_t dPlayer[MAXDUNX][MAXDUNY];
int16_t dMonster[MAXDUNX][MAXDUNY];
int8_t dCorpse[MAXDUNX][MAXDUNY];
int8_t dObject[MAXDUNX][MAXDUNY];
int8_t dSpecial[MAXDUNX][MAXDUNY];
int themeCount;
THEME_LOC themeLoc[MAXTHEMES];
uint32_t DungeonSeeds[NUMLEVELS];
std::optional<uint32_t> LevelSeeds[NUMLEVELS];

namespace {

std::unique_ptr<uint16_t[]> LoadMinData(size_t &tileCount)
{
	switch (leveltype) {
	case DTYPE_TOWN: {
		const TownAssets &active = GetActiveTownConfigForTileLoad().assets;
		const TownAssets &tristram = GetTownRegistry().GetTown(TristramTownId).assets;
		LogVerbose("LoadMinData (town): {}", active.pieceMinPath);
		auto min = LoadTownAssetWithFallback(
		    active.pieceMinPath, tristram.pieceMinPath.c_str(), TownAssets::RetailPieceMin,
		    [&tileCount](const char *p) { return LoadFileInMemWithStatus<uint16_t>(p, &tileCount); });
		if (!min.has_value())
			app_fatal("LoadMinData");
		return AppendTownAddedMin(active, std::move(*min), tileCount); // (a mod's pieces after the town's own: TownAssets::added)
	}
	case DTYPE_CATHEDRAL:
		return LoadFileInMem<uint16_t>("levels\\l1data\\l1.min", &tileCount);
	case DTYPE_CATACOMBS:
		return LoadFileInMem<uint16_t>("levels\\l2data\\l2.min", &tileCount);
	case DTYPE_CAVES:
		return LoadFileInMem<uint16_t>("levels\\l3data\\l3.min", &tileCount);
	case DTYPE_HELL:
		return LoadFileInMem<uint16_t>("levels\\l4data\\l4.min", &tileCount);
	case DTYPE_NEST:
		return LoadFileInMem<uint16_t>("nlevels\\l6data\\l6.min", &tileCount);
	case DTYPE_CRYPT:
		return LoadFileInMem<uint16_t>("nlevels\\l5data\\l5.min", &tileCount);
	default:
		app_fatal("LoadMinData");
	}
}

/** The studio's name for the tileset LoadMinData loads (see pixel-hd-studio games/diablo/catalog.py). */
std::string HdTilesetName()
{
	switch (leveltype) {
	case DTYPE_TOWN: {
		// A town of a mod: its own name, or Tristram's while it uses Tristram's pieces, else "town<id>" (TownAssets::hdTileset)
		const TownConfig &town = GetActiveTownConfigForTileLoad();
		if (!town.assets.hdTileset.empty())
			return town.assets.hdTileset;
		if (town.townId != TristramTownId && town.assets.pieceMinPath != GetTownRegistry().GetTown(TristramTownId).assets.pieceMinPath)
			return StrCat("town", static_cast<int>(town.townId));
		return FindAsset("nlevels\\towndata\\town.min").ok() ? "hftown" : "town";
	}
	case DTYPE_CATHEDRAL: return "l1";
	case DTYPE_CATACOMBS: return "l2";
	case DTYPE_CAVES: return "l3";
	case DTYPE_HELL: return "l4";
	case DTYPE_CRYPT: return "l5";
	case DTYPE_NEST: return "l6";
	default: return "";
	}
}

} // namespace

void ApplyLevelSOLDataFixes(dungeon_type type)
{
	switch (type) {
	case DTYPE_CATHEDRAL:
		// Fix incorrectly marked arched tiles
		SOLData[9] |= TileProperties::BlockLight | TileProperties::BlockMissile;
		SOLData[15] |= TileProperties::BlockLight | TileProperties::BlockMissile;
		SOLData[16] |= TileProperties::BlockLight | TileProperties::BlockMissile;
		SOLData[20] |= TileProperties::BlockLight | TileProperties::BlockMissile;
		SOLData[21] |= TileProperties::BlockLight | TileProperties::BlockMissile;
		SOLData[27] |= TileProperties::BlockMissile;
		SOLData[28] |= TileProperties::BlockMissile;
		SOLData[51] |= TileProperties::BlockLight | TileProperties::BlockMissile;
		SOLData[56] |= TileProperties::BlockLight | TileProperties::BlockMissile;
		SOLData[58] |= TileProperties::BlockLight | TileProperties::BlockMissile;
		SOLData[61] |= TileProperties::BlockLight | TileProperties::BlockMissile;
		SOLData[63] |= TileProperties::BlockLight | TileProperties::BlockMissile;
		SOLData[65] |= TileProperties::BlockLight | TileProperties::BlockMissile;
		SOLData[72] |= TileProperties::BlockLight | TileProperties::BlockMissile;
		SOLData[208] |= TileProperties::BlockLight | TileProperties::BlockMissile;
		SOLData[247] |= TileProperties::BlockLight | TileProperties::BlockMissile;
		SOLData[253] |= TileProperties::BlockLight | TileProperties::BlockMissile;
		SOLData[257] |= TileProperties::BlockLight | TileProperties::BlockMissile;
		SOLData[323] |= TileProperties::BlockLight | TileProperties::BlockMissile;
		SOLData[403] |= TileProperties::BlockLight;
		// Fix incorrectly marked pillar tile
		SOLData[24] |= TileProperties::BlockLight;
		// Fix incorrectly marked wall tile
		SOLData[450] |= TileProperties::BlockLight | TileProperties::BlockMissile;
		break;
	case DTYPE_CAVES:
		// The graphics for tile 48 sub-tile 171 frame 461 are partly incorrect, as they
		// have a few pixels that should belong to the solid tile 49 instead.
		// Marks the sub-tile as "BlockMissile" to avoid treating it as a floor during rendering.
		SOLData[170] |= TileProperties::BlockMissile;
		// Fence sub-tiles 481 and 487 are substitutes for solid sub-tiles 473 and 479
		// but are not marked as solid.
		SOLData[481] |= TileProperties::Solid;
		SOLData[487] |= TileProperties::Solid;
		break;
	case DTYPE_HELL:
		SOLData[210] = TileProperties::None; // Tile is incorrectly marked as being solid
		// HD Hell town warp (L4TWARP) replaces the old solid bone arch with an open chalk ritual circle.
		// Clear Solid/BlockMissile on the 12 formerly solid 0-based L4TWARP pieces (1-based: 425, 427, 429-434, 437-440).
		for (const uint16_t piece : { 424, 426, 428, 429, 430, 431, 432, 433, 436, 437, 438, 439 }) {
			SOLData[piece] = TileProperties::None;
		}
		break;
	case DTYPE_CRYPT:
		SOLData[142] = TileProperties::None; // Tile is incorrectly marked as being solid
		break;
	default:
		break;
	}
}

void ClearTileOverrides()
{
	LevelTileOverrides.active = false;
	memset(LevelTileOverrides.mask, 0, sizeof(LevelTileOverrides.mask));
	memset(LevelTileOverrides.value, 0, sizeof(LevelTileOverrides.value));
	memset(LevelTileOverrides.edgeWalls, 0, sizeof(LevelTileOverrides.edgeWalls));
}

void SetTileOverride(Point position, TileProperties mask, TileProperties value)
{
	if (!InDungeonBounds(position))
		return;
	TileProperties &m = LevelTileOverrides.mask[position.x][position.y];
	TileProperties &v = LevelTileOverrides.value[position.x][position.y];
	m |= mask;
	v = (v & ~mask) | (value & mask);
	LevelTileOverrides.active = true;
}

void AddEdgeWall(Point from, Point to)
{
	if (from.x != to.x && from.y != to.y)
		return;
	LevelTileOverrides.active = true;
	if (from.y == to.y) {
		// a horizontal line y: between the squares (x, y - 1) and (x, y)
		for (int x = std::min(from.x, to.x); x < std::max(from.x, to.x); x++) {
			if (InDungeonBounds({ x, from.y }))
				LevelTileOverrides.edgeWalls[x][from.y] |= EdgeWallNorth;
		}
	} else {
		// a vertical line x: between the squares (x - 1, y) and (x, y)
		for (int y = std::min(from.y, to.y); y < std::max(from.y, to.y); y++) {
			if (InDungeonBounds({ from.x, y }))
				LevelTileOverrides.edgeWalls[from.x][y] |= EdgeWallWest;
		}
	}
}

namespace {

/** Whether a wall stands between two squares side by side (4 directions). */
bool EdgeWallBetween(Point a, Point b)
{
	if (a.x == b.x) {
		const Point lower { a.x, std::max(a.y, b.y) };
		return InDungeonBounds(lower) && (LevelTileOverrides.edgeWalls[lower.x][lower.y] & EdgeWallNorth) != 0;
	}
	const Point right { std::max(a.x, b.x), a.y };
	return InDungeonBounds(right) && (LevelTileOverrides.edgeWalls[right.x][right.y] & EdgeWallWest) != 0;
}

} // namespace

bool StepCrossesEdgeWall(Point from, Point to)
{
	if (!LevelTileOverrides.active)
		return false;
	const int dx = to.x - from.x;
	const int dy = to.y - from.y;
	if (dx == 0 || dy == 0)
		return EdgeWallBetween(from, to);
	// a diagonal step passes the corner the four squares share: no wall may touch it from any side
	const Point viaX { to.x, from.y };
	const Point viaY { from.x, to.y };
	return EdgeWallBetween(from, viaX) || EdgeWallBetween(viaX, to) || EdgeWallBetween(from, viaY) || EdgeWallBetween(viaY, to);
}

std::expected<void, std::string> LoadLevelSOLData()
{
	ClearTileOverrides(); // (a level's own pieces alone; a town puts its overrides back as it builds its map)
	switch (leveltype) {
	case DTYPE_TOWN: {
		const TownAssets &active = GetActiveTownConfigForTileLoad().assets;
		const TownAssets &tristram = GetTownRegistry().GetTown(TristramTownId).assets;
		LogVerbose("LoadLevelSOLData (town): {}", active.solPath);
		RETURN_IF_ERROR(LoadTownAssetWithFallback(
		    active.solPath, tristram.solPath.c_str(), TownAssets::RetailSol,
		    [](const char *p) { return LoadIntegralFileInMemWithStatus(p, SOLData); }));
		break;
	}
	case DTYPE_CATHEDRAL:
		RETURN_IF_ERROR(LoadIntegralFileInMemWithStatus("levels\\l1data\\l1.sol", SOLData));
		break;
	case DTYPE_CATACOMBS:
		RETURN_IF_ERROR(LoadIntegralFileInMemWithStatus("levels\\l2data\\l2.sol", SOLData));
		break;
	case DTYPE_CAVES:
		RETURN_IF_ERROR(LoadIntegralFileInMemWithStatus("levels\\l3data\\l3.sol", SOLData));
		break;
	case DTYPE_HELL:
		RETURN_IF_ERROR(LoadIntegralFileInMemWithStatus("levels\\l4data\\l4.sol", SOLData));
		break;
	case DTYPE_NEST:
		RETURN_IF_ERROR(LoadIntegralFileInMemWithStatus("nlevels\\l6data\\l6.sol", SOLData));
		break;
	case DTYPE_CRYPT:
		RETURN_IF_ERROR(LoadIntegralFileInMemWithStatus("nlevels\\l5data\\l5.sol", SOLData));
		break;
	default:
		return std::unexpected("LoadLevelSOLData");
	}
	ApplyLevelSOLDataFixes(leveltype);
	return {};
}

// ---- Added pieces (TownAssets::added): a mod's pieces after the town's own ----

namespace {

/** The loaded town's megatiles (its own and the added ones): a sector's megatile beyond them is left out. */
size_t TownMegaTiles = SIZE_MAX;
/** Whether the loaded town's added pieces are in (TownAssets::added, AppendTownAddedTiles), and the frame number its added .min counts from. */
bool TownAddedLoaded = false;
uint32_t TownAddedFrameBase = 0;

uint32_t ReadLE32(const std::byte *p)
{
	return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

void WriteLE32At(std::byte *p, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		p[i] = static_cast<std::byte>((v >> (8 * i)) & 0xFF);
}

} // namespace

void AppendTownAddedTiles(const TownAssets &assets, std::unique_ptr<std::byte[]> &cels, std::unique_ptr<MegaTile[]> &megaTiles, size_t megaTileCount)
{
	TownMegaTiles = megaTileCount;
	TownAddedLoaded = false;
	if (!assets.added.has_value() || cels == nullptr || megaTiles == nullptr)
		return;
	const TownAssets::Added &added = *assets.added;
	// the town's own tiles must be the ones the mod counted on (Diablo's Tristram, not a Hellfire one)
	size_t minWords = 0;
	const TownAssets &tristram = GetTownRegistry().GetTown(TristramTownId).assets;
	auto baseMin = LoadTownAssetWithFallback(assets.pieceMinPath, tristram.pieceMinPath.c_str(), TownAssets::RetailPieceMin,
	    [&minWords](const char *p) { return LoadFileInMemWithStatus<uint16_t>(p, &minWords); });
	const size_t basePieces = minWords / 16;
	if (!baseMin.has_value() || basePieces != added.firstPiece || megaTileCount != added.firstMegaTile) {
		LogError("towns: the town's tileset has {} pieces and {} megatiles, the added pieces count on {} and {}: not added", basePieces,
		    megaTileCount, added.firstPiece, added.firstMegaTile);
		return;
	}
	size_t addedCelSize = 0, addedTiles = 0, addedSol = 0;
	auto addedCel = LoadFileInMemWithStatus(added.celPath.c_str(), &addedCelSize);
	auto addedTil = LoadFileInMemWithStatus<MegaTile>(added.tilPath.c_str(), &addedTiles);
	auto addedSols = LoadFileInMemWithStatus<uint8_t>(added.solPath.c_str(), &addedSol);
	if (!addedCel.has_value() || !addedTil.has_value() || !addedSols.has_value() || addedCelSize < 8) {
		LogError("towns: cannot read the added pieces ({}, {}, {})", added.celPath, added.tilPath, added.solPath);
		return;
	}
	const std::byte *base = cels.get();
	const std::byte *more = addedCel->get();
	const uint32_t n0 = ReadLE32(base), n1 = ReadLE32(more);
	if (static_cast<size_t>(n0) + n1 >= 8192 || basePieces + addedSol > MAXTILES || addedCelSize < 4 + 4 * (static_cast<size_t>(n1) + 1)) {
		LogError("towns: too many added frames ({} + {}) or pieces ({} + {})", n0, n1, basePieces, addedSol);
		return;
	}
	const uint32_t baseBegin = ReadLE32(base + 4), baseEnd = ReadLE32(base + 4 + 4 * n0);
	const uint32_t moreBegin = ReadLE32(more + 4), moreEnd = ReadLE32(more + 4 + 4 * n1);
	const uint32_t n = n0 + n1;
	const uint32_t header = 4 + 4 * (n + 1);
	const size_t size = header + (baseEnd - baseBegin) + (moreEnd - moreBegin);
	std::unique_ptr<std::byte[]> out { new std::byte[size] };
	WriteLE32At(out.get(), n);
	for (uint32_t i = 0; i <= n0; i++)
		WriteLE32At(out.get() + 4 + 4 * i, ReadLE32(base + 4 + 4 * i) - baseBegin + header);
	const uint32_t moreAt = header + (baseEnd - baseBegin);
	for (uint32_t i = 1; i <= n1; i++)
		WriteLE32At(out.get() + 4 + 4 * (n0 + i), ReadLE32(more + 4 + 4 * i) - moreBegin + moreAt);
	memcpy(out.get() + header, base + baseBegin, baseEnd - baseBegin);
	memcpy(out.get() + moreAt, more + moreBegin, moreEnd - moreBegin);
	cels = std::move(out);

	std::unique_ptr<MegaTile[]> tiles { new MegaTile[megaTileCount + addedTiles] };
	std::copy_n(megaTiles.get(), megaTileCount, tiles.get());
	std::copy_n(addedTil->get(), addedTiles, tiles.get() + megaTileCount);
	megaTiles = std::move(tiles);
	TownMegaTiles = megaTileCount + addedTiles;

	for (size_t i = 0; i < addedSol; i++)
		SOLData[basePieces + i] = static_cast<TileProperties>((*addedSols)[i]);
	TownAddedFrameBase = n0;
	TownAddedLoaded = true;
	LogVerbose("towns: {} pieces, {} frames and {} megatiles added", addedSol, n1, addedTiles);
}

std::unique_ptr<uint16_t[]> AppendTownAddedMin(const TownAssets &assets, std::unique_ptr<uint16_t[]> min, size_t &words)
{
	if (!TownAddedLoaded || !assets.added.has_value() || words != static_cast<size_t>(assets.added->firstPiece) * 16)
		return min;
	size_t addedWords = 0;
	auto added = LoadFileInMemWithStatus<uint16_t>(assets.added->minPath.c_str(), &addedWords);
	if (!added.has_value()) {
		LogError("towns: cannot read the added pieces' {}", assets.added->minPath);
		return min;
	}
	std::unique_ptr<uint16_t[]> out { new uint16_t[words + addedWords] };
	std::copy_n(min.get(), words, out.get());
	for (size_t i = 0; i < addedWords; i++) {
		LevelCelBlock block { Swap16LE((*added)[i]) };
		if (block.hasValue())
			block.setFrame(static_cast<uint16_t>(block.frame() + TownAddedFrameBase));
		out[words + i] = Swap16LE(block.data);
	}
	words += addedWords;
	return out;
}

bool AreTownAddedTilesLoaded()
{
	return TownAddedLoaded;
}

size_t TownMegaTileCount()
{
	return TownMegaTiles;
}

void SetDungeonMicros(std::unique_ptr<std::byte[]> &dungeonCels, uint_fast8_t &microTileLen)
{
	// Clear the DPieceMicros array so if other towns have less tiles, they don't break with segfault
	std::memset(DPieceMicros, 0, sizeof(DPieceMicros));

	microTileLen = 10;
	size_t blocks = 10;

	if (leveltype == DTYPE_TOWN) {
		microTileLen = GetActiveTownConfigForTileLoad().assets.microTileLen;
		blocks = microTileLen;
	} else if (leveltype == DTYPE_HELL) {
		microTileLen = 12;
		blocks = 16;
	}

	size_t tileCount;
	const std::unique_ptr<uint16_t[]> levelPieces = LoadMinData(tileCount);
	hd::SetTileset(HdTilesetName(), microTileLen / 2);

	const size_t pieceCount = tileCount / blocks;
	if (pieceCount > MAXTILES) {
		LogWarn("Tileset has {} level pieces but the engine supports at most {}; extra pieces will be ignored.",
		    pieceCount, MAXTILES);
	}
	ankerl::unordered_dense::map<uint16_t, DunFrameInfo> frameToTypeMap;
	frameToTypeMap.reserve(4096);
	for (size_t levelPieceId = 0; levelPieceId < std::min(pieceCount, static_cast<size_t>(MAXTILES)); levelPieceId++) {
		uint16_t *pieces = &levelPieces[blocks * levelPieceId];
		for (uint32_t block = 0; block < blocks; block++) {
			const LevelCelBlock levelCelBlock { Swap16LE(pieces[blocks - 2 + (block & 1) - (block & 0xE)]) };
			DPieceMicros[levelPieceId].mt[block] = levelCelBlock;
			if (levelCelBlock.hasValue()) {
				if (const auto it = frameToTypeMap.find(levelCelBlock.frame()); it == frameToTypeMap.end()) {
					frameToTypeMap.emplace_hint(it, levelCelBlock.frame(),
					    DunFrameInfo { static_cast<uint8_t>(block), levelCelBlock.type(), SOLData[levelPieceId] });
				}
			}
		}
	}
	std::vector<std::pair<uint16_t, DunFrameInfo>> frameToTypeList = std::move(frameToTypeMap).extract();
	c_sort(frameToTypeList, [](const std::pair<uint16_t, DunFrameInfo> &a, const std::pair<uint16_t, DunFrameInfo> &b) {
		return a.first < b.first;
	});
	ReencodeDungeonCels(dungeonCels, frameToTypeList);

	std::vector<std::pair<uint16_t, uint16_t>> celBlockAdjustments = ComputeCelBlockAdjustments(frameToTypeList);
	if (celBlockAdjustments.size() == 0) return;
	for (size_t levelPieceId = 0; levelPieceId < std::min(pieceCount, static_cast<size_t>(MAXTILES)); levelPieceId++) {
		for (uint32_t block = 0; block < blocks; block++) {
			LevelCelBlock &levelCelBlock = DPieceMicros[levelPieceId].mt[block];
			const uint16_t frame = levelCelBlock.frame();
			const auto pair = std::make_pair(frame, frame);
			const auto it = std::upper_bound(celBlockAdjustments.begin(), celBlockAdjustments.end(), pair,
			    [](std::pair<uint16_t, uint16_t> p1, std::pair<uint16_t, uint16_t> p2) { return p1.first < p2.first; });
			if (it != celBlockAdjustments.end() && it->second != 0) {
				levelCelBlock.setFrame(frame - it->second);
			}
		}
	}
}

} // namespace devilution
