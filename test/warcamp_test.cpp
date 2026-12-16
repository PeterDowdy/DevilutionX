#include <gtest/gtest.h>

#include <fstream>
#include <vector>

#include "headless_mode.hpp"
#include "items.h"
#include "levels/drlg_l1.h"
#include "levels/gendung.h"
#include "levels/warcamp.h"
#include "levels/warcamp_layout.h"
#include "monster.h"
#include "objects.h"
#include "player.h"
#include "quests.h"
#include "tables/itemdat.h"
#include "tables/monstdat.h"
#include "tables/objdat.h"

using namespace devilution;

namespace {

class WarCampTest : public ::testing::Test {
protected:
	void SetUp() override
	{
		HeadlessMode = true;
		gbIsMultiplayer = false;
		sgGameInitInfo.nDifficulty = DIFF_NORMAL;
		currlevel = 4;
		setlevel = false;
		leveltype = DTYPE_CATHEDRAL;
		warcamp::ForceWarCampVariantForTest(std::nullopt);
		warcamp::ResetState();

		for (auto &q : Quests) {
			q._qactive = QUEST_INIT;
			q._qvar1 = 0;
			q._qvar2 = 0;
		}
		Quests[Q_LTBANNER]._qactive = QUEST_INIT;
		Quests[Q_LTBANNER]._qvar2 = warcamp::QuestVar2VariantBit;

		ActiveObjectCount = 0;
		for (int i = 0; i < MAXOBJECTS; ++i) {
			AvailableObjects[i] = i;
			ActiveObjects[i] = 0;
			Objects[i] = Object {};
		}
		memset(dObject, 0, sizeof(dObject));

		ActiveMonsterCount = 0;
		for (size_t i = 0; i < MaxMonsters; ++i) {
			ActiveMonsters[i] = static_cast<int>(i);
			Monsters[i] = Monster {};
		}
		memset(dMonster, 0, sizeof(dMonster));

		testPlayer = Player {};
		testPlayer.plractive = true;
		testPlayer._pGold = 0;
		testPlayer._pNumInv = 0;
		testPlayer.position.tile = warcamp::EntryMainSpawn;
		testPlayer.position.future = warcamp::EntryMainSpawn;
		testPlayer._pIMinDam = 20;
		testPlayer._pIMaxDam = 20;
		testPlayer._pDamageMod = 0;
		MyPlayer = &testPlayer;
	}

	void TearDown() override
	{
		warcamp::ForceWarCampVariantForTest(std::nullopt);
		warcamp::ResetState();
	}

	Monster &SpawnSyntheticClanMember(uint8_t faction, WorldTilePosition pos, bool isWarleader, bool isHonorGuard)
	{
		const size_t idx = ActiveMonsterCount++;
		ActiveMonsters[idx] = static_cast<int>(idx);
		Monster &m = Monsters[idx];
		m = Monster {};
		m.hitPoints = 100 << 6;
		m.maxHitPoints = 100 << 6;
		m.position.tile = pos;
		m.position.future = pos;
		m.position.old = pos;
		m.warCampFaction = faction;
		m.warCampWarleader = isWarleader;
		m.warCampHonorGuard = isHonorGuard;
		m.flags = MFLAG_NO_ENEMY;
		m.goal = isWarleader ? MonsterGoal::Inquiring : MonsterGoal::Normal;
		dMonster[pos.x][pos.y] = static_cast<int16_t>(idx + 1);
		return m;
	}

	void SpawnSyntheticFourClans()
	{
		warcamp::State.active = true;
		for (uint8_t f = 1; f <= warcamp::ClanCount; ++f) {
			const auto &clan = warcamp::Clans[f - 1];
			SpawnSyntheticClanMember(f, clan.warleaderPos, true, false);
			SpawnSyntheticClanMember(f, clan.honorGuardPos, false, true);
			SpawnSyntheticClanMember(f, clan.packSpawns[0], false, false);
		}
	}

	Object *FindPropByKey(std::string_view key)
	{
		for (int i = 0; i < ActiveObjectCount; ++i) {
			Object &obj = Objects[ActiveObjects[i]];
			if (warcamp::IsWarCampProp(obj) && std::string_view(warcamp::Props[obj._oVar1].key) == key)
				return &obj;
		}
		return nullptr;
	}

	void AddInventoryItem(const Item &item)
	{
		ASSERT_LT(testPlayer._pNumInv, InventoryGridCells);
		testPlayer.InvList[testPlayer._pNumInv++] = item;
	}

	Player testPlayer {};
};

TEST_F(WarCampTest, VariantSelectionAndForceHelper)
{
	warcamp::ForceWarCampVariantForTest(true);
	Quests[Q_LTBANNER]._qactive = QUEST_INIT;
	Quests[Q_LTBANNER]._qvar2 = 0;
	warcamp::RollWarCampVariant(12345, Quests);
	EXPECT_TRUE(warcamp::IsWarCampVariant());
	EXPECT_TRUE(warcamp::IsWarCampLevel());

	warcamp::ForceWarCampVariantForTest(false);
	warcamp::RollWarCampVariant(12345, Quests);
	EXPECT_FALSE(warcamp::IsWarCampVariant());
	EXPECT_FALSE(warcamp::IsWarCampLevel());

	// Inactive Q_LTBANNER never enables War Camp even if forced
	warcamp::ForceWarCampVariantForTest(true);
	Quests[Q_LTBANNER]._qactive = QUEST_NOTAVAIL;
	warcamp::RollWarCampVariant(12345, Quests);
	EXPECT_FALSE(warcamp::IsWarCampVariant());
}

TEST_F(WarCampTest, ShiftClickHostilityGateAndTruceBreak)
{
	SpawnSyntheticFourClans();
	warcamp::SpawnWarCampProps();

	Monster &pukeratLeader = Monsters[0];
	Monster &pukeratGuard = Monsters[1];
	Object *barricade = warcamp::FindBarricadeObject();
	ASSERT_NE(barricade, nullptr);

	// Initial state: non-hostile
	EXPECT_FALSE(warcamp::IsMonsterHostileToPlayer(pukeratLeader));
	EXPECT_FALSE(warcamp::IsMonsterHostileToPlayer(pukeratGuard));

	// Regular left-click on neutral Fallen warrior/guard is BLOCKED (zero accidental aggro)
	EXPECT_EQ(warcamp::EvaluateLeftClick(false, &pukeratGuard, nullptr), warcamp::LeftClickAction::Block);
	// Regular left-click on non-hostile Warleader opens Talk menu
	EXPECT_EQ(warcamp::EvaluateLeftClick(false, &pukeratLeader, nullptr), warcamp::LeftClickAction::TalkWarleader);
	// Regular left-click on intact barricade inspects/warns (never damages)
	EXPECT_EQ(warcamp::EvaluateLeftClick(false, nullptr, barricade), warcamp::LeftClickAction::OperateProp);

	// Shift+Click on barricade initiates attack
	EXPECT_EQ(warcamp::EvaluateLeftClick(true, nullptr, barricade), warcamp::LeftClickAction::ProvokeAndAttackBarricade);

	// Shift+Click on neutral Fallen initiates hostility
	EXPECT_EQ(warcamp::EvaluateLeftClick(true, &pukeratGuard, nullptr), warcamp::LeftClickAction::ProvokeAndAttackMonster);
	warcamp::OnPlayerHitMonster(pukeratGuard);
	EXPECT_TRUE(warcamp::IsMonsterHostileToPlayer(pukeratGuard));
	EXPECT_TRUE(warcamp::IsMonsterHostileToPlayer(pukeratLeader));

	// Once hostile, regular left-click works normally!
	EXPECT_EQ(warcamp::EvaluateLeftClick(false, &pukeratGuard, nullptr), warcamp::LeftClickAction::Normal);
	EXPECT_EQ(warcamp::EvaluateLeftClick(false, &pukeratLeader, nullptr), warcamp::LeftClickAction::Normal);

	// Truce-Break Penalty: attacking an allied clan breaks truce with ALL allied clans!
	warcamp::State.alliedMask = (1U << 2) | (1U << 3);
	Monster &bongoGuard = Monsters[4];
	warcamp::OnPlayerHitMonster(bongoGuard);
	EXPECT_FALSE(warcamp::IsFactionAllied(2));
	EXPECT_FALSE(warcamp::IsFactionAllied(3));
	EXPECT_TRUE(warcamp::IsFactionHostileToPlayer(2));
	EXPECT_TRUE(warcamp::IsFactionHostileToPlayer(3));
}

TEST_F(WarCampTest, DestructibleBarricadeDamageStatesAndWalkability)
{
	SpawnSyntheticFourClans();
	warcamp::SpawnWarCampProps();

	Object *barricade = warcamp::FindBarricadeObject();
	ASSERT_NE(barricade, nullptr);
	EXPECT_EQ(barricade->position, warcamp::BarricadeTile);
	EXPECT_TRUE(barricade->_oSolidFlag);
	EXPECT_FALSE(barricade->_oMissFlag);
	EXPECT_EQ(barricade->_oAnimFrame, 0U);
	EXPECT_EQ(warcamp::State.barricadeState, 0);

	// Regular click inspects without damaging
	warcamp::OperateWarCampProp(testPlayer, *barricade);
	EXPECT_EQ(warcamp::State.barricadeHp, 120);
	EXPECT_FALSE(warcamp::IsFactionHostileToPlayer(1));

	// Hit 1 (melee/arrow): 40 damage -> still intact (>50%), but turns unallied clans hostile!
	EXPECT_TRUE(warcamp::DamageBarricade(40, true));
	EXPECT_EQ(warcamp::State.barricadeHp, 80);
	EXPECT_EQ(warcamp::State.barricadeState, 0);
	EXPECT_EQ(barricade->_oAnimFrame, 0U);
	EXPECT_TRUE(barricade->_oSolidFlag);
	EXPECT_TRUE(warcamp::IsFactionHostileToPlayer(1));
	EXPECT_TRUE(warcamp::IsFactionHostileToPlayer(2));

	// Hit 2 (spell e.g. Fireball): 50 damage -> 30 HP (<=50%) -> damaged (frame 1), still solid
	EXPECT_TRUE(warcamp::DamageBarricade(50, true));
	EXPECT_EQ(warcamp::State.barricadeHp, 30);
	EXPECT_EQ(warcamp::State.barricadeState, 1);
	EXPECT_EQ(barricade->_oAnimFrame, 1U);
	EXPECT_TRUE(barricade->_oSolidFlag);

	// Hit 3 (final blow): 30 damage -> 0 HP -> broken rubble (frame 2), walkable & missiles pass through!
	EXPECT_TRUE(warcamp::DamageBarricade(30, true));
	EXPECT_EQ(warcamp::State.barricadeHp, 0);
	EXPECT_EQ(warcamp::State.barricadeState, 2);
	EXPECT_EQ(barricade->_oAnimFrame, 2U);
	EXPECT_FALSE(barricade->_oSolidFlag);
	EXPECT_TRUE(barricade->_oMissFlag);
}

TEST_F(WarCampTest, AutomaticPeacefulBarricadeDismantling)
{
	SpawnSyntheticFourClans();
	warcamp::SpawnWarCampProps();
	Object *barricade = warcamp::FindBarricadeObject();
	ASSERT_NE(barricade, nullptr);
	EXPECT_TRUE(barricade->_oSolidFlag);

	// Ally 3 clans, kill all members of clan 4 -> all surviving clans are allied -> auto-dismantle!
	warcamp::State.alliedMask = (1U << 1) | (1U << 2) | (1U << 3);
	EXPECT_FALSE(warcamp::CheckPeacefulBarricadeDismantle());
	EXPECT_EQ(warcamp::State.barricadeState, 0);

	for (size_t i = 0; i < ActiveMonsterCount; ++i) {
		if (Monsters[i].warCampFaction == 4) {
			Monsters[i].hitPoints = 0;
			warcamp::OnMonsterKilled(Monsters[i]);
		}
	}

	EXPECT_EQ(warcamp::State.barricadeState, 2);
	EXPECT_FALSE(barricade->_oSolidFlag);
	EXPECT_TRUE(barricade->_oMissFlag);
	EXPECT_EQ(barricade->_oAnimFrame, 2U);
}

TEST_F(WarCampTest, HighStakesBriberyAndScrollRejection)
{
	SpawnSyntheticFourClans();
	warcamp::SpawnWarCampProps();

	// Gold cost scaling (Normal / Nightmare / Hell)
	EXPECT_EQ(warcamp::GetGoldBribeCost(1, DIFF_NORMAL), 1000);
	EXPECT_EQ(warcamp::GetGoldBribeCost(1, DIFF_NIGHTMARE), 4000);
	EXPECT_EQ(warcamp::GetGoldBribeCost(1, DIFF_HELL), 10000);
	EXPECT_EQ(warcamp::GetGoldBribeCost(4, DIFF_NORMAL), 2250);

	// Shadowcrow MUST REJECT cheap Scroll of Identify!
	Item cheapScroll {};
	cheapScroll._itype = ItemType::Misc;
	cheapScroll._iMiscId = IMISC_SCROLL;
	cheapScroll._ivalue = 100;
	AddInventoryItem(cheapScroll);
	EXPECT_FALSE(warcamp::IsQualifyingTribute(cheapScroll, 4));
	EXPECT_EQ(warcamp::TryBribeWarleader(testPlayer, 4, DIFF_NORMAL), warcamp::BribeResult::InsufficientPayment);
	EXPECT_FALSE(warcamp::IsFactionAllied(4));

	// Shadowcrow ACCEPTS a real Spellbook (IMISC_BOOK)!
	Item spellbook {};
	spellbook._itype = ItemType::Misc;
	spellbook._iMiscId = IMISC_BOOK;
	spellbook._ivalue = 1000;
	AddInventoryItem(spellbook);
	EXPECT_TRUE(warcamp::IsQualifyingTribute(spellbook, 4));
	EXPECT_EQ(warcamp::TryBribeWarleader(testPlayer, 4, DIFF_NORMAL), warcamp::BribeResult::SuccessTribute);
	EXPECT_TRUE(warcamp::IsFactionAllied(4));

	// Bongo ACCEPTS The Butcher's Cleaver (0 gold)!
	Item cleaver {};
	cleaver._itype = ItemType::Axe;
	cleaver.IDidx = IDI_CLEAVER;
	cleaver._iMagical = ITEM_QUALITY_UNIQUE;
	AddInventoryItem(cleaver);
	EXPECT_EQ(warcamp::TryBribeWarleader(testPlayer, 2, DIFF_NORMAL), warcamp::BribeResult::SuccessTribute);
	EXPECT_TRUE(warcamp::IsFactionAllied(2));

	// Pukerat ACCEPTS Undead Crown (0 gold)!
	Item crown {};
	crown._itype = ItemType::Helm;
	crown.IDidx = IDI_SKCROWN;
	crown._iMagical = ITEM_QUALITY_UNIQUE;
	AddInventoryItem(crown);
	EXPECT_EQ(warcamp::TryBribeWarleader(testPlayer, 1, DIFF_NORMAL), warcamp::BribeResult::SuccessTribute);
	EXPECT_TRUE(warcamp::IsFactionAllied(1));

	// Gutshank ACCEPTS gold bribe (1,750g on Normal) -> all 4 allied -> barricade auto-dismantles!
	testPlayer._pGold = 1750;
	EXPECT_EQ(warcamp::TryBribeWarleader(testPlayer, 3, DIFF_NORMAL), warcamp::BribeResult::SuccessGold);
	EXPECT_TRUE(warcamp::IsFactionAllied(3));
	EXPECT_EQ(testPlayer._pGold, 0);
	EXPECT_EQ(warcamp::State.barricadeState, 2);
}

TEST_F(WarCampTest, BloodDebtTrophyAndDoubleBribe)
{
	SpawnSyntheticFourClans();

	// Killing Gutshank (clan 3 warleader) grants Blood-Debt Trophy
	Monster &gutshank = Monsters[6];
	ASSERT_TRUE(gutshank.warCampWarleader);
	ASSERT_EQ(gutshank.warCampFaction, 3);
	gutshank.hitPoints = 0;
	warcamp::OnMonsterKilled(gutshank);
	EXPECT_TRUE(warcamp::HasBloodDebtTrophyFor(1));

	// Handing trophy to Pukerat (clan 1) grants 0-gold alliance!
	testPlayer._pGold = 0;
	EXPECT_EQ(warcamp::TryBribeWarleader(testPlayer, 1, DIFF_NORMAL), warcamp::BribeResult::SuccessBloodDebt);
	EXPECT_TRUE(warcamp::IsFactionAllied(1));

	// Double-Bribe (1,000g) makes allied Pukerat raid Bongo!
	testPlayer._pGold = 1000;
	EXPECT_TRUE(warcamp::TryDoubleBribe(testPlayer, 1, 2));
	EXPECT_EQ(testPlayer._pGold, 0);
	EXPECT_TRUE(warcamp::IsFactionHostileToFaction(1, 2));
	EXPECT_TRUE(warcamp::IsFactionHostileToFaction(2, 1));
}

TEST_F(WarCampTest, InsiderAccessGatingPurloinedReturnAndSabotage)
{
	SpawnSyntheticFourClans();
	warcamp::SpawnWarCampProps();

	Object *gutshankStash = FindPropByKey("warcamp_gutshank_stash");
	Object *bongoKegs = FindPropByKey("warcamp_bongo_kegs");
	Object *pukeratDrum = FindPropByKey("warcamp_pukerat_drum");
	Object *signRack = FindPropByKey("warcamp_sign_rack");
	ASSERT_NE(gutshankStash, nullptr);
	ASSERT_NE(bongoKegs, nullptr);
	ASSERT_NE(pukeratDrum, nullptr);
	ASSERT_NE(signRack, nullptr);

	// Unallied click 1 -> Zhar-style warning; click 2 -> clan turns hostile!
	warcamp::OperateWarCampProp(testPlayer, *pukeratDrum);
	EXPECT_FALSE(warcamp::IsFactionHostileToPlayer(1));
	EXPECT_NE(warcamp::State.propWarnedMask & (1U << 1), 0);

	warcamp::OperateWarCampProp(testPlayer, *pukeratDrum);
	EXPECT_TRUE(warcamp::IsFactionHostileToPlayer(1));

	// Allied purloined item: pocket Drumstick from Gutshank's stash, leave SW campBounds, return -> Gutshank notices and turns hostile!
	warcamp::State.alliedMask |= (1U << 3);
	warcamp::OperateWarCampProp(testPlayer, *gutshankStash);
	EXPECT_NE(warcamp::State.purloinedMask & (1U << 3), 0);
	EXPECT_FALSE(warcamp::IsFactionHostileToPlayer(3));

	// Inside SW camp -> still safe
	warcamp::UpdatePlayerPosition(warcamp::Clans[2].warleaderPos);
	EXPECT_FALSE(warcamp::IsFactionHostileToPlayer(3));

	// Leave SW camp to central plaza -> marked as left
	warcamp::UpdatePlayerPosition(warcamp::TruceBannerTile);
	EXPECT_NE(warcamp::State.leftCampWithPurloinedMask & (1U << 3), 0);
	EXPECT_FALSE(warcamp::IsFactionHostileToPlayer(3));

	// Return to SW camp with purloined item -> noticed, turns hostile!
	warcamp::UpdatePlayerPosition(warcamp::Clans[2].warleaderPos);
	EXPECT_TRUE(warcamp::IsFactionHostileToPlayer(3));
	EXPECT_FALSE(warcamp::IsFactionAllied(3));

	// Direct Sabotage: allied with Bongo -> spiking warcamp_bongo_kegs triggers automatic Berserk!
	warcamp::State.alliedMask |= (1U << 2);
	warcamp::OperateWarCampProp(testPlayer, *bongoKegs);
	EXPECT_FALSE(warcamp::IsFactionAllied(2));
	EXPECT_TRUE(warcamp::IsFactionHostileToPlayer(2));
	EXPECT_TRUE(warcamp::IsFactionHostileToFaction(2, 1));
	EXPECT_TRUE(warcamp::IsFactionHostileToFaction(2, 3));
	EXPECT_TRUE(warcamp::IsFactionHostileToFaction(2, 4));
	EXPECT_NE(Monsters[3].flags & MFLAG_BERSERK, 0);

	// Domino Cascade: stray hit from Bongo onto Shadowcrow's Honor Guard pulls Shadowcrow into war!
	warcamp::State.hostileMask[4] = 0;
	warcamp::State.hostileMask[2] &= static_cast<uint8_t>(~(1U << 4));
	warcamp::OnMonsterHitByMonster(Monsters[3], Monsters[10]); // Bongo -> Shadowcrow Honor Guard
	EXPECT_TRUE(warcamp::IsFactionHostileToFaction(4, 2));

	// Ogden's Sign claimable when Gutshank is distracted in war
	warcamp::SparkClanWar(3, 4);
	warcamp::OperateWarCampProp(testPlayer, *signRack);
	EXPECT_TRUE(warcamp::State.ogdenSignClaimed);
	EXPECT_EQ(signRack->_oAnimFrame, 1U);
}

TEST_F(WarCampTest, TwoStrikeDownStairGuardTrigger)
{
	SpawnSyntheticFourClans();
	warcamp::SpawnWarCampProps();
	testPlayer.position.tile = warcamp::DownStairsTrigger;

	// Strike 1: pushes player back 1 tile, warns, does NOT turn clans hostile yet
	EXPECT_FALSE(warcamp::CheckDownStairsTrigger(testPlayer));
	EXPECT_TRUE(warcamp::State.stairWarned);
	EXPECT_EQ(testPlayer.position.tile.y, warcamp::DownStairsTrigger.y + 1);
	EXPECT_FALSE(warcamp::IsFactionHostileToPlayer(1));
	EXPECT_FALSE(warcamp::IsFactionHostileToPlayer(2));

	// Strike 2: flips all unallied clans hostile simultaneously!
	testPlayer.position.tile = warcamp::DownStairsTrigger;
	EXPECT_FALSE(warcamp::CheckDownStairsTrigger(testPlayer));
	EXPECT_TRUE(warcamp::IsFactionHostileToPlayer(1));
	EXPECT_TRUE(warcamp::IsFactionHostileToPlayer(2));
	EXPECT_TRUE(warcamp::IsFactionHostileToPlayer(3));
	EXPECT_TRUE(warcamp::IsFactionHostileToPlayer(4));

	// Once barricade is broken and all surviving clans are cleared/allied, descent succeeds!
	warcamp::DamageBarricade(120, true);
	EXPECT_TRUE(warcamp::CheckDownStairsTrigger(testPlayer));
}

TEST_F(WarCampTest, MultiplayerQuestStateSyncRoundTrip)
{
	SpawnSyntheticFourClans();
	warcamp::SpawnWarCampProps();

	warcamp::State.alliedMask = (1U << 1) | (1U << 4);
	warcamp::State.hostileMask[2] |= 1U;
	warcamp::State.stairWarned = true;
	warcamp::State.ogdenSignClaimed = true;
	warcamp::DamageBarricade(70, false); // damaged (state 1)

	warcamp::SyncWarCampQuestState(false);

	// Wipe local state and reconstruct from Quests[Q_LTBANNER]._qvar1 / _qvar2
	warcamp::ResetState();
	warcamp::State.active = true;
	warcamp::ApplySyncedQuestState();

	EXPECT_TRUE(warcamp::IsFactionAllied(1));
	EXPECT_FALSE(warcamp::IsFactionAllied(2));
	EXPECT_FALSE(warcamp::IsFactionAllied(3));
	EXPECT_TRUE(warcamp::IsFactionAllied(4));
	EXPECT_TRUE(warcamp::IsFactionHostileToPlayer(2));
	EXPECT_TRUE(warcamp::State.stairWarned);
	EXPECT_TRUE(warcamp::State.ogdenSignClaimed);
	EXPECT_EQ(warcamp::State.barricadeState, 1);
}

TEST_F(WarCampTest, WarCampDunAssetHeaderAndWalkableLayout)
{
	// Verify warcamp.dun exists in assets/levels/l1data/warcamp.dun and key tiles are non-void floor tiles.
	std::ifstream dunFile("assets/levels/l1data/warcamp.dun", std::ios::binary);
	if (!dunFile.is_open()) {
		dunFile.open("../assets/levels/l1data/warcamp.dun", std::ios::binary);
	}
	ASSERT_TRUE(dunFile.is_open()) << "Expected assets/levels/l1data/warcamp.dun to be present";

	uint16_t width = 0;
	uint16_t height = 0;
	dunFile.read(reinterpret_cast<char *>(&width), sizeof(width));
	dunFile.read(reinterpret_cast<char *>(&height), sizeof(height));
	ASSERT_GT(width, 0U);
	ASSERT_GT(height, 0U);

	std::vector<uint16_t> tiles(static_cast<size_t>(width) * height, 0);
	dunFile.read(reinterpret_cast<char *>(tiles.data()), static_cast<std::streamsize>(tiles.size() * sizeof(uint16_t)));
	ASSERT_TRUE(dunFile.good());

	auto dunTileAtWorld = [&](WorldTilePosition pos) -> uint16_t {
		const int mx = (pos.x - 16) / 2;
		const int my = (pos.y - 16) / 2;
		EXPECT_GE(mx, 0);
		EXPECT_GE(my, 0);
		EXPECT_LT(mx, static_cast<int>(width));
		EXPECT_LT(my, static_cast<int>(height));
		return tiles[static_cast<size_t>(my) * width + static_cast<size_t>(mx)];
	};

	// Entry spawn, central plaza banner, barricade, and all 4 warleader positions must be non-void tiles
	EXPECT_NE(dunTileAtWorld(warcamp::EntryMainSpawn), 0U);
	EXPECT_NE(dunTileAtWorld(warcamp::TruceBannerTile), 0U);
	EXPECT_NE(dunTileAtWorld(warcamp::BarricadeTile), 0U);
	for (const auto &clan : warcamp::Clans) {
		EXPECT_NE(dunTileAtWorld(clan.warleaderPos), 0U) << clan.name;
		EXPECT_NE(dunTileAtWorld(clan.honorGuardPos), 0U) << clan.name;
	}
}

} // namespace
