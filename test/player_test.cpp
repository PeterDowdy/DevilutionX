#include "player_test.h"

#include <gtest/gtest.h>

#include "cursor.h"
#include "engine/assets.hpp"
#include "init.hpp"
#include "pack.h"
#include "tables/playerdat.hpp"

using namespace devilution;

namespace devilution {
extern bool TestPlayerDoGotHit(Player &player);
}

int RunBlockTest(int frames, ItemSpecialEffect flags)
{
	devilution::Player &player = Players[0];

	player._pHFrames = frames;
	player._pIFlags = flags;
	player.hitAnimCooldown = 0;
	// StartPlrHit compares damage (a 6 bit fixed point value) to character level to determine if the player shrugs off the hit.
	// We don't initialise player so this comparison can't be relied on, instead we use forcehit to ensure the player enters hit mode
	StartPlrHit(player, 0, true);

	int i = 1;
	for (; i < 100; i++) {
		TestPlayerDoGotHit(player);
		if (player._pmode != PM_GOTHIT)
			break;
		player.AnimInfo.currentFrame++;
	}

	return i;
}

constexpr ItemSpecialEffect Normal = ItemSpecialEffect::None;
constexpr ItemSpecialEffect Balance = ItemSpecialEffect::FastHitRecovery;
constexpr ItemSpecialEffect Stability = ItemSpecialEffect::FasterHitRecovery;
constexpr ItemSpecialEffect Harmony = ItemSpecialEffect::FastestHitRecovery;
constexpr ItemSpecialEffect BalanceStability = Balance | Stability;
constexpr ItemSpecialEffect BalanceHarmony = Balance | Harmony;
constexpr ItemSpecialEffect StabilityHarmony = Stability | Harmony;

constexpr int Warrior = 6;
constexpr int Rogue = 7;
constexpr int Sorcerer = 8;

struct BlockTestCase {
	int expectedRecoveryFrame;
	int maxRecoveryFrame;
	ItemSpecialEffect itemFlags;
};

BlockTestCase BlockData[] = {
	{ 6, Warrior, Normal },
	{ 7, Rogue, Normal },
	{ 8, Sorcerer, Normal },

	{ 5, Warrior, Balance },
	{ 6, Rogue, Balance },
	{ 7, Sorcerer, Balance },

	{ 4, Warrior, Stability },
	{ 5, Rogue, Stability },
	{ 6, Sorcerer, Stability },

	{ 3, Warrior, Harmony },
	{ 4, Rogue, Harmony },
	{ 5, Sorcerer, Harmony },

	{ 4, Warrior, BalanceStability },
	{ 5, Rogue, BalanceStability },
	{ 6, Sorcerer, BalanceStability },

	{ 3, Warrior, BalanceHarmony },
	{ 4, Rogue, BalanceHarmony },
	{ 5, Sorcerer, BalanceHarmony },

	{ 3, Warrior, StabilityHarmony },
	{ 4, Rogue, StabilityHarmony },
	{ 5, Sorcerer, StabilityHarmony },
};

TEST(Player, PM_DoGotHit)
{
	LoadCoreArchives();
	LoadGameArchives();
	if (!HaveMainData()) {
		GTEST_SKIP() << "MPQ assets (spawn.mpq or DIABDAT.MPQ) not found - skipping test";
	}
	LoadPlayerDataFiles();

	Players.resize(1);
	MyPlayer = &Players[0];
	for (size_t i = 0; i < sizeof(BlockData) / sizeof(*BlockData); i++) {
		EXPECT_EQ(BlockData[i].expectedRecoveryFrame, RunBlockTest(BlockData[i].maxRecoveryFrame, BlockData[i].itemFlags));
	}
}

static void AssertPlayer(devilution::Player &player)
{
	ASSERT_EQ(CountU8(player._pSplLvl, 64), 0);
	ASSERT_EQ(Count8(player.InvGrid, InventoryGridCells), 1);
	ASSERT_EQ(CountItems(player.InvBody, NUM_INVLOC), 1);
	ASSERT_EQ(CountItems(player.InvList, InventoryGridCells), 1);
	ASSERT_EQ(CountItems(player.SpdList, MaxBeltItems), 2);
	ASSERT_EQ(CountItems(&player.HoldItem, 1), 0);

	ASSERT_EQ(player.position.tile.x, 0);
	ASSERT_EQ(player.position.tile.y, 0);
	ASSERT_EQ(player.position.future.x, 0);
	ASSERT_EQ(player.position.future.y, 0);
	ASSERT_EQ(player.plrlevel, 0);
	ASSERT_EQ(player.destAction, 0);
	ASSERT_STREQ(player._pName, "");
	ASSERT_EQ(player._pClass, HeroClass::Rogue);
	ASSERT_EQ(player._pBaseStr, 20);
	ASSERT_EQ(player._pStrength, 20);
	ASSERT_EQ(player._pBaseMag, 15);
	ASSERT_EQ(player._pMagic, 15);
	ASSERT_EQ(player._pBaseDex, 30);
	ASSERT_EQ(player._pDexterity, 30);
	ASSERT_EQ(player._pBaseVit, 20);
	ASSERT_EQ(player._pVitality, 20);
	ASSERT_EQ(player.getCharacterLevel(), 1);
	ASSERT_EQ(player._pStatPts, 0);
	ASSERT_EQ(player._pExperience, 0);
	ASSERT_EQ(player._pGold, 100);
	ASSERT_EQ(player._pMaxHPBase, 2880);
	ASSERT_EQ(player._pHPBase, 2880);
	ASSERT_EQ(player.getBaseToBlock(), 20);
	ASSERT_EQ(player._pMaxManaBase, 1440);
	ASSERT_EQ(player._pManaBase, 1440);
	ASSERT_EQ(player._pMemSpells, 0);
	ASSERT_EQ(player._pNumInv, 1);
	ASSERT_EQ(player.wReflections, 0);
	ASSERT_EQ(player.pTownWarps, 0);
	ASSERT_EQ(player.pDungMsgs, 0);
	ASSERT_EQ(player.pDungMsgs2, 0);
	ASSERT_EQ(player.pLvlLoad, 0);
	ASSERT_EQ(player.pDiabloKillLevel, 0);
	ASSERT_EQ(player.pManaShield, 0);
	ASSERT_EQ(player.pDamAcFlags, ItemSpecialEffectHf::None);

	ASSERT_EQ(player._pmode, 0);
	ASSERT_EQ(Count8(player.walkpath, MaxPathLengthPlayer), 0);
	ASSERT_EQ(player.queuedSpell.spellId, SpellID::Null);
	ASSERT_EQ(player.queuedSpell.spellType, SpellType::Skill);
	ASSERT_EQ(player.queuedSpell.spellFrom, 0);
	ASSERT_EQ(player.inventorySpell, SpellID::Null);
	ASSERT_EQ(player._pRSpell, SpellID::TrapDisarm);
	ASSERT_EQ(player._pRSplType, SpellType::Skill);
	ASSERT_EQ(player._pSBkSpell, SpellID::Null);
	ASSERT_EQ(player._pAblSpells, 134217728);
	ASSERT_EQ(player._pScrlSpells, 0);
	ASSERT_EQ(player._pSpellFlags, SpellFlag::None);
	ASSERT_EQ(player._pBlockFlag, 0);
	ASSERT_EQ(player._pLightRad, 10);
	ASSERT_EQ(player._pDamageMod, 0);
	ASSERT_EQ(player._pHitPoints, 2880);
	ASSERT_EQ(player._pMaxHP, 2880);
	ASSERT_EQ(player._pMana, 1440);
	ASSERT_EQ(player._pMaxMana, 1440);
	ASSERT_EQ(player.getNextExperienceThreshold(), 2000);
	ASSERT_EQ(player._pMagResist, 0);
	ASSERT_EQ(player._pFireResist, 0);
	ASSERT_EQ(player._pLghtResist, 0);
	ASSERT_EQ(CountBool(player._pLvlVisited, NUMLEVELS), 0);
	ASSERT_EQ(CountBool(player._pSLvlVisited, NUMLEVELS), 0);
	// This test case uses a Rogue, starting loadout is a short bow with damage 1-4
	ASSERT_EQ(player._pIMinDam, 1);
	ASSERT_EQ(player._pIMaxDam, 4);
	ASSERT_EQ(player._pIAC, 0);
	ASSERT_EQ(player._pIBonusDam, 0);
	ASSERT_EQ(player._pIBonusToHit, 0);
	ASSERT_EQ(player._pIBonusAC, 0);
	ASSERT_EQ(player._pIBonusDamMod, 0);
	ASSERT_EQ(player._pISpells, 0);
	ASSERT_EQ(player._pIFlags, ItemSpecialEffect::None);
	ASSERT_EQ(player._pIGetHit, 0);
	ASSERT_EQ(player._pISplLvlAdd, 0);
	ASSERT_EQ(player._pIEnAc, 0);
	ASSERT_EQ(player._pIFMinDam, 0);
	ASSERT_EQ(player._pIFMaxDam, 0);
	ASSERT_EQ(player._pILMinDam, 0);
	ASSERT_EQ(player._pILMaxDam, 0);
}

TEST(Player, CreatePlayer)
{
	LoadCoreArchives();
	LoadGameArchives();

	// The tests need spawn.mpq or diabdat.mpq
	if (!HaveMainData()) {
		GTEST_SKIP() << "MPQ assets (spawn.mpq or DIABDAT.MPQ) not found - skipping test";
	}

	LoadPlayerDataFiles();
	LoadMonsterData();
	LoadItemData();
	Players.resize(1);
	CreatePlayer(Players[0], HeroClass::Rogue);
	AssertPlayer(Players[0]);
}

namespace {

Player &SetupCooldownTestPlayer()
{
	LoadCoreArchives();
	LoadPlayerDataFiles();

	Players.clear();
	Players.resize(1);
	Player &player = Players[0];
	MyPlayer = &player;

	player.plractive = true;
	player.setLevel(currlevel);
	player.setCharacterLevel(10);
	player._pClass = HeroClass::Warrior;
	player._pHitPoints = 100 << 6;
	player._pMaxHP = 100 << 6;
	player._pBFrames = 6;
	player._pHFrames = 6;
	player._pNFrames = 8;
	player._pmode = PM_STAND;
	player._pdir = Direction::South;
	player.position.tile = { 25, 25 };
	player.walkpath[0] = WALK_NONE;
	player.destAction = ACTION_NONE;
	player.blockAnimCooldown = 0;
	player.hitAnimCooldown = 0;
	return player;
}

} // namespace

TEST(Player, BlockAnimCooldown)
{
	Player &player = SetupCooldownTestPlayer();

	// First blocked hit enters PM_BLOCK and starts the 1-second (20-tick) cooldown.
	StartPlrBlock(player, Direction::North);
	EXPECT_EQ(player._pmode, PM_BLOCK);
	EXPECT_EQ(player.blockAnimCooldown, BlockAnimCooldownTicks);

	// Subsequent blocked hits during cooldown do not interrupt walking/attacking/standing or re-enter PM_BLOCK.
	player._pmode = PM_ATTACK;
	StartPlrBlock(player, Direction::East);
	EXPECT_EQ(player._pmode, PM_ATTACK);
	EXPECT_EQ(player.blockAnimCooldown, BlockAnimCooldownTicks);

	player._pmode = PM_WALK_NORTHWARDS;
	StartPlrBlock(player, Direction::West);
	EXPECT_EQ(player._pmode, PM_WALK_NORTHWARDS);
	EXPECT_EQ(player.blockAnimCooldown, BlockAnimCooldownTicks);

	// Advance 19 game ticks: cooldown should still be active (1 tick remaining).
	player._pmode = PM_STAND;
	for (int tick = 0; tick < BlockAnimCooldownTicks - 1; tick++) {
		ProcessPlayers();
	}
	EXPECT_EQ(player.blockAnimCooldown, 1);

	StartPlrBlock(player, Direction::East);
	EXPECT_EQ(player._pmode, PM_STAND);
	EXPECT_EQ(player.blockAnimCooldown, 1);

	// Advance 1 more tick (20 total): cooldown expires and next block enters PM_BLOCK again.
	ProcessPlayers();
	EXPECT_EQ(player.blockAnimCooldown, 0);

	StartPlrBlock(player, Direction::South);
	EXPECT_EQ(player._pmode, PM_BLOCK);
	EXPECT_EQ(player.blockAnimCooldown, BlockAnimCooldownTicks);
}

TEST(Player, HitAnimCooldown)
{
	Player &player = SetupCooldownTestPlayer();
	const int hitDam = std::max(1, static_cast<int>(player.getCharacterLevel())) << 6;

	// Shrugged-off hits (damage below level threshold, not forced) do not enter PM_GOTHIT or consume cooldown.
	StartPlrHit(player, 0, false);
	EXPECT_EQ(player._pmode, PM_STAND);
	EXPECT_EQ(player.hitAnimCooldown, 0);

	// First real hit enters PM_GOTHIT and starts the 1-second (20-tick) cooldown.
	StartPlrHit(player, hitDam, false);
	EXPECT_EQ(player._pmode, PM_GOTHIT);
	EXPECT_EQ(player.hitAnimCooldown, HitAnimCooldownTicks);

	// Subsequent normal hits during cooldown do not interrupt walking/attacking/standing or re-enter PM_GOTHIT.
	player._pmode = PM_ATTACK;
	StartPlrHit(player, hitDam, false);
	EXPECT_EQ(player._pmode, PM_ATTACK);
	EXPECT_EQ(player.hitAnimCooldown, HitAnimCooldownTicks);

	player._pmode = PM_WALK_SOUTHWARDS;
	StartPlrHit(player, hitDam, false);
	EXPECT_EQ(player._pmode, PM_WALK_SOUTHWARDS);
	EXPECT_EQ(player.hitAnimCooldown, HitAnimCooldownTicks);

	// Knockback's forced hit (forcehit = true) bypasses hitAnimCooldown so knockback still interrupts reliably.
	player._pmode = PM_ATTACK;
	StartPlrHit(player, 0, true);
	EXPECT_EQ(player._pmode, PM_GOTHIT);
	EXPECT_EQ(player.hitAnimCooldown, HitAnimCooldownTicks);

	// Block and hit cooldowns are independent: active hit cooldown does not suppress PM_BLOCK.
	player._pmode = PM_STAND;
	StartPlrBlock(player, Direction::North);
	EXPECT_EQ(player._pmode, PM_BLOCK);
	EXPECT_EQ(player.blockAnimCooldown, BlockAnimCooldownTicks);
	EXPECT_EQ(player.hitAnimCooldown, HitAnimCooldownTicks);

	// Advance 19 game ticks: hit cooldown still has 1 tick left.
	player._pmode = PM_STAND;
	for (int tick = 0; tick < HitAnimCooldownTicks - 1; tick++) {
		ProcessPlayers();
	}
	EXPECT_EQ(player.hitAnimCooldown, 1);

	StartPlrHit(player, hitDam, false);
	EXPECT_EQ(player._pmode, PM_STAND);
	EXPECT_EQ(player.hitAnimCooldown, 1);

	// Advance 1 more tick (20 total): cooldown expires and next hit enters PM_GOTHIT again.
	ProcessPlayers();
	EXPECT_EQ(player.hitAnimCooldown, 0);

	StartPlrHit(player, hitDam, false);
	EXPECT_EQ(player._pmode, PM_GOTHIT);
	EXPECT_EQ(player.hitAnimCooldown, HitAnimCooldownTicks);
}

TEST(Player, BlackDeathDrainPersistsAcrossPackUnpack)
{
	Player &player = SetupCooldownTestPlayer();
	player._pBaseStr = 30;
	player._pBaseMag = 10;
	player._pBaseDex = 20;
	player._pBaseVit = 25;
	player._pMaxHPBase = 60 << 6;
	player._pHPBase = 60 << 6;
	player._pMaxManaBase = 10 << 6;
	player._pManaBase = 10 << 6;
	const int drain = 10 << 6;
	player.blackDeathDrain = drain;
	CalcPlrInv(player, false);
	const int expectedMaxHP = player._pMaxHP;
	ASSERT_EQ(player.blackDeathDrain, drain);

	PlayerPack packed {};
	PackPlayer(packed, player);

	Player reloaded {};
	UnPackPlayer(packed, reloaded);
	EXPECT_EQ(reloaded.blackDeathDrain, drain);
	EXPECT_EQ(reloaded._pMaxHP, expectedMaxHP);
	EXPECT_LE(reloaded._pHitPoints, reloaded._pMaxHP);
}
