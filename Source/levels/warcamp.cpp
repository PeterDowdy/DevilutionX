/**
 * @file levels/warcamp.cpp
 *
 * Fallen One War Camp (Q_LTBANNER variant on Cathedral Level 4) engine mechanics.
 */
#include "levels/warcamp.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "engine/clx_sprite.hpp"
#include "engine/load_cel.hpp"
#include "engine/random.hpp"
#include "engine/render/hd.hpp"
#include "headless_mode.hpp"
#include "inv.h"
#include "items.h"
#include "levels/drlg_l1.h"
#include "levels/gendung.h"
#include "levels/trigs.h"
#include "monster.h"
#include "msg.h"
#include "objects.h"
#include "player.h"
#include "plrmsg.h"
#include "quests.h"
#include "stores.h"
#include "tables/itemdat.h"
#include "tables/monstdat.h"
#include "tables/objdat.h"
#include "utils/language.h"
#include "utils/str_cat.hpp"

namespace devilution::warcamp {

namespace {

std::optional<bool> ForcedVariantForTest;

/** Synthetic fallback CLX sprite lists for the 19 warcamp_* props, registered with hd::RegisterSpriteList. */
std::array<OptionalOwnedClxSpriteList, PropCount> PropSprites;

void WriteLE16(uint8_t *dst, uint16_t v)
{
	dst[0] = static_cast<uint8_t>(v & 0xFFU);
	dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
}

void WriteLE32(uint8_t *dst, uint32_t v)
{
	dst[0] = static_cast<uint8_t>(v & 0xFFU);
	dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
	dst[2] = static_cast<uint8_t>((v >> 16) & 0xFFU);
	dst[3] = static_cast<uint8_t>((v >> 24) & 0xFFU);
}

/** Build a valid minimal CLX sprite list with N 96x96 transparent frames so HD renderer resolves sprite/objects/<key>/0.<f>.png. */
OwnedClxSpriteList BuildSyntheticPropSpriteList(uint32_t numFrames, uint16_t width = 96, uint16_t height = 96)
{
	// Each row is a single CL2 transparent skip byte (width <= 127).
	const uint32_t frameHeaderSize = 10;
	const uint32_t framePixelBytes = height;
	const uint32_t frameSize = frameHeaderSize + framePixelBytes;
	const uint32_t listHeaderSize = (numFrames + 2) * 4;
	const uint32_t totalSize = listHeaderSize + numFrames * frameSize;

	auto buffer = std::make_unique<uint8_t[]>(totalSize);
	std::memset(buffer.get(), 0, totalSize);

	WriteLE32(buffer.get(), numFrames);
	for (uint32_t f = 0; f <= numFrames; ++f) {
		WriteLE32(buffer.get() + 4 + f * 4, listHeaderSize + f * frameSize);
	}
	for (uint32_t f = 0; f < numFrames; ++f) {
		uint8_t *frame = buffer.get() + listHeaderSize + f * frameSize;
		WriteLE16(frame + 0, static_cast<uint16_t>(frameHeaderSize));
		WriteLE16(frame + 2, width);
		WriteLE16(frame + 4, height);
		// Fill rows with CL2 transparent skip of `width` pixels (values 0x00..0x7F skip N transparent pixels).
		std::memset(frame + frameHeaderSize, static_cast<uint8_t>(std::min<uint16_t>(width, 127)), height);
	}

	return OwnedClxSpriteList { std::move(buffer) };
}

uint32_t FrameCountForProp(std::string_view key)
{
	if (key == "warcamp_barricade")
		return 3; // 0: intact, 1: damaged, 2: broken rubble
	if (key == "warcamp_sign_rack" || key == "warcamp_gutshank_stash" || key == "warcamp_shadowcrow_wartable"
	    || key == "warcamp_bongo_kegs" || key == "warcamp_bongo_meatrack" || key == "warcamp_pukerat_drum"
	    || key == "warcamp_shadowcrow_brazier")
		return 2; // 0: default, 1: used/empty/sabotaged
	return 1;
}

std::string_view DisplayNameForProp(std::string_view key)
{
	if (key == "warcamp_barricade") return _("Fallen War-Barricade");
	if (key == "warcamp_truce_banner") return _("Four-Clan Truce Banner");
	if (key == "warcamp_pukerat_drum") return _("Tribal War-Drum");
	if (key == "warcamp_pukerat_totem") return _("Drum-Pit Totem");
	if (key == "warcamp_pukerat_bonfire") return _("Tribal Bonfire");
	if (key == "warcamp_pukerat_spears") return _("Fallen Spear Rack");
	if (key == "warcamp_bongo_spit") return _("Roasting Spit");
	if (key == "warcamp_bongo_meatrack") return _("Butcher Meat-Rack");
	if (key == "warcamp_bongo_kegs") return _("Stolen Ale Kegs");
	if (key == "warcamp_bongo_midden") return _("Bone Midden");
	if (key == "warcamp_sign_rack") return _("Ogden's Sign");
	if (key == "warcamp_gutshank_hoard") return _("Loot Hoard Pile");
	if (key == "warcamp_gutshank_weapons") return _("Plundered Weapon Rack");
	if (key == "warcamp_gutshank_crates") return _("Stolen Tristram Crates");
	if (key == "warcamp_gutshank_stash") return _("Hidden Drumstick Stash");
	if (key == "warcamp_shadowcrow_altar") return _("Ash-Tongue Altar");
	if (key == "warcamp_shadowcrow_brazier") return _("Cursed Brazier");
	if (key == "warcamp_shadowcrow_wartable") return _("Tactical War-Table");
	if (key == "warcamp_shadowcrow_cage") return _("Prisoner Cage");
	return _("War Camp Prop");
}

bool IsInteractiveProp(std::string_view key)
{
	return key == "warcamp_barricade"
	    || key == "warcamp_sign_rack"
	    || key == "warcamp_pukerat_drum"
	    || key == "warcamp_bongo_kegs"
	    || key == "warcamp_bongo_meatrack"
	    || key == "warcamp_gutshank_stash"
	    || key == "warcamp_shadowcrow_wartable"
	    || key == "warcamp_shadowcrow_brazier";
}

constexpr std::array<_monster_id, ClanCount> ClanPrimaryMonsterType {{
	MT_RFALLSP, // Pukerat — Fallen Ones
	MT_YFALLSP, // Bongo — Carvers
	MT_DFALLSD, // Gutshank — Devil Kin
	MT_BFALLSD, // Shadowcrow — Dark Ones
}};

constexpr std::array<_monster_id, ClanCount> ClanSecondaryMonsterType {{
	MT_RFALLSD, // Pukerat — Fallen One Sword
	MT_YFALLSD, // Bongo — Carver Sword
	MT_DFALLSP, // Gutshank — Devil Kin Spear
	MT_BFALLSP, // Shadowcrow — Dark One Spear
}};

int FindLevelMonsterTypeIndex(_monster_id monsterId)
{
	for (size_t i = 0; i < LevelMonsterTypeCount; ++i) {
		if (LevelMonsterTypes[i].type == monsterId)
			return static_cast<int>(i);
	}
	return -1;
}

UniqueMonsterType FindUniqueMonsterByName(std::string_view name)
{
	for (size_t i = 0; i < UniqueMonstersData.size(); ++i) {
		if (UniqueMonstersData[i].mName == name)
			return static_cast<UniqueMonsterType>(i);
	}
	return UniqueMonsterType::None;
}

void ReportMessage(std::string_view msg)
{
	State.lastMessage = std::string(msg);
	if (!HeadlessMode) {
		EventPlrMsg(msg);
	}
}

void WakeFactionMonsters(uint8_t faction, bool berserk = false)
{
	if (faction < 1 || faction > ClanCount)
		return;
	for (size_t i = 0; i < ActiveMonsterCount; ++i) {
		Monster &m = Monsters[ActiveMonsters[i]];
		if (m.warCampFaction != faction || m.hasNoLife())
			continue;
		m.activeForTicks = UINT8_MAX;
		m.goal = MonsterGoal::Normal;
		m.flags &= ~MFLAG_NO_ENEMY;
		if (berserk) {
			m.flags |= MFLAG_BERSERK;
		}
	}
}

bool HasSurvivingFactionMembers(uint8_t faction)
{
	for (size_t i = 0; i < ActiveMonsterCount; ++i) {
		const Monster &m = Monsters[ActiveMonsters[i]];
		if (m.warCampFaction == faction && !m.hasNoLife())
			return true;
	}
	return false;
}

bool DeductPlayerGold(Player &player, int cost)
{
	if (cost <= 0)
		return true;
	if (player._pGold < cost)
		return false;

	player._pGold -= cost;
	int remaining = cost;
	for (int i = 0; i < player._pNumInv && remaining > 0; ++i) {
		Item &item = player.InvList[i];
		if (item._itype != ItemType::Gold)
			continue;
		if (item._ivalue <= remaining) {
			remaining -= item._ivalue;
			player.RemoveInvItem(i, false);
			--i;
		} else {
			item._ivalue -= remaining;
			SetPlrHandGoldCurs(item);
			remaining = 0;
		}
	}
	return true;
}

bool IsWeaponShieldOrArmor(ItemType type)
{
	return IsAnyOf(type,
	    ItemType::Sword,
	    ItemType::Axe,
	    ItemType::Bow,
	    ItemType::Mace,
	    ItemType::Shield,
	    ItemType::LightArmor,
	    ItemType::MediumArmor,
	    ItemType::HeavyArmor,
	    ItemType::Helm,
	    ItemType::Staff);
}

int EffectiveItemValue(const Item &item)
{
	return std::max(item._iIvalue, item._ivalue);
}

bool IsClanDistractedInWar(uint8_t faction)
{
	if (faction < 1 || faction > ClanCount)
		return false;
	return (State.hostileMask[faction] & 0x1E) != 0;
}

void ApplyBarricadeVisualState(Object &barricade)
{
	if (State.barricadeState >= 2) {
		barricade._oAnimFrame = 2;
		barricade._oSolidFlag = false;
		barricade._oMissFlag = true;
		barricade._oPreFlag = true;
		barricade.selectionRegion = SelectionRegion::None;
	} else if (State.barricadeState == 1) {
		barricade._oAnimFrame = 1;
		barricade._oSolidFlag = true;
		barricade._oMissFlag = false;
		barricade._oPreFlag = false;
		barricade.selectionRegion = SelectionRegion::Bottom | SelectionRegion::Middle;
	} else {
		barricade._oAnimFrame = 0;
		barricade._oSolidFlag = true;
		barricade._oMissFlag = false;
		barricade._oPreFlag = false;
		barricade.selectionRegion = SelectionRegion::Bottom | SelectionRegion::Middle;
	}
}

} // namespace

WarCampState State;

void ResetState()
{
	State = WarCampState {};
}

void ForceWarCampVariantForTest(std::optional<bool> forced)
{
	ForcedVariantForTest = forced;
}

void RollWarCampVariant(uint32_t seed, Quest quests[])
{
	Quest &banner = quests[Q_LTBANNER];
	banner._qvar2 &= static_cast<uint8_t>(~QuestVar2VariantBit);

	if (banner._qactive == QUEST_NOTAVAIL)
		return;

	bool enableWarCamp = false;
	if (ForcedVariantForTest.has_value()) {
		enableWarCamp = *ForcedVariantForTest;
	} else {
		// Deterministic seeded 50/50 roll without mutating vanilla quest RNG stream.
		enableWarCamp = (((seed ^ 0x5A3C961BU) >> 3) & 1U) != 0;
	}

	if (enableWarCamp) {
		banner._qvar2 |= QuestVar2VariantBit;
	}
}

bool IsWarCampVariant()
{
	return Quests[Q_LTBANNER]._qactive != QUEST_NOTAVAIL
	    && (Quests[Q_LTBANNER]._qvar2 & QuestVar2VariantBit) != 0;
}

bool IsWarCampLevel()
{
	return IsWarCampVariant() && currlevel == 4 && !setlevel;
}

std::expected<void, std::string> LoadWarCampDungeon(lvl_entry entry)
{
	const WorldTilePosition spawn = (entry == ENTRY_PREV) ? EntryPrevSpawn : EntryMainSpawn;
	const dungeon_type savedSetLvlType = setlvltype;
	setlvltype = DTYPE_CATHEDRAL;
	auto res = LoadL1Dungeon(MapAssetPath, spawn);
	setlvltype = savedSetLvlType;
	if (!res.has_value())
		return res;

	ViewPosition = spawn;
	SetPiece = { { 0, 0 }, { 0, 0 } };
	ResetState();
	State.active = true;
	ApplySyncedQuestState();
	return {};
}

std::expected<void, std::string> RegisterWarCampMonsterTypes()
{
	for (size_t i = 0; i < ClanCount; ++i) {
		auto primary = AddMonsterType(ClanPrimaryMonsterType[i], PLACE_SPECIAL);
		if (!primary.has_value())
			return std::unexpected(primary.error());
		auto secondary = AddMonsterType(ClanSecondaryMonsterType[i], PLACE_SPECIAL);
		if (!secondary.has_value())
			return std::unexpected(secondary.error());
	}
	return {};
}

void SpawnWarCampMonsters()
{
	if (!State.active) {
		State.active = true;
	}

	for (size_t c = 0; c < ClanCount; ++c) {
		const ClanLayout &clan = Clans[c];
		const uint8_t faction = static_cast<uint8_t>(c + 1);
		const int primaryIdx = FindLevelMonsterTypeIndex(ClanPrimaryMonsterType[c]);
		const int secondaryIdx = FindLevelMonsterTypeIndex(ClanSecondaryMonsterType[c]);
		if (primaryIdx < 0)
			continue;

		// 1. Spawn Warleader
		if (Monster *leader = AddMonster(clan.warleaderPos, Direction::South, static_cast<size_t>(primaryIdx), true)) {
			const UniqueMonsterType uniq = FindUniqueMonsterByName(clan.warleaderName);
			if (uniq != UniqueMonsterType::None) {
				const UniqueMonsterData &ud = UniqueMonstersData[static_cast<size_t>(uniq)];
				leader->uniqueType = uniq;
				leader->maxHitPoints = ud.mmaxhp << 6;
				leader->hitPoints = leader->maxHitPoints;
				leader->ai = ud.mAi;
				leader->intelligence = ud.mint;
				leader->minDamage = ud.mMinDamage;
				leader->maxDamage = ud.mMaxDamage;
				leader->minDamageSpecial = ud.mMinDamage;
				leader->maxDamageSpecial = ud.mMaxDamage;
				leader->resistance = ud.mMagicRes;
			}
			leader->warCampFaction = faction;
			leader->warCampWarleader = true;
			leader->warCampHonorGuard = false;
			leader->flags |= MFLAG_NO_ENEMY;
			leader->goal = MonsterGoal::Inquiring;
			leader->activeForTicks = 0;
		}

		// 2. Spawn Honor Guard at the central plaza corner
		if (Monster *guard = AddMonster(clan.honorGuardPos, Direction::South, static_cast<size_t>(primaryIdx), true)) {
			guard->warCampFaction = faction;
			guard->warCampHonorGuard = true;
			guard->warCampWarleader = false;
			guard->flags |= MFLAG_NO_ENEMY;
			guard->goal = MonsterGoal::Normal;
			guard->activeForTicks = 0;
		}

		// 3. Spawn 8 Pack Warriors per clan
		for (size_t p = 0; p < PackSpawnsPerClan; ++p) {
			const int mtypeIdx = (p % 2 == 1 && secondaryIdx >= 0) ? secondaryIdx : primaryIdx;
			if (Monster *warrior = AddMonster(clan.packSpawns[p], Direction::South, static_cast<size_t>(mtypeIdx), true)) {
				warrior->warCampFaction = faction;
				warrior->warCampHonorGuard = false;
				warrior->warCampWarleader = false;
				warrior->flags |= MFLAG_NO_ENEMY;
				warrior->goal = MonsterGoal::Normal;
				warrior->activeForTicks = 0;
			}
		}
	}
}

void SpawnWarCampProps()
{
	for (size_t idx = 0; idx < PropCount; ++idx) {
		const PropPlacement &prop = Props[idx];
		if (ActiveObjectCount >= MAXOBJECTS)
			break;

		const uint32_t frameCount = FrameCountForProp(prop.key);
		if (!HeadlessMode) {
			PropSprites[idx] = BuildSyntheticPropSpriteList(frameCount);
			const std::string hdPath = StrCat("objects/", prop.key);
			const ClxSpriteList spriteList { *PropSprites[idx] };
			hd::RegisterSpriteList(hdPath, 0, spriteList, spriteList.data());
		}

		const int oi = AvailableObjects[0];
		AvailableObjects[0] = AvailableObjects[MAXOBJECTS - 1 - ActiveObjectCount];
		ActiveObjects[ActiveObjectCount] = oi;
		ActiveObjectCount++;

		Object &object = Objects[oi];
		object = Object {};
		object._otype = OBJ_WARCAMP_PROP;
		object.position = prop.position;
		object._oVar1 = static_cast<int>(idx); // Index into warcamp::Props
		object._oVar2 = static_cast<int>(prop.owner);
		object._oAnimFlag = 0;
		object._oAnimDelay = 1;
		object._oAnimCnt = 0;
		object._oAnimLen = frameCount;
		object._oAnimFrame = 0;
		object._oAnimWidth = 96;
		object._oSolidFlag = prop.solid;
		object._oMissFlag = (std::string_view(prop.key) != "warcamp_barricade");
		object._oBreak = 0;
		object._oPreFlag = false;
		object.applyLighting = true;
		object.selectionRegion = IsInteractiveProp(prop.key)
		    ? (SelectionRegion::Bottom | SelectionRegion::Middle)
		    : SelectionRegion::None;

		if (PropSprites[idx].has_value()) {
			object._oAnimData.emplace(*PropSprites[idx]);
		}

		dObject[prop.position.x][prop.position.y] = static_cast<int8_t>(oi + 1);

		if (std::string_view(prop.key) == "warcamp_barricade") {
			ApplyBarricadeVisualState(object);
		}
	}
}

void FreeWarCampPropGFX()
{
	for (auto &sprite : PropSprites) {
		sprite = std::nullopt;
	}
}

void InitWarCampTriggers()
{
	bool hasUp = false;
	bool hasDown = false;
	for (int i = 0; i < numtrigs; ++i) {
		if (trigs[i]._tmsg == WM_DIABPREVLVL)
			hasUp = true;
		if (trigs[i]._tmsg == WM_DIABNEXTLVL)
			hasDown = true;
	}
	if (!hasUp && numtrigs < MAXTRIGGERS) {
		trigs[numtrigs].position = UpStairsTrigger;
		trigs[numtrigs]._tmsg = WM_DIABPREVLVL;
		numtrigs++;
	}
	if (!hasDown && numtrigs < MAXTRIGGERS) {
		trigs[numtrigs].position = DownStairsTrigger;
		trigs[numtrigs]._tmsg = WM_DIABNEXTLVL;
		numtrigs++;
	}
}

// --- Multi-faction hostility helpers ---

bool IsFactionAllied(uint8_t faction)
{
	if (faction < 1 || faction > ClanCount)
		return false;
	return (State.alliedMask & (1U << faction)) != 0;
}

bool IsFactionHostileToPlayer(uint8_t faction)
{
	if (faction < 1 || faction > ClanCount)
		return true;
	return (State.hostileMask[faction] & 1U) != 0;
}

bool IsFactionHostileToFaction(uint8_t factionA, uint8_t factionB)
{
	if (factionA < 1 || factionA > ClanCount || factionB < 1 || factionB > ClanCount || factionA == factionB)
		return false;
	return (State.hostileMask[factionA] & (1U << factionB)) != 0;
}

bool IsMonsterHostileToPlayer(const Monster &monster)
{
	if (monster.warCampFaction == 0)
		return true;
	if ((monster.flags & MFLAG_BERSERK) != 0)
		return true;
	return IsFactionHostileToPlayer(monster.warCampFaction);
}

bool AreMonstersHostile(const Monster &a, const Monster &b)
{
	if (a.warCampFaction == 0 || b.warCampFaction == 0)
		return false;
	if (a.warCampFaction == b.warCampFaction)
		return false;
	if ((a.flags & MFLAG_BERSERK) != 0 || (b.flags & MFLAG_BERSERK) != 0)
		return true;
	return IsFactionHostileToFaction(a.warCampFaction, b.warCampFaction);
}

bool IsWarleaderTalkable(const Monster &monster)
{
	return monster.warCampWarleader && monster.warCampFaction != 0 && !IsMonsterHostileToPlayer(monster);
}

void SetFactionHostileToPlayer(uint8_t faction, bool wakeMonsters)
{
	if (faction < 1 || faction > ClanCount)
		return;

	// Truce-Break Penalty: attacking an allied clan breaks truce with ALL allied clans!
	if (IsFactionAllied(faction)) {
		const uint8_t prevAllied = State.alliedMask;
		State.alliedMask = 0;
		for (uint8_t f = 1; f <= ClanCount; ++f) {
			if ((prevAllied & (1U << f)) != 0) {
				State.hostileMask[f] |= 1U;
				if (wakeMonsters)
					WakeFactionMonsters(f);
			}
		}
		ReportMessage(_("Truce broken! All allied clans turn hostile!"));
	} else {
		State.hostileMask[faction] |= 1U;
		if (wakeMonsters)
			WakeFactionMonsters(faction);
	}
	SyncWarCampQuestState();
}

void SparkClanWar(uint8_t factionA, uint8_t factionB)
{
	if (factionA < 1 || factionA > ClanCount || factionB < 1 || factionB > ClanCount || factionA == factionB)
		return;
	State.hostileMask[factionA] |= static_cast<uint8_t>(1U << factionB);
	State.hostileMask[factionB] |= static_cast<uint8_t>(1U << factionA);
	WakeFactionMonsters(factionA);
	WakeFactionMonsters(factionB);
	SyncWarCampQuestState();
}

void OnPlayerHitMonster(Monster &monster)
{
	if (monster.warCampFaction == 0)
		return;
	if (!IsFactionHostileToPlayer(monster.warCampFaction)) {
		SetFactionHostileToPlayer(monster.warCampFaction, true);
	}
}

void OnMonsterHitByMonster(const Monster &attacker, const Monster &victim)
{
	if (attacker.warCampFaction == 0 || victim.warCampFaction == 0)
		return;
	if (attacker.warCampFaction == victim.warCampFaction)
		return;

	// Domino Cascade: a stray hit on a 3rd clan's Honor Guard pulls that clan into the fight!
	if (!IsFactionHostileToFaction(victim.warCampFaction, attacker.warCampFaction)) {
		SparkClanWar(victim.warCampFaction, attacker.warCampFaction);
		if (victim.warCampHonorGuard) {
			ReportMessage(_("An Honor Guard was struck! Their clan storms into the brawl!"));
		}
	}
}

void OnMonsterKilled(const Monster &monster)
{
	if (monster.warCampFaction == 0)
		return;

	if (monster.warCampWarleader) {
		State.warleaderTrophyMask |= static_cast<uint8_t>(1U << monster.warCampFaction);
		ReportMessage(StrCat(Clans[monster.warCampFaction - 1].warleaderName, _(" has fallen! You claim their Warleader Trophy.")));
	}

	CheckPeacefulBarricadeDismantle();
}

// --- Shift+Click hostility gate ---

LeftClickAction EvaluateLeftClick(bool shiftHeld, const Monster *monster, const Object *object)
{
	if (object != nullptr && IsBarricade(*object) && State.barricadeState < 2) {
		if (!shiftHeld) {
			return LeftClickAction::OperateProp;
		}
		return LeftClickAction::ProvokeAndAttackBarricade;
	}

	if (monster != nullptr && monster->warCampFaction != 0 && !IsMonsterHostileToPlayer(*monster)) {
		if (!shiftHeld) {
			if (monster->warCampWarleader) {
				return LeftClickAction::TalkWarleader;
			}
			return LeftClickAction::Block;
		}
		return LeftClickAction::ProvokeAndAttackMonster;
	}

	return LeftClickAction::Normal;
}

// --- Barricade & 2-strike down-stair guard ---

bool IsWarCampProp(const Object &object)
{
	return object._otype == OBJ_WARCAMP_PROP && object._oVar1 >= 0 && static_cast<size_t>(object._oVar1) < PropCount;
}

bool IsBarricade(const Object &object)
{
	return IsWarCampProp(object) && std::string_view(Props[object._oVar1].key) == "warcamp_barricade";
}

Object *FindBarricadeObject()
{
	for (int i = 0; i < ActiveObjectCount; ++i) {
		Object &obj = Objects[ActiveObjects[i]];
		if (IsBarricade(obj))
			return &obj;
	}
	return nullptr;
}

std::string_view GetWarCampPropName(const Object &object)
{
	if (!IsWarCampProp(object))
		return "";
	return DisplayNameForProp(Props[object._oVar1].key);
}

bool DamageBarricade(int damage, bool byPlayer)
{
	if (State.barricadeState >= 2 || damage <= 0)
		return false;

	State.barricadeHp = std::max(0, State.barricadeHp - damage);
	if (State.barricadeHp == 0) {
		State.barricadeState = 2;
	} else if (State.barricadeHp <= State.barricadeMaxHp / 2) {
		State.barricadeState = 1;
	} else {
		State.barricadeState = 0;
	}

	if (Object *barricade = FindBarricadeObject()) {
		ApplyBarricadeVisualState(*barricade);
	}

	if (byPlayer) {
		for (uint8_t f = 1; f <= ClanCount; ++f) {
			if (!IsFactionAllied(f) && HasSurvivingFactionMembers(f)) {
				State.hostileMask[f] |= 1U;
				WakeFactionMonsters(f);
			}
		}
	}

	if (State.barricadeState == 2) {
		ReportMessage(_("The Fallen war-barricade shatters into rubble! The stairs are open."));
	}

	SyncWarCampQuestState();
	return true;
}

bool CheckPeacefulBarricadeDismantle()
{
	if (State.barricadeState >= 2)
		return false;

	for (uint8_t f = 1; f <= ClanCount; ++f) {
		if (HasSurvivingFactionMembers(f) && !IsFactionAllied(f)) {
			return false;
		}
	}

	State.barricadeHp = 0;
	State.barricadeState = 2;
	if (Object *barricade = FindBarricadeObject()) {
		ApplyBarricadeVisualState(*barricade);
	}
	ReportMessage(_("Your allied Honor Guards dismantle the barricade. The stairs to Catacombs Level 5 are open!"));
	SyncWarCampQuestState();
	return true;
}

bool CheckDownStairsTrigger(Player &player)
{
	// First check if peaceful dismantle already applies
	CheckPeacefulBarricadeDismantle();

	bool contested = (State.barricadeState < 2);
	if (!contested) {
		for (uint8_t f = 1; f <= ClanCount; ++f) {
			if (HasSurvivingFactionMembers(f) && !IsFactionAllied(f) && !IsFactionHostileToPlayer(f)) {
				contested = true;
				break;
			}
		}
	}

	if (!contested) {
		return true;
	}

	// Push player back 1 tile south
	const WorldTilePosition pushBack { player.position.tile.x, static_cast<WorldTileCoord>(player.position.tile.y + 1) };
	if (!State.stairWarned) {
		State.stairWarned = true;
		player.position.tile = pushBack;
		player.position.future = pushBack;
		ReportMessage(_("Halt, tall-meat! Stairs belong to the Four Clans! Pay the bosses, or stay out!"));
		SyncWarCampQuestState();
		return false;
	}

	// Strike 2: all unallied clans turn hostile simultaneously and converge!
	for (uint8_t f = 1; f <= ClanCount; ++f) {
		if (!IsFactionAllied(f)) {
			State.hostileMask[f] |= 1U;
			WakeFactionMonsters(f);
		}
	}
	player.position.tile = pushBack;
	player.position.future = pushBack;
	ReportMessage(_("The Honor Guards screech the alarm! Every unallied clan turns hostile!"));
	SyncWarCampQuestState();
	return false;
}

// --- Warleader talk, high-stakes bribery & blood-debt ---

int GetGoldBribeCost(uint8_t faction, _difficulty difficulty)
{
	static constexpr std::array<std::array<int, 3>, ClanCount> Costs {{
		{{ 1000, 4000, 10000 }},  // Pukerat
		{{ 1500, 5500, 12500 }},  // Bongo
		{{ 1750, 6500, 15000 }},  // Gutshank
		{{ 2250, 8000, 18000 }},  // Shadowcrow
	}};
	if (faction < 1 || faction > ClanCount)
		return 0;
	const size_t diffIdx = std::min<size_t>(static_cast<size_t>(difficulty), 2);
	return Costs[faction - 1][diffIdx];
}

bool IsQualifyingTribute(const Item &item, uint8_t faction)
{
	if (item.isEmpty())
		return false;

	switch (faction) {
	case 1: // Pukerat: Undead Crown OR Magic/Unique Ring/Amulet >= 1,000g
		if (item.IDidx == IDI_SKCROWN)
			return true;
		if (IsAnyOf(item._itype, ItemType::Ring, ItemType::Amulet)
		    && IsAnyOf(item._iMagical, ITEM_QUALITY_MAGIC, ITEM_QUALITY_UNIQUE)
		    && EffectiveItemValue(item) >= 1000)
			return true;
		return false;

	case 2: // Bongo: The Butcher's Cleaver OR Elixir of Vitality
		if (item.IDidx == IDI_CLEAVER)
			return true;
		if (item._iMiscId == IMISC_ELIXVIT)
			return true;
		return false;

	case 3: // Gutshank: Any Unique Weapon/Shield/Armor OR Magic gear >= 1,500g
		if (!IsWeaponShieldOrArmor(item._itype))
			return false;
		if (item._iMagical == ITEM_QUALITY_UNIQUE)
			return true;
		if (item._iMagical == ITEM_QUALITY_MAGIC && EffectiveItemValue(item) >= 1500)
			return true;
		return false;

	case 4: // Shadowcrow: Any Spellbook/Tome (NEVER scrolls!) OR Unique/High-Tier Staff >= 2,000g OR Elixir of Magic
		if (IsAnyOf(item._iMiscId, IMISC_SCROLL, IMISC_SCROLLT))
			return false;
		if (item._iMiscId == IMISC_BOOK)
			return true;
		if (item._iMiscId == IMISC_ELIXMAG)
			return true;
		if (item._itype == ItemType::Staff) {
			if (item._iMagical == ITEM_QUALITY_UNIQUE)
				return true;
			if (item._iMagical == ITEM_QUALITY_MAGIC && EffectiveItemValue(item) >= 2000)
				return true;
		}
		return false;

	default:
		return false;
	}
}

std::optional<int> FindQualifyingTributeInvIndex(const Player &player, uint8_t faction)
{
	for (int i = 0; i < player._pNumInv; ++i) {
		if (IsQualifyingTribute(player.InvList[i], faction))
			return i;
	}
	return std::nullopt;
}

bool HasBloodDebtTrophyFor(uint8_t faction)
{
	if (faction < 1 || faction > ClanCount)
		return false;
	const uint8_t rivalBits = static_cast<uint8_t>(State.warleaderTrophyMask & ~(1U << faction));
	return rivalBits != 0;
}

BribeResult TryBribeWarleader(Player &player, uint8_t faction, _difficulty difficulty, bool preferTribute)
{
	if (faction < 1 || faction > ClanCount)
		return BribeResult::InvalidFaction;
	if (IsFactionHostileToPlayer(faction))
		return BribeResult::Hostile;
	if (IsFactionAllied(faction))
		return BribeResult::AlreadyAllied;

	// 1. Blood-Debt Trophy (0 Gold)
	if (HasBloodDebtTrophyFor(faction)) {
		for (uint8_t r = 1; r <= ClanCount; ++r) {
			if (r != faction && (State.warleaderTrophyMask & (1U << r)) != 0) {
				State.warleaderTrophyMask &= static_cast<uint8_t>(~(1U << r));
				break;
			}
		}
		State.alliedMask |= static_cast<uint8_t>(1U << faction);
		ReportMessage(StrCat(Clans[faction - 1].warleaderName, _(" grins at the rival's trophy and declares you a blood-friend!")));
		CheckPeacefulBarricadeDismantle();
		SyncWarCampQuestState();
		return BribeResult::SuccessBloodDebt;
	}

	// 2. Qualifying Tribute (if preferred or if player lacks gold)
	auto tryTribute = [&]() -> bool {
		if (const auto invIdx = FindQualifyingTributeInvIndex(player, faction)) {
			player.RemoveInvItem(*invIdx, false);
			State.alliedMask |= static_cast<uint8_t>(1U << faction);
			ReportMessage(StrCat(Clans[faction - 1].warleaderName, _(" accepts your tribute and opens their camp to you!")));
			CheckPeacefulBarricadeDismantle();
			SyncWarCampQuestState();
			return true;
		}
		return false;
	};

	const int goldCost = GetGoldBribeCost(faction, difficulty);
	auto tryGold = [&]() -> bool {
		if (DeductPlayerGold(player, goldCost)) {
			State.alliedMask |= static_cast<uint8_t>(1U << faction);
			ReportMessage(StrCat(Clans[faction - 1].warleaderName, _(" pockets your gold and calls off their Honor Guard!")));
			CheckPeacefulBarricadeDismantle();
			SyncWarCampQuestState();
			return true;
		}
		return false;
	};

	if (preferTribute) {
		if (tryTribute())
			return BribeResult::SuccessTribute;
		if (tryGold())
			return BribeResult::SuccessGold;
	} else {
		if (tryGold())
			return BribeResult::SuccessGold;
		if (tryTribute())
			return BribeResult::SuccessTribute;
	}

	return BribeResult::InsufficientPayment;
}

bool TryDoubleBribe(Player &player, uint8_t alliedFaction, uint8_t targetRivalFaction)
{
	if (!IsFactionAllied(alliedFaction) || targetRivalFaction < 1 || targetRivalFaction > ClanCount || alliedFaction == targetRivalFaction)
		return false;
	constexpr int DoubleBribeCost = 1000;
	if (!DeductPlayerGold(player, DoubleBribeCost))
		return false;

	SparkClanWar(alliedFaction, targetRivalFaction);
	ReportMessage(StrCat(Clans[alliedFaction - 1].warleaderName, _(" takes the 1,000g and launches a raid on "), Clans[targetRivalFaction - 1].warleaderName, "!"));
	return true;
}

void OpenWarleaderTalkMenu(Player & /*player*/, Monster &monster)
{
	if (!IsWarleaderTalkable(monster))
		return;
	State.activeTalkFaction = monster.warCampFaction;
	StartStore(TalkID::WarCampWarleader);
}

bool DeliverEvidenceToWarleader(uint8_t targetFaction)
{
	if (targetFaction < 1 || targetFaction > ClanCount)
		return false;

	// Pukerat's Stolen Drumstick (purloined from Gutshank = bit 3) -> deliver to Pukerat (1)
	if (targetFaction == 1 && (State.purloinedMask & (1U << 3)) != 0 && (State.deliveredEvidenceMask & (1U << 3)) == 0) {
		State.deliveredEvidenceMask |= (1U << 3);
		State.purloinedMask &= static_cast<uint8_t>(~(1U << 3));
		State.leftCampWithPurloinedMask &= static_cast<uint8_t>(~(1U << 3));
		SparkClanWar(1, 3);
		ReportMessage(_("Pukerat shrieks in fury over his stolen drumstick and charges Gutshank's hoard!"));
		return true;
	}

	// Shadowcrow's Betrayal Map (purloined from Shadowcrow = bit 4) -> deliver to Pukerat (1), Bongo (2), or Gutshank (3)
	if (targetFaction != 4 && (State.purloinedMask & (1U << 4)) != 0 && (State.deliveredEvidenceMask & (1U << 4)) == 0) {
		State.deliveredEvidenceMask |= (1U << 4);
		State.purloinedMask &= static_cast<uint8_t>(~(1U << 4));
		State.leftCampWithPurloinedMask &= static_cast<uint8_t>(~(1U << 4));
		SparkClanWar(targetFaction, 4);
		ReportMessage(StrCat(Clans[targetFaction - 1].warleaderName, _(" sees Shadowcrow's Betrayal Map and storms the SE Den!")));
		return true;
	}

	return false;
}

std::string GetWarleaderTalkLine(uint8_t faction)
{
	if (DeliverEvidenceToWarleader(faction)) {
		return State.lastMessage;
	}
	switch (faction) {
	case 1:
		return std::string(_("Pukerat beats his chest: \"Gutshank's rats stole my lucky drumstick! Bring me gold, shiny rings, or his head!\""));
	case 2:
		return std::string(_("Bongo belches: \"Meat and ale! Bring me gold, a proper Butcher's Cleaver, or Vitality Elixir!\""));
	case 3:
		return std::string(_("Gutshank sneers: \"No cheap junk! Bring real plunder — unique gear or heavy coin — if you want in!\""));
	case 4:
		return std::string(_("Shadowcrow hisses: \"Only real arcane power buys my favor — a true Spellbook, an Elixir of Magic, or a prince's gold.\""));
	default:
		return {};
	}
}

// --- Insider-access prop interaction & purloined leave-and-return ---

void OperateWarCampProp(Player &player, Object &object)
{
	if (!IsWarCampProp(object))
		return;

	const PropPlacement &prop = Props[object._oVar1];
	const std::string_view key = prop.key;
	const uint8_t ownerFaction = static_cast<uint8_t>(prop.owner);

	// 1. Barricade inspection (regular left-click NEVER damages it!)
	if (key == "warcamp_barricade") {
		if (State.barricadeState < 2) {
			ReportMessage(_("A spiked Fallen war-barricade blocks the stairs. Shift+Click or cast a spell to smash it."));
		}
		return;
	}

	// 2. Ogden's Sign Rack
	if (key == "warcamp_sign_rack") {
		if (State.ogdenSignClaimed)
			return;
		const bool gutshankAllied = IsFactionAllied(3);
		const bool gutshankDistracted = IsClanDistractedInWar(3);
		const bool gutshankDead = !HasSurvivingFactionMembers(3);
		if (!gutshankAllied && !gutshankDistracted && !gutshankDead && !IsFactionHostileToPlayer(3)) {
			if ((State.propWarnedMask & (1U << 3)) == 0) {
				State.propWarnedMask |= (1U << 3);
				ReportMessage(_("Hands off the tavern sign, tall-meat! Only friends of Gutshank touch the hoard!"));
			} else {
				SetFactionHostileToPlayer(3, true);
				ReportMessage(_("Gutshank's looters snarl and attack!"));
			}
			SyncWarCampQuestState();
			return;
		}
		State.ogdenSignClaimed = true;
		object._oAnimFrame = 1;
		object.selectionRegion = SelectionRegion::None;
		Quests[Q_LTBANNER]._qactive = QUEST_ACTIVE;
		Quests[Q_LTBANNER]._qlog = true;
		if (!AllItemsList.empty()) {
			SpawnQuestItem(IDI_BANNER, player.position.tile, 0, SelectionRegion::Bottom, false);
		}
		ReportMessage(_("You reclaim Ogden's Rising Sun sign from the rack!"));
		SyncWarCampQuestState();
		return;
	}

	if (!IsInteractiveProp(key) || ownerFaction < 1 || ownerFaction > ClanCount)
		return;

	// 3. Insider-Access Gate: unallied player gets 1st-click Zhar warning, 2nd-click clan aggro!
	if (!IsFactionAllied(ownerFaction)) {
		if (!IsFactionHostileToPlayer(ownerFaction) && HasSurvivingFactionMembers(ownerFaction)) {
			if ((State.propWarnedMask & (1U << ownerFaction)) == 0) {
				State.propWarnedMask |= static_cast<uint8_t>(1U << ownerFaction);
				ReportMessage(StrCat(_("Hands off, tall-meat! Only friends of "), Clans[ownerFaction - 1].warleaderName, _(" touch that!")));
			} else {
				SetFactionHostileToPlayer(ownerFaction, true);
				ReportMessage(StrCat(Clans[ownerFaction - 1].warleaderName, _("'s clan turns hostile!")));
			}
			SyncWarCampQuestState();
		}
		return;
	}

	// 4. Allied Insider-Access Actions (every prop sparks interfaction conflict!)
	if (key == "warcamp_gutshank_stash") {
		if ((State.purloinedMask & (1U << 3)) == 0 && (State.deliveredEvidenceMask & (1U << 3)) == 0) {
			State.purloinedMask |= (1U << 3);
			object._oAnimFrame = 1;
			ReportMessage(_("You quietly pocket Pukerat's Stolen Drumstick from Gutshank's stash."));
			SyncWarCampQuestState();
		}
		return;
	}

	if (key == "warcamp_shadowcrow_wartable") {
		if ((State.purloinedMask & (1U << 4)) == 0 && (State.deliveredEvidenceMask & (1U << 4)) == 0) {
			State.purloinedMask |= (1U << 4);
			object._oAnimFrame = 1;
			ReportMessage(_("You quietly pocket Shadowcrow's Betrayal Map from the war-table."));
			SyncWarCampQuestState();
		}
		return;
	}

	if (key == "warcamp_bongo_kegs") {
		if ((State.sabotagedMask & static_cast<uint8_t>(SabotageBit::BongoKegs)) == 0) {
			State.sabotagedMask |= static_cast<uint8_t>(SabotageBit::BongoKegs);
			object._oAnimFrame = 1;
			State.alliedMask &= static_cast<uint8_t>(~(1U << 2));
			State.hostileMask[2] |= 0x1F; // Hostile to player + all other clans!
			for (uint8_t other = 1; other <= ClanCount; ++other) {
				if (other != 2) {
					State.hostileMask[other] |= (1U << 2);
					WakeFactionMonsters(other);
				}
			}
			WakeFactionMonsters(2, true); // Automatic Berserk!
			ReportMessage(_("Bongo's Carvers guzzle the spiked ale and go BERSERK, rampaging into the plaza!"));
			SyncWarCampQuestState();
		}
		return;
	}

	if (key == "warcamp_bongo_meatrack") {
		if ((State.sabotagedMask & static_cast<uint8_t>(SabotageBit::BongoMeatrack)) == 0) {
			State.sabotagedMask |= static_cast<uint8_t>(SabotageBit::BongoMeatrack);
			object._oAnimFrame = 1;
			State.alliedMask &= static_cast<uint8_t>(~(1U << 2));
			SparkClanWar(2, 3); // Bongo vs Gutshank
			ReportMessage(_("You tip the meat-rack toward SW! Gutshank's looters rush in and clash with Bongo's Carvers!"));
		}
		return;
	}

	if (key == "warcamp_pukerat_drum") {
		if ((State.sabotagedMask & static_cast<uint8_t>(SabotageBit::PukeratDrum)) == 0) {
			State.sabotagedMask |= static_cast<uint8_t>(SabotageBit::PukeratDrum);
			object._oAnimFrame = 1;
			State.alliedMask &= static_cast<uint8_t>(~(1U << 1));
			SparkClanWar(1, 4); // Pukerat charges Shadowcrow
			ReportMessage(_("Ash-smeared war-drum booms! Pukerat's Fallen Ones blame Shadowcrow and charge SE!"));
		}
		return;
	}

	if (key == "warcamp_shadowcrow_brazier") {
		if ((State.sabotagedMask & static_cast<uint8_t>(SabotageBit::ShadowcrowBrazier)) == 0) {
			State.sabotagedMask |= static_cast<uint8_t>(SabotageBit::ShadowcrowBrazier);
			object._oAnimFrame = 1;
			State.alliedMask &= static_cast<uint8_t>(~(1U << 4));
			SparkClanWar(4, 1); // Shadowcrow charges Pukerat
			ReportMessage(_("You snuff the cursed brazier! Shadowcrow's Dark Ones blame Pukerat and storm NW!"));
		}
		return;
	}
}

void UpdatePlayerPosition(WorldTilePosition playerPos)
{
	if (!State.active)
		return;

	for (uint8_t f : { uint8_t { 3 }, uint8_t { 4 } }) {
		if ((State.purloinedMask & (1U << f)) == 0 || (State.deliveredEvidenceMask & (1U << f)) != 0)
			continue;

		const bool inCamp = Clans[f - 1].campBounds.contains(playerPos);
		if (!inCamp) {
			State.leftCampWithPurloinedMask |= static_cast<uint8_t>(1U << f);
		} else if ((State.leftCampWithPurloinedMask & (1U << f)) != 0) {
			// Returned to camp after leaving with purloined item -> theft noticed!
			State.alliedMask &= static_cast<uint8_t>(~(1U << f));
			State.hostileMask[f] |= 1U;
			State.leftCampWithPurloinedMask &= static_cast<uint8_t>(~(1U << f));
			WakeFactionMonsters(f);
			ReportMessage(StrCat(Clans[f - 1].warleaderName, _("'s clan noticed the theft and turns hostile!")));
			SyncWarCampQuestState();
		}
	}
}

// --- Multiplayer quest state sync ---

void SyncWarCampQuestState(bool sendNet)
{
	if (!IsWarCampVariant())
		return;

	uint8_t var1 = 0;
	for (uint8_t f = 1; f <= ClanCount; ++f) {
		if (IsFactionHostileToPlayer(f))
			var1 |= static_cast<uint8_t>(1U << (f - 1));
	}
	if (State.ogdenSignClaimed)
		var1 |= 0x10;
	for (uint8_t f = 1; f <= ClanCount; ++f) {
		if ((State.hostileMask[f] & 0x1E) != 0)
			var1 |= 0x20;
	}

	uint8_t var2 = QuestVar2VariantBit;
	var2 |= static_cast<uint8_t>((State.alliedMask >> 1) & 0x0F);
	var2 |= static_cast<uint8_t>((State.barricadeState & 0x03) << 4);
	if (State.stairWarned)
		var2 |= 0x40;

	Quests[Q_LTBANNER]._qvar1 = var1;
	Quests[Q_LTBANNER]._qvar2 = var2;

	if (sendNet && gbIsMultiplayer) {
		NetSendCmdQuest(true, Quests[Q_LTBANNER]);
	}
}

void ApplySyncedQuestState()
{
	if (!IsWarCampVariant())
		return;

	const uint8_t var1 = Quests[Q_LTBANNER]._qvar1;
	const uint8_t var2 = Quests[Q_LTBANNER]._qvar2;

	State.alliedMask = static_cast<uint8_t>((var2 & 0x0F) << 1);
	State.barricadeState = static_cast<uint8_t>((var2 >> 4) & 0x03);
	State.stairWarned = (var2 & 0x40) != 0;
	if (State.barricadeState == 2)
		State.barricadeHp = 0;
	else if (State.barricadeState == 1 && State.barricadeHp > State.barricadeMaxHp / 2)
		State.barricadeHp = State.barricadeMaxHp / 2;

	for (uint8_t f = 1; f <= ClanCount; ++f) {
		if ((var1 & (1U << (f - 1))) != 0)
			State.hostileMask[f] |= 1U;
	}
	State.ogdenSignClaimed = (var1 & 0x10) != 0;

	if (Object *barricade = FindBarricadeObject()) {
		ApplyBarricadeVisualState(*barricade);
	}
}

} // namespace devilution::warcamp
