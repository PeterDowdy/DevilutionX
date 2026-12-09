/**
 * @file store_transaction_test.cpp
 *
 * End-to-end tests for the text dialogues of the town's services that are not
 * the visual store (visual_store_test.cpp covers buying, selling and repairing):
 * Cain's identification, Pepin's healing, Wirt's viewing fee, the menus.
 *
 * These tests drive the store state machine through its TalkID transitions
 * (StartStore → browse items → select → Confirm → commit) and assert only
 * on **game state outcomes**: player gold, inventory contents, item
 * properties.
 *
 * The store state machine works as follows:
 *   - StartStore(TalkID) sets up the text UI and sets ActiveStore at the end.
 *   - StoreEnter() dispatches on ActiveStore to the appropriate *Enter() fn.
 *   - *Enter() functions check CurrentTextLine to decide what action to take:
 *     - For item lists, item index = ScrollPos + ((CurrentTextLine - 5) / 4)
 *       where 5 is PreviousScrollPos (set by ScrollVendorStore).
 *     - For confirmations, line 18 = Yes, line 20 = No.
 *   - On buy: checks afford → checks room → copies to TempItem → Confirm.
 *   - ConfirmEnter dispatches to the actual transaction function on Yes.
 */

#include <gtest/gtest.h>

#include "ui_test.hpp"

#include "control/control.hpp"
#include "engine/random.hpp"
#include "inv.h"
#include "items.h"
#include "minitext.h"
#include "options.h"
#include "player.h"
#include "qol/stash.h"
#include "quests.h"
#include "stores.h"
#include "storm/storm_net.hpp"
#include "tables/itemdat.h"
#include "tables/playerdat.hpp"
#include "tables/spelldat.h"

namespace devilution {
namespace {

// ---------------------------------------------------------------------------
// Helpers to drive the store state machine at a high level.
//
// These abstract over the text-line / scroll-position encoding so that
// tests read as "select item 0, confirm yes" rather than
// "set CurrentTextLine=5, ScrollPos=0, call StoreEnter, ...".
// ---------------------------------------------------------------------------

/**
 * @brief Open a vendor's top-level menu.
 *
 * Equivalent to the player clicking on a towner NPC.
 */
void OpenVendor(TalkID vendor)
{
	StartStore(vendor);
}

/**
 * @brief In a top-level vendor menu, select a menu option by its text line.
 *
 * The line numbers are fixed by the Start*() functions:
 *   Smith:  10=Talk, 12=Trade / Repair (the visual store), 14=Leave
 *   Witch:  12=Talk, 14=Buy / Sell (the visual store), 16=Recharge, 18=Leave
 *   Healer: 12=Talk, 14=Buy (the visual store), 18=Leave
 *   Storyteller: 12=Talk, 14=Identify, 18=Leave
 *   Boy:    18=What have you got? (if item exists)
 */
void SelectMenuLine(int line)
{
	CurrentTextLine = line;
	StoreEnter();
}

/**
 * @brief In an item list (buy/sell/repair/identify/recharge), select item
 * at the given 0-based index.
 *
 * The store text layout puts items starting at line 5 (PreviousScrollPos),
 * with each item taking 4 lines.  So item N is at line 5 + N*4 when
 * ScrollPos is 0.
 */
void SelectItemAtIndex(int itemIndex)
{
	ScrollPos = 0;
	CurrentTextLine = 5 + itemIndex * 4;
	StoreEnter();
}

/**
 * @brief Confirm a pending transaction (press "Yes" in the Confirm dialog).
 *
 * Precondition: ActiveStore == TalkID::Confirm.
 */
void ConfirmYes()
{
	CurrentTextLine = 18;
	StoreEnter();
}

/**
 * @brief Decline a pending transaction (press "No" in the Confirm dialog).
 *
 * Precondition: ActiveStore == TalkID::Confirm.
 */
void ConfirmNo()
{
	CurrentTextLine = 20;
	StoreEnter();
}

// ---------------------------------------------------------------------------
// Test fixture
// ---------------------------------------------------------------------------

class StoreTransactionTest : public UITest {
protected:
	void SetUp() override
	{
		UITest::SetUp();
		if (IsSkipped()) return; // (no game data: UITest skipped the test, and there is no player to set up)

		// Seed the RNG for deterministic item generation.
		SetRndSeed(42);
	}

	/**
	 * @brief Populate all town vendors with items appropriate for a level-25 player.
	 *
	 * Must be called after SetUp() and after any adjustments to player level.
	 */
	void PopulateVendors()
	{
		SetRndSeed(42);
		int l = 16; // max store level
		SpawnSmith(l);
		SpawnWitch(l);
		SpawnHealer(l);
		SpawnBoy(MyPlayer->getCharacterLevel());
		SpawnPremium(*MyPlayer);
	}

	/**
	 * @brief Create a magic item that is unidentified (for Cain tests).
	 */
	Item MakeUnidentifiedMagicItem()
	{
		Item item {};
		InitializeItem(item, IDI_BARDSWORD);
		item._iMagical = ITEM_QUALITY_MAGIC;
		item._iIdentified = false;
		item._iIvalue = 2000;
		item._ivalue = 2000;
		return item;
	}
};

// ===========================================================================
// Level A: Transaction primitive tests (completely UI-agnostic)
// ===========================================================================

TEST_F(StoreTransactionTest, PlayerCanAfford_SufficientGold)
{
	SetPlayerGold(10000);
	EXPECT_TRUE(PlayerCanAfford(5000));
	EXPECT_TRUE(PlayerCanAfford(10000));
}

TEST_F(StoreTransactionTest, PlayerCanAfford_InsufficientGold)
{
	SetPlayerGold(1000);
	EXPECT_FALSE(PlayerCanAfford(5000));
}

TEST_F(StoreTransactionTest, PlayerCanAfford_IncludesStashGold)
{
	SetPlayerGold(2000);
	Stash.gold = 3000;
	EXPECT_TRUE(PlayerCanAfford(5000));
	EXPECT_TRUE(PlayerCanAfford(4999));
	EXPECT_FALSE(PlayerCanAfford(5001));
}

TEST_F(StoreTransactionTest, TakePlrsMoney_DeductsFromInventory)
{
	SetPlayerGold(10000);
	int goldBefore = MyPlayer->_pGold;

	TakePlrsMoney(3000);

	EXPECT_EQ(MyPlayer->_pGold, goldBefore - 3000);
}

TEST_F(StoreTransactionTest, TakePlrsMoney_OverflowsToStash)
{
	SetPlayerGold(2000);
	Stash.gold = 5000;

	TakePlrsMoney(4000);

	// 2000 from inventory + 2000 from stash
	EXPECT_EQ(MyPlayer->_pGold, 0);
	EXPECT_EQ(Stash.gold, 3000);
}

TEST_F(StoreTransactionTest, StoreAutoPlace_EmptyInventory)
{
	ClearInventory();
	ClearBelt();
	ClearEquipment();

	Item item {};
	InitializeItem(item, IDI_HEAL);

	// Dry-run: should succeed.
	EXPECT_TRUE(StoreAutoPlace(item, false));

	// Persist: item should appear in player's inventory/belt/equipment.
	EXPECT_TRUE(StoreAutoPlace(item, true));
}

TEST_F(StoreTransactionTest, SmithWillBuy_AcceptsMeleeWeapon)
{
	Item sword {};
	InitializeItem(sword, IDI_BARDSWORD);
	sword._iIdentified = true;
	EXPECT_TRUE(SmithWillBuy(sword));
}

TEST_F(StoreTransactionTest, SmithWillBuy_RejectsMiscItems)
{
	Item scroll {};
	InitializeItem(scroll, IDI_HEAL);
	EXPECT_FALSE(SmithWillBuy(scroll));
}

TEST_F(StoreTransactionTest, WitchWillBuy_AcceptsStaff)
{
	// Witch buys staves and misc magical items but not most weapons.
	Item staff {};
	InitializeItem(staff, IDI_SHORTSTAFF);
	staff._iIdentified = true;
	EXPECT_TRUE(WitchWillBuy(staff));
}

TEST_F(StoreTransactionTest, WitchWillBuy_RejectsSword)
{
	Item sword {};
	InitializeItem(sword, IDI_BARDSWORD);
	sword._iIdentified = true;
	EXPECT_FALSE(WitchWillBuy(sword));
}

// ===========================================================================
// Level B: End-to-end store flows through the state machine
// ===========================================================================

// ---- Healer ---------------------------------------------------------------

TEST_F(StoreTransactionTest, Healer_FreeHealOnTalk)
{
	// Damage the player.
	MyPlayer->_pHitPoints = MyPlayer->_pMaxHP / 2;
	MyPlayer->_pHPBase = MyPlayer->_pMaxHPBase / 2;
	ASSERT_NE(MyPlayer->_pHitPoints, MyPlayer->_pMaxHP);

	const int goldBefore = MyPlayer->_pGold;

	// Just opening the healer menu heals the player for free.
	OpenVendor(TalkID::Healer);
	ASSERT_EQ(ActiveStore, TalkID::Healer);

	EXPECT_EQ(MyPlayer->_pHitPoints, MyPlayer->_pMaxHP)
	    << "Player should be fully healed just by talking to Pepin";
	EXPECT_EQ(MyPlayer->_pHPBase, MyPlayer->_pMaxHPBase)
	    << "Player HP base should also be restored";
	EXPECT_EQ(MyPlayer->_pGold, goldBefore)
	    << "Healing at Pepin is free — gold should be unchanged";
}

// ---- Boy (Wirt) -----------------------------------------------------------

TEST_F(StoreTransactionTest, BoyBuy_CantAffordViewingFee)
{
	PopulateVendors();
	if (BoyItem.isEmpty()) {
		GTEST_SKIP() << "Wirt has no item with this seed — skipping";
	}

	SetPlayerGold(30); // Less than 50g viewing fee.
	Stash.gold = 0;

	OpenVendor(TalkID::Boy);
	ASSERT_EQ(ActiveStore, TalkID::Boy);

	SelectMenuLine(18);
	EXPECT_EQ(ActiveStore, TalkID::NoMoney)
	    << "Should get NoMoney when can't afford viewing fee";
}

// ---- Storyteller (Cain) — Identify ----------------------------------------

TEST_F(StoreTransactionTest, StorytellerIdentify_Success)
{
	StripPlayer();
	SetPlayerGold(10000);

	// Place an unidentified magic item in inventory.
	Item magic = MakeUnidentifiedMagicItem();
	int invIdx = PlaceItemInInventory(magic);
	ASSERT_GE(invIdx, 0);
	ASSERT_FALSE(MyPlayer->InvList[invIdx]._iIdentified);

	const int goldBefore = MyPlayer->_pGold;

	// Open identify.
	OpenVendor(TalkID::StorytellerIdentify);
	ASSERT_EQ(ActiveStore, TalkID::StorytellerIdentify);
	ASSERT_GT(CurrentItemIndex, 0) << "Cain should see the unidentified item";

	// The identify cost is always 100 gold.
	EXPECT_EQ(PlayerItems[0]._iIvalue, 100);

	SelectItemAtIndex(0);
	ASSERT_EQ(ActiveStore, TalkID::Confirm);

	ConfirmYes();

	// After ConfirmEnter for identify, it transitions to IdentifyShow.
	EXPECT_EQ(ActiveStore, TalkID::StorytellerIdentifyShow)
	    << "Should show the identified item";

	// The actual item in the player's inventory should now be identified.
	EXPECT_TRUE(MyPlayer->InvList[invIdx]._iIdentified)
	    << "Item should be identified after Cain's service";
	EXPECT_EQ(MyPlayer->_pGold, goldBefore - 100)
	    << "Identification costs 100 gold";
}

TEST_F(StoreTransactionTest, StorytellerIdentify_CantAfford)
{
	StripPlayer();
	SetPlayerGold(50); // Less than 100g identify cost.
	Stash.gold = 0;

	Item magic = MakeUnidentifiedMagicItem();
	int invIdx = PlaceItemInInventory(magic);
	ASSERT_GE(invIdx, 0);

	OpenVendor(TalkID::StorytellerIdentify);
	ASSERT_EQ(ActiveStore, TalkID::StorytellerIdentify);
	ASSERT_GT(CurrentItemIndex, 0);

	SelectItemAtIndex(0);
	EXPECT_EQ(ActiveStore, TalkID::NoMoney)
	    << "Should get NoMoney when can't afford identification";
	EXPECT_FALSE(MyPlayer->InvList[invIdx]._iIdentified)
	    << "Item should remain unidentified";
}

// ---- Store leaves correct state after ESC ---------------------------------

TEST_F(StoreTransactionTest, StoreESC_ClosesStore)
{
	OpenVendor(TalkID::Smith);
	ASSERT_EQ(ActiveStore, TalkID::Smith);
	ASSERT_TRUE(IsPlayerInStore());

	// Select "Leave" (line 14).
	SelectMenuLine(14);

	EXPECT_EQ(ActiveStore, TalkID::None)
	    << "Leaving the store should set ActiveStore to None";
	EXPECT_FALSE(IsPlayerInStore());
}

// ---- Confirm dialog returns to correct sub-store --------------------------

TEST_F(StoreTransactionTest, ConfirmNo_ReturnsToItemList)
{
	StripPlayer();
	SetPlayerGold(10000);
	Item magic = MakeUnidentifiedMagicItem();
	const int invIdx = PlaceItemInInventory(magic);
	ASSERT_GE(invIdx, 0);

	OpenVendor(TalkID::StorytellerIdentify);
	SelectItemAtIndex(0);
	ASSERT_EQ(ActiveStore, TalkID::Confirm);

	ConfirmNo();

	EXPECT_EQ(ActiveStore, TalkID::StorytellerIdentify)
	    << "Declining should return to the item list";
	EXPECT_FALSE(MyPlayer->InvList[invIdx]._iIdentified);
}

// ---- NoMoney returns to correct sub-store on enter ------------------------

TEST_F(StoreTransactionTest, NoMoney_ReturnsToItemListOnEnter)
{
	StripPlayer();
	SetPlayerGold(0);
	Stash.gold = 0;
	Item magic = MakeUnidentifiedMagicItem();
	ASSERT_GE(PlaceItemInInventory(magic), 0);

	OpenVendor(TalkID::StorytellerIdentify);
	SelectItemAtIndex(0);
	ASSERT_EQ(ActiveStore, TalkID::NoMoney);

	// Pressing enter on NoMoney should return to the original item list.
	StoreEnter();

	EXPECT_EQ(ActiveStore, TalkID::StorytellerIdentify)
	    << "Entering on NoMoney should return to the item list";
}

} // namespace
} // namespace devilution