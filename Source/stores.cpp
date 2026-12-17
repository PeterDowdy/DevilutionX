/**
 * @file stores.cpp
 *
 * Implementation of functionality for stores and towner dialogs.
 */
#include "stores.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "controls/control_mode.hpp"
#include "controls/plrctrls.h"
#include "cursor.h"
#include "engine/backbuffer_state.hpp"
#include "engine/random.hpp"
#include "engine/render/clx_render.hpp"
#include "engine/render/primitive_render.hpp"
#include "engine/render/text_render.hpp"
#include "engine/trn.hpp"
#include "game_mode.hpp"
#include "inv.h"
#include "levels/town.h"
#include "lua/lua_event.hpp"
#include "minitext.h"
#include "multi.h"
#include "options.h"
#include "panels/info_box.hpp"
#include "panels/quest_log.hpp"
#include "qol/stash.h"
#include "qol/visual_store.h"
#include "score/score.h"
#include "tables/townerdat.hpp"
#include "towners.h"
#include "utils/format.hpp"
#include "utils/format_int.hpp"
#include "utils/language.h"
#include "utils/log.hpp"
#include "utils/str_cat.hpp"
#include "utils/utf8.hpp"

namespace devilution {

TalkID ActiveStore;

int CurrentItemIndex;
int8_t PlayerItemIndexes[48];
Item PlayerItems[48];

StaticVector<Item, NumSmithBasicItemsHf> SmithItems;
int PremiumItemCount;
int PremiumItemLevel;
StaticVector<Item, NumSmithItemsHf> PremiumItems;

StaticVector<Item, NumHealerItemsHf> HealerItems;

StaticVector<Item, NumWitchItemsHf> WitchItems;

int BoyItemLevel;
Item BoyItem;

/** Remember currently selected text line from TextLine while displaying a dialog */
int OldTextLine;
/** Currently selected text line from TextLine */
int CurrentTextLine;
/** Remember last scroll position */
int OldScrollPos;
/** Scroll position */
int ScrollPos;
/** Remember current store while displaying a dialog */
TalkID OldActiveStore;
/** Temporary item used to hold the item being traded */
Item TempItem;

std::vector<std::pair<std::string, std::vector<TownerDialogOption>>> ExtraTownerOptions;

const char *TownerNameForTalkID(TalkID s)
{
	switch (s) {
	case TalkID::Smith: return "griswold";
	case TalkID::Witch: return "adria";
	case TalkID::Boy: return "wirt";
	case TalkID::Healer: return "pepin";
	case TalkID::Storyteller: return "cain";
	case TalkID::Tavern: return "ogden";
	case TalkID::Drunk: return "farnham";
	case TalkID::Barmaid: return "gillian";
	default: return nullptr;
	}
}

/** Finds the entry for a towner in ExtraTownerOptions, or nullptr if none. */
static std::vector<TownerDialogOption> *FindExtraTownerOptions(std::string_view townerName)
{
	for (auto &[name, opts] : ExtraTownerOptions) {
		if (name == townerName)
			return &opts;
	}
	return nullptr;
}

void RegisterTownerDialogOption(std::string_view townerName,
    std::function<std::string()> getLabel,
    std::function<void()> onSelect)
{
	// Validate that the towner name is known.
	bool found = false;
	for (const auto &[id, shortName] : TownerShortNames) {
		if (shortName == townerName) {
			found = true;
			break;
		}
	}
	if (!found) {
		LogWarn("RegisterTownerDialogOption: unknown towner name \"{}\"", townerName);
	}

	if (auto *opts = FindExtraTownerOptions(townerName); opts != nullptr) {
		opts->push_back({ std::move(getLabel), std::move(onSelect) });
	} else {
		std::vector<TownerDialogOption> newOpts;
		newOpts.push_back({ std::move(getLabel), std::move(onSelect) });
		ExtraTownerOptions.emplace_back(std::string(townerName), std::move(newOpts));
	}
}

/**
 * Maps dialog line number to ExtraTownerOptions vector index for
 * options visible in the current dialog session.
 * Indexed by text line number (0..NumStoreLines-1).
 */
static std::optional<size_t> CurrentExtraOptionIndices[NumStoreLines];

void ClearTownerDialogOptions()
{
	ExtraTownerOptions.clear();
	std::fill(std::begin(CurrentExtraOptionIndices), std::end(CurrentExtraOptionIndices), std::nullopt);
}

namespace {

/** The current towner being interacted with */
_talker_id TownerId;

/** Is the current dialog full size */
bool IsTextFullSize;

/** Number of text lines in the current dialog */
int NumTextLines;

struct STextStruct {
	enum Type : uint8_t {
		Label,
		Divider,
		Selectable,
	};

	std::string text;
	int _sval;
	int y;
	UiFlags flags;
	Type type;
	uint8_t _sx;
	uint8_t _syoff;

	[[nodiscard]] bool isDivider() const
	{
		return type == Divider;
	}
	[[nodiscard]] bool isSelectable() const
	{
		return type == Selectable;
	}

	[[nodiscard]] bool hasText() const
	{
		return !text.empty();
	}
};

/** Text lines */
STextStruct TextLine[NumStoreLines];

/** Whether to render the player's gold amount in the top left */
bool RenderGold;

/** Does the current panel have a scrollbar */
bool HasScrollbar;
/** Next scroll position */
int NextScrollPos;
/** Previous scroll position */
int PreviousScrollPos;
/** Countdown for the push state of the scroll up button */
int8_t CountdownScrollUp;
/** Countdown for the push state of the scroll down button */
int8_t CountdownScrollDown;

/** Pending live-shelf purchase context while TalkID::Confirm is open. */
struct ShelfBuyContext {
	bool active = false;
	ShelfVendor vendor = ShelfVendor::Smith;
	int itemIndex = -1;
};
ShelfBuyContext ShelfBuyPending;

/** Session-only ledger of items bought from Griswold in town (cleared on entering a dungeon). */
struct SmithReturnEntry {
	uint32_t seed = 0;
	_item_indexes idIdx = IDI_NONE;
	uint16_t createInfo = 0;
	int price = 0;
	bool isPremium = false;
};
std::vector<SmithReturnEntry> SmithReturnLedger;
/** Maps each PlayerItems[i] row in TalkID::SmithReturn to its SmithReturnLedger index. */
int SmithReturnLedgerIndexes[48];

void GivePlayerGold(Player &player, int amount)
{
	if (amount <= 0)
		return;
	const int remainder = AddGoldToInventory(player, amount);
	player._pGold = CalculateGold(player);
	if (remainder > 0) {
		Stash.gold += remainder;
		Stash.dirty = true;
	}
}

void RecordSmithPurchase(const Item &item, int price, bool isPremium)
{
	SmithReturnLedger.push_back({ item._iSeed, item.IDidx, item._iCreateInfo, price, isPremium });
}

bool MatchesReturnEntry(const Item &item, const SmithReturnEntry &entry)
{
	return !item.isEmpty()
	    && item._iSeed == entry.seed
	    && item.IDidx == entry.idIdx
	    && item._iCreateInfo == entry.createInfo;
}

constexpr int PaddingTop = 32;

// For most languages, line height is always 12.
// This includes blank lines and divider line.
constexpr int SmallLineHeight = 12;
constexpr int SmallTextHeight = 12;

// For larger small fonts (Chinese and Japanese), text lines are
// taller and overflow.
// We space out blank lines a bit more to give space to 3-line store items.
constexpr int LargeLineHeight = SmallLineHeight + 1;
constexpr int LargeTextHeight = 18;

/**
 * The line index with the Back / Leave button.
 * This is a special button that is always the last line.
 *
 * For lists with a scrollbar, it is not selectable (mouse-only).
 */
int BackButtonLine()
{
	if (IsSmallFontTall()) {
		return HasScrollbar ? 21 : 20;
	}
	return 22;
}

int LineHeight()
{
	return IsSmallFontTall() ? LargeLineHeight : SmallLineHeight;
}

int TextHeight()
{
	return IsSmallFontTall() ? LargeTextHeight : SmallTextHeight;
}

void CalculateLineHeights()
{
	TextLine[0].y = 0;
	if (IsSmallFontTall()) {
		for (int i = 1; i < NumStoreLines; ++i) {
			// Space out consecutive text lines, unless they are both selectable (never the case currently).
			if (TextLine[i].hasText() && TextLine[i - 1].hasText() && !(TextLine[i].isSelectable() && TextLine[i - 1].isSelectable())) {
				TextLine[i].y = TextLine[i - 1].y + LargeTextHeight;
			} else {
				TextLine[i].y = i * LargeLineHeight;
			}
		}
	} else {
		for (int i = 1; i < NumStoreLines; ++i) {
			TextLine[i].y = i * SmallLineHeight;
		}
	}
}

void DrawSTextBack(const Surface &out)
{
	const Point uiPosition = GetUIRectangle().position;
	ClxDraw(out, { uiPosition.x + 320 + 24, 327 + uiPosition.y }, (*pSTextBoxCels)[0]);
	DrawHalfTransparentRectTo(out, uiPosition.x + 347, uiPosition.y + 28, 265, 297);
}

void DrawSSlider(const Surface &out, int y1, int y2)
{
	const Point uiPosition = GetUIRectangle().position;
	int yd1 = (y1 * 12) + 44 + uiPosition.y;
	const int yd2 = (y2 * 12) + 44 + uiPosition.y;
	if (CountdownScrollUp != -1)
		ClxDraw(out, { uiPosition.x + 601, yd1 }, (*pSTextSlidCels)[11]);
	else
		ClxDraw(out, { uiPosition.x + 601, yd1 }, (*pSTextSlidCels)[9]);
	if (CountdownScrollDown != -1)
		ClxDraw(out, { uiPosition.x + 601, yd2 }, (*pSTextSlidCels)[10]);
	else
		ClxDraw(out, { uiPosition.x + 601, yd2 }, (*pSTextSlidCels)[8]);
	yd1 += 12;
	int yd3 = yd1;
	for (; yd3 < yd2; yd3 += 12) {
		ClxDraw(out, { uiPosition.x + 601, yd3 }, (*pSTextSlidCels)[13]);
	}
	if (CurrentTextLine == BackButtonLine())
		yd3 = OldTextLine;
	else
		yd3 = CurrentTextLine;
	if (CurrentItemIndex > 1)
		yd3 = 1000 * (ScrollPos + ((yd3 - PreviousScrollPos) / 4)) / (CurrentItemIndex - 1) * (y2 * 12 - y1 * 12 - 24) / 1000;
	else
		yd3 = 0;
	ClxDraw(out, { uiPosition.x + 601, ((y1 + 1) * 12) + 44 + uiPosition.y + yd3 }, (*pSTextSlidCels)[12]);
}

void AddSLine(size_t y)
{
	TextLine[y]._sx = 0;
	TextLine[y]._syoff = 0;
	TextLine[y].text.clear();
	TextLine[y].text.shrink_to_fit();
	TextLine[y].type = STextStruct::Divider;
}

void AddSTextVal(size_t y, int val)
{
	TextLine[y]._sval = val;
}

void AddSText(uint8_t x, size_t y, std::string_view text, UiFlags flags, bool sel)
{
	TextLine[y]._sx = x;
	TextLine[y]._syoff = 0;
	TextLine[y].text.clear();
	TextLine[y].text.append(text);
	TextLine[y].flags = flags;
	TextLine[y].type = sel ? STextStruct::Selectable : STextStruct::Label;
}

/** A row of a top-level towner menu. */
struct TownerMenuEntry {
	int line;
	std::string text;
	UiFlags flags;
	bool selectable;
};

/** Entries of the top-level towner menu being built. StartStore draws them with DrawTownerMenu. */
std::vector<TownerMenuEntry> TownerMenuEntries;

/** Adds a selectable option to the towner menu being built. */
void AddMenuEntry(int line, std::string_view text)
{
	TownerMenuEntries.push_back({ line, std::string(text), UiFlags::ColorWhite | UiFlags::AlignCenter, true });
}

/** Adds the selectable "Talk to <towner>" option to the towner menu being built. */
void AddTalkMenuEntry(int line, std::string_view text)
{
	TownerMenuEntries.push_back({ line, std::string(text), UiFlags::ColorBlue | UiFlags::AlignCenter, true });
}

/** Adds a plain, non-selectable text row to the towner menu being built. */
void AddMenuLabel(int line, std::string_view text)
{
	TownerMenuEntries.push_back({ line, std::string(text), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false });
}

/** Draws the towner menu being built into TextLine. */
void DrawTownerMenu()
{
	for (const TownerMenuEntry &entry : TownerMenuEntries) {
		AddSText(0, entry.line, entry.text, entry.flags, entry.selectable);
	}
	TownerMenuEntries.clear();
}

void AddOptionsBackButton()
{
	const int line = BackButtonLine();
	AddSText(0, line, _("Back"), UiFlags::ColorWhite | UiFlags::AlignCenter, true);
	TextLine[line]._syoff = IsSmallFontTall() ? 0 : 6;
}

void AddItemListBackButton(bool selectable = false)
{
	const int line = BackButtonLine();
	const std::string_view text = _("Back");
	if (!selectable && IsSmallFontTall()) {
		AddSText(0, line, text, UiFlags::ColorWhite | UiFlags::AlignRight, selectable);
	} else {
		AddSLine(line - 1);
		AddSText(0, line, text, UiFlags::ColorWhite | UiFlags::AlignCenter, selectable);
		TextLine[line]._syoff = 6;
	}
}

void PrintStoreItem(const Item &item, int l, UiFlags flags)
{
	std::string productLine;

	if (item._iIdentified) {
		if (item._iMagical != ITEM_QUALITY_UNIQUE) {
			if (item._iPrePower != -1) {
				productLine.append(PrintItemPower(item._iPrePower, item));
			}
		}
		if (item._iSufPower != -1) {
			if (!productLine.empty())
				productLine.append(_(",  "));
			productLine.append(PrintItemPower(item._iSufPower, item));
		}
	}
	if (item._iMiscId == IMISC_STAFF && item._iMaxCharges != 0) {
		if (!productLine.empty())
			productLine.append(_(",  "));
		productLine.append(FormatRuntime(_("Charges: {:d}/{:d}"), item._iCharges, item._iMaxCharges));
	}
	if (!productLine.empty()) {
		AddSText(40, l, productLine, flags, false);
		l++;
		productLine.clear();
	}

	if (item._itype != ItemType::Misc) {
		if (item._iClass == ICLASS_WEAPON)
			productLine = FormatRuntime(_("Damage: {:d}-{:d}  "), item._iMinDam, item._iMaxDam);
		else if (item._iClass == ICLASS_ARMOR)
			productLine = FormatRuntime(_("Armor: {:d}  "), item._iAC);
		if (item._iMaxDur != DUR_INDESTRUCTIBLE && item._iMaxDur != 0)
			productLine += FormatRuntime(_("Dur: {:d}/{:d}"), item._iDurability, item._iMaxDur);
		else
			productLine.append(_("Indestructible"));
	}

	int8_t str = item._iMinStr;
	uint8_t mag = item._iMinMag;
	int8_t dex = item._iMinDex;

	if (str != 0 || mag != 0 || dex != 0) {
		if (!productLine.empty())
			productLine.append(_(",  "));
		productLine.append(_("Required:"));
		if (str != 0)
			productLine.append(FormatRuntime(_(" {:d} Str"), str));
		if (mag != 0)
			productLine.append(FormatRuntime(_(" {:d} Mag"), mag));
		if (dex != 0)
			productLine.append(FormatRuntime(_(" {:d} Dex"), dex));
	}
	AddSText(40, l++, productLine, flags, false);
}

void ScrollVendorStore(std::span<Item> itemData, int storeLimit, int idx, int selling = true)
{
	ClearSText(5, 21);
	PreviousScrollPos = 5;

	for (int l = 5; l < 20 && idx < storeLimit; l += 4) {
		const Item &item = itemData[idx];
		const UiFlags itemColor = item.getTextColorWithStatCheck();
		AddSText(20, l, item.getName(), itemColor, true);
		AddSTextVal(l, item._iIdentified ? item._iIvalue : item._ivalue);
		PrintStoreItem(item, l + 1, itemColor);
		NextScrollPos = l;
		idx++;
	}
	if (selling) {
		if (CurrentTextLine != -1 && !TextLine[CurrentTextLine].isSelectable() && CurrentTextLine != BackButtonLine())
			CurrentTextLine = NextScrollPos;
	} else {
		NumTextLines = std::max(storeLimit - 4, 0);
	}
}

void ScrollSmithSell(int idx)
{
	ScrollVendorStore(PlayerItems, CurrentItemIndex, idx, false);
}

void StartSmith()
{
	IsTextFullSize = false;
	HasScrollbar = false;
	AddSText(0, 1, _("Welcome to the"), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddSText(0, 3, _("Blacksmith's shop"), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddSText(0, 7, _("Would you like to:"), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddTalkMenuEntry(10, FormatRuntime(_("Talk to {:s}"), GetTownerShortName(TOWN_SMITH)));
	AddMenuEntry(12, _("Repair items"));
	AddMenuEntry(14, _("Sell items"));
	AddMenuEntry(16, _("Return item"));
	AddMenuEntry(18, _("Leave the shop"));
	AddSLine(5);
	CurrentItemIndex = 20;
}

void AddStoreHoldRepair(Item itm, int8_t idx)
{
	const int cost = GetRepairCost(itm);
	PlayerItems[CurrentItemIndex] = itm;
	PlayerItems[CurrentItemIndex]._ivalue = cost;
	PlayerItems[CurrentItemIndex]._iIvalue = cost;
	PlayerItemIndexes[CurrentItemIndex] = idx;
	CurrentItemIndex++;
}

void StartSmithRepair()
{
	IsTextFullSize = true;
	CurrentItemIndex = 0;

	for (auto &item : PlayerItems) {
		item.clear();
	}

	const Player &myPlayer = *MyPlayer;
	static constexpr std::array<std::pair<inv_body_loc, int8_t>, 4> RepairBodySlots = { {
		{ INVLOC_HEAD, -1 },
		{ INVLOC_CHEST, -2 },
		{ INVLOC_HAND_LEFT, -3 },
		{ INVLOC_HAND_RIGHT, -4 },
	} };
	for (const auto &[loc, idx] : RepairBodySlots) {
		if (GetRepairCost(myPlayer.InvBody[loc]) > 0)
			AddStoreHoldRepair(myPlayer.InvBody[loc], idx);
	}
	for (int i = 0; i < myPlayer._pNumInv; i++) {
		if (CurrentItemIndex >= 48)
			break;
		if (GetRepairCost(myPlayer.InvList[i]) > 0)
			AddStoreHoldRepair(myPlayer.InvList[i], static_cast<int8_t>(i));
	}

	if (CurrentItemIndex == 0) {
		HasScrollbar = false;
		RenderGold = true;
		AddSText(20, 1, _("You have nothing to repair."), UiFlags::ColorWhitegold, false);
		AddSLine(3);
		AddItemListBackButton(/*selectable=*/true);
		return;
	}

	HasScrollbar = true;
	ScrollPos = 0;
	NumTextLines = CurrentItemIndex;

	RenderGold = true;
	AddSText(20, 1, _("Repair which item?"), UiFlags::ColorWhitegold, false);
	AddSLine(3);
	ScrollSmithSell(ScrollPos);
	AddItemListBackButton();
}

void StartSmithSell()
{
	IsTextFullSize = true;
	CurrentItemIndex = 0;

	for (auto &item : PlayerItems) {
		item.clear();
	}

	const Player &myPlayer = *MyPlayer;
	for (int i = 0; i < myPlayer._pNumInv; i++) {
		if (CurrentItemIndex >= 48)
			break;
		const Item &item = myPlayer.InvList[i];
		if (!SmithWillBuy(item))
			continue;
		const int baseVal = (item._iMagical != ITEM_QUALITY_NORMAL && item._iIdentified) ? item._iIvalue : item._ivalue;
		const int sellPrice = std::max(baseVal / 4, 1);
		PlayerItems[CurrentItemIndex] = item;
		PlayerItems[CurrentItemIndex]._ivalue = sellPrice;
		PlayerItems[CurrentItemIndex]._iIvalue = sellPrice;
		PlayerItemIndexes[CurrentItemIndex] = static_cast<int8_t>(i);
		CurrentItemIndex++;
	}

	if (CurrentItemIndex == 0) {
		HasScrollbar = false;
		RenderGold = true;
		AddSText(20, 1, _("You have nothing to sell."), UiFlags::ColorWhitegold, false);
		AddSLine(3);
		AddItemListBackButton(/*selectable=*/true);
		return;
	}

	HasScrollbar = true;
	ScrollPos = 0;
	NumTextLines = CurrentItemIndex;

	RenderGold = true;
	AddSText(20, 1, _("Which item is for sale?"), UiFlags::ColorWhitegold, false);
	AddSLine(3);
	ScrollSmithSell(ScrollPos);
	AddItemListBackButton();
}

void StartSmithReturn()
{
	IsTextFullSize = true;
	CurrentItemIndex = 0;

	for (auto &item : PlayerItems) {
		item.clear();
	}
	std::fill(std::begin(SmithReturnLedgerIndexes), std::end(SmithReturnLedgerIndexes), -1);

	const Player &myPlayer = *MyPlayer;
	std::vector<bool> ledgerUsed(SmithReturnLedger.size(), false);

	const auto tryMatchItem = [&](const Item &item, int8_t slotIdx) {
		if (CurrentItemIndex >= 48 || item.isEmpty())
			return;
		for (size_t li = 0; li < SmithReturnLedger.size(); li++) {
			if (ledgerUsed[li] || !MatchesReturnEntry(item, SmithReturnLedger[li]))
				continue;
			ledgerUsed[li] = true;
			PlayerItems[CurrentItemIndex] = item;
			PlayerItems[CurrentItemIndex]._ivalue = SmithReturnLedger[li].price;
			PlayerItems[CurrentItemIndex]._iIvalue = SmithReturnLedger[li].price;
			PlayerItemIndexes[CurrentItemIndex] = slotIdx;
			SmithReturnLedgerIndexes[CurrentItemIndex] = static_cast<int>(li);
			CurrentItemIndex++;
			break;
		}
	};

	// Check inventory first, then equipped slots (in case AutoEquip equipped the bought item)
	for (int i = 0; i < myPlayer._pNumInv; i++) {
		tryMatchItem(myPlayer.InvList[i], static_cast<int8_t>(i));
	}
	for (int b = 0; b < NUM_INVLOC; b++) {
		tryMatchItem(myPlayer.InvBody[b], static_cast<int8_t>(-1 - b));
	}

	if (CurrentItemIndex == 0) {
		HasScrollbar = false;
		RenderGold = true;
		AddSText(20, 1, _("You have nothing to return."), UiFlags::ColorWhitegold, false);
		AddSLine(3);
		AddItemListBackButton(/*selectable=*/true);
		return;
	}

	HasScrollbar = true;
	ScrollPos = 0;
	NumTextLines = CurrentItemIndex;

	RenderGold = true;
	AddSText(20, 1, _("Return which item?"), UiFlags::ColorWhitegold, false);
	AddSLine(3);
	ScrollSmithSell(ScrollPos);
	AddItemListBackButton();
}

uint32_t TotalPlayerGold()
{
	return MyPlayer->_pGold + Stash.gold;
}

void StartWitch()
{
	IsTextFullSize = false;
	HasScrollbar = false;
	AddSText(0, 2, _("Witch's shack"), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddSText(0, 9, _("Would you like to:"), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddTalkMenuEntry(12, FormatRuntime(_("Talk to {:s}"), GetTownerShortName(TOWN_WITCH)));
	AddMenuEntry(14, _("Buy / Sell"));
	AddMenuEntry(16, _("Recharge staves"));
	AddMenuEntry(18, _("Leave the shack"));
	AddSLine(4);

	CurrentItemIndex = 20;
}

bool WitchRechargeOk(int i)
{
	const auto &item = MyPlayer->InvList[i];

	if (item._itype == ItemType::Staff && item._iCharges != item._iMaxCharges) {
		return true;
	}

	if ((item._iMiscId == IMISC_UNIQUE || item._iMiscId == IMISC_STAFF) && item._iCharges < item._iMaxCharges) {
		return true;
	}

	return false;
}

void AddStoreHoldRecharge(Item itm, int8_t i)
{
	PlayerItems[CurrentItemIndex] = itm;
	PlayerItems[CurrentItemIndex]._ivalue += GetSpellData(itm._iSpell).staffCost();
	PlayerItems[CurrentItemIndex]._ivalue = PlayerItems[CurrentItemIndex]._ivalue * (PlayerItems[CurrentItemIndex]._iMaxCharges - PlayerItems[CurrentItemIndex]._iCharges) / (PlayerItems[CurrentItemIndex]._iMaxCharges * 2);
	PlayerItems[CurrentItemIndex]._iIvalue = PlayerItems[CurrentItemIndex]._ivalue;
	PlayerItemIndexes[CurrentItemIndex] = i;
	CurrentItemIndex++;
}

void StartWitchRecharge()
{
	IsTextFullSize = true;
	bool rechargeok = false;
	CurrentItemIndex = 0;

	for (auto &item : PlayerItems) {
		item.clear();
	}

	const Player &myPlayer = *MyPlayer;
	const auto &leftHand = myPlayer.InvBody[INVLOC_HAND_LEFT];

	if ((leftHand._itype == ItemType::Staff || leftHand._iMiscId == IMISC_UNIQUE) && leftHand._iCharges != leftHand._iMaxCharges) {
		rechargeok = true;
		AddStoreHoldRecharge(leftHand, -1);
	}

	for (int i = 0; i < myPlayer._pNumInv; i++) {
		if (CurrentItemIndex >= 48)
			break;
		if (WitchRechargeOk(i)) {
			rechargeok = true;
			AddStoreHoldRecharge(myPlayer.InvList[i], i);
		}
	}

	if (!rechargeok) {
		HasScrollbar = false;

		RenderGold = true;
		AddSText(20, 1, _("You have nothing to recharge."), UiFlags::ColorWhitegold, false);
		AddSLine(3);
		AddItemListBackButton(/*selectable=*/true);
		return;
	}

	HasScrollbar = true;
	ScrollPos = 0;
	NumTextLines = myPlayer._pNumInv;

	RenderGold = true;
	AddSText(20, 1, _("Recharge which item?"), UiFlags::ColorWhitegold, false);
	AddSLine(3);
	ScrollSmithSell(ScrollPos);
	AddItemListBackButton();
}

void StoreNoMoney()
{
	StartStore(OldActiveStore);
	HasScrollbar = false;
	IsTextFullSize = true;
	RenderGold = true;
	ClearSText(5, 23);
	if (OldActiveStore == TalkID::None) {
		AddSText(20, 1, _("Griswold's Smithy"), UiFlags::ColorWhitegold, false);
		AddSLine(3);
	}
	AddSText(0, 14, _("You do not have enough gold"), UiFlags::ColorWhite | UiFlags::AlignCenter, true);
}

void StoreNoRoom()
{
	StartStore(OldActiveStore);
	HasScrollbar = false;
	ClearSText(5, 23);
	if (OldActiveStore == TalkID::None) {
		IsTextFullSize = true;
		RenderGold = true;
		AddSText(20, 1, _("Griswold's Smithy"), UiFlags::ColorWhitegold, false);
		AddSLine(3);
	}
	AddSText(0, 14, _("You do not have enough room in inventory"), UiFlags::ColorWhite | UiFlags::AlignCenter, true);
}

void StoreConfirm(Item &item)
{
	StartStore(OldActiveStore);
	HasScrollbar = false;
	ClearSText(5, 23);

	std::string_view prompt;

	if (OldActiveStore == TalkID::None && ShelfBuyPending.active) {
		IsTextFullSize = true;
		RenderGold = true;
		AddSText(20, 1, ShelfBuyPending.vendor == ShelfVendor::Healer ? _("Pepin's Clinic") : _("Griswold's Smithy"), UiFlags::ColorWhitegold, false);
		AddSLine(3);
		prompt = _("Are you sure you want to buy this item?");
	} else {
		switch (OldActiveStore) {
		case TalkID::SmithRepair:
			prompt = _("Are you sure you want to repair this item?");
			break;
		case TalkID::SmithSell:
			prompt = _("Are you sure you want to sell this item?");
			break;
		case TalkID::SmithReturn:
			prompt = _("Are you sure you want to return this item?");
			break;
		case TalkID::StorytellerIdentify:
			prompt = _("Are you sure you want to identify this item?");
			break;
		case TalkID::WitchRecharge:
			prompt = _("Are you sure you want to recharge this item?");
			break;
		default:
			app_fatal(StrCat("Unknown store dialog ", static_cast<int>(OldActiveStore)));
		}
	}

	const UiFlags itemColor = item.getTextColorWithStatCheck();
	AddSText(20, 8, item.getName(), itemColor, false);
	AddSTextVal(8, item._iIvalue);
	PrintStoreItem(item, 9, itemColor);

	AddSText(0, 15, prompt, UiFlags::ColorWhite | UiFlags::AlignCenter, false);
	AddSText(0, 18, _("Yes"), UiFlags::ColorWhite | UiFlags::AlignCenter, true);
	AddSText(0, 20, _("No"), UiFlags::ColorWhite | UiFlags::AlignCenter, true);
}

void StartBoy()
{
	IsTextFullSize = false;
	HasScrollbar = false;
	AddSText(0, 2, GetTownerFullName(TOWN_PEGBOY), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddSLine(5);
	if (!BoyItem.isEmpty()) {
		AddTalkMenuEntry(8, FormatRuntime(_("Talk to {:s}"), GetTownerShortName(TOWN_PEGBOY)));
		AddMenuLabel(12, _("I have something for sale,"));
		AddMenuLabel(14, _("but it will cost 50 gold"));
		AddMenuLabel(16, _("just to take a look. "));
		AddMenuEntry(18, _("What have you got?"));
		AddMenuEntry(20, _("Say goodbye"));
	} else {
		AddTalkMenuEntry(12, FormatRuntime(_("Talk to {:s}"), GetTownerShortName(TOWN_PEGBOY)));
		AddMenuEntry(18, _("Say goodbye"));
	}
}

void HealPlayer()
{
	Player &myPlayer = *MyPlayer;

	const bool needsHeal = myPlayer._pHitPoints != myPlayer._pMaxHP || myPlayer.blackDeathDrain > 0;
	if (myPlayer.blackDeathDrain > 0) {
		myPlayer.blackDeathDrain = 0;
		CalcPlrInv(myPlayer, false);
	}
	if (needsHeal) {
		PlaySFX(SfxID::CastHealing);
	}
	myPlayer._pHitPoints = myPlayer._pMaxHP;
	myPlayer._pHPBase = myPlayer._pMaxHPBase;
	RedrawComponent(PanelDrawComponent::Health);
}

void StartHealer()
{
	HealPlayer();
	IsTextFullSize = false;
	HasScrollbar = false;
	AddSText(0, 1, _("Welcome to the"), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddSText(0, 3, _("Healer's home"), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddSText(0, 9, _("Would you like to:"), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddTalkMenuEntry(12, FormatRuntime(_("Talk to {:s}"), GetTownerShortName(TOWN_HEALER)));
	AddMenuEntry(14, _("Buy items"));
	AddMenuEntry(18, _("Leave Healer's home"));
	AddSLine(5);
	CurrentItemIndex = 20;
}

void StartStoryteller()
{
	IsTextFullSize = false;
	HasScrollbar = false;
	AddSText(0, 2, _("The Town Elder"), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddSText(0, 9, _("Would you like to:"), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddTalkMenuEntry(12, FormatRuntime(_("Talk to {:s}"), GetTownerShortName(TOWN_STORY)));
	AddMenuEntry(14, _("Identify an item"));
	AddMenuEntry(18, _("Say goodbye"));
	AddSLine(5);
}

bool IdItemOk(Item *i)
{
	if (i->isEmpty()) {
		return false;
	}
	if (i->_iMagical == ITEM_QUALITY_NORMAL) {
		return false;
	}
	return !i->_iIdentified;
}

void AddStoreHoldId(Item itm, int8_t i)
{
	PlayerItems[CurrentItemIndex] = itm;
	PlayerItems[CurrentItemIndex]._ivalue = 100;
	PlayerItems[CurrentItemIndex]._iIvalue = 100;
	PlayerItemIndexes[CurrentItemIndex] = i;
	CurrentItemIndex++;
}

void StartStorytellerIdentify()
{
	bool idok = false;
	IsTextFullSize = true;
	CurrentItemIndex = 0;

	for (auto &item : PlayerItems) {
		item.clear();
	}

	Player &myPlayer = *MyPlayer;

	auto &helmet = myPlayer.InvBody[INVLOC_HEAD];
	if (IdItemOk(&helmet)) {
		idok = true;
		AddStoreHoldId(helmet, -1);
	}

	auto &armor = myPlayer.InvBody[INVLOC_CHEST];
	if (IdItemOk(&armor)) {
		idok = true;
		AddStoreHoldId(armor, -2);
	}

	auto &leftHand = myPlayer.InvBody[INVLOC_HAND_LEFT];
	if (IdItemOk(&leftHand)) {
		idok = true;
		AddStoreHoldId(leftHand, -3);
	}

	auto &rightHand = myPlayer.InvBody[INVLOC_HAND_RIGHT];
	if (IdItemOk(&rightHand)) {
		idok = true;
		AddStoreHoldId(rightHand, -4);
	}

	auto &leftRing = myPlayer.InvBody[INVLOC_RING_LEFT];
	if (IdItemOk(&leftRing)) {
		idok = true;
		AddStoreHoldId(leftRing, -5);
	}

	auto &rightRing = myPlayer.InvBody[INVLOC_RING_RIGHT];
	if (IdItemOk(&rightRing)) {
		idok = true;
		AddStoreHoldId(rightRing, -6);
	}

	auto &amulet = myPlayer.InvBody[INVLOC_AMULET];
	if (IdItemOk(&amulet)) {
		idok = true;
		AddStoreHoldId(amulet, -7);
	}

	for (int i = 0; i < myPlayer._pNumInv; i++) {
		if (CurrentItemIndex >= 48)
			break;
		auto &item = myPlayer.InvList[i];
		if (IdItemOk(&item)) {
			idok = true;
			AddStoreHoldId(item, i);
		}
	}

	if (!idok) {
		HasScrollbar = false;

		RenderGold = true;
		AddSText(20, 1, _("You have nothing to identify."), UiFlags::ColorWhitegold, false);
		AddSLine(3);
		AddItemListBackButton(/*selectable=*/true);
		return;
	}

	HasScrollbar = true;
	ScrollPos = 0;
	NumTextLines = myPlayer._pNumInv;

	RenderGold = true;
	AddSText(20, 1, _("Identify which item?"), UiFlags::ColorWhitegold, false);
	AddSLine(3);

	ScrollSmithSell(ScrollPos);
	AddItemListBackButton();
}

void StartStorytellerIdentifyShow(Item &item)
{
	StartStore(OldActiveStore);
	HasScrollbar = false;
	ClearSText(5, 23);

	const UiFlags itemColor = item.getTextColorWithStatCheck();

	AddSText(0, 7, _("This item is:"), UiFlags::ColorWhite | UiFlags::AlignCenter, false);
	AddSText(20, 11, item.getName(), itemColor, false);
	PrintStoreItem(item, 12, itemColor);
	AddSText(0, 18, _("Done"), UiFlags::ColorWhite | UiFlags::AlignCenter, true);
}

void StartTalk()
{
	int la;

	IsTextFullSize = false;
	HasScrollbar = false;
	AddSText(0, 2, FormatRuntime(_("Talk to {:s}"), GetTownerShortName(TownerId)), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddSLine(5);
	if (gbIsSpawn) {
		AddSText(0, 10, FormatRuntime(_("Talking to {:s}"), GetTownerShortName(TownerId)), UiFlags::ColorWhite | UiFlags::AlignCenter, false);
		AddSText(0, 12, _("is not available"), UiFlags::ColorWhite | UiFlags::AlignCenter, false);
		AddSText(0, 14, _("in the shareware"), UiFlags::ColorWhite | UiFlags::AlignCenter, false);
		AddSText(0, 16, _("version"), UiFlags::ColorWhite | UiFlags::AlignCenter, false);
		AddOptionsBackButton();
		return;
	}

	int sn = 0;
	for (auto &quest : Quests) {
		if (quest._qactive == QUEST_ACTIVE && GetTownerQuestDialog(TownerId, quest._qidx) != TEXT_NONE && quest._qlog)
			sn++;
	}

	if (sn > 6) {
		sn = 14 - (sn / 2);
		la = 1;
	} else {
		sn = 15 - sn;
		la = 2;
	}

	const int sn2 = sn - 2;

	for (auto &quest : Quests) {
		if (quest._qactive == QUEST_ACTIVE && GetTownerQuestDialog(TownerId, quest._qidx) != TEXT_NONE && quest._qlog) {
			AddSText(0, sn, _(QuestsData[quest._qidx]._qlstr), UiFlags::ColorWhite | UiFlags::AlignCenter, true);
			sn += la;
		}
	}
	AddSText(0, sn2, _("Gossip"), UiFlags::ColorBlue | UiFlags::AlignCenter, true);
	AddOptionsBackButton();
}

void StartTavern()
{
	IsTextFullSize = false;
	HasScrollbar = false;
	AddSText(0, 1, _("Welcome to the"), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddSText(0, 3, _("Rising Sun"), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddSText(0, 9, _("Would you like to:"), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddTalkMenuEntry(12, FormatRuntime(_("Talk to {:s}"), GetTownerShortName(TOWN_TAVERN)));
	AddMenuEntry(18, _("Leave the tavern"));
	AddSLine(5);
	CurrentItemIndex = 20;
}

void StartBarmaid()
{
	IsTextFullSize = false;
	HasScrollbar = false;
	AddSText(0, 2, GetTownerShortName(TOWN_BMAID), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddSText(0, 9, _("Would you like to:"), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddTalkMenuEntry(12, FormatRuntime(_("Talk to {:s}"), GetTownerShortName(TOWN_BMAID)));
	AddMenuEntry(14, _("Access Storage"));
	AddMenuEntry(18, _("Say goodbye"));
	AddSLine(5);
	CurrentItemIndex = 20;
}

void StartDrunk()
{
	IsTextFullSize = false;
	HasScrollbar = false;
	AddSText(0, 2, GetTownerFullName(TOWN_DRUNK), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddSText(0, 9, _("Would you like to:"), UiFlags::ColorWhitegold | UiFlags::AlignCenter, false);
	AddTalkMenuEntry(12, FormatRuntime(_("Talk to {:s}"), GetTownerShortName(TOWN_DRUNK)));
	AddMenuEntry(18, _("Say Goodbye"));
	AddSLine(5);
	CurrentItemIndex = 20;
}

void SmithEnter()
{
	switch (CurrentTextLine) {
	case 10:
		TownerId = TOWN_SMITH;
		OldTextLine = 10;
		OldActiveStore = TalkID::Smith;
		StartStore(TalkID::Gossip);
		break;
	case 12:
		StartStore(TalkID::SmithRepair);
		break;
	case 14:
		StartStore(TalkID::SmithSell);
		break;
	case 16:
		StartStore(TalkID::SmithReturn);
		break;
	case 18:
		ActiveStore = TalkID::None;
		break;
	}
}

void SmithRepairItem(int price)
{
	const int idx = OldScrollPos + ((OldTextLine - PreviousScrollPos) / 4);
	Player &myPlayer = *MyPlayer;
	const int8_t slot = PlayerItemIndexes[idx];
	if (slot < 0) {
		static constexpr inv_body_loc Worn[] = { INVLOC_HEAD, INVLOC_CHEST, INVLOC_HAND_LEFT, INVLOC_HAND_RIGHT };
		const int w = -slot - 1;
		if (w >= 0 && w < 4) {
			myPlayer.InvBody[Worn[w]]._iDurability = myPlayer.InvBody[Worn[w]]._iMaxDur;
			NetSendCmdChItem(true, static_cast<uint8_t>(Worn[w]));
		}
	} else if (slot < myPlayer._pNumInv) {
		myPlayer.InvList[slot]._iDurability = myPlayer.InvList[slot]._iMaxDur;
		NetSyncInvItem(myPlayer, slot);
	}
	TakePlrsMoney(price);
	PlaySFX(SfxID::ItemGold);
	CalcPlrInv(myPlayer, true);
}

void SmithRepairEnter()
{
	if (CurrentTextLine == BackButtonLine()) {
		StartStore(TalkID::Smith);
		CurrentTextLine = 12;
		return;
	}

	OldActiveStore = TalkID::SmithRepair;
	OldTextLine = CurrentTextLine;
	OldScrollPos = ScrollPos;

	const int idx = ScrollPos + ((CurrentTextLine - PreviousScrollPos) / 4);
	if (!PlayerCanAfford(PlayerItems[idx]._iIvalue)) {
		StartStore(TalkID::NoMoney);
		return;
	}

	TempItem = PlayerItems[idx];
	StartStore(TalkID::Confirm);
}

void SmithSellItem(int price)
{
	const int idx = OldScrollPos + ((OldTextLine - PreviousScrollPos) / 4);
	Player &myPlayer = *MyPlayer;
	const int8_t slot = PlayerItemIndexes[idx];
	if (slot >= 0 && slot < myPlayer._pNumInv) {
		myPlayer.RemoveInvItem(slot);
	}
	GivePlayerGold(myPlayer, price);
	PlaySFX(SfxID::ItemGold);
	CalcPlrInv(myPlayer, true);
}

void SmithSellEnter()
{
	if (CurrentTextLine == BackButtonLine()) {
		StartStore(TalkID::Smith);
		CurrentTextLine = 14;
		return;
	}

	OldActiveStore = TalkID::SmithSell;
	OldTextLine = CurrentTextLine;
	OldScrollPos = ScrollPos;

	const int idx = ScrollPos + ((CurrentTextLine - PreviousScrollPos) / 4);
	TempItem = PlayerItems[idx];
	StartStore(TalkID::Confirm);
}

void SmithReturnItem()
{
	const int idx = OldScrollPos + ((OldTextLine - PreviousScrollPos) / 4);
	const int ledgerIdx = SmithReturnLedgerIndexes[idx];
	if (ledgerIdx < 0 || static_cast<size_t>(ledgerIdx) >= SmithReturnLedger.size())
		return;

	const SmithReturnEntry entry = SmithReturnLedger[static_cast<size_t>(ledgerIdx)];
	Player &myPlayer = *MyPlayer;
	const int8_t slot = PlayerItemIndexes[idx];

	Item returnedItem = {};
	if (slot < 0) {
		const int bodyIdx = -slot - 1;
		if (bodyIdx >= 0 && bodyIdx < NUM_INVLOC) {
			returnedItem = myPlayer.InvBody[bodyIdx];
			myPlayer.InvBody[bodyIdx].clear();
		}
	} else if (slot < myPlayer._pNumInv) {
		returnedItem = myPlayer.InvList[slot];
		myPlayer.RemoveInvItem(slot);
	}

	if (returnedItem.isEmpty())
		return;

	GivePlayerGold(myPlayer, entry.price);
	PlaySFX(SfxID::ItemGold);
	CalcPlrInv(myPlayer, true);

	// Restore the returned item back onto Griswold's shelves
	if (entry.isPremium) {
		bool restored = false;
		for (Item &slotItem : PremiumItems) {
			if (slotItem.isEmpty()) {
				slotItem = returnedItem;
				restored = true;
				break;
			}
		}
		if (!restored) {
			const size_t maxPremium = gbIsHellfire ? NumSmithItemsHf : NumSmithItems;
			if (PremiumItems.size() < maxPremium)
				PremiumItems.push_back(returnedItem);
		}
	} else {
		const size_t maxBasic = gbIsHellfire ? NumSmithBasicItemsHf : NumSmithBasicItems;
		if (SmithItems.size() < maxBasic)
			SmithItems.push_back(returnedItem);
	}

	SmithReturnLedger.erase(SmithReturnLedger.begin() + ledgerIdx);
}

void SmithReturnEnter()
{
	if (CurrentTextLine == BackButtonLine()) {
		StartStore(TalkID::Smith);
		CurrentTextLine = 16;
		return;
	}

	OldActiveStore = TalkID::SmithReturn;
	OldTextLine = CurrentTextLine;
	OldScrollPos = ScrollPos;

	const int idx = ScrollPos + ((CurrentTextLine - PreviousScrollPos) / 4);
	TempItem = PlayerItems[idx];
	StartStore(TalkID::Confirm);
}

void WitchEnter()
{
	switch (CurrentTextLine) {
	case 12:
		OldTextLine = 12;
		TownerId = TOWN_WITCH;
		OldActiveStore = TalkID::Witch;
		StartStore(TalkID::Gossip);
		break;
	case 14:
		ActiveStore = TalkID::None;
		OpenVisualStore(VisualStoreVendor::Witch);
		break;
	case 16:
		StartStore(TalkID::WitchRecharge);
		break;
	case 18:
		ActiveStore = TalkID::None;
		break;
	}
}

/**
 * @brief Recharges an item in the player's inventory or body in the witch.
 */
void WitchRechargeItem(int price)
{
	const int idx = OldScrollPos + ((OldTextLine - PreviousScrollPos) / 4);
	PlayerItems[idx]._iCharges = PlayerItems[idx]._iMaxCharges;

	Player &myPlayer = *MyPlayer;

	const int8_t i = PlayerItemIndexes[idx];
	if (i < 0) {
		myPlayer.InvBody[INVLOC_HAND_LEFT]._iCharges = myPlayer.InvBody[INVLOC_HAND_LEFT]._iMaxCharges;
		NetSendCmdChItem(true, INVLOC_HAND_LEFT);
	} else {
		myPlayer.InvList[i]._iCharges = myPlayer.InvList[i]._iMaxCharges;
		NetSyncInvItem(myPlayer, i);
	}

	TakePlrsMoney(price);
	CalcPlrInv(myPlayer, true);
}

void WitchRechargeEnter()
{
	if (CurrentTextLine == BackButtonLine()) {
		StartStore(TalkID::Witch);
		CurrentTextLine = 16;
		return;
	}

	OldActiveStore = TalkID::WitchRecharge;
	OldTextLine = CurrentTextLine;
	OldScrollPos = ScrollPos;

	const int idx = ScrollPos + ((CurrentTextLine - PreviousScrollPos) / 4);

	if (!PlayerCanAfford(PlayerItems[idx]._iIvalue)) {
		StartStore(TalkID::NoMoney);
		return;
	}

	TempItem = PlayerItems[idx];
	StartStore(TalkID::Confirm);
}

void BoyEnter()
{
	if (!BoyItem.isEmpty() && CurrentTextLine == 18) {
		if (!PlayerCanAfford(50)) {
			OldActiveStore = TalkID::Boy;
			OldTextLine = 18;
			OldScrollPos = ScrollPos;
			StartStore(TalkID::NoMoney);
		} else {
			TakePlrsMoney(50);
			ActiveStore = TalkID::None;
			OpenVisualStore(VisualStoreVendor::Boy);
		}
		return;
	}

	if ((CurrentTextLine != 8 && !BoyItem.isEmpty()) || (CurrentTextLine != 12 && BoyItem.isEmpty())) {
		ActiveStore = TalkID::None;
		return;
	}

	TownerId = TOWN_PEGBOY;
	OldActiveStore = TalkID::Boy;
	OldTextLine = CurrentTextLine;
	StartStore(TalkID::Gossip);
}

void StorytellerIdentifyItem(Item &item)
{
	Player &myPlayer = *MyPlayer;

	if (!item._iIdentified && ScoringActive())
		ScoreOnIdentified(item); // `item` is the store's copy of the player's item (same seed)

	const int8_t idx = PlayerItemIndexes[((OldTextLine - PreviousScrollPos) / 4) + OldScrollPos];
	if (idx < 0) {
		if (idx == -1)
			myPlayer.InvBody[INVLOC_HEAD]._iIdentified = true;
		if (idx == -2)
			myPlayer.InvBody[INVLOC_CHEST]._iIdentified = true;
		if (idx == -3)
			myPlayer.InvBody[INVLOC_HAND_LEFT]._iIdentified = true;
		if (idx == -4)
			myPlayer.InvBody[INVLOC_HAND_RIGHT]._iIdentified = true;
		if (idx == -5)
			myPlayer.InvBody[INVLOC_RING_LEFT]._iIdentified = true;
		if (idx == -6)
			myPlayer.InvBody[INVLOC_RING_RIGHT]._iIdentified = true;
		if (idx == -7)
			myPlayer.InvBody[INVLOC_AMULET]._iIdentified = true;
	} else {
		myPlayer.InvList[idx]._iIdentified = true;
	}
	item._iIdentified = true;
	TakePlrsMoney(item._iIvalue);
	CalcPlrInv(myPlayer, true);
	if (idx < 0 && idx >= -7) {
		// a worn item: the others' copy of it is identified too (a unique's own held art, HdHeldItem)
		static constexpr inv_body_loc Worn[] = { INVLOC_HEAD, INVLOC_CHEST, INVLOC_HAND_LEFT, INVLOC_HAND_RIGHT, INVLOC_RING_LEFT, INVLOC_RING_RIGHT, INVLOC_AMULET };
		NetSendCmdChItem(false, static_cast<uint8_t>(Worn[-idx - 1]));
	}
}

void ConfirmEnter(Item &item)
{
	if (OldActiveStore == TalkID::None && ShelfBuyPending.active) {
		const ShelfVendor vendor = ShelfBuyPending.vendor;
		const int idx = ShelfBuyPending.itemIndex;
		ShelfBuyPending = {};
		if (CurrentTextLine == 18 && MyPlayer != nullptr && idx >= 0) {
			Item *srcItem = nullptr;
			switch (vendor) {
			case ShelfVendor::SmithPremium:
				if (static_cast<size_t>(idx) < PremiumItems.size() && !PremiumItems[idx].isEmpty())
					srcItem = &PremiumItems[idx];
				break;
			case ShelfVendor::Healer:
				if (static_cast<size_t>(idx) < HealerItems.size() && !HealerItems[idx].isEmpty())
					srcItem = &HealerItems[idx];
				break;
			case ShelfVendor::Smith:
			default:
				if (static_cast<size_t>(idx) < SmithItems.size() && !SmithItems[idx].isEmpty())
					srcItem = &SmithItems[idx];
				break;
			}
			if (srcItem != nullptr) {
				const int price = srcItem->_iIdentified ? srcItem->_iIvalue : srcItem->_ivalue;
				if (!PlayerCanAfford(price)) {
					StartStore(TalkID::NoMoney);
					return;
				}
				if (!StoreAutoPlace(*srcItem, false)) {
					StartStore(TalkID::NoRoom);
					return;
				}
				TakePlrsMoney(price);
				if (vendor != ShelfVendor::Healer)
					RecordSmithPurchase(*srcItem, price, vendor == ShelfVendor::SmithPremium);
				StoreAutoPlace(*srcItem, true);
				PlaySFX(SfxID::ItemGold);
				if (vendor == ShelfVendor::SmithPremium) {
					ReplacePremium(*MyPlayer, idx);
				} else if (vendor == ShelfVendor::Healer) {
					const int pinned = gbIsMultiplayer ? NumHealerPinnedItemsMp : NumHealerPinnedItems;
					if (idx >= pinned)
						HealerItems.erase(HealerItems.begin() + idx);
				} else {
					SmithItems.erase(SmithItems.begin() + idx);
				}
			}
		}
		StartStore(TalkID::None);
		return;
	}

	if (CurrentTextLine == 18) {
		switch (OldActiveStore) {
		case TalkID::SmithRepair:
			SmithRepairItem(item._iIvalue);
			break;
		case TalkID::SmithSell:
			SmithSellItem(item._iIvalue);
			break;
		case TalkID::SmithReturn:
			SmithReturnItem();
			break;
		case TalkID::WitchRecharge:
			WitchRechargeItem(item._iIvalue);
			break;
		case TalkID::StorytellerIdentify:
			StorytellerIdentifyItem(item);
			StartStore(TalkID::StorytellerIdentifyShow);
			return;
		default:
			break;
		}
	}

	StartStore(OldActiveStore);

	if (CurrentTextLine == BackButtonLine())
		return;

	CurrentTextLine = OldTextLine;
	ScrollPos = std::min(OldScrollPos, NumTextLines);

	while (CurrentTextLine != -1 && !TextLine[CurrentTextLine].isSelectable()) {
		CurrentTextLine--;
	}
}

void HealerEnter()
{
	switch (CurrentTextLine) {
	case 12:
		OldTextLine = 12;
		TownerId = TOWN_HEALER;
		OldActiveStore = TalkID::Healer;
		StartStore(TalkID::Gossip);
		break;
	case 14:
		ActiveStore = TalkID::None;
		OpenVisualStore(VisualStoreVendor::Healer);
		break;
	case 18:
		ActiveStore = TalkID::None;
		break;
	}
}

void StorytellerEnter()
{
	switch (CurrentTextLine) {
	case 12:
		OldTextLine = 12;
		TownerId = TOWN_STORY;
		OldActiveStore = TalkID::Storyteller;
		StartStore(TalkID::Gossip);
		break;
	case 14:
		StartStore(TalkID::StorytellerIdentify);
		break;
	case 18:
		ActiveStore = TalkID::None;
		break;
	}
}

void StorytellerIdentifyEnter()
{
	if (CurrentTextLine == BackButtonLine()) {
		StartStore(TalkID::Storyteller);
		CurrentTextLine = 14;
		return;
	}

	OldActiveStore = TalkID::StorytellerIdentify;
	OldTextLine = CurrentTextLine;
	OldScrollPos = ScrollPos;

	const int idx = ScrollPos + ((CurrentTextLine - PreviousScrollPos) / 4);

	if (!PlayerCanAfford(PlayerItems[idx]._iIvalue)) {
		StartStore(TalkID::NoMoney);
		return;
	}

	TempItem = PlayerItems[idx];
	StartStore(TalkID::Confirm);
}

void TalkEnter()
{
	if (CurrentTextLine == BackButtonLine()) {
		StartStore(OldActiveStore);
		CurrentTextLine = OldTextLine;
		return;
	}

	int sn = 0;
	for (auto &quest : Quests) {
		if (quest._qactive == QUEST_ACTIVE && GetTownerQuestDialog(TownerId, quest._qidx) != TEXT_NONE && quest._qlog)
			sn++;
	}
	int la = 2;
	if (sn > 6) {
		sn = 14 - (sn / 2);
		la = 1;
	} else {
		sn = 15 - sn;
	}

	if (CurrentTextLine == sn - 2) {
		Towner *target = GetTalkingTowner(TownerId);
		assert(target != nullptr);
		InitQTextMsg(target->gossip);
		return;
	}

	for (auto &quest : Quests) {
		if (quest._qactive == QUEST_ACTIVE && GetTownerQuestDialog(TownerId, quest._qidx) != TEXT_NONE && quest._qlog) {
			if (sn == CurrentTextLine) {
				InitQTextMsg(GetTownerQuestDialog(TownerId, quest._qidx));
			}
			sn += la;
		}
	}
}

void TavernEnter()
{
	switch (CurrentTextLine) {
	case 12:
		OldTextLine = 12;
		TownerId = TOWN_TAVERN;
		OldActiveStore = TalkID::Tavern;
		StartStore(TalkID::Gossip);
		break;
	case 18:
		ActiveStore = TalkID::None;
		break;
	}
}

void BarmaidEnter()
{
	switch (CurrentTextLine) {
	case 12:
		OldTextLine = 12;
		TownerId = TOWN_BMAID;
		OldActiveStore = TalkID::Barmaid;
		StartStore(TalkID::Gossip);
		break;
	case 14:
		ActiveStore = TalkID::None;
		IsStashOpen = true;
		Stash.RefreshItemStatFlags();
		invflag = true;
		if (ControlMode != ControlTypes::KeyboardAndMouse) {
			if (pcurs == CURSOR_DISARM)
				NewCursor(CURSOR_HAND);
			FocusOnInventory();
		}
		break;
	case 18:
		ActiveStore = TalkID::None;
		break;
	}
}

void DrunkEnter()
{
	switch (CurrentTextLine) {
	case 12:
		OldTextLine = 12;
		TownerId = TOWN_DRUNK;
		OldActiveStore = TalkID::Drunk;
		StartStore(TalkID::Gossip);
		break;
	case 18:
		ActiveStore = TalkID::None;
		break;
	}
}

int TakeGold(Player &player, int cost, bool skipMaxPiles)
{
	for (int i = 0; i < player._pNumInv; i++) {
		auto &item = player.InvList[i];
		if (item._itype != ItemType::Gold || (skipMaxPiles && item._ivalue == MaxGold))
			continue;

		if (cost < item._ivalue) {
			item._ivalue -= cost;
			SetPlrHandGoldCurs(player.InvList[i]);
			return 0;
		}

		cost -= item._ivalue;
		player.RemoveInvItem(i);
		i = -1;
	}

	return cost;
}

void DrawSelector(const Surface &out, const Rectangle &rect, std::string_view text, UiFlags flags)
{
	const int lineWidth = GetLineWidth(text);

	int x1 = rect.position.x - 20;
	if (HasAnyOf(flags, UiFlags::AlignCenter))
		x1 += (rect.size.width - lineWidth) / 2;

	ClxDraw(out, { x1, rect.position.y + 13 }, (*pSPentSpn2Cels)[PentSpn2Spin()]);

	int x2 = rect.position.x + rect.size.width + 5;
	if (HasAnyOf(flags, UiFlags::AlignCenter))
		x2 = rect.position.x + (rect.size.width - lineWidth) / 2 + lineWidth + 5;

	ClxDraw(out, { x2, rect.position.y + 13 }, (*pSPentSpn2Cels)[PentSpn2Spin()]);
}

} // namespace

bool StoreAutoPlace(Item &item, bool persistItem)
{
	Player &player = *MyPlayer;

	if (AutoEquipEnabled(player, item) && AutoEquip(player, item, persistItem, true)) {
		return true;
	}

	if (AutoPlaceItemInBelt(player, item, persistItem, true)) {
		return true;
	}

	if (persistItem) {
		return AutoPlaceItemInInventory(player, item, true);
	}

	return CanFitItemInInventory(player, item);
}

void InitStores()
{
	ClearSText(0, NumStoreLines);
	ActiveStore = TalkID::None;
	IsTextFullSize = false;
	HasScrollbar = false;
	ShelfBuyPending = {};
	ClearSmithReturnLedger();
	PremiumItemCount = 0;
	PremiumItemLevel = 1;

	SmithItems.clear();
	WitchItems.clear();
	HealerItems.clear();
	PremiumItems.clear();

	BoyItem.clear();
	BoyItemLevel = 0;
}

void SetupTownStores()
{
	const Player &myPlayer = *MyPlayer;

	int l = myPlayer.getCharacterLevel() / 2;
	if (!gbIsMultiplayer) {
		l = 0;
		for (int i = 0; i < NUMLEVELS; i++) {
			if (myPlayer._pLvlVisited[i])
				l = i;
		}
	}

	l = std::clamp(l + 2, 6, 16);
	SpawnSmith(l);
	SpawnWitch(l);
	SpawnHealer(l);
	SpawnBoy(myPlayer.getCharacterLevel());
	SpawnPremium(myPlayer);
}

void FreeStoreMem()
{
	ActiveStore = TalkID::None;
	ShelfBuyPending = {};
	ClearSmithReturnLedger();
	for (STextStruct &entry : TextLine) {
		entry.text.clear();
		entry.text.shrink_to_fit();
	}
}

void PrintSString(const Surface &out, int margin, int line, std::string_view text, UiFlags flags, int price)
{
	const Point uiPosition = GetUIRectangle().position;
	int sx = uiPosition.x + 32 + margin;
	if (!IsTextFullSize) {
		sx += 320;
	}

	const int sy = uiPosition.y + PaddingTop + TextLine[line].y + TextLine[line]._syoff;

	int width = IsTextFullSize ? 575 : 255;
	if (HasScrollbar && line >= 4 && line <= 20) {
		width -= 9; // Space for the selector
	}
	width -= margin * 2;

	const Rectangle rect { { sx, sy }, { width, 0 } };
	DrawString(out, text, rect, { .flags = flags });

	if (price > 0)
		DrawString(out, FormatInteger(price), rect, { .flags = flags | UiFlags::AlignRight });

	if (CurrentTextLine == line) {
		DrawSelector(out, rect, text, flags);
	}
}

void DrawSLine(const Surface &out, int sy)
{
	const Point uiPosition = GetUIRectangle().position;
	int sx = 26;
	int width = 587;

	if (!IsTextFullSize) {
		sx += SidePanelSize.width;
		width -= SidePanelSize.width;
	}

	uint8_t *src = out.at(uiPosition.x + sx, uiPosition.y + 25);
	uint8_t *dst = out.at(uiPosition.x + sx, sy);

	for (int i = 0; i < 3; i++, src += out.pitch(), dst += out.pitch())
		memcpy(dst, src, width);
}

void DrawSTextHelp()
{
	CurrentTextLine = -1;
	IsTextFullSize = true;
}

void ClearSText(int s, int e)
{
	for (int i = s; i < e; i++) {
		TextLine[i]._sx = 0;
		TextLine[i]._syoff = 0;
		TextLine[i].text.clear();
		TextLine[i].text.shrink_to_fit();
		TextLine[i].flags = UiFlags::None;
		TextLine[i].type = STextStruct::Label;
		TextLine[i]._sval = 0;
	}
}

void StartStore(TalkID s)
{
	SpellbookFlag = false;
	CloseInventory();
	CloseCharPanel();
	RenderGold = false;
	QuestLogIsOpen = false;
	CloseGoldDrop();
	ClearSText(0, NumStoreLines);
	TownerMenuEntries.clear();
	ReleaseStoreBtn();

	// Fire StoreOpened Lua event for main store entries
	if (const char *name = TownerNameForTalkID(s); name != nullptr)
		lua::StoreOpened(name);

	switch (s) {
	case TalkID::Smith:
		StartSmith();
		break;
	case TalkID::SmithRepair:
		StartSmithRepair();
		break;
	case TalkID::SmithSell:
		StartSmithSell();
		break;
	case TalkID::SmithReturn:
		StartSmithReturn();
		break;
	case TalkID::Witch:
		StartWitch();
		break;
	case TalkID::WitchRecharge:
		StartWitchRecharge();
		break;
	case TalkID::NoMoney:
		StoreNoMoney();
		break;
	case TalkID::NoRoom:
		StoreNoRoom();
		break;
	case TalkID::Confirm:
		StoreConfirm(TempItem);
		break;
	case TalkID::Boy:
		StartBoy();
		break;
	case TalkID::Healer:
		StartHealer();
		break;
	case TalkID::Storyteller:
		StartStoryteller();
		break;
	case TalkID::StorytellerIdentify:
		StartStorytellerIdentify();
		break;
	case TalkID::Gossip:
		StartTalk();
		break;
	case TalkID::StorytellerIdentifyShow:
		StartStorytellerIdentifyShow(TempItem);
		break;
	case TalkID::Tavern:
		StartTavern();
		break;
	case TalkID::Drunk:
		StartDrunk();
		break;
	case TalkID::Barmaid:
		StartBarmaid();
		break;
	case TalkID::None:
		break;
	}

	// Top-level towner menus are built by the Start* functions above.
	DrawTownerMenu();

	std::fill(std::begin(CurrentExtraOptionIndices), std::end(CurrentExtraOptionIndices), std::nullopt);
	if (const char *extraTownerName = TownerNameForTalkID(s); extraTownerName != nullptr) {
		if (auto *extraOpts = FindExtraTownerOptions(extraTownerName); extraOpts != nullptr) {
			// Find the last selectable line (the "leave"/"say goodbye" option).
			int lastSelectableLine = -1;
			for (int i = NumStoreLines - 1; i >= 0; --i) {
				if (TextLine[i].isSelectable()) {
					lastSelectableLine = i;
					break;
				}
			}

			// Insert extra options into empty even-numbered lines before the leave option.
			size_t optIdx = 0;
			for (int line = 10; line < lastSelectableLine && optIdx < extraOpts->size(); line += 2) {
				if (TextLine[line].hasText()) continue;
				std::string label = (*extraOpts)[optIdx].getLabel();
				if (!label.empty()) {
					AddSText(0, line, label, UiFlags::ColorWhite | UiFlags::AlignCenter, true);
					CurrentExtraOptionIndices[line] = optIdx;
				}
				++optIdx;
			}
			if (optIdx < extraOpts->size()) {
				LogWarn("Towner \"{}\" dialog: {} extra option(s) could not be placed (no empty lines)",
				    extraTownerName, extraOpts->size() - optIdx);
			}
		}
	}

	CurrentTextLine = -1;
	for (int i = 0; i < NumStoreLines; i++) {
		if (TextLine[i].isSelectable()) {
			CurrentTextLine = i;
			break;
		}
	}

	ActiveStore = s;
}

void DrawSText(const Surface &out)
{
	if (!IsTextFullSize)
		DrawSTextBack(out);
	else
		DrawQTextBack(out);

	if (HasScrollbar) {
		switch (ActiveStore) {
		case TalkID::SmithRepair:
		case TalkID::SmithSell:
		case TalkID::SmithReturn:
		case TalkID::WitchRecharge:
		case TalkID::StorytellerIdentify:
			ScrollSmithSell(ScrollPos);
			break;
		default:
			break;
		}
	}

	CalculateLineHeights();
	const Point uiPosition = GetUIRectangle().position;
	for (int i = 0; i < NumStoreLines; i++) {
		if (TextLine[i].isDivider())
			DrawSLine(out, uiPosition.y + PaddingTop + TextLine[i].y + (TextHeight() / 2));
		else if (TextLine[i].hasText())
			PrintSString(out, TextLine[i]._sx, i, TextLine[i].text, TextLine[i].flags, TextLine[i]._sval);
	}

	if (RenderGold) {
		PrintSString(out, 28, 1, FormatRuntime(_("Your gold: {:s}"), FormatInteger(TotalPlayerGold())).c_str(), UiFlags::ColorWhitegold | UiFlags::AlignRight);
	}

	if (HasScrollbar)
		DrawSSlider(out, 4, 20);
}

void StoreESC()
{
	if (qtextflag) {
		qtextflag = false;
		if (leveltype == DTYPE_TOWN)
			stream_stop();
		return;
	}

	switch (ActiveStore) {
	case TalkID::Smith:
	case TalkID::Witch:
	case TalkID::Boy:
	case TalkID::Healer:
	case TalkID::Storyteller:
	case TalkID::Tavern:
	case TalkID::Drunk:
	case TalkID::Barmaid:
		ActiveStore = TalkID::None;
		break;
	case TalkID::Gossip:
		StartStore(OldActiveStore);
		CurrentTextLine = OldTextLine;
		break;
	case TalkID::SmithRepair:
		StartStore(TalkID::Smith);
		CurrentTextLine = 12;
		break;
	case TalkID::SmithSell:
		StartStore(TalkID::Smith);
		CurrentTextLine = 14;
		break;
	case TalkID::SmithReturn:
		StartStore(TalkID::Smith);
		CurrentTextLine = 16;
		break;
	case TalkID::WitchRecharge:
		StartStore(TalkID::Witch);
		CurrentTextLine = 16;
		break;
	case TalkID::StorytellerIdentify:
		StartStore(TalkID::Storyteller);
		CurrentTextLine = 14;
		break;
	case TalkID::StorytellerIdentifyShow:
		StartStore(TalkID::StorytellerIdentify);
		break;
	case TalkID::NoMoney:
	case TalkID::NoRoom:
	case TalkID::Confirm:
		ShelfBuyPending = {};
		StartStore(OldActiveStore);
		CurrentTextLine = OldTextLine;
		ScrollPos = OldScrollPos;
		break;
	case TalkID::None:
		break;
	}
}

void StoreUp()
{
	PlaySFX(SfxID::MenuMove);
	if (CurrentTextLine == -1) {
		return;
	}

	if (HasScrollbar) {
		if (CurrentTextLine == PreviousScrollPos) {
			if (ScrollPos != 0)
				ScrollPos--;
			return;
		}

		CurrentTextLine--;
		while (!TextLine[CurrentTextLine].isSelectable()) {
			if (CurrentTextLine == 0)
				CurrentTextLine = NumStoreLines - 1;
			else
				CurrentTextLine--;
		}
		return;
	}

	if (CurrentTextLine == 0)
		CurrentTextLine = NumStoreLines - 1;
	else
		CurrentTextLine--;

	while (!TextLine[CurrentTextLine].isSelectable()) {
		if (CurrentTextLine == 0)
			CurrentTextLine = NumStoreLines - 1;
		else
			CurrentTextLine--;
	}
}

void StoreDown()
{
	PlaySFX(SfxID::MenuMove);
	if (CurrentTextLine == -1) {
		return;
	}

	if (HasScrollbar) {
		if (CurrentTextLine == NextScrollPos) {
			if (ScrollPos < NumTextLines)
				ScrollPos++;
			return;
		}

		CurrentTextLine++;
		while (!TextLine[CurrentTextLine].isSelectable()) {
			if (CurrentTextLine == NumStoreLines - 1)
				CurrentTextLine = 0;
			else
				CurrentTextLine++;
		}
		return;
	}

	if (CurrentTextLine == NumStoreLines - 1)
		CurrentTextLine = 0;
	else
		CurrentTextLine++;

	while (!TextLine[CurrentTextLine].isSelectable()) {
		if (CurrentTextLine == NumStoreLines - 1)
			CurrentTextLine = 0;
		else
			CurrentTextLine++;
	}
}

void StorePrior()
{
	PlaySFX(SfxID::MenuMove);
	if (CurrentTextLine != -1 && HasScrollbar) {
		if (CurrentTextLine == PreviousScrollPos) {
			ScrollPos = std::max(ScrollPos - 4, 0);
		} else {
			CurrentTextLine = PreviousScrollPos;
		}
	}
}

void StoreNext()
{
	PlaySFX(SfxID::MenuMove);
	if (CurrentTextLine != -1 && HasScrollbar) {
		if (CurrentTextLine == NextScrollPos) {
			if (ScrollPos < NumTextLines)
				ScrollPos += 4;
			if (ScrollPos > NumTextLines)
				ScrollPos = NumTextLines;
		} else {
			CurrentTextLine = NextScrollPos;
		}
	}
}

void TakePlrsMoney(int cost)
{
	Player &myPlayer = *MyPlayer;

	myPlayer._pGold -= std::min(cost, myPlayer._pGold);

	cost = TakeGold(myPlayer, cost, true);
	if (cost != 0) {
		cost = TakeGold(myPlayer, cost, false);
	}

	Stash.gold -= cost;
	Stash.dirty = true;
}

void StoreEnter()
{
	if (qtextflag) {
		qtextflag = false;
		if (leveltype == DTYPE_TOWN)
			stream_stop();

		return;
	}

	PlaySFX(SfxID::MenuSelect);

	if (CurrentTextLine >= 0 && CurrentTextLine < NumStoreLines && CurrentExtraOptionIndices[CurrentTextLine].has_value()) {
		size_t optIdx = *CurrentExtraOptionIndices[CurrentTextLine];
		if (const char *townerName = TownerNameForTalkID(ActiveStore); townerName != nullptr) {
			if (auto *extraOpts = FindExtraTownerOptions(townerName); extraOpts != nullptr && optIdx < extraOpts->size()) {
				ActiveStore = TalkID::None;
				(*extraOpts)[optIdx].onSelect();
				// If onSelect() set ActiveStore (e.g. to open a sub-dialog), preserve it.
				// Otherwise it stays TalkID::None (dialog closed).
				return;
			}
		}
		ActiveStore = TalkID::None;
		return;
	}

	switch (ActiveStore) {
	case TalkID::Smith:
		SmithEnter();
		break;
	case TalkID::SmithRepair:
		SmithRepairEnter();
		break;
	case TalkID::SmithSell:
		SmithSellEnter();
		break;
	case TalkID::SmithReturn:
		SmithReturnEnter();
		break;
	case TalkID::Witch:
		WitchEnter();
		break;
	case TalkID::WitchRecharge:
		WitchRechargeEnter();
		break;
	case TalkID::NoMoney:
	case TalkID::NoRoom:
		StartStore(OldActiveStore);
		CurrentTextLine = OldTextLine;
		ScrollPos = OldScrollPos;
		break;
	case TalkID::Confirm:
		ConfirmEnter(TempItem);
		break;
	case TalkID::Boy:
		BoyEnter();
		break;
	case TalkID::Healer:
		HealerEnter();
		break;
	case TalkID::Storyteller:
		StorytellerEnter();
		break;
	case TalkID::StorytellerIdentify:
		StorytellerIdentifyEnter();
		break;
	case TalkID::Gossip:
		TalkEnter();
		break;
	case TalkID::StorytellerIdentifyShow:
		StartStore(TalkID::StorytellerIdentify);
		break;
	case TalkID::Drunk:
		DrunkEnter();
		break;
	case TalkID::Tavern:
		TavernEnter();
		break;
	case TalkID::Barmaid:
		BarmaidEnter();
		break;
	case TalkID::None:
		break;
	}
}

void CheckStoreBtn()
{
	const Point uiPosition = GetUIRectangle().position;
	const Rectangle windowRect { { uiPosition.x + 344, uiPosition.y + PaddingTop - 7 }, { 271, 303 } };
	const Rectangle windowRectFull { { uiPosition.x + 24, uiPosition.y + PaddingTop - 7 }, { 591, 303 } };

	if (!IsTextFullSize) {
		if (!windowRect.contains(MousePosition)) {
			while (IsPlayerInStore())
				StoreESC();
		}
	} else {
		if (!windowRectFull.contains(MousePosition)) {
			while (IsPlayerInStore())
				StoreESC();
		}
	}

	if (qtextflag) {
		qtextflag = false;
		if (leveltype == DTYPE_TOWN)
			stream_stop();
	} else if (CurrentTextLine != -1) {
		const int relativeY = MousePosition.y - (uiPosition.y + PaddingTop);

		if (HasScrollbar && MousePosition.x > 600 + uiPosition.x) {
			// Scroll bar is always measured in terms of the small line height.
			const int y = relativeY / SmallLineHeight;
			if (y == 4) {
				if (CountdownScrollUp <= 0) {
					StoreUp();
					CountdownScrollUp = 10;
				} else {
					CountdownScrollUp--;
				}
			}
			if (y == 20) {
				if (CountdownScrollDown <= 0) {
					StoreDown();
					CountdownScrollDown = 10;
				} else {
					CountdownScrollDown--;
				}
			}
			return;
		}

		int y = relativeY / LineHeight();

		// Large small fonts draw beyond LineHeight. Check if the click was on the overflow text.
		if (IsSmallFontTall() && y > 0 && y < NumStoreLines
		    && TextLine[y - 1].hasText() && !TextLine[y].hasText()
		    && relativeY < TextLine[y - 1].y + LargeTextHeight) {
			--y;
		}

		if (y >= 5) {
			if (y >= BackButtonLine() + 1)
				y = BackButtonLine();
			if (HasScrollbar && y <= 20 && !TextLine[y].isSelectable()) {
				if (TextLine[y - 2].isSelectable()) {
					y -= 2;
				} else if (TextLine[y - 1].isSelectable()) {
					y--;
				}
			}
			if (TextLine[y].isSelectable() || (HasScrollbar && y == BackButtonLine())) {
				CurrentTextLine = y;
				StoreEnter();
			}
		}
	}
}

void ReleaseStoreBtn()
{
	CountdownScrollUp = -1;
	CountdownScrollDown = -1;
}

bool IsPlayerInStore()
{
	return ActiveStore != TalkID::None;
}

// TODO: Change `_iIvalue` to be unsigned instead of passing `int` here.
bool PlayerCanAfford(int price)
{
	return TotalPlayerGold() >= static_cast<uint32_t>(price);
}

bool SmithWillBuy(const Item &item)
{
	if (item.isEmpty())
		return false;

	if (item._iMiscId > IMISC_OILFIRST && item._iMiscId < IMISC_OILLAST)
		return true;

	if (item._itype == ItemType::Misc)
		return false;
	if (item._itype == ItemType::Gold)
		return false;
	if (item._itype == ItemType::Staff && (!gbIsHellfire || IsValidSpell(item._iSpell)))
		return false;
	if (item._iClass == ICLASS_QUEST)
		return false;
	if (item.IDidx == IDI_LAZSTAFF)
		return false;

	return true;
}

bool WitchWillBuy(const Item &item)
{
	if (item.isEmpty())
		return false;

	bool rv = false;

	if (item._itype == ItemType::Misc)
		rv = true;
	if (item._iMiscId > 29 && item._iMiscId < 41)
		rv = false;
	if (item._iClass == ICLASS_QUEST)
		rv = false;
	if (item._itype == ItemType::Staff && (!gbIsHellfire || IsValidSpell(item._iSpell)))
		rv = true;
	if (item.IDidx >= IDI_FIRSTQUEST && item.IDidx <= IDI_LASTQUEST)
		rv = false;
	if (item.IDidx == IDI_LAZSTAFF)
		rv = false;

	return rv;
}

bool OpenShelfBuyConfirm(ShelfVendor vendor, int itemIndex)
{
	if (MyPlayer == nullptr || itemIndex < 0)
		return false;

	Item *item = nullptr;
	switch (vendor) {
	case ShelfVendor::SmithPremium:
		if (static_cast<size_t>(itemIndex) >= PremiumItems.size() || PremiumItems[itemIndex].isEmpty())
			return false;
		item = &PremiumItems[itemIndex];
		break;
	case ShelfVendor::Healer:
		if (static_cast<size_t>(itemIndex) >= HealerItems.size() || HealerItems[itemIndex].isEmpty())
			return false;
		item = &HealerItems[itemIndex];
		break;
	case ShelfVendor::Smith:
	default:
		if (static_cast<size_t>(itemIndex) >= SmithItems.size() || SmithItems[itemIndex].isEmpty())
			return false;
		item = &SmithItems[itemIndex];
		break;
	}

	item->_iStatFlag = MyPlayer->CanUseItem(*item);
	const int price = item->_iIdentified ? item->_iIvalue : item->_ivalue;

	OldActiveStore = TalkID::None;
	OldTextLine = 0;
	OldScrollPos = 0;

	if (!PlayerCanAfford(price)) {
		ShelfBuyPending = {};
		StartStore(TalkID::NoMoney);
		return true;
	}

	TempItem = *item;
	TempItem._iIvalue = price;
	ShelfBuyPending = { true, vendor, itemIndex };
	StartStore(TalkID::Confirm);
	return true;
}

bool OpenShelfBuyConfirm(bool isPremium, int itemIndex)
{
	return OpenShelfBuyConfirm(isPremium ? ShelfVendor::SmithPremium : ShelfVendor::Smith, itemIndex);
}

bool TryClickShelfItem(Point mousePos)
{
	if (leveltype != DTYPE_TOWN || !HasTownInteriors())
		return false;
	if (IsPlayerInStore() || IsVisualStoreOpen || IsStashOpen || qtextflag)
		return false;
	if (MyPlayer == nullptr || !MyPlayer->HoldItem.isEmpty() || pcurs != CURSOR_HAND)
		return false;

	const std::optional<RenderedShelfItem> hit = HitTestShelfItem(mousePos);
	if (hit.has_value()) {
		ClearHoveredShelfItem();
		ClearHoveredTownLedger();
		return OpenShelfBuyConfirm(hit->vendor, hit->itemIndex);
	}

	const std::optional<RenderedTownLedger> ledgerHit = HitTestTownLedger(mousePos);
	if (ledgerHit.has_value()) {
		ClearHoveredShelfItem();
		ClearHoveredTownLedger();
		if (ledgerHit->config.vendor == ShelfVendor::Healer) {
			OpenVisualStore(VisualStoreVendor::Healer);
		} else {
			OpenVisualStore(VisualStoreVendor::Smith);
			if (ledgerHit->config.isPremium)
				SetVisualStoreTab(VisualStoreTab::Premium);
		}
		return true;
	}

	return false;
}

void RecordSmithReturnPurchase(const Item &item, int price, bool isPremium)
{
	RecordSmithPurchase(item, price, isPremium);
}

void ClearSmithReturnLedger()
{
	SmithReturnLedger.clear();
}

size_t GetSmithReturnLedgerSize()
{
	return SmithReturnLedger.size();
}

std::string_view GetStoreLineTextForTest(int line)
{
	if (line < 0 || line >= NumStoreLines)
		return {};
	return TextLine[line].text;
}

} // namespace devilution
