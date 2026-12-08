#include "levels/tile_properties.hpp"

#include <cstring>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "control/control.hpp"
#include "cursor.h"
#include "levels/dun_tile.hpp"
#include "levels/dun_tile_data.hpp"
#include "levels/gendung.h"
#include "levels/trigs.h"
#include "missiles.h"
#include "objects.h"
#include "quests.h"
#include "tables/objdat.h"

namespace devilution {
namespace {

TEST(TilePropertiesTest, Solid)
{
	dPiece[5][5] = 0;
	SOLData[0] = TileProperties::Solid;
	EXPECT_TRUE(IsTileSolid({ 5, 5 })) << "Solid in-bounds tiles are solid";
	EXPECT_FALSE(IsTileNotSolid({ 5, 5 })) << "IsTileNotSolid returns the inverse of IsTileSolid for in-bounds tiles";

	dPiece[6][6] = 1;
	SOLData[1] = TileProperties::None;
	EXPECT_FALSE(IsTileSolid({ 6, 6 })) << "Non-solid in-bounds tiles are not solid";
	EXPECT_TRUE(IsTileNotSolid({ 6, 6 })) << "IsTileNotSolid returns the inverse of IsTileSolid for in-bounds tiles";

	EXPECT_FALSE(IsTileSolid({ -1, 1 })) << "Out of bounds tiles are not solid"; // this reads out of bounds in the current code and may fail unexpectedly
	EXPECT_FALSE(IsTileNotSolid({ -1, 1 })) << "Out of bounds tiles are also not not solid";
}

TEST(TilePropertiesTest, Walkable)
{
	dPiece[5][5] = 0;
	SOLData[0] = TileProperties::Solid; // Doing this manually to save running through the code in gendung.cpp
	EXPECT_FALSE(IsTileWalkable({ 5, 5 })) << "Tile which is marked as solid should be considered blocked";
	EXPECT_FALSE(IsTileWalkable({ 5, 5 }, true)) << "Solid non-door tiles remain unwalkable when ignoring doors";

	SOLData[0] = TileProperties::None;
	EXPECT_TRUE(IsTileWalkable({ 5, 5 })) << "Non-solid tiles are walkable";
	EXPECT_TRUE(IsTileWalkable({ 5, 5 }, true)) << "Non-solid tiles remain walkable when ignoring doors";

	dObject[5][5] = 1;
	Objects[0]._oSolidFlag = true;
	EXPECT_FALSE(IsTileWalkable({ 5, 5 })) << "Tile occupied by a solid object is unwalkable";
	EXPECT_FALSE(IsTileWalkable({ 5, 5 }, true)) << "Tile occupied by a solid non-door object are unwalkable when ignoring doors";

	Objects[0]._otype = _object_id::OBJ_L1LDOOR;
	EXPECT_FALSE(IsTileWalkable({ 5, 5 })) << "Tile occupied by a door which is marked as solid should be considered blocked";
	EXPECT_TRUE(IsTileWalkable({ 5, 5 }, true)) << "Tile occupied by a door is considered walkable when ignoring doors";

	Objects[0]._oSolidFlag = false;
	EXPECT_TRUE(IsTileWalkable({ 5, 5 })) << "Tile occupied by an open door is walkable";
	EXPECT_TRUE(IsTileWalkable({ 5, 5 }, true)) << "Tile occupied by a door is considered walkable when ignoring doors";

	SOLData[0] = TileProperties::Solid;
	EXPECT_FALSE(IsTileWalkable({ 5, 5 })) << "Solid tiles occupied by an open door remain unwalkable";
	EXPECT_TRUE(IsTileWalkable({ 5, 5 }, true)) << "Solid tiles occupied by an open door become walkable when ignoring doors";
}

TEST(TilePropertiesTest, CanStepTest)
{
	dPiece[0][0] = 0;
	dPiece[0][1] = 0;
	dPiece[1][0] = 0;
	dPiece[1][1] = 0;
	SOLData[0] = TileProperties::None;
	EXPECT_TRUE(CanStep({ 0, 0 }, { 1, 1 })) << "A step in open space is free of solid pieces";
	EXPECT_TRUE(CanStep({ 1, 1 }, { 0, 0 })) << "A step in open space is free of solid pieces";
	EXPECT_TRUE(CanStep({ 1, 0 }, { 0, 1 })) << "A step in open space is free of solid pieces";
	EXPECT_TRUE(CanStep({ 0, 1 }, { 1, 0 })) << "A step in open space is free of solid pieces";

	SOLData[1] = TileProperties::Solid;
	dPiece[1][0] = 1;
	EXPECT_TRUE(CanStep({ 0, 1 }, { 1, 0 })) << "Can path to a destination which is solid";
	EXPECT_TRUE(CanStep({ 1, 0 }, { 0, 1 })) << "Can path from a starting position which is solid";
	EXPECT_TRUE(CanStep({ 0, 1 }, { 1, 1 })) << "Stepping in a cardinal direction ignores solid pieces";
	EXPECT_TRUE(CanStep({ 1, 0 }, { 1, 1 })) << "Stepping in a cardinal direction ignores solid pieces";
	EXPECT_TRUE(CanStep({ 0, 0 }, { 1, 0 })) << "Stepping in a cardinal direction ignores solid pieces";
	EXPECT_TRUE(CanStep({ 1, 1 }, { 1, 0 })) << "Stepping in a cardinal direction ignores solid pieces";

	EXPECT_FALSE(CanStep({ 0, 0 }, { 1, 1 })) << "Can't cut a solid corner";
	EXPECT_FALSE(CanStep({ 1, 1 }, { 0, 0 })) << "Can't cut a solid corner";
	dPiece[0][1] = 1;
	EXPECT_FALSE(CanStep({ 0, 0 }, { 1, 1 })) << "Can't walk through the boundary between two corners";
	EXPECT_FALSE(CanStep({ 1, 1 }, { 0, 0 })) << "Can't walk through the boundary between two corners";
	dPiece[1][0] = 0;
	EXPECT_FALSE(CanStep({ 0, 0 }, { 1, 1 })) << "Can't cut a solid corner";
	EXPECT_FALSE(CanStep({ 1, 1 }, { 0, 0 })) << "Can't cut a solid corner";
	dPiece[0][1] = 0;

	dPiece[0][0] = 1;
	EXPECT_FALSE(CanStep({ 1, 0 }, { 0, 1 })) << "Can't cut a solid corner";
	EXPECT_FALSE(CanStep({ 0, 1 }, { 1, 0 })) << "Can't cut a solid corner";
	dPiece[1][1] = 1;
	EXPECT_FALSE(CanStep({ 1, 0 }, { 0, 1 })) << "Can't walk through the boundary between two corners";
	EXPECT_FALSE(CanStep({ 0, 1 }, { 1, 0 })) << "Can't walk through the boundary between two corners";
	dPiece[0][0] = 0;
	EXPECT_FALSE(CanStep({ 1, 0 }, { 0, 1 })) << "Can't cut a solid corner";
	EXPECT_FALSE(CanStep({ 0, 1 }, { 1, 0 })) << "Can't cut a solid corner";
	dPiece[1][1] = 0;
}

TEST(TilePropertiesTest, HellTownWarpTilesAreNonSolid)
{
	const uint16_t l4TwarpSolidPieces[] = { 424, 426, 428, 429, 430, 431, 432, 433, 436, 437, 438, 439 };
	for (TileProperties &entry : SOLData) {
		entry = TileProperties::Solid | TileProperties::BlockMissile;
	}

	ApplyLevelSOLDataFixes(DTYPE_HELL);

	for (const uint16_t piece : l4TwarpSolidPieces) {
		EXPECT_EQ(SOLData[piece], TileProperties::None) << "L4TWARP 0-based piece " << piece << " must be non-solid";
	}
	EXPECT_EQ(SOLData[210], TileProperties::None);
	EXPECT_TRUE(HasAnyOf(SOLData[425], TileProperties::Solid)) << "Unrelated solid tiles must remain solid";
	EXPECT_TRUE(HasAnyOf(SOLData[440], TileProperties::Solid)) << "Unrelated solid tiles must remain solid";
}

TEST(TilePropertiesTest, HellTownWarpTriggerAndHoverList)
{
	std::memset(dPiece, 0, sizeof(dPiece));
	Quests[Q_BETRAYER]._qactive = QUEST_NOTAVAIL;
	currlevel = 13;
	setlevel = false;

	const Point center { 30, 30 };
	dPiece[center.x][center.y] = 428; // 0-based center tile of chalk circle
	dPiece[31][32] = 421;             // Old bone-arch trigger tile must no longer register

	InitL4Triggers();

	ASSERT_EQ(numtrigs, 1);
	EXPECT_EQ(trigs[0]._tmsg, WM_DIABTWARPUP);
	EXPECT_EQ(trigs[0]._tlvl, 0);
	EXPECT_EQ(trigs[0].position, center);

	// All 6 interior tiles of the chalk circle must resolve to the center trigger.
	const std::pair<uint16_t, Point> interiorTiles[] = {
		{ 428, { 30, 30 } },
		{ 429, { 31, 30 } },
		{ 430, { 30, 31 } },
		{ 431, { 31, 31 } },
		{ 433, { 29, 30 } },
		{ 438, { 30, 29 } },
	};
	for (const auto &[piece, pos] : interiorTiles) {
		dPiece[pos.x][pos.y] = piece;
		cursPosition = pos;
		EXPECT_TRUE(ForceL4Trig()) << "Piece " << piece << " should be in L4TWarpUpList";
		EXPECT_EQ(cursPosition, center);
	}

	// Old doorway tiles 420 and 421 should no longer trigger town warp hover.
	dPiece[30][32] = 420;
	cursPosition = { 30, 32 };
	EXPECT_FALSE(ForceL4Trig());
	cursPosition = { 31, 32 };
	EXPECT_FALSE(ForceL4Trig());
}

TEST(TilePropertiesTest, CheckRportalOnLevel13ShowsUpToTown)
{
	Missiles.clear();
	Missile portal {};
	portal._mitype = MissileID::RedPortal;
	portal.position.tile = { 30, 30 };
	Missiles.push_back(portal);

	currlevel = 13;
	setlevel = false;
	trigflag = false;
	InfoString = std::string_view {};
	cursPosition = { 30, 30 };
	CheckRportal();
	EXPECT_TRUE(trigflag);
	EXPECT_EQ(InfoString.str(), "Up to town");
	EXPECT_EQ(cursPosition, Point(30, 30));

	currlevel = 15;
	trigflag = false;
	InfoString = std::string_view {};
	cursPosition = { 30, 30 };
	CheckRportal();
	EXPECT_TRUE(trigflag);
	EXPECT_EQ(InfoString.str(), "Portal to\nThe Unholy Altar");

	Missiles.clear();
}

} // namespace
} // namespace devilution
