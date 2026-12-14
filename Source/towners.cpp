#include "towners.h"

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "cursor.h"
#include "cursor_defs.hpp"
#include "engine/clx_sprite.hpp"
#include "engine/load_cel.hpp"
#include "engine/load_cl2.hpp"
#include "engine/load_file.hpp"
#include "engine/random.hpp"
#include "game_mode.hpp"
#include "inv.h"
#include "levels/gendung.h"
#include "levels/town_data.h"
#include "minitext.h"
#include "stores.h"
#include "tables/textdat.h"
#include "tables/townerdat.hpp"
#include "utils/is_of.hpp"
#include "utils/language.h"
#include "utils/log.hpp"
#include "utils/str_case.hpp"

namespace devilution {
namespace {

OptionalOwnedClxSpriteSheet CowSprites;
int CowMsg;
int CowClicks;

/** Specifies the active sound effect ID for interacting with cows. */
SfxID CowPlaying = SfxID::None;

/** Towner entries for the currently loaded town (kept alive for string_view/span users). */
std::vector<TownerDataEntry> ActiveTownerEntries;

/** Storage for animation order data loaded from TSV (needs stable addresses for span). */
std::vector<std::vector<uint8_t>> TownerAnimOrderStorage;

/**
 * @brief Defines the behavior (init and talk functions) for each towner type.
 *
 * The actual data (position, animation, gossip) comes from TSV files.
 * This struct only holds the code that can't be data-driven.
 */
struct TownerData {
	_talker_id type;
	/** Custom initialization function, or nullptr to use the default InitTownerFromData. */
	void (*init)(Towner &towner, const TownerDataEntry &entry);
	/** Function called when the player talks to this towner. */
	void (*talk)(Player &player, Towner &towner);
};

/**
 * @brief Lookup table from towner type to its behavior data.
 *
 * Populated during InitTowners() from the TownersData array.
 */
std::unordered_map<_talker_id, const TownerData *> TownerBehaviors;

/**
 * @brief Default towner initialization using TSV data.
 *
 * Sets up animation, gossip texts, and other properties from the TSV entry.
 * Used for most towners; special cases (cows, cow farmer) have custom init functions.
 */
void InitTownerFromData(Towner &towner, const TownerDataEntry &entry);

#ifdef _DEBUG
/**
 * @brief Finds the towner data entry from TSV for a given type.
 */
const TownerDataEntry *FindTownerDataEntry(_talker_id type, Point position = {})
{
	for (const auto &entry : TownersDataEntries) {
		if (entry.type == type) {
			// For types with multiple instances (like cows), match by position
			if (position != Point {} && entry.position != position)
				continue;
			return &entry;
		}
	}
	return nullptr;
}
#endif

void NewTownerAnim(Towner &towner, ClxSpriteList sprites, uint8_t numFrames, int delay)
{
	towner.anim.emplace(sprites);
	towner._tAnimLen = numFrames;
	towner._tAnimFrame = 0;
	towner._tAnimCnt = 0;
	towner._tAnimDelay = delay;
}

void InitTownerInfo(Towner &towner, const TownerData &townerData, const TownerDataEntry &entry)
{
	towner._ttype = townerData.type;
	towner.name = _(entry.name.c_str());
	towner.shortName = entry.shortName.empty() ? towner.name : _(entry.shortName.c_str());
	towner.position = entry.position;
	towner.drawAfter = entry.drawAfter.value_or(entry.position);
	towner.talk = townerData.talk;

	if (townerData.init != nullptr) {
		townerData.init(towner, entry);
	} else {
		InitTownerFromData(towner, entry);
	}
}

OptionalOwnedClxSpriteList LoadTownerPauseAnim(const char *path, uint16_t width)
{
	if (OptionalOwnedClxSpriteList cel = LoadOptionalCel(path, width))
		return cel;
	if (auto cl2 = LoadCl2WithStatus(path, width); cl2.has_value())
		return std::move(*cl2);
	LogError("Towner walk pause animation '{}' not found as .cel or .cl2", path);
	return std::nullopt;
}

void LoadTownerAnimations(Towner &towner, const char *path, int frames, int delay)
{
	towner.ownedAnim = std::nullopt;
	towner.ownedAnim = LoadCel(path, towner._tAnimWidth);
	NewTownerAnim(towner, *towner.ownedAnim, frames, delay);
}

/**
 * @brief Default towner initialization using TSV data.
 */
void InitTownerFromData(Towner &towner, const TownerDataEntry &entry)
{
	towner._tAnimWidth = entry.animWidth;

	// Store animation order and set the span
	if (!entry.animOrder.empty()) {
		TownerAnimOrderStorage.push_back(entry.animOrder);
		towner.animOrder = { TownerAnimOrderStorage.back() };
	} else {
		towner.animOrder = {};
	}

	if (!entry.animPath.empty()) {
		LoadTownerAnimations(towner, entry.animPath.c_str(), entry.animFrames, entry.animDelay);
	}

	// a walking NPC (TownNpcWalk): its walk sheet beside its standing animation; it stands on its first square of the round
	towner.walk = nullptr;
	towner.walkSprites = std::nullopt;
	towner.walkPauseSprites.clear();
	towner.activePauseIndex = std::nullopt;
	if (entry.walk != nullptr && entry.walk->path.size() >= 2 && towner.ownedAnim) {
		towner.walk = entry.walk;
		towner.walkSprites.emplace(LoadCl2Sheet(entry.walk->animPath.c_str(), towner._tAnimWidth));
		towner.walkPauseSprites.reserve(entry.walk->pauses.size());
		for (const TownNpcWalk::Pause &pause : entry.walk->pauses) {
			if (pause.animPath.has_value() && !pause.animPath->empty()) {
				towner.walkPauseSprites.push_back(LoadTownerPauseAnim(pause.animPath->c_str(), towner._tAnimWidth));
			} else {
				towner.walkPauseSprites.emplace_back(std::nullopt);
			}
		}
		towner.standLen = towner._tAnimLen;
		towner.standDelay = towner._tAnimDelay;
		towner.standOrder = towner.animOrder;
		const std::vector<Point> &path = entry.walk->path;
		const auto at = std::find(path.begin(), path.end(), entry.position);
		towner.walkIndex = static_cast<uint16_t>(at != path.end() ? at - path.begin() : 0);
		towner.position = path[towner.walkIndex];
		towner.drawAfter = towner.position;
		towner.walkFrom = towner.position;
		towner.walkTick = 0;
		towner.walkWait = 0;
		towner.walkShown = false;
	}

	// Set gossip from TSV data
	if (!entry.gossipTexts.empty()) {
		const auto index = std::max<int32_t>(GenerateRnd(static_cast<int32_t>(entry.gossipTexts.size())), 0);
		towner.gossip = entry.gossipTexts[index];
	}
}

/**
 * @brief Special initialization for cows.
 *
 * Cows differ from other towners:
 * - They share a sprite sheet (CowSprites) instead of loading individual animations
 * - They occupy multiple tiles (4 tiles for collision purposes)
 * - Animation frame is randomized on spawn
 */
void InitCows(Towner &towner, const TownerDataEntry &entry)
{
	// Cows use a shared sprite sheet and need special handling
	towner._tAnimWidth = entry.animWidth;
	towner.animOrder = {};

	NewTownerAnim(towner, (*CowSprites)[static_cast<size_t>(entry.direction)], 12, 3);
	towner._tAnimFrame = GenerateRnd(11);

	const Point position = entry.position;
	const int16_t cowId = dMonster[position.x][position.y];

	// Cows are large sprites so take up multiple tiles. Vanilla Diablo/Hellfire allowed the player to stand adjacent
	//  to a cow facing an ordinal direction (the two top-right cows) which leads to visual clipping. It's easier to
	//  treat all cows as 4 tile sprites since this works for all facings.
	// The active tile is always the south tile as this is closest to the camera, we mark the other 3 tiles as occupied
	//  using -id to match the convention used for moving/large monsters and players.
	Point offset = position + Direction::NorthWest;
	dMonster[offset.x][offset.y] = -cowId;
	offset = position + Direction::NorthEast;
	dMonster[offset.x][offset.y] = -cowId;
	offset = position + Direction::North;
	dMonster[offset.x][offset.y] = -cowId;
}

/**
 * @brief Special initialization for the cow farmer (Complete Nut).
 *
 * Uses different sprites depending on whether the Jersey quest is complete.
 */
void InitCowFarmer(Towner &towner, const TownerDataEntry &entry)
{
	towner._tAnimWidth = entry.animWidth;
	towner.animOrder = {};

	// CowFarmer has special logic for quest state
	const char *celPath = "towners\\farmer\\cfrmrn2";
	if (Quests[Q_JERSEY]._qactive == QUEST_DONE) {
		celPath = "towners\\farmer\\mfrmrn2";
	}
	LoadTownerAnimations(towner, celPath, 15, 3);
}

void TownDead(Towner &towner)
{
	if (qtextflag) {
		if (Quests[Q_BUTCHER]._qvar1 == 1)
			towner._tAnimCnt = 0; // Freeze while speaking
		return;
	}

	if ((Quests[Q_BUTCHER]._qactive == QUEST_DONE || Quests[Q_BUTCHER]._qvar1 == 1) && towner._tAnimLen != 1) {
		towner._tAnimLen = 1;
		towner.name = _("Slain Townsman");
	}
}

void TownerTalk(_speech_id message)
{
	CowClicks = 0;
	CowMsg = 0;
	InitQTextMsg(message);
}

void TalkToBarOwner(Player &player, Towner &barOwner)
{
	if (!player._pLvlVisited[0]) {
		InitQTextMsg(TEXT_INTRO);
		return;
	}

	auto &kingQuest = Quests[Q_SKELKING];
	if (kingQuest._qactive != QUEST_NOTAVAIL) {
		if (player._pLvlVisited[2] || player._pLvlVisited[4]) {
			if (kingQuest._qvar2 == 0) {
				kingQuest._qvar2 = 1;
				kingQuest._qlog = true;
				if (kingQuest._qactive == QUEST_INIT) {
					kingQuest._qactive = QUEST_ACTIVE;
					kingQuest._qvar1 = 1;
				}
				InitQTextMsg(TEXT_KING2);
				NetSendCmdQuest(true, kingQuest);
				return;
			}
			if (kingQuest._qactive == QUEST_DONE && kingQuest._qvar2 == 1) {
				kingQuest._qvar2 = 2;
				kingQuest._qvar1 = 2;
				InitQTextMsg(TEXT_KING4);
				NetSendCmdQuest(true, kingQuest);
				return;
			}
		}
	}

	auto &bannerQuest = Quests[Q_LTBANNER];
	if (bannerQuest._qactive != QUEST_NOTAVAIL) {
		if ((player._pLvlVisited[3] || player._pLvlVisited[4]) && bannerQuest._qactive != QUEST_DONE) {
			if (bannerQuest._qvar2 == 0) {
				bannerQuest._qvar2 = 1;
				if (bannerQuest._qactive == QUEST_INIT) {
					bannerQuest._qvar1 = 1;
					bannerQuest._qactive = QUEST_ACTIVE;
				}
				bannerQuest._qlog = true;
				NetSendCmdQuest(true, bannerQuest);
				InitQTextMsg(TEXT_BANNER2);
				return;
			}

			if (bannerQuest._qvar2 == 1 && RemoveInventoryItemById(player, IDI_BANNER)) {
				bannerQuest._qactive = QUEST_DONE;
				bannerQuest._qvar1 = 3;
				NetSendCmdQuest(true, bannerQuest);
				SpawnUnique(UITEM_HARCREST, barOwner.position + Direction::SouthWest, bannerQuest._qlevel);
				InitQTextMsg(TEXT_BANNER3);
				return;
			}
		}
	}

	TownerTalk(TEXT_OGDEN1);
	StartStore(TalkID::Tavern);
}

void TalkToDeadguy(Player &player, Towner & /*deadguy*/)
{
	auto &quest = Quests[Q_BUTCHER];
	if (quest._qactive == QUEST_DONE)
		return;

	if (quest._qvar1 == 1) {
		player.SaySpecific(HeroSpeech::YourDeathWillBeAvenged);
		return;
	}

	quest._qactive = QUEST_ACTIVE;
	quest._qlog = true;
	quest._qmsg = TEXT_BUTCH9;
	quest._qvar1 = 1;
	InitQTextMsg(TEXT_BUTCH9);
	NetSendCmdQuest(true, quest);
}

void TalkToBlackSmith(Player &player, Towner &blackSmith)
{
	if (Quests[Q_ROCK]._qactive != QUEST_NOTAVAIL) {
		if ((player._pLvlVisited[4] || player._pLvlVisited[5]) && Quests[Q_ROCK]._qactive != QUEST_DONE) {
			if (Quests[Q_ROCK]._qvar2 == 0) {
				Quests[Q_ROCK]._qvar2 = 1;
				Quests[Q_ROCK]._qlog = true;
				if (Quests[Q_ROCK]._qactive == QUEST_INIT) {
					Quests[Q_ROCK]._qactive = QUEST_ACTIVE;
				}
				NetSendCmdQuest(true, Quests[Q_ROCK]);
				InitQTextMsg(TEXT_INFRA5);
				return;
			}

			if (Quests[Q_ROCK]._qvar2 == 1 && RemoveInventoryItemById(player, IDI_ROCK)) {
				Quests[Q_ROCK]._qactive = QUEST_DONE;
				NetSendCmdQuest(true, Quests[Q_ROCK]);
				SpawnUnique(UITEM_INFRARING, blackSmith.position + Direction::SouthWest, Quests[Q_ROCK]._qlevel);
				InitQTextMsg(TEXT_INFRA7);
				return;
			}
		}
	}
	if (IsNoneOf(Quests[Q_ANVIL]._qactive, QUEST_NOTAVAIL, QUEST_DONE)) {
		if ((player._pLvlVisited[9] || player._pLvlVisited[10]) && Quests[Q_ANVIL]._qvar2 == 0) {
			Quests[Q_ANVIL]._qvar2 = 1;
			Quests[Q_ANVIL]._qlog = true;
			if (Quests[Q_ANVIL]._qactive == QUEST_INIT) {
				Quests[Q_ANVIL]._qactive = QUEST_ACTIVE;
			}
			NetSendCmdQuest(true, Quests[Q_ANVIL]);
			InitQTextMsg(TEXT_ANVIL5);
			return;
		}

		if (Quests[Q_ANVIL]._qvar2 == 1 && RemoveInventoryItemById(player, IDI_ANVIL)) {
			Quests[Q_ANVIL]._qactive = QUEST_DONE;
			NetSendCmdQuest(true, Quests[Q_ANVIL]);
			SpawnUnique(UITEM_GRISWOLD, blackSmith.position + Direction::SouthWest, Quests[Q_ANVIL]._qlevel);
			InitQTextMsg(TEXT_ANVIL7);
			return;
		}
	}

	TownerTalk(TEXT_GRISWOLD1);
	StartStore(TalkID::Smith);
}

void TalkToWitch(Player &player, Towner & /*witch*/)
{
	if (Quests[Q_MUSHROOM]._qactive != QUEST_NOTAVAIL) {
		if (Quests[Q_MUSHROOM]._qactive == QUEST_INIT && RemoveInventoryItemById(player, IDI_FUNGALTM)) {
			Quests[Q_MUSHROOM]._qactive = QUEST_ACTIVE;
			Quests[Q_MUSHROOM]._qlog = true;
			Quests[Q_MUSHROOM]._qvar1 = QS_TOMEGIVEN;
			NetSendCmdQuest(true, Quests[Q_MUSHROOM]);
			InitQTextMsg(TEXT_MUSH8);
			return;
		}
		if (Quests[Q_MUSHROOM]._qactive == QUEST_ACTIVE) {
			if (Quests[Q_MUSHROOM]._qvar1 >= QS_TOMEGIVEN && Quests[Q_MUSHROOM]._qvar1 < QS_MUSHGIVEN) {
				if (RemoveInventoryItemById(player, IDI_MUSHROOM)) {
					Quests[Q_MUSHROOM]._qvar1 = QS_MUSHGIVEN;
					SetTownerQuestDialog(TOWN_HEALER, Q_MUSHROOM, TEXT_MUSH3);
					SetTownerQuestDialog(TOWN_WITCH, Q_MUSHROOM, TEXT_NONE);
					Quests[Q_MUSHROOM]._qmsg = TEXT_MUSH10;
					NetSendCmdQuest(true, Quests[Q_MUSHROOM]);
					InitQTextMsg(TEXT_MUSH10);
					return;
				}
				if (Quests[Q_MUSHROOM]._qmsg != TEXT_MUSH9) {
					Quests[Q_MUSHROOM]._qmsg = TEXT_MUSH9;
					NetSendCmdQuest(true, Quests[Q_MUSHROOM]);
					InitQTextMsg(TEXT_MUSH9);
					return;
				}
			}
			if (Quests[Q_MUSHROOM]._qvar1 >= QS_MUSHGIVEN) {
				if (HasInventoryItemWithId(player, IDI_BRAIN) && Quests[Q_MUSHROOM]._qvar2 != TEXT_MUSH11) {
					Quests[Q_MUSHROOM]._qmsg = TEXT_MUSH11;
					Quests[Q_MUSHROOM]._qvar2 = TEXT_MUSH11;
					NetSendCmdQuest(true, Quests[Q_MUSHROOM]);
					InitQTextMsg(TEXT_MUSH11);
					return;
				}
				if (HasInventoryOrBeltItemWithId(player, IDI_SPECELIX)) {
					Quests[Q_MUSHROOM]._qactive = QUEST_DONE;
					NetSendCmdQuest(true, Quests[Q_MUSHROOM]);
					InitQTextMsg(TEXT_MUSH12);
					return;
				}
			}
		}
	}

	TownerTalk(TEXT_ADRIA1);
	StartStore(TalkID::Witch);
}

void TalkToBarmaid(Player &player, Towner & /*barmaid*/)
{
	if (!player._pLvlVisited[21] && HasInventoryItemWithId(player, IDI_MAPOFDOOM) && Quests[Q_GRAVE]._qmsg != TEXT_GRAVE8) {
		Quests[Q_GRAVE]._qactive = QUEST_ACTIVE;
		Quests[Q_GRAVE]._qlog = true;
		Quests[Q_GRAVE]._qmsg = TEXT_GRAVE8;
		NetSendCmdQuest(true, Quests[Q_GRAVE]);
		InitQTextMsg(TEXT_GRAVE8);
		return;
	}

	TownerTalk(TEXT_GILLIAN1);
	StartStore(TalkID::Barmaid);
}

void TalkToDrunk(Player & /*player*/, Towner & /*drunk*/)
{
	TownerTalk(TEXT_FARNHAM1);
	StartStore(TalkID::Drunk);
}

void TalkToHealer(Player &player, Towner &healer)
{
	Quest &poisonWater = Quests[Q_PWATER];
	if (poisonWater._qactive != QUEST_NOTAVAIL) {
		if ((poisonWater._qactive == QUEST_INIT && (player._pLvlVisited[1] || player._pLvlVisited[5])) || (poisonWater._qactive == QUEST_ACTIVE && !poisonWater._qlog)) {
			// Play the dialog and make the quest visible in the log if the player has not started the quest but has
			// visited the dungeon at least once, or if they've found the poison water cave before speaking to Pepin
			poisonWater._qactive = QUEST_ACTIVE;
			poisonWater._qlog = true;
			poisonWater._qmsg = TEXT_POISON3;
			InitQTextMsg(TEXT_POISON3);
			NetSendCmdQuest(true, poisonWater);
			return;
		}
		if (poisonWater._qactive == QUEST_DONE && poisonWater._qvar1 != 2) {
			poisonWater._qvar1 = 2;
			InitQTextMsg(TEXT_POISON5);
			SpawnUnique(UITEM_TRING, healer.position + Direction::SouthWest, poisonWater._qlevel);
			NetSendCmdQuest(true, poisonWater);
			return;
		}
	}
	Quest &blackMushroom = Quests[Q_MUSHROOM];
	if (blackMushroom._qactive == QUEST_ACTIVE) {
		if (blackMushroom._qvar1 >= QS_MUSHGIVEN && blackMushroom._qvar1 < QS_BRAINGIVEN && RemoveInventoryItemById(player, IDI_BRAIN)) {
			SpawnQuestItem(IDI_SPECELIX, healer.position + Displacement { 0, 1 }, 0, SelectionRegion::None, true);
			InitQTextMsg(TEXT_MUSH4);
			blackMushroom._qvar1 = QS_BRAINGIVEN;
			SetTownerQuestDialog(TOWN_HEALER, Q_MUSHROOM, TEXT_NONE);
			NetSendCmdQuest(true, blackMushroom);
			return;
		}
	}

	TownerTalk(TEXT_PEPIN1);
	StartStore(TalkID::Healer);
}

void TalkToBoy(Player & /*player*/, Towner & /*boy*/)
{
	TownerTalk(TEXT_WIRT1);
	StartStore(TalkID::Boy);
}

void TalkToStoryteller(Player &player, Towner & /*storyteller*/)
{
	auto &betrayerQuest = Quests[Q_BETRAYER];
	if (!UseMultiplayerQuests()) {
		if (betrayerQuest._qactive == QUEST_INIT && RemoveInventoryItemById(player, IDI_LAZSTAFF)) {
			InitQTextMsg(TEXT_VILE1);
			betrayerQuest._qlog = true;
			betrayerQuest._qactive = QUEST_ACTIVE;
			betrayerQuest._qvar1 = 2;
			NetSendCmdQuest(true, betrayerQuest);
			return;
		}
	} else {
		if (betrayerQuest._qactive == QUEST_ACTIVE && !betrayerQuest._qlog) {
			InitQTextMsg(TEXT_VILE1);
			betrayerQuest._qlog = true;
			NetSendCmdQuest(true, betrayerQuest);
			return;
		}
	}
	if (betrayerQuest._qactive == QUEST_DONE && betrayerQuest._qvar1 == 7) {
		betrayerQuest._qvar1 = 8;
		InitQTextMsg(TEXT_VILE3);
		auto &diabloQuest = Quests[Q_DIABLO];
		diabloQuest._qlog = true;
		if (gbIsMultiplayer) {
			NetSendCmdQuest(true, betrayerQuest);
			NetSendCmdQuest(true, diabloQuest);
		}
		return;
	}

	TownerTalk(TEXT_STORY1);
	StartStore(TalkID::Storyteller);
}

void TalkToCow(Player &player, Towner &cow)
{
	if (CowPlaying != SfxID::None && effect_is_playing(CowPlaying))
		return;

	CowClicks++;

	CowPlaying = SfxID::Cow1;
	if (CowClicks == 4) {
		if (gbIsSpawn)
			CowClicks = 0;

		CowPlaying = SfxID::Cow2;
	} else if (CowClicks >= 8 && !gbIsSpawn) {
		CowClicks = 4;

		static const HeroSpeech SnSfx[3] = {
			HeroSpeech::YepThatsACowAlright,
			HeroSpeech::ImNotThirsty,
			HeroSpeech::ImNoMilkmaid,
		};
		player.SaySpecific(SnSfx[CowMsg]);
		CowMsg++;
		if (CowMsg >= 3)
			CowMsg = 0;
	}

	PlaySfxLoc(CowPlaying, cow.position);
}

void TalkToFarmer(Player &player, Towner &farmer)
{
	auto &quest = Quests[Q_FARMER];
	switch (quest._qactive) {
	case QUEST_NOTAVAIL:
	case QUEST_INIT:
		if (HasInventoryItemWithId(player, IDI_RUNEBOMB)) {
			InitQTextMsg(TEXT_FARMER2);
			quest._qactive = QUEST_ACTIVE;
			quest._qvar1 = 1;
			quest._qmsg = TEXT_FARMER1;
			quest._qlog = true;
			if (gbIsMultiplayer)
				NetSendCmdQuest(true, quest);
			break;
		}

		if (!player._pLvlVisited[9] && player.getCharacterLevel() < 15) {
			_speech_id qt = TEXT_FARMER8;
			if (player._pLvlVisited[2])
				qt = TEXT_FARMER5;
			if (player._pLvlVisited[5])
				qt = TEXT_FARMER7;
			if (player._pLvlVisited[7])
				qt = TEXT_FARMER9;
			InitQTextMsg(qt);
			break;
		}

		InitQTextMsg(TEXT_FARMER1);
		quest._qactive = QUEST_ACTIVE;
		quest._qvar1 = 1;
		quest._qlog = true;
		quest._qmsg = TEXT_FARMER1;
		SpawnRuneBomb(farmer.position + Displacement { 1, 0 }, true);
		if (gbIsMultiplayer)
			NetSendCmdQuest(true, quest);
		break;
	case QUEST_ACTIVE:
		InitQTextMsg(HasInventoryItemWithId(player, IDI_RUNEBOMB) ? TEXT_FARMER2 : TEXT_FARMER3);
		break;
	case QUEST_DONE:
		InitQTextMsg(TEXT_FARMER4);
		SpawnRewardItem(IDI_AURIC, farmer.position + Displacement { 1, 0 }, true);
		quest._qactive = QUEST_HIVE_DONE;
		if (gbIsMultiplayer)
			NetSendCmdQuest(true, quest);
		break;
	case QUEST_HIVE_DONE:
		break;
	default:
		InitQTextMsg(TEXT_FARMER4);
		break;
	}
}

void TalkToCowFarmer(Player &player, Towner &cowFarmer)
{
	if (RemoveInventoryItemById(player, IDI_GREYSUIT)) {
		InitQTextMsg(TEXT_JERSEY7);
		return;
	}

	auto &quest = Quests[Q_JERSEY];

	if (RemoveInventoryItemById(player, IDI_BROWNSUIT)) {
		SpawnUnique(UITEM_BOVINE, cowFarmer.position + Direction::SouthEast, quest._qlevel);
		InitQTextMsg(TEXT_JERSEY8);
		quest._qactive = QUEST_DONE;
		UpdateCowFarmerAnimAfterQuestComplete();
		NetSendCmdQuest(true, quest);
		return;
	}

	if (HasInventoryItemWithId(player, IDI_RUNEBOMB)) {
		InitQTextMsg(TEXT_JERSEY5);
		quest._qactive = QUEST_ACTIVE;
		quest._qvar1 = 1;
		quest._qmsg = TEXT_JERSEY4;
		quest._qlog = true;
		NetSendCmdQuest(true, quest);
		return;
	}

	switch (quest._qactive) {
	case QUEST_NOTAVAIL:
	case QUEST_INIT:
		InitQTextMsg(TEXT_JERSEY1);
		quest._qactive = QUEST_HIVE_TEASE1;
		if (gbIsMultiplayer)
			NetSendCmdQuest(true, quest);
		break;
	case QUEST_DONE:
		InitQTextMsg(TEXT_JERSEY1);
		break;
	case QUEST_HIVE_TEASE1:
		InitQTextMsg(TEXT_JERSEY2);
		quest._qactive = QUEST_HIVE_TEASE2;
		if (gbIsMultiplayer)
			NetSendCmdQuest(true, quest);
		break;
	case QUEST_HIVE_TEASE2:
		InitQTextMsg(TEXT_JERSEY3);
		quest._qactive = QUEST_HIVE_ACTIVE;
		if (gbIsMultiplayer)
			NetSendCmdQuest(true, quest);
		break;
	case QUEST_HIVE_ACTIVE:
		if (!player._pLvlVisited[9] && player.getCharacterLevel() < 15) {
			InitQTextMsg(PickRandomlyAmong({ TEXT_JERSEY9, TEXT_JERSEY10, TEXT_JERSEY11, TEXT_JERSEY12 }));
			break;
		}

		InitQTextMsg(TEXT_JERSEY4);
		quest._qactive = QUEST_ACTIVE;
		quest._qvar1 = 1;
		quest._qmsg = TEXT_JERSEY4;
		quest._qlog = true;
		SpawnRuneBomb(cowFarmer.position + Displacement { 1, 0 }, true);
		if (gbIsMultiplayer)
			NetSendCmdQuest(true, quest);
		break;
	default:
		InitQTextMsg(TEXT_JERSEY5);
		break;
	}
}

void TalkToGirl(Player &player, Towner &girl)
{
	auto &quest = Quests[Q_GIRL];

	if (quest._qactive != QUEST_DONE && RemoveInventoryItemById(player, IDI_THEODORE)) {
		InitQTextMsg(TEXT_GIRL4);
		CreateAmulet(girl.position, 13, false, false, true);
		quest._qactive = QUEST_DONE;
		UpdateGirlAnimAfterQuestComplete();
		if (gbIsMultiplayer)
			NetSendCmdQuest(true, quest);
		return;
	}

	switch (quest._qactive) {
	case QUEST_NOTAVAIL:
	case QUEST_INIT:
		InitQTextMsg(TEXT_GIRL2);
		quest._qactive = QUEST_ACTIVE;
		quest._qvar1 = 1;
		quest._qlog = true;
		quest._qmsg = TEXT_GIRL2;
		if (gbIsMultiplayer)
			NetSendCmdQuest(true, quest);
		return;
	case QUEST_ACTIVE:
		InitQTextMsg(TEXT_GIRL3);
		return;
	default:
		return;
	}
}

/** Garda, at her pot (no store, no quest): one of her lines, as the wounded townsman speaks (voiced through effects.tsv by name, e.g. GardaMenu). */
void TalkToCook(Player & /*player*/, Towner &cook)
{
	if (cook.gossip == TEXT_NONE)
		return;
	TownerTalk(cook.gossip);
}

const TownerData TownersData[] = {
	// clang-format off
	// type          init (nullptr = default)  talk
	{ TOWN_SMITH,   nullptr,       TalkToBlackSmith  },
	{ TOWN_HEALER,  nullptr,       TalkToHealer      },
	{ TOWN_DEADGUY, nullptr,       TalkToDeadguy     },
	{ TOWN_TAVERN,  nullptr,       TalkToBarOwner    },
	{ TOWN_STORY,   nullptr,       TalkToStoryteller },
	{ TOWN_DRUNK,   nullptr,       TalkToDrunk       },
	{ TOWN_WITCH,   nullptr,       TalkToWitch       },
	{ TOWN_BMAID,   nullptr,       TalkToBarmaid     },
	{ TOWN_PEGBOY,  nullptr,       TalkToBoy         },
	{ TOWN_COW,     InitCows,      TalkToCow         },
	{ TOWN_COWFARM, InitCowFarmer, TalkToCowFarmer   },
	{ TOWN_FARMER,  nullptr,       TalkToFarmer      },
	{ TOWN_GIRL,    nullptr,       TalkToGirl        },
	{ TOWN_COOK,    nullptr,       TalkToCook        },
	// clang-format on
};

} // namespace

std::vector<Towner> Towners;

std::unordered_map<_talker_id, std::string> TownerLongNames;

const std::unordered_map<_talker_id, const char *> TownerShortNames = {
	{ TOWN_SMITH, "griswold" },
	{ TOWN_HEALER, "pepin" },
	{ TOWN_DEADGUY, "deadguy" },
	{ TOWN_TAVERN, "ogden" },
	{ TOWN_STORY, "cain" },
	{ TOWN_DRUNK, "farnham" },
	{ TOWN_WITCH, "adria" },
	{ TOWN_BMAID, "gillian" },
	{ TOWN_PEGBOY, "wirt" },
	{ TOWN_COW, "cow" },
	{ TOWN_FARMER, "lester" },
	{ TOWN_GIRL, "celia" },
	{ TOWN_COWFARM, "nut" },
	{ TOWN_COOK, "garda" },
};

size_t GetNumTownerTypes()
{
	return TownerLongNames.size();
}

size_t GetNumTowners()
{
	return Towners.size();
}

bool IsTownerDrawSquare(Point tile)
{
	for (const Towner &towner : Towners) {
		if (towner.drawAfter == tile && towner.drawAfter != towner.position)
			return true;
	}
	return false;
}

Towner *TownerOnSquare(Point tile)
{
	if (!InDungeonBounds(tile))
		return nullptr;
	const int index = std::abs(dMonster[tile.x][tile.y]) - 1;
	if (index < 0 || static_cast<size_t>(index) >= Towners.size())
		return nullptr;
	return &Towners[index];
}

bool IsTownerPresent(_talker_id npc)
{
	switch (npc) {
	case TOWN_DEADGUY:
		return Quests[Q_BUTCHER]._qactive != QUEST_NOTAVAIL && Quests[Q_BUTCHER]._qactive != QUEST_DONE;
	case TOWN_FARMER:
		return gbIsHellfire && sgGameInitInfo.bCowQuest == 0 && Quests[Q_FARMER]._qactive != QUEST_HIVE_DONE;
	case TOWN_COWFARM:
		return gbIsHellfire && sgGameInitInfo.bCowQuest != 0;
	case TOWN_GIRL:
		return gbIsHellfire && sgGameInitInfo.bTheoQuest != 0 && MyPlayer->_pLvlVisited[17] && Quests[Q_GIRL]._qactive != QUEST_DONE;
	default:
		return true;
	}
}

namespace {

constexpr std::pair<std::string_view, _talker_id> TownerRoles[] = {
	{ "smith", TOWN_SMITH },
	{ "healer", TOWN_HEALER },
	{ "deadguy", TOWN_DEADGUY },
	{ "tavern", TOWN_TAVERN },
	{ "storyteller", TOWN_STORY },
	{ "drunk", TOWN_DRUNK },
	{ "witch", TOWN_WITCH },
	{ "barmaid", TOWN_BMAID },
	{ "boy", TOWN_PEGBOY },
	{ "cow", TOWN_COW },
	{ "farmer", TOWN_FARMER },
	{ "girl", TOWN_GIRL },
	{ "cowfarmer", TOWN_COWFARM },
	{ "cook", TOWN_COOK },
};

} // namespace

std::optional<_talker_id> ParseTownerRole(std::string_view role)
{
	for (const auto &[name, type] : TownerRoles) {
		if (name == role)
			return type;
	}
	return std::nullopt;
}

std::optional<std::string_view> RoleNameForShortName(std::string_view shortName)
{
	std::optional<_talker_id> type;
	for (const auto &[id, name] : TownerShortNames) {
		if (shortName == name) {
			type = id;
			break;
		}
	}
	if (!type.has_value())
		return std::nullopt;
	for (const auto &[role, id] : TownerRoles) {
		if (id == *type)
			return role;
	}
	return std::nullopt;
}

namespace {

std::string_view GetTownerFullNameDefault(_talker_id type)
{
	const auto nameIt = TownerLongNames.find(type);
	return nameIt != TownerLongNames.end() ? _(nameIt->second.c_str()) : std::string_view {};
}

} // namespace

static std::optional<size_t> TalkingTownerIndex;

void SetTalkingTowner(std::optional<size_t> index)
{
	TalkingTownerIndex = index;
}

Towner *GetTalkingTowner(_talker_id type)
{
	if (TalkingTownerIndex.has_value() && *TalkingTownerIndex < Towners.size() && Towners[*TalkingTownerIndex]._ttype == type)
		return &Towners[*TalkingTownerIndex];
	return GetTowner(type);
}

std::string_view GetTownerShortName(_talker_id type)
{
	if (const Towner *towner = GetTalkingTowner(type); towner != nullptr)
		return towner->shortName;
	for (const TownerDataEntry &entry : TownersDataEntries) {
		if (entry.type == type && !entry.shortName.empty())
			return _(entry.shortName.c_str());
	}
	return GetTownerFullNameDefault(type);
}

std::string_view GetTownerFullName(_talker_id type)
{
	if (const Towner *towner = GetTalkingTowner(type); towner != nullptr && !towner->name.empty())
		return towner->name;
	return GetTownerFullNameDefault(type);
}

std::vector<TownerDataEntry> ResolveTownerEntries(const TownConfig *config)
{
	if (config == nullptr || (config->npcs.empty() && !config->ownNpcs))
		return TownersDataEntries;

	std::vector<TownerDataEntry> result;
	result.reserve(config->npcs.size());
	for (const TownNpc &npc : config->npcs) {
		const std::optional<_talker_id> type = ParseTownerRole(npc.role);
		if (!type.has_value()) {
			LogError("Town NPC: unknown role '{}', skipping", npc.role);
			continue;
		}
		const auto baseIt = std::find_if(TownersDataEntries.begin(), TownersDataEntries.end(),
		    [&](const TownerDataEntry &e) { return e.type == *type; });
		if (baseIt == TownersDataEntries.end()) {
			LogError("Town NPC: no base data for role '{}', skipping", npc.role);
			continue;
		}

		TownerDataEntry entry = *baseIt;
		entry.position = npc.position;
		ApplyTownNpcFields(npc, entry);
		result.push_back(std::move(entry));
	}
	return result;
}

/** @brief What a TownNpc says beyond its role and square (name, animation, frame order, draw square, gossip), over `entry`. */
void ApplyTownNpcFields(const TownNpc &npc, TownerDataEntry &entry)
{
	if (npc.name.has_value()) {
		entry.name = *npc.name;
		// The base entry's short name belongs to the original NPC.
		entry.shortName.clear();
	}
	if (npc.animPath.has_value()) {
		entry.animPath = *npc.animPath;
		// The base entry's frame order belongs to its own sprite.
		entry.animOrder.clear();
	}
	if (npc.animFrames.has_value())
		entry.animFrames = *npc.animFrames;
	if (npc.animDelay.has_value())
		entry.animDelay = *npc.animDelay;
	if (npc.animOrder.has_value())
		entry.animOrder = *npc.animOrder;
	entry.drawAfter = npc.drawAfter;
	if (npc.walk != nullptr)
		entry.walk = npc.walk;
	if (npc.gossip.has_value()) {
		entry.gossipTexts.clear();
		for (const std::string &speechName : *npc.gossip) {
			const auto speech = ParseSpeechId(speechName);
			if (!speech.has_value()) {
				LogError("Town NPC: unknown gossip id '{}', skipping", speechName);
				continue;
			}
			entry.gossipTexts.push_back(*speech);
		}
	}
}

/** @brief The NPCs of a town after what mods moved or removed (TownRegistry::PlaceNpc). */
std::vector<TownerDataEntry> PlaceTownerEntries(std::vector<TownerDataEntry> entries, uint8_t townId)
{
	for (const TownNpcPlacement &placement : GetTownRegistry().GetNpcPlacements(townId)) {
		const std::optional<_talker_id> type = ParseTownerRole(placement.role);
		if (!type.has_value()) {
			LogError("Town NPC placement: unknown role '{}'", placement.role);
			continue;
		}
		// (an NPC set into a building of Tristram's added pieces: not in a Hellfire game, whose Tristram has no such building; TownRegistry::SetNpc)
		if (placement.npc != nullptr && townId == TristramTownId && gbIsHellfire)
			continue;
		if (!placement.position.has_value()) {
			std::erase_if(entries, [&](const TownerDataEntry &e) { return e.type == *type; });
			continue;
		}
		for (TownerDataEntry &entry : entries) {
			if (entry.type != *type)
				continue;
			entry.position = *placement.position;
			if (placement.npc != nullptr)
				ApplyTownNpcFields(*placement.npc, entry);
		}
	}
	// towners.tsv's NPCs that stand nowhere (0, 0: Garda) are only where a town places them
	std::erase_if(entries, [](const TownerDataEntry &e) { return e.position == Point { 0, 0 }; });
	return entries;
}

Towner *GetTowner(_talker_id type)
{
	for (Towner &towner : Towners) {
		if (towner._ttype == type)
			return &towner;
	}
	return nullptr;
}

void InitTowners()
{
	assert(!CowSprites);

	// Load towner data from TSV files
	LoadTownerData();
	TownerAnimOrderStorage.clear();

	// Build lookup table for towner behaviors
	TownerBehaviors.clear();
	for (const auto &behavior : TownersData) {
		TownerBehaviors[behavior.type] = &behavior;
	}

	// Build TownerLongNames from TSV data (first occurrence of each type wins)
	TownerLongNames.clear();
	for (const auto &entry : TownersDataEntries) {
		TownerLongNames.try_emplace(entry.type, entry.name);
	}

	CowSprites.emplace(LoadCelSheet("towners\\animals\\cow", 128));

	// Entries must outlive the towners: Towner::name may point into them.
	ActiveTownerEntries = PlaceTownerEntries(ResolveTownerEntries(GetCurrentTownConfig()), GetCurrentTownId());

	SetTalkingTowner(std::nullopt);
	Towners.clear();
	Towners.reserve(ActiveTownerEntries.size());
	int16_t i = 0;
	for (const auto &entry : ActiveTownerEntries) {
		if (!IsTownerPresent(entry.type))
			continue;

		auto behaviorIt = TownerBehaviors.find(entry.type);
		if (behaviorIt == TownerBehaviors.end() || behaviorIt->second == nullptr)
			continue;

		// It's necessary to assign this before invoking townerData.init()
		// specifically for the cows that need to read this value to fill adjacent tiles
		dMonster[entry.position.x][entry.position.y] = i + 1;

		Towners.emplace_back();
		InitTownerInfo(Towners.back(), *behaviorIt->second, entry);
		if (Towners.back().walk != nullptr) {
			// a walker is in no square's dMonster: heroes' paths never meet it (TownNpcWalk)
			dMonster[entry.position.x][entry.position.y] = 0;
		}
		i++;
	}
}

void FreeTownerGFX()
{
	for (Towner &towner : Towners) {
		towner.ownedAnim = std::nullopt;
		towner.walkSprites = std::nullopt;
		towner.walkPauseSprites.clear();
		towner.activePauseIndex = std::nullopt;
	}
	CowSprites = std::nullopt;
}

namespace {

/** Index into `walk.pauses` for this square, or nullopt when the walker does not pause here. */
std::optional<size_t> WalkPauseIndexAt(const TownNpcWalk &walk, Point square)
{
	for (size_t i = 0; i < walk.pauses.size(); i++) {
		if (walk.pauses[i].position == square)
			return i;
	}
	return std::nullopt;
}

/** Is the local player currently talking to the walker `index` (dialog text or store open)? */
bool IsWalkerTalking(size_t index)
{
	return TalkingTownerIndex == index && (qtextflag || IsPlayerInStore());
}

/** Does the local player hold the walker `index` still: pointing at it, walking up to talk to it, or talking to it (its text, its store)? */
bool IsWalkerHeld(size_t index)
{
	if (pcursmonst == static_cast<int>(index))
		return true;
	if (MyPlayer != nullptr && MyPlayer->destAction == ACTION_TALK && MyPlayer->destParam1 == static_cast<int>(index))
		return true;
	return IsWalkerTalking(index);
}

void WalkerStand(Towner &towner)
{
	if (!towner.walkShown && !towner.activePauseIndex.has_value())
		return;
	towner.walkShown = false;
	towner.activePauseIndex = std::nullopt;
	towner.anim.emplace(*towner.ownedAnim);
	towner._tAnimLen = towner.standLen;
	towner._tAnimDelay = towner.standDelay;
	towner.animOrder = towner.standOrder;
	towner._tAnimFrameCnt = 0;
	towner._tAnimFrame = !towner.animOrder.empty() ? towner.animOrder[0] : 0;
	towner._tAnimCnt = 0;
}

void WalkerPause(Towner &towner, size_t pauseIndex)
{
	if (pauseIndex >= towner.walk->pauses.size()
	    || pauseIndex >= towner.walkPauseSprites.size()
	    || !towner.walkPauseSprites[pauseIndex].has_value()) {
		WalkerStand(towner);
		return;
	}
	if (!towner.walkShown && towner.activePauseIndex == pauseIndex)
		return;
	const TownNpcWalk::Pause &pause = towner.walk->pauses[pauseIndex];
	const ClxSpriteList sprites = *towner.walkPauseSprites[pauseIndex];
	const uint8_t spriteCount = static_cast<uint8_t>(std::clamp<size_t>(sprites.numSprites(), 1, 255));
	towner.walkShown = false;
	towner.activePauseIndex = pauseIndex;
	towner.anim.emplace(sprites);
	towner._tAnimLen = pause.animFrames.has_value()
	    ? std::min(*pause.animFrames, spriteCount)
	    : spriteCount;
	towner._tAnimDelay = std::max<int16_t>(pause.animDelay.value_or(towner.standDelay), 1);
	if (pause.animOrder.has_value() && !pause.animOrder->empty()) {
		towner.animOrder = *pause.animOrder;
	} else {
		towner.animOrder = {};
	}
	towner._tAnimFrameCnt = 0;
	towner._tAnimFrame = !towner.animOrder.empty()
	    ? std::min<uint8_t>(towner.animOrder[0], spriteCount - 1)
	    : 0;
	towner._tAnimCnt = 0;
}

void WalkerStep(Towner &towner, Point next)
{
	const Direction dir = GetDirection(towner.position, next);
	const ClxSpriteList sprites = (*towner.walkSprites)[static_cast<size_t>(dir)];
	const bool walking = towner.walkShown;
	towner.walkShown = true;
	towner.activePauseIndex = std::nullopt;
	towner.anim.emplace(sprites);
	towner._tAnimLen = towner.walk->animFrames;
	towner._tAnimDelay = towner.walk->animDelay;
	towner.animOrder = {};
	if (!walking) {
		towner._tAnimFrame = 0;
		towner._tAnimCnt = 0;
	}
	towner.walkFrom = towner.position;
	towner.position = next;
	towner.drawAfter = next;
	towner.walkTick = 0;
}

/** One game tick of a walker's round (TownNpcWalk): cosmetic and local, see there. */
void ProcessWalker(Towner &towner, size_t index)
{
	const TownNpcWalk &walk = *towner.walk;
	if (towner.walkFrom != towner.position) { // stepping
		if (++towner.walkTick < TownerStepTicks(towner))
			return;
		towner.walkFrom = towner.position;
		towner.walkTick = 0;
		if (std::optional<size_t> pauseIdx = WalkPauseIndexAt(walk, towner.position)) {
			towner.walkWait = walk.pauses[*pauseIdx].ticks;
		} else {
			towner.walkWait = 0;
		}
	}
	if (towner.walkWait > 0) {
		if (IsWalkerTalking(index)) {
			WalkerStand(towner);
			return;
		}
		if (!IsWalkerHeld(index)) {
			towner.walkWait--;
		}
		if (std::optional<size_t> pauseIdx = WalkPauseIndexAt(walk, towner.position)) {
			WalkerPause(towner, *pauseIdx);
		} else {
			WalkerStand(towner);
		}
		return;
	}
	const size_t nextIndex = (towner.walkIndex + 1u) % walk.path.size();
	const Point next = walk.path[nextIndex];
	if (IsWalkerHeld(index) || !InDungeonBounds(next) || dPlayer[next.x][next.y] != 0) {
		WalkerStand(towner); // (someone in the way: it waits)
		return;
	}
	towner.walkIndex = static_cast<uint16_t>(nextIndex);
	WalkerStep(towner, next);
}

} // namespace

int TownerStepTicks(const Towner &towner)
{
	return towner.walk != nullptr ? std::max(towner.walk->animFrames * towner.walk->animDelay, 1) : 1;
}

Point TownerDrawSquare(const Towner &towner)
{
	const Point from = towner.walkFrom;
	const Point to = towner.position;
	if (towner.walk == nullptr || from == to)
		return to;
	// the square drawn later: the nearer row, on a row the one further right (DrawDungeon's order)
	const int fromRow = from.x + from.y;
	const int toRow = to.x + to.y;
	return (fromRow > toRow || (fromRow == toRow && from.x > to.x)) ? from : to;
}

Displacement TownerWalkOffset(const Towner &towner)
{
	if (towner.walk == nullptr)
		return {};
	if (towner.walkFrom == towner.position) {
		if (towner.activePauseIndex.has_value() && *towner.activePauseIndex < towner.walk->pauses.size())
			return towner.walk->pauses[*towner.activePauseIndex].offset;
		return {};
	}
	const Point square = TownerDrawSquare(towner);
	const int total = TownerStepTicks(towner);
	const int t = std::clamp<int>(towner.walkTick, 0, total);
	// where it is between the two squares, in squares x total, from the draw square
	const int dx = (towner.walkFrom.x - square.x) * (total - t) + (towner.position.x - square.x) * t;
	const int dy = (towner.walkFrom.y - square.y) * (total - t) + (towner.position.y - square.y) * t;
	return { (dx - dy) * (TILE_WIDTH / 2) / total, (dx + dy) * (TILE_HEIGHT / 2) / total };
}

void ProcessTowners()
{
	// BUGFIX: should be `i < numtowners`, was `i < NUM_TOWNERS`
	for (size_t index = 0; index < Towners.size(); index++) {
		Towner &towner = Towners[index];
		if (towner._ttype == TOWN_DEADGUY) {
			TownDead(towner);
		}
		if (towner.walk != nullptr) {
			ProcessWalker(towner, index);
		}

		towner._tAnimCnt++;
		if (towner._tAnimCnt < towner._tAnimDelay) {
			continue;
		}

		towner._tAnimCnt = 0;

		if (!towner.animOrder.empty()) {
			towner._tAnimFrameCnt++;
			if (towner._tAnimFrameCnt > towner.animOrder.size() - 1)
				towner._tAnimFrameCnt = 0;

			towner._tAnimFrame = towner.animOrder[towner._tAnimFrameCnt];
			continue;
		}

		towner._tAnimFrame++;
		if (towner._tAnimFrame >= towner._tAnimLen)
			towner._tAnimFrame = 0;
	}
}

void TalkToTowner(Player &player, int t)
{
	auto &towner = Towners[t];

	if (player.position.tile.WalkingDistance(towner.position) >= 2)
		return;

	if (!player.HoldItem.isEmpty()) {
		return;
	}

	SetTalkingTowner(static_cast<size_t>(t));
	towner.talk(player, towner);
}

void UpdateGirlAnimAfterQuestComplete()
{
	Towner *girl = GetTowner(TOWN_GIRL);
	if (girl == nullptr || !girl->ownedAnim)
		return; // Girl is not spawned in town yet
	auto curFrame = girl->_tAnimFrame;
	LoadTownerAnimations(*girl, "towners\\girl\\girls1", 20, 6);
	girl->_tAnimFrame = std::min<uint8_t>(curFrame, girl->_tAnimLen - 1);
}

void UpdateCowFarmerAnimAfterQuestComplete()
{
	Towner *cowFarmer = GetTowner(TOWN_COWFARM);
	if (cowFarmer == nullptr)
		return;
	auto curFrame = cowFarmer->_tAnimFrame;
	LoadTownerAnimations(*cowFarmer, "towners\\farmer\\mfrmrn2", 15, 3);
	cowFarmer->_tAnimFrame = std::min<uint8_t>(curFrame, cowFarmer->_tAnimLen - 1);
}

#ifdef _DEBUG
bool DebugTalkToTowner(_talker_id type)
{
	if (!IsTownerPresent(type))
		return false;
	// cows have an init function that differs from the rest and isn't compatible with this code, skip them :(
	if (type == TOWN_COW)
		return false;

	const TownerData *behavior = TownerBehaviors[type];
	if (behavior == nullptr)
		return false;

	const TownerDataEntry *entry = FindTownerDataEntry(type);
	if (entry == nullptr)
		return false;

	SetTalkingTowner(std::nullopt);
	SetupTownStores();
	Player &myPlayer = *MyPlayer;
	Towner fakeTowner;
	InitTownerInfo(fakeTowner, *behavior, *entry);
	fakeTowner.position = myPlayer.position.tile;
	behavior->talk(myPlayer, fakeTowner);
	return true;
}
#endif

} // namespace devilution
