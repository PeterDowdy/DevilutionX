#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <ankerl/unordered_dense.h>

#include "engine/random.hpp"
#include "game_mode.hpp"
#include "levels/gendung.h"
#include "missiles.h"
#include "tables/monstdat.h"
#include "tables/playerdat.hpp"

using namespace devilution;
using ::testing::AllOf;
using ::testing::Gt;
using ::testing::Lt;
using ::testing::Pair;
using ::testing::UnorderedElementsAre;

void TestArrowRotatesUniformly(Missile &missile, int startingFrame, int leftFrame, int rightFrame)
{
	ankerl::unordered_dense::map<int, unsigned> observed {};
	for (auto i = 0; i < 100; i++) {
		missile._miAnimFrame = startingFrame;
		TestRotateBlockedMissile(missile);
		observed[missile._miAnimFrame]++;
	}

	EXPECT_THAT(observed, UnorderedElementsAre(Pair(leftFrame, AllOf(Gt(30U), Lt(70U))), Pair(rightFrame, AllOf(Gt(30U), Lt(70U))))) << "Arrows should rotate either direction roughly 50% of the time";
}

void TestAnimatedMissileRotatesUniformly(Missile &missile, int startingDir, int leftDir, int rightDir)
{
	ankerl::unordered_dense::map<int, unsigned> observed {};
	for (auto i = 0; i < 100; i++) {
		missile.setFrameGroupRaw(startingDir);
		TestRotateBlockedMissile(missile);
		observed[missile.getFrameGroupRaw()]++;
	}

	EXPECT_THAT(observed, UnorderedElementsAre(Pair(leftDir, AllOf(Gt(30U), Lt(70U))), Pair(rightDir, AllOf(Gt(30U), Lt(70U))))) << "Animated missiles should rotate either direction roughly 50% of the time";
}

TEST(Missiles, RotateBlockedMissileArrow)
{
	Players.resize(1);
	MyPlayerId = 0;
	MyPlayer = &Players[MyPlayerId];
	*MyPlayer = {};
	LoadMissileData();

	const devilution::Player &player = Players[0];
	// missile can be a copy or a reference, there's no nullptr check and the functions that use it don't expect the instance to be part of a global structure so it doesn't really matter for this use.
	Missile missile = *AddMissile({ 0, 0 }, { 0, 0 }, Direction::South, MissileID::Arrow, TARGET_MONSTERS, player, 0, 0);

	// Arrows have a hardcoded frame count and use 1-indexed sprites
	EXPECT_EQ(missile._miAnimFrame, 1);

	TestArrowRotatesUniformly(missile, 5, 4, 6);
	TestArrowRotatesUniformly(missile, 1, 16, 2);
	TestArrowRotatesUniformly(missile, 16, 15, 1);

	// All other missiles use the number of 0-indexed sprites defined in MissileSpriteData
	missile = *AddMissile({ 0, 0 }, { 0, 0 }, Direction::South, MissileID::Firebolt, TARGET_MONSTERS, player, 0, 0);
	EXPECT_EQ(missile.getFrameGroupRaw(), 0);
	TestAnimatedMissileRotatesUniformly(missile, 5, 4, 6);
	TestAnimatedMissileRotatesUniformly(missile, 0, 15, 1);
	TestAnimatedMissileRotatesUniformly(missile, 15, 14, 0);
}

TEST(Missiles, GetDirection8)
{
	EXPECT_EQ(Direction::South, GetDirection({ 0, 0 }, { 15, 15 }));
	EXPECT_EQ(Direction::SouthWest, GetDirection({ 0, 0 }, { 0, 15 }));
	EXPECT_EQ(Direction::South, GetDirection({ 0, 0 }, { 8, 15 }));
	EXPECT_EQ(Direction::South, GetDirection({ 0, 0 }, { 8, 8 }));
	EXPECT_EQ(Direction::South, GetDirection({ 0, 0 }, { 15, 8 }));
	EXPECT_EQ(Direction::South, GetDirection({ 0, 0 }, { 15, 7 }));
	EXPECT_EQ(Direction::South, GetDirection({ 0, 0 }, { 11, 7 }));
	EXPECT_EQ(Direction::South, GetDirection({ 0, 0 }, { 8, 11 }));
	EXPECT_EQ(Direction::North, GetDirection({ 15, 15 }, { 0, 0 }));
	EXPECT_EQ(Direction::NorthEast, GetDirection({ 0, 15 }, { 0, 0 }));
	EXPECT_EQ(Direction::North, GetDirection({ 8, 15 }, { 0, 0 }));
	EXPECT_EQ(Direction::North, GetDirection({ 8, 8 }, { 0, 0 }));
	EXPECT_EQ(Direction::North, GetDirection({ 15, 8 }, { 0, 0 }));
	EXPECT_EQ(Direction::North, GetDirection({ 15, 7 }, { 0, 0 }));
	EXPECT_EQ(Direction::North, GetDirection({ 11, 7 }, { 0, 0 }));
	EXPECT_EQ(Direction::North, GetDirection({ 8, 11 }, { 0, 0 }));
	EXPECT_EQ(Direction::East, GetDirection({ 0, 15 }, { 15, 0 }));
	EXPECT_EQ(Direction::SouthEast, GetDirection({ 0, 0 }, { 15, 0 }));
	EXPECT_EQ(Direction::East, GetDirection({ 0, 8 }, { 15, 0 }));
	EXPECT_EQ(Direction::East, GetDirection({ 0, 8 }, { 8, 0 }));
	EXPECT_EQ(Direction::East, GetDirection({ 0, 15 }, { 8, 0 }));
	EXPECT_EQ(Direction::East, GetDirection({ 0, 15 }, { 7, 0 }));
	EXPECT_EQ(Direction::East, GetDirection({ 0, 11 }, { 7, 0 }));
	EXPECT_EQ(Direction::East, GetDirection({ 0, 8 }, { 11, 0 }));

	EXPECT_EQ(Direction::South, GetDirection({ 1, 1 }, { 2, 2 }));
	EXPECT_EQ(Direction::SouthWest, GetDirection({ 1, 1 }, { 1, 2 }));
	EXPECT_EQ(Direction::West, GetDirection({ 1, 1 }, { 0, 2 }));
	EXPECT_EQ(Direction::NorthWest, GetDirection({ 1, 1 }, { 0, 1 }));
	EXPECT_EQ(Direction::North, GetDirection({ 1, 1 }, { 0, 0 }));
	EXPECT_EQ(Direction::NorthEast, GetDirection({ 1, 1 }, { 1, 0 }));
	EXPECT_EQ(Direction::East, GetDirection({ 1, 1 }, { 2, 0 }));
	EXPECT_EQ(Direction::SouthEast, GetDirection({ 1, 1 }, { 2, 1 }));

	EXPECT_EQ(Direction::SouthWest, GetDirection({ 0, 0 }, { 0, 0 })) << "GetDirection is expected to default to Direction::SouthWest when the points occupy the same tile";
}

TEST(Missiles, GetDirection16)
{
	EXPECT_EQ(Direction16::South, GetDirection16({ 0, 0 }, { 15, 15 }));
	EXPECT_EQ(Direction16::SouthWest, GetDirection16({ 0, 0 }, { 0, 15 }));
	EXPECT_EQ(Direction16::South_SouthWest, GetDirection16({ 0, 0 }, { 8, 15 }));
	EXPECT_EQ(Direction16::South, GetDirection16({ 0, 0 }, { 8, 8 }));
	EXPECT_EQ(Direction16::South_SouthEast, GetDirection16({ 0, 0 }, { 15, 8 }));
	EXPECT_EQ(Direction16::South_SouthEast, GetDirection16({ 0, 0 }, { 15, 7 }));
	EXPECT_EQ(Direction16::South_SouthEast, GetDirection16({ 0, 0 }, { 11, 7 }));
	EXPECT_EQ(Direction16::South, GetDirection16({ 0, 0 }, { 8, 11 }));
	EXPECT_EQ(Direction16::North, GetDirection16({ 15, 15 }, { 0, 0 }));
	EXPECT_EQ(Direction16::NorthEast, GetDirection16({ 0, 15 }, { 0, 0 }));
	EXPECT_EQ(Direction16::North_NorthEast, GetDirection16({ 8, 15 }, { 0, 0 }));
	EXPECT_EQ(Direction16::North, GetDirection16({ 8, 8 }, { 0, 0 }));
	EXPECT_EQ(Direction16::North_NorthWest, GetDirection16({ 15, 8 }, { 0, 0 }));
	EXPECT_EQ(Direction16::North_NorthWest, GetDirection16({ 15, 7 }, { 0, 0 }));
	EXPECT_EQ(Direction16::North_NorthWest, GetDirection16({ 11, 7 }, { 0, 0 }));
	EXPECT_EQ(Direction16::North, GetDirection16({ 8, 11 }, { 0, 0 }));
	EXPECT_EQ(Direction16::East, GetDirection16({ 0, 15 }, { 15, 0 }));
	EXPECT_EQ(Direction16::SouthEast, GetDirection16({ 0, 0 }, { 15, 0 }));
	EXPECT_EQ(Direction16::East_SouthEast, GetDirection16({ 0, 8 }, { 15, 0 }));
	EXPECT_EQ(Direction16::East, GetDirection16({ 0, 8 }, { 8, 0 }));
	EXPECT_EQ(Direction16::East_NorthEast, GetDirection16({ 0, 15 }, { 8, 0 }));
	EXPECT_EQ(Direction16::East_NorthEast, GetDirection16({ 0, 15 }, { 7, 0 }));
	EXPECT_EQ(Direction16::East_NorthEast, GetDirection16({ 0, 11 }, { 7, 0 }));
	EXPECT_EQ(Direction16::East, GetDirection16({ 0, 8 }, { 11, 0 }));

	EXPECT_EQ(Direction16::South, GetDirection16({ 2, 2 }, { 3, 3 }));
	EXPECT_EQ(Direction16::South_SouthWest, GetDirection16({ 2, 2 }, { 3, 4 }));
	EXPECT_EQ(Direction16::SouthWest, GetDirection16({ 2, 2 }, { 2, 4 }));
	EXPECT_EQ(Direction16::West_SouthWest, GetDirection16({ 2, 2 }, { 1, 4 }));
	EXPECT_EQ(Direction16::West, GetDirection16({ 2, 2 }, { 1, 3 }));
	EXPECT_EQ(Direction16::West_NorthWest, GetDirection16({ 2, 2 }, { 0, 3 }));
	EXPECT_EQ(Direction16::NorthWest, GetDirection16({ 2, 2 }, { 0, 2 }));
	EXPECT_EQ(Direction16::North_NorthWest, GetDirection16({ 2, 2 }, { 0, 1 }));
	EXPECT_EQ(Direction16::North, GetDirection16({ 2, 2 }, { 1, 1 }));
	EXPECT_EQ(Direction16::North_NorthEast, GetDirection16({ 2, 2 }, { 1, 0 }));
	EXPECT_EQ(Direction16::NorthEast, GetDirection16({ 2, 2 }, { 2, 0 }));
	EXPECT_EQ(Direction16::East_NorthEast, GetDirection16({ 2, 2 }, { 3, 0 }));
	EXPECT_EQ(Direction16::East, GetDirection16({ 2, 2 }, { 3, 1 }));
	EXPECT_EQ(Direction16::East_SouthEast, GetDirection16({ 2, 2 }, { 4, 1 }));
	EXPECT_EQ(Direction16::SouthEast, GetDirection16({ 2, 2 }, { 4, 2 }));
	EXPECT_EQ(Direction16::South_SouthEast, GetDirection16({ 2, 2 }, { 4, 3 }));

	EXPECT_EQ(Direction16::South_SouthWest, GetDirection16({ 0, 0 }, { 0, 0 })) << "GetDirection16 is expected to default to Direction16::South_SouthWest when the points occupy the same tile";
}

TEST(Missiles, AreaEffectClassification)
{
	// Non-area projectiles: arrows and single-target spells
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::Arrow));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::FireArrow));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::LightningArrow));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::SpectralArrow));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::LightningBow));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::ChargedBoltBow));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::HolyBoltBow));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::WeaponExplosion));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::Firebolt));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::HolyBolt));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::ChargedBolt));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::Lightning));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::LightningControl));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::ThinLightning));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::ThinLightningControl));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::ChainLightning));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::BoneSpirit));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::BloodStar));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::MagmaBall));
	EXPECT_FALSE(IsAreaEffectMissile(MissileID::Acid));

	// Area-effect spells
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::FireWall));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::FireWallControl));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::Fireball));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::FireballBow));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::FlashBottom));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::FlashTop));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::FlameWave));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::FlameWaveControl));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::Nova));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::NovaBall));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::Apocalypse));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::ApocalypseBoom));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::DiabloApocalypse));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::DiabloApocalypseBoom));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::Inferno));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::InfernoControl));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::Elemental));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::AcidPuddle));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::LightningWall));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::LightningWallControl));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::Immolation));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::RingOfFire));
	EXPECT_TRUE(IsAreaEffectMissile(MissileID::BigExplosion));
}

TEST(Missiles, FriendlyFireModes)
{
	Player caster {};
	caster.friendlyMode = true;

	sgGameInitInfo.bFriendlyFire = FriendlyFireOff;
	EXPECT_TRUE(IsFriendlyFireDisabledForMissile(caster, MissileID::Arrow));
	EXPECT_TRUE(IsFriendlyFireDisabledForMissile(caster, MissileID::Firebolt));
	EXPECT_TRUE(IsFriendlyFireDisabledForMissile(caster, MissileID::Fireball));
	EXPECT_TRUE(IsFriendlyFireDisabledForMissile(caster, MissileID::NovaBall));

	sgGameInitInfo.bFriendlyFire = FriendlyFireAll;
	EXPECT_FALSE(IsFriendlyFireDisabledForMissile(caster, MissileID::Arrow));
	EXPECT_FALSE(IsFriendlyFireDisabledForMissile(caster, MissileID::Firebolt));
	EXPECT_FALSE(IsFriendlyFireDisabledForMissile(caster, MissileID::Fireball));
	EXPECT_FALSE(IsFriendlyFireDisabledForMissile(caster, MissileID::NovaBall));

	sgGameInitInfo.bFriendlyFire = FriendlyFireAreaOnly;
	EXPECT_TRUE(IsFriendlyFireDisabledForMissile(caster, MissileID::Arrow));
	EXPECT_TRUE(IsFriendlyFireDisabledForMissile(caster, MissileID::Firebolt));
	EXPECT_TRUE(IsFriendlyFireDisabledForMissile(caster, MissileID::Lightning));
	EXPECT_TRUE(IsFriendlyFireDisabledForMissile(caster, MissileID::ChargedBolt));
	EXPECT_TRUE(IsFriendlyFireDisabledForMissile(caster, MissileID::BoneSpirit));
	EXPECT_FALSE(IsFriendlyFireDisabledForMissile(caster, MissileID::FireWall));
	EXPECT_FALSE(IsFriendlyFireDisabledForMissile(caster, MissileID::Fireball));
	EXPECT_FALSE(IsFriendlyFireDisabledForMissile(caster, MissileID::FlashBottom));
	EXPECT_FALSE(IsFriendlyFireDisabledForMissile(caster, MissileID::NovaBall));
	EXPECT_FALSE(IsFriendlyFireDisabledForMissile(caster, MissileID::FlameWave));
	EXPECT_FALSE(IsFriendlyFireDisabledForMissile(caster, MissileID::ApocalypseBoom));
	EXPECT_FALSE(IsFriendlyFireDisabledForMissile(caster, MissileID::Inferno));

	// When caster is in hostile (PvP) mode, friendly fire is never disabled
	caster.friendlyMode = false;
	EXPECT_FALSE(IsFriendlyFireDisabledForMissile(caster, MissileID::Arrow));
	EXPECT_FALSE(IsFriendlyFireDisabledForMissile(caster, MissileID::Firebolt));
	EXPECT_FALSE(IsFriendlyFireDisabledForMissile(caster, MissileID::Fireball));
}

TEST(Missiles, ApplyAllyPassThroughDamagePenalty)
{
	// 0 allies -> 100%
	EXPECT_EQ(ApplyAllyPassThroughDamagePenalty(6400, 0b0000), 6400);
	EXPECT_EQ(ApplyAllyPassThroughDamagePenalty(100, 0b0000), 100);

	// 1 ally -> x0.75
	EXPECT_EQ(ApplyAllyPassThroughDamagePenalty(6400, 0b0010), 4800);
	EXPECT_EQ(ApplyAllyPassThroughDamagePenalty(100, 0b0010), 75);

	// 2 allies -> x0.5625
	EXPECT_EQ(ApplyAllyPassThroughDamagePenalty(6400, 0b0110), 3600);
	EXPECT_EQ(ApplyAllyPassThroughDamagePenalty(100, 0b0110), 56);

	// 3 allies -> x0.421875
	EXPECT_EQ(ApplyAllyPassThroughDamagePenalty(6400, 0b1110), 2700);
	EXPECT_EQ(ApplyAllyPassThroughDamagePenalty(100, 0b1110), 42);

	// Minimum 1 for positive damage; 0 and negative unchanged
	EXPECT_EQ(ApplyAllyPassThroughDamagePenalty(1, 0b1111), 1);
	EXPECT_EQ(ApplyAllyPassThroughDamagePenalty(0, 0b1111), 0);
	EXPECT_EQ(ApplyAllyPassThroughDamagePenalty(-10, 0b0010), -10);
}

TEST(Missiles, AreaOnlyFriendlyFireAndPassThroughCollision)
{
	LoadMissileData();
	LoadPlayerDataFiles();
	LoadMonsterData();
	Players.resize(4);
	for (size_t i = 0; i < Players.size(); ++i) {
		Players[i] = {};
		Players[i].plractive = true;
		Players[i].friendlyMode = true;
		Players[i]._pHitPoints = 6400;
		Players[i]._pMaxHP = 6400;
		Players[i].setCharacterLevel(20);
		Players[i]._pDexterity = 100;
		Players[i]._pMagic = 100;
		Players[i].position.tile = { static_cast<uint8_t>(10 + i * 2), 10 };
	}
	MyPlayerId = 0;
	MyPlayer = &Players[0];

	memset(dMonster, 0, sizeof(dMonster));
	memset(dPlayer, 0, sizeof(dPlayer));
	memset(dPiece, 0, sizeof(dPiece));
	for (size_t i = 0; i < Players.size(); ++i) {
		const Point p = Players[i].position.tile;
		dPlayer[p.x][p.y] = static_cast<int8_t>(i + 1);
	}

	sgGameInitInfo.bFriendlyFire = FriendlyFireAreaOnly;
	sgGameInitInfo.bAllyPassThroughPenalty = 1;
	SetRndSeed(12345);

	// 1. Arrow passes through ally 1 multiple ticks: no hit, not consumed, ally bit set only once
	Missile arrow {};
	arrow._mitype = MissileID::Arrow;
	arrow._micaster = TARGET_MONSTERS;
	arrow._misource = 0;
	arrow.duration = 20;
	arrow.position.start = Players[0].position.tile;
	arrow.position.tile = Players[1].position.tile;

	TestCheckMissileCol(arrow, DamageType::Physical, 10, 10, false, Players[1].position.tile, false);
	TestCheckMissileCol(arrow, DamageType::Physical, 10, 10, false, Players[1].position.tile, false);
	EXPECT_FALSE(arrow._miHitFlag);
	EXPECT_EQ(arrow.duration, 20);
	EXPECT_EQ(Players[1]._pHitPoints, 6400);
	EXPECT_EQ(arrow.passedAlliesMask, static_cast<uint8_t>(1U << 1));
	EXPECT_EQ(ApplyAllyPassThroughDamagePenalty(6400, arrow.passedAlliesMask), 4800);

	// Passing through ally 2 and ally 3 accumulates bits multiplicatively
	TestCheckMissileCol(arrow, DamageType::Physical, 10, 10, false, Players[2].position.tile, false);
	EXPECT_EQ(arrow.passedAlliesMask, static_cast<uint8_t>((1U << 1) | (1U << 2)));
	EXPECT_EQ(ApplyAllyPassThroughDamagePenalty(6400, arrow.passedAlliesMask), 3600);

	TestCheckMissileCol(arrow, DamageType::Physical, 10, 10, false, Players[3].position.tile, false);
	EXPECT_EQ(arrow.passedAlliesMask, static_cast<uint8_t>((1U << 1) | (1U << 2) | (1U << 3)));
	EXPECT_EQ(ApplyAllyPassThroughDamagePenalty(6400, arrow.passedAlliesMask), 2700);

	// 2. Firebolt passes through ally 1 without hitting or stopping
	Missile firebolt {};
	firebolt._mitype = MissileID::Firebolt;
	firebolt._micaster = TARGET_MONSTERS;
	firebolt._misource = 0;
	firebolt.duration = 20;
	firebolt.position.start = Players[0].position.tile;
	firebolt.position.tile = Players[1].position.tile;

	TestCheckMissileCol(firebolt, DamageType::Fire, 20, 20, false, Players[1].position.tile, false);
	EXPECT_FALSE(firebolt._miHitFlag);
	EXPECT_EQ(firebolt.duration, 20);
	EXPECT_EQ(Players[1]._pHitPoints, 6400);
	EXPECT_EQ(firebolt.passedAlliesMask, static_cast<uint8_t>(1U << 1));

	// 3. Area spells (Fireball, NovaBall, FireWall) STILL hit friendly players in AreaOnly mode
	MyPlayerId = 1;
	MyPlayer = &Players[1];
	Players[1]._pFireResist = 1;
	Players[1]._pLghtResist = 1;
	auto expectAreaHitsAlly = [&](MissileID id, DamageType dmgType, mienemy_type casterType) {
		bool hitObserved = false;
		for (int attempt = 0; attempt < 20 && !hitObserved; ++attempt) {
			Missile area {};
			area._mitype = id;
			area._micaster = casterType;
			area._misource = 0;
			area.duration = 20;
			area.position.start = Players[0].position.tile;
			area.position.tile = Players[1].position.tile;
			TestCheckMissileCol(area, dmgType, 20, 20, false, Players[1].position.tile, true);
			if (area._miHitFlag)
				hitObserved = true;
		}
		EXPECT_TRUE(hitObserved) << "Area missile should still hit friendly player in AreaOnly mode";
	};

	expectAreaHitsAlly(MissileID::Fireball, DamageType::Fire, TARGET_MONSTERS);
	expectAreaHitsAlly(MissileID::NovaBall, DamageType::Lightning, TARGET_MONSTERS);
	expectAreaHitsAlly(MissileID::FireWall, DamageType::Fire, TARGET_BOTH);

	// 4. Verify monster hit damage respects bAllyPassThroughPenalty toggle (ON vs OFF)
	MyPlayerId = 0;
	MyPlayer = &Players[0];
	LevelMonsterTypes[0].type = MT_NZOMBIE;
	auto setupMonster = [&](Monster &mon, Point pos) {
		mon = {};
		mon.levelType = 0;
		mon.talkMsg = TEXT_NONE;
		mon.position.tile = pos;
		mon.hitPoints = 10000;
		mon.maxHitPoints = 10000;
		mon.mode = MonsterMode::Petrified; // guarantees 100% hit chance (hit = 0 < hper)
		dMonster[pos.x][pos.y] = 1;
	};

	const Point monPos { 20, 10 };

	// Toggle ON: 1 ally passed -> 75% of 100 HP (6400 -> 4800)
	setupMonster(Monsters[0], monPos);
	sgGameInitInfo.bAllyPassThroughPenalty = 1;
	Missile boltPenaltyOn {};
	boltPenaltyOn._mitype = MissileID::Firebolt;
	boltPenaltyOn._micaster = TARGET_MONSTERS;
	boltPenaltyOn._misource = 0;
	boltPenaltyOn.duration = 20;
	boltPenaltyOn.passedAlliesMask = static_cast<uint8_t>(1U << 1);
	TestCheckMissileCol(boltPenaltyOn, DamageType::Fire, 100, 100, false, monPos, false);
	EXPECT_TRUE(boltPenaltyOn._miHitFlag);
	EXPECT_EQ(Monsters[0].hitPoints, 10000 - 4800);

	// Toggle OFF: 1 ally passed -> 100% of 100 HP (6400)
	setupMonster(Monsters[0], monPos);
	sgGameInitInfo.bAllyPassThroughPenalty = 0;
	Missile boltPenaltyOff {};
	boltPenaltyOff._mitype = MissileID::Firebolt;
	boltPenaltyOff._micaster = TARGET_MONSTERS;
	boltPenaltyOff._misource = 0;
	boltPenaltyOff.duration = 20;
	boltPenaltyOff.passedAlliesMask = static_cast<uint8_t>(1U << 1);
	TestCheckMissileCol(boltPenaltyOff, DamageType::Fire, 100, 100, false, monPos, false);
	EXPECT_TRUE(boltPenaltyOff._miHitFlag);
	EXPECT_EQ(Monsters[0].hitPoints, 10000 - 6400);

	memset(dMonster, 0, sizeof(dMonster));
	memset(dPlayer, 0, sizeof(dPlayer));
	Monsters[0] = {};
}
