#include "hd_showcase.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <sstream>
#include <utility>
#include <vector>

#include "control/control.hpp"
#include "cursor.h"
#include "dead.h"
#include "diablo.h"
#include "effects.h"
#include "engine/render/hd.hpp"
#include "engine/render/hd_perf.hpp"
#include "engine/render/scrollrt.h"
#include "interfac.h"
#include "inv.h"
#include "items.h"
#include "levels/dun_tile_data.hpp"
#include "levels/gendung.h"
#include "levels/tile_properties.hpp"
#include "monster.h"
#include "msg.h"
#include "objects.h"
#include "player.h"
#include "score/score.h"
#include "tables/spelldat.h"
#include "towners.h"
#include "utils/log.hpp"
#include "utils/ui_fwd.h"
// "ui": the dialogues drawn see-through over the game view
#include "automap.h"
#include "diablo_msg.hpp"
#include "help.h"
#include "minitext.h"
#include "plrmsg.h"
#include "qol/visual_store.h"
#include "stores.h"

#ifdef USE_SDL3
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_timer.h>
#else
#include <SDL.h>
#endif

namespace devilution {
std::expected<void, std::string> InitTRNForUniqueMonster(Monster &monster); // (monster.cpp; anim-audit)
} // namespace devilution

namespace devilution::hd_showcase {

namespace {

struct Command {
	std::string verb;
	std::vector<std::string> args;
};

std::vector<Command> Script;
size_t NextCommand = 0;
int TicksToWait = 0;
int StormTicks = 0;     ///< sfxstorm: game ticks left
int StormStopEvery = 0; ///< sfxstorm: every this many ticks, all sounds are stopped (sound_stop)
int StormTick = 0;
bool ScriptRead = false;
bool LevelLoaded = false;
bool StillDemo = false; ///< "still": the demo's recorded input is dropped (DropDemoInput)
bool God = false;       ///< "god": the hero's life and mana are refilled every tick (perf runs among many monsters)
bool ShowHero = false;
bool KeepLight = false;
bool KeepMonsters = false; ///< "monster": the script's monster stays (frozen: the game doesn't run it)
bool KeepObjects = false;  ///< "keep objects": the level's objects stay
bool UseLightMap = false;  ///< anim-audit: "light"/"lightbox" set dLight from LightMap after every tick
uint8_t LightMap[MAXDUNX][MAXDUNY] {};
Monster *ShownMonster = nullptr; ///< the script's monster ("monster"), posed by "mpose"
/** "hover": what the cursor is kept on, set again after every tick (CheckCursMove runs before the game logic, the draw after it) */
struct Hover {
	enum Kind : uint8_t { None,
		ScriptMonster,
		Hero,
		Towner,
		ObjectAt } kind
	    = None;
	int index = 0;
	Point tile {};
} HoverOn;
std::string Path;
std::string Palette;

const char *ScriptFile()
{
	const char *file = std::getenv("DEVILUTIONX_HD_SHOWCASE");
	return file != nullptr && *file != '\0' ? file : nullptr;
}

void ReadScript()
{
	ScriptRead = true;
	std::ifstream in(ScriptFile());
	std::string line;
	while (std::getline(in, line)) {
		if (!line.empty() && line.back() == '\r') line.pop_back();
		std::istringstream words(line);
		Command command;
		words >> command.verb;
		if (command.verb.empty() || command.verb[0] == '#') continue;
		for (std::string word; words >> word;)
			command.args.push_back(word);
		Script.push_back(std::move(command));
	}
	LogInfo("HD showcase: {} commands from {}", Script.size(), ScriptFile());
}

/** Fully lit, nobody about: what the tiles look like, not the game. `hero` and `dim` keep the player and the game's own lighting. */
void Settle()
{
	if (UseLightMap)
		std::memcpy(dLight, LightMap, sizeof(dLight));
	else if (!KeepLight)
		std::memset(dLight, 0, sizeof(dLight));
	if (!ShowHero) std::memset(dPlayer, 0, sizeof(dPlayer));
	if (KeepMonsters) { // the script's monster shows wherever it stands, as everything shows here (DrawMonsterHelper draws it only on a lit square)
		for (int x = 0; x < MAXDUNX; ++x)
			for (int y = 0; y < MAXDUNY; ++y)
				dFlags[x][y] |= DungeonFlag::Lit;
	} else {
		std::memset(dMonster, 0, sizeof(dMonster));
	}
	if (!KeepObjects) std::memset(dObject, 0, sizeof(dObject));
	ActiveMonsterCount = 0;
}

/** Points the cursor at what "hover" asked for: its outline shows in the next draw. */
void KeepHover()
{
	switch (HoverOn.kind) {
	case Hover::None:
		return;
	case Hover::ScriptMonster:
		if (ShownMonster != nullptr) pcursmonst = static_cast<int>(ShownMonster->getId());
		break;
	case Hover::Hero:
		PlayerUnderCursor = MyPlayer;
		break;
	case Hover::Towner:
		pcursmonst = HoverOn.index;
		break;
	case Hover::ObjectAt:
		ObjectUnderCursor = FindObjectAtPosition(HoverOn.tile);
		break;
	}
}

void WriteCamera(const std::string &name)
{
	const char *dir = std::getenv("DEVILUTIONX_HD_DUMP");
	if (dir == nullptr) return;
	const Point origin = GetScreenPosition({ 0, 0 });
	const Point east = GetScreenPosition({ 1, 0 });
	const Point south = GetScreenPosition({ 0, 1 });
	std::ofstream out(std::string(dir) + "/" + name + ".json");
	out << "{\"name\":\"" << name << "\",\"width\":" << gnScreenWidth << ",\"height\":" << gnScreenHeight
	    << ",\"panelTop\":" << GetMainPanel().position.y << ",\"view\":[" << ViewPosition.x << ',' << ViewPosition.y << "],"
	    << "\"screenOfSquare00\":[" << origin.x << ',' << origin.y << "],\"screenOfSquare10\":[" << east.x << ',' << east.y << "],\"screenOfSquare01\":["
	    << south.x << ',' << south.y << "],\"dim\":" << MAXDUNX << ",\"piece\":[";
	for (int x = 0; x < MAXDUNX; ++x)
		for (int y = 0; y < MAXDUNY; ++y)
			out << (x + y > 0 ? "," : "") << dPiece[x][y];
	// where the hero stands, and each square's solidity as the game decides it (TileHasAny: the pieces' and the town's overrides)
	out << "],\"hero\":[" << static_cast<int>(MyPlayer->position.tile.x) << ',' << static_cast<int>(MyPlayer->position.tile.y) << "],\"solid\":[";
	for (int x = 0; x < MAXDUNX; ++x)
		for (int y = 0; y < MAXDUNY; ++y)
			out << (x + y > 0 ? "," : "") << (TileHasAny({ x, y }, TileProperties::Solid) ? 1 : 0);
	out << "]}\n";
}

int Int(const Command &command, size_t i)
{
	return i < command.args.size() ? std::atoi(command.args[i].c_str()) : 0;
}

/** An item by its name: a unique item's (UniqueItems), else a base item's (AllItemsList); -> whether it was found. */
bool MakeItem(const std::string &name, bool identified, Item &item)
{
	for (size_t u = 0; u < UniqueItems.size(); ++u) {
		if (UniqueItems[u].UIName != name) continue;
		Item *spawned = SpawnUnique(static_cast<_unique_items>(u), MyPlayer->position.tile, std::nullopt, false, false);
		if (spawned == nullptr) return false;
		item = *spawned; // (the one on the floor is taken away again: the last allocated)
		dItem[spawned->position.x][spawned->position.y] = 0;
		DeleteItem(ActiveItemCount - 1);
		item._iIdentified = identified;
		return true;
	}
	for (size_t i = 0; i < AllItemsList.size(); ++i) {
		if (AllItemsList[i].iName != name) continue;
		InitializeItem(item, static_cast<_item_indexes>(i));
		item._iIdentified = identified;
		return true;
	}
	return false;
}

#ifdef USE_SDL3
Uint32 SDLCALL PushCloseRequest(void * /*userdata*/, SDL_TimerID /*timer*/, Uint32 /*interval*/)
#else
Uint32 SDLCALL PushCloseRequest(Uint32 /*interval*/, void * /*userdata*/)
#endif
{
	SDL_Event close {};
#ifdef USE_SDL3
	close.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
#elif !defined(USE_SDL1)
	close.type = SDL_WINDOWEVENT;
	close.window.event = SDL_WINDOWEVENT_CLOSE;
#else
	close.type = SDL_QUIT; // (SDL 1 has no window events)
#endif
	SDL_PushEvent(&close);
	return 0; // (once)
}

} // namespace

bool Active()
{
	return ScriptFile() != nullptr;
}

bool DropDemoInput()
{
	return StillDemo;
}

const std::string &MapPath()
{
	return Path;
}

const std::string &MapPalette()
{
	return Palette;
}

void AfterGameTick()
{
	if (!Active()) return;
	if (!ScriptRead) ReadScript();
	if (LevelLoaded) Settle();
	KeepHover();
	if (God) {
		MyPlayer->_pHitPoints = MyPlayer->_pMaxHP;
		MyPlayer->_pHPBase = MyPlayer->_pMaxHPBase;
		MyPlayer->_pMana = MyPlayer->_pMaxMana;
		MyPlayer->_pManaBase = MyPlayer->_pMaxManaBase;
	}
	if (StormTicks > 0) {
		// sfxstorm: the same short sounds again and again while they still play (each a duplicate, DuplicateSound) and all of them stopped
		// every few ticks, so duplicates finish on the audio thread while sound_stop clears them (ClearDuplicateSounds)
		--StormTicks;
		for (int i = 0; i < 3; ++i)
			for (const SfxID sfx : { SfxID::Walk, SfxID::Swing, SfxID::ShootBow, SfxID::CastSpell })
				PlaySFX(sfx);
		if (StormStopEvery > 0 && ++StormTick % StormStopEvery == 0) sound_stop();
		if (StormTicks == 0) LogInfo("HD showcase: sfxstorm done");
		return;
	}
	if (TicksToWait > 0) {
		--TicksToWait;
		return;
	}
	if (NextCommand >= Script.size()) {
		diablo_quit(0);
	}
	const Command &command = Script[NextCommand++];
	if (command.verb == "map" && command.args.size() >= 4) {
		Path = command.args[0];
		Palette = command.args.size() > 4 ? command.args[4] : "";
		setlvltype = static_cast<dungeon_type>(Int(command, 1));
		ViewPosition = { Int(command, 2), Int(command, 3) };
		MyPlayer->_pSLvlVisited[SL_NONE] = false;
		LogInfo("HD showcase: map {} type {} view {},{} (setlevel {} level {} before)", Path, static_cast<int>(setlvltype), ViewPosition.x, ViewPosition.y, setlevel, currlevel);
		StartNewLvl(*MyPlayer, WM_DIABSETLVL, SL_NONE);
		LogInfo("HD showcase: loaded (setlevel {} setlvlnum {} level {})", setlevel, static_cast<int>(setlvlnum), currlevel);
		LevelLoaded = true;
		Settle();
	} else if (command.verb == "town") {
		// town: the hero goes back to town (a level of its own, not a map file)
		MyPlayer->setLevel(0);
		StartNewLvl(*MyPlayer, WM_DIABRETOWN, 0);
		LevelLoaded = true;
		Settle();
	} else if (command.verb == "view" && !command.args.empty() && command.args[0] == "towner") {
		// view towner <index>: the view centres on that towner (in town)
		const int index = Int(command, 1);
		if (index >= 0 && static_cast<size_t>(index) < Towners.size()) ViewPosition = Towners[index].position;
	} else if (command.verb == "view") {
		ViewPosition = { Int(command, 0), Int(command, 1) };
	} else if (command.verb == "zoom") {
		// zoom <on|off>: the game's Z key (twice the size, half the squares) (tile-seams-1218)
		ZoomView = command.args.empty() || command.args[0] != "off";
	} else if (command.verb == "wait") {
		TicksToWait = Int(command, 0);
	} else if (command.verb == "sfxstorm" && !command.args.empty()) {
		// sfxstorm <ticks> [stop every n ticks]: a stress of duplicate sounds finishing while they are cleared (see AfterGameTick)
		StormTicks = Int(command, 0);
		StormStopEvery = command.args.size() > 1 ? Int(command, 1) : 2;
		StormTick = 0;
	} else if (command.verb == "hero") {
		ShowHero = true;
	} else if (command.verb == "dim") {
		KeepLight = true;
	} else if (command.verb == "strip" && !command.args.empty() && command.args[0] == "pack") {
		for (Item &spot : MyPlayer->InvList)
			spot.clear();
		for (Item &spot : MyPlayer->SpdList)
			spot.clear();
		std::memset(MyPlayer->InvGrid, 0, sizeof(MyPlayer->InvGrid));
		MyPlayer->_pNumInv = 0;
		CalcPlrInv(*MyPlayer, true);
	} else if (command.verb == "strip") {
		const std::string what = command.args.empty() ? "" : command.args[0];
		for (int slot = INVLOC_HEAD; slot < NUM_INVLOC; ++slot) {
			const bool hand = slot == INVLOC_HAND_LEFT || slot == INVLOC_HAND_RIGHT;
			if (what.empty() || (what == "hands") == hand)
				MyPlayer->InvBody[slot].clear();
		}
		CalcPlrInv(*MyPlayer, true);
	} else if (command.verb == "cast" && command.args.size() >= 2) {
		const auto direction = static_cast<Direction>(Int(command, 1) & 7);
		const Point target = MyPlayer->position.tile + Displacement(direction) * 3;
		NetSendCmdLocParam3(true, CMD_SPELLXY, target, static_cast<uint16_t>(Int(command, 0)), static_cast<uint16_t>(SpellType::Spell), 0);
	} else if (command.verb == "equip" && command.args.size() >= 2) {
		static const std::pair<const char *, inv_body_loc> Slots[] = { { "head", INVLOC_HEAD }, { "chest", INVLOC_CHEST }, { "left", INVLOC_HAND_LEFT }, { "right", INVLOC_HAND_RIGHT } };
		std::string name = command.args[1];
		for (size_t i = 2; i < command.args.size(); ++i)
			name += " " + command.args[i];
		bool found = false;
		for (const auto &[word, slot] : Slots) {
			if (command.args[0] != word) continue;
			for (size_t i = 0; i < AllItemsList.size() && !found; ++i) {
				if (AllItemsList[i].iName != name) continue;
				InitializeItem(MyPlayer->InvBody[slot], static_cast<_item_indexes>(i));
				found = true;
			}
		}
		if (!found) LogError("HD showcase: nothing to equip as '{}' in '{}'", name, command.args[0]);
		CalcPlrInv(*MyPlayer, true);
	} else if (command.verb == "put" && command.args.size() >= 2) {
		// put <where> [id] <name>: an item by its name (a unique's or a base item's) at head/chest/left/right, pack, belt, hold (on the cursor)
		// or floor:<dx>:<dy> (dropped next to the hero). Unique items are unidentified unless "id" comes first.
		static const std::pair<const char *, inv_body_loc> Slots[] = { { "head", INVLOC_HEAD }, { "chest", INVLOC_CHEST }, { "left", INVLOC_HAND_LEFT }, { "right", INVLOC_HAND_RIGHT } };
		size_t first = 1;
		bool identified = false;
		if (command.args[first] == "id") {
			identified = true;
			++first;
		}
		std::string name = command.args[first];
		for (size_t i = first + 1; i < command.args.size(); ++i)
			name += " " + command.args[i];
		Item item;
		if (!MakeItem(name, identified, item)) {
			LogError("HD showcase: no item '{}'", name);
			diablo_quit(1);
			return;
		}
		const std::string &where = command.args[0];
		bool placed = false;
		for (const auto &[word, slot] : Slots) {
			if (where != word) continue;
			MyPlayer->InvBody[slot] = item;
			placed = true;
		}
		if (where == "pack") {
			placed = AutoPlaceItemInInventory(*MyPlayer, item);
		} else if (where == "belt") {
			for (Item &spot : MyPlayer->SpdList) {
				if (!spot.isEmpty()) continue;
				spot = item;
				placed = true;
				break;
			}
		} else if (where == "hold") {
			MyPlayer->HoldItem = item;
			NewCursor(item);
			placed = true;
		} else if (where.rfind("floor:", 0) == 0) {
			int dx = 0, dy = 0;
			std::sscanf(where.c_str(), "floor:%d:%d", &dx, &dy);
			PlaceItemInWorld(std::move(item), MyPlayer->position.tile + Displacement { dx, dy });
			placed = true;
		}
		if (!placed) LogError("HD showcase: can't put an item at '{}'", where);
		CalcPlrInv(*MyPlayer, true);
	} else if (command.verb == "stat" && command.args.size() >= 2) {
		// stat str|mag|dex|vit <n>: the hero's base attribute, so that any item can be equipped and used (held art: a weapon the hero can't use
		// shows the unarmed set)
		const int value = Int(command, 1);
		const std::string &which = command.args[0];
		if (which == "str") MyPlayer->_pBaseStr = value;
		if (which == "mag") MyPlayer->_pBaseMag = value;
		if (which == "dex") MyPlayer->_pBaseDex = value;
		if (which == "vit") MyPlayer->_pBaseVit = value;
		CalcPlrInv(*MyPlayer, true);
	} else if (command.verb == "held") {
		// held: logs the held art the HD layer has noted for the hero, and what it has loaded
		const hd::HeldUse use = hd::Held();
		LogInfo("HD showcase: held '{}' ({} layer keys, {} sprite files; {} frames holding composed art, {} composed)", hd::HeldArt(MyPlayer), use.layers,
		    use.layerKits, use.frames, use.composed);
	} else if (command.verb == "inv") {
		invflag = true;
	} else if (command.verb == "mouse" && command.args.size() >= 2) {
		MousePosition = { Int(command, 0), Int(command, 1) };
	} else if (command.verb == "face" && !command.args.empty()) {
		StartStand(*MyPlayer, static_cast<Direction>(Int(command, 0) & 7));
	} else if (command.verb == "attack" && !command.args.empty()) {
		const auto direction = static_cast<Direction>(Int(command, 0) & 7);
		NetSendCmdLoc(MyPlayerId, true, CMD_SATTACKXY, MyPlayer->position.tile + Displacement(direction));
	} else if (command.verb == "goto" && command.args.size() >= 2) {
		// goto <x> <y> [direction]: the hero stands on the square at once (the view follows)
		Player &player = *MyPlayer;
		const Point at { Int(command, 0), Int(command, 1) };
		if (InDungeonBounds(player.position.tile)) dPlayer[player.position.tile.x][player.position.tile.y] = 0;
		player.position.tile = player.position.old = player.position.future = at;
		StartStand(player, static_cast<Direction>(Int(command, 2) & 7));
	} else if (command.verb == "monster" && command.args.size() >= 3) {
		// monster <monster type> <x> <y> [direction]: one monster of that type (MonstersData index) standing on the square, the last one gone
		std::memset(dMonster, 0, sizeof(dMonster));
		ActiveMonsterCount = 0;
		KeepMonsters = true;
		const auto type = static_cast<_monster_id>(Int(command, 0));
		const auto typeIndex = AddMonsterType(type, PLACE_SCATTER);
		if (!typeIndex.has_value()) {
			LogError("HD showcase: monster type {}: {}", Int(command, 0), typeIndex.error());
		} else {
			CMonster &monsterType = LevelMonsterTypes[*typeIndex];
			if (monsterType.animData == nullptr) {
				if (const auto loaded = InitMonsterGFX(monsterType); !loaded.has_value()) LogError("HD showcase: monster graphics: {}", loaded.error());
			}
			ShownMonster = nullptr;
			if (monsterType.animData != nullptr) ShownMonster = AddMonster({ Int(command, 1), Int(command, 2) }, static_cast<Direction>(Int(command, 3) & 7), *typeIndex, true);
			// (a golem has no standing animation: the game only ever spawns it walking)
			if (ShownMonster != nullptr && monsterType.getAnimData(MonsterGraphic::Stand).frames == 0) ShownMonster->changeAnimationData(MonsterGraphic::Walk);
			LogInfo("HD showcase: monster {} at {},{}", Int(command, 0), Int(command, 1), Int(command, 2));
		}
	} else if (command.verb == "mpose" && command.args.size() >= 2) {
		// mpose <graphic> <frame> [direction]: the script's monster shows that frame (0-based) of that animation (MonsterGraphic: 0 stand, 1 walk,
		// 2 attack, 3 got hit, 4 death, 5 special), frozen
		if (ShownMonster != nullptr) {
			const auto graphic = static_cast<MonsterGraphic>(std::clamp(Int(command, 0), 0, 5));
			if (command.args.size() > 2) ShownMonster->direction = static_cast<Direction>(Int(command, 2) & 7);
			const AnimStruct &anim = ShownMonster->type().getAnimData(graphic);
			if (anim.frames > 0 && anim.spritesForDirection(ShownMonster->direction)) {
				ShownMonster->changeAnimationData(graphic, ShownMonster->direction);
				ShownMonster->animInfo.currentFrame = static_cast<int8_t>(Int(command, 1) % anim.frames);
			} else {
				LogError("HD showcase: mpose {}: the monster has no such animation", Int(command, 0));
			}
		}
	} else if (command.verb == "hover" && !command.args.empty()) {
		// hover monster | hero | towner <index> | object <x> <y> | off: the cursor stays on it (its hover outline shows)
		const std::string &what = command.args[0];
		HoverOn = {};
		pcursmonst = -1;
		PlayerUnderCursor = nullptr;
		ObjectUnderCursor = nullptr;
		if (what == "monster") HoverOn.kind = Hover::ScriptMonster;
		if (what == "hero") HoverOn.kind = Hover::Hero;
		if (what == "towner" && Int(command, 1) >= 0 && static_cast<size_t>(Int(command, 1)) < Towners.size()) HoverOn = { Hover::Towner, Int(command, 1), {} };
		if (what == "object") HoverOn = { Hover::ObjectAt, 0, { Int(command, 1), Int(command, 2) } };
		KeepHover();
	} else if (command.verb == "keep" && !command.args.empty()) {
		// keep monsters | objects: the level's own (the towners in town) stay instead of being cleared away
		if (command.args[0] == "monsters") KeepMonsters = true;
		if (command.args[0] == "objects") KeepObjects = true;
	} else if (command.verb == "still") {
		// still: the demo's recorded mouse and keys are dropped from here on (its ticks still run the game), so only the script moves the hero
		StillDemo = true;
	} else if (command.verb == "pos") {
		// pos [label]: the log says where the hero stands and is going (a walk traced without a dump)
		LogInfo("HD showcase: pos {} {} {} -> {} {}", command.args.empty() ? "-" : command.args[0], static_cast<int>(MyPlayer->position.tile.x),
		    static_cast<int>(MyPlayer->position.tile.y), static_cast<int>(MyPlayer->position.future.x), static_cast<int>(MyPlayer->position.future.y));
	} else if (command.verb == "walkto" && command.args.size() >= 2) {
		// walkto <x> <y>: the hero walks to the square as a click there would send it (the game's own path finding)
		NetSendCmdLoc(MyPlayerId, true, CMD_WALKXY, Point { Int(command, 0), Int(command, 1) });
	} else if (command.verb == "walk" && !command.args.empty()) {
		const auto direction = static_cast<Direction>(Int(command, 0) & 7);
		NetSendCmdLoc(MyPlayerId, true, CMD_WALKXY, MyPlayer->position.tile + Displacement(direction) * std::max(Int(command, 1), 1));
	} else if (command.verb == "die") {
		const bool keep = !command.args.empty() && command.args[0] == "keep";
		StartPlayerKill(*MyPlayer, keep ? DeathReason::Unknown : DeathReason::MonsterOrTrap);
	} else if (command.verb == "shot" && !command.args.empty()) {
		WriteCamera(command.args[0]);
		hd::RequestDump(command.args[0]);
	} else if (command.verb == "mem") {
		const hd::MemoryUse use = hd::Memory();
		std::string rss = "?", hwm = "?";
		std::ifstream status("/proc/self/status");
		for (std::string line; std::getline(status, line);) {
			if (line.rfind("VmRSS:", 0) == 0) rss = line.substr(6);
			if (line.rfind("VmHWM:", 0) == 0) hwm = line.substr(6);
		}
		const auto trim = [](std::string &s) { s.erase(0, s.find_first_not_of(" \t")); };
		trim(rss);
		trim(hwm);
		const hd::HeldUse held = hd::Held();
		LogInfo("HD showcase: mem {} hd_bytes {} hd_peak {} images {} indexed {} loads {} unloads {} held_frames {} rss {} hwm {} composed {} composed_indexed {}",
		    command.args.empty() ? "" : command.args[0], use.bytes, use.peak, use.images, use.indexed, use.loads, use.unloads, held.frames, rss, hwm,
		    held.composed, held.composedIndexed);
	} else if (command.verb == "loadclose" && !command.args.empty()) {
		// loadclose <level> [ms]: off to that level, and the window is closed during its loading screen, ms (default 500) after the level
		// change is asked for (an SDL timer pushes the close request: by then the loading thread is building the level). The game must quit once
		// the level is loaded (log "quitting now that the level is loaded", exit 0) and not free the game under the loading thread.
		StartNewLvl(*MyPlayer, WM_DIABNEXTLVL, Int(command, 0));
		const int delay = command.args.size() > 1 ? Int(command, 1) : 500;
		SDL_AddTimer(static_cast<uint32_t>(std::max(delay, 1)), PushCloseRequest, nullptr);
		LogInfo("HD showcase: loadclose {} (window closed after {} ms)", Int(command, 0), delay);
	} else if (command.verb == "scene") {
		// scene <name>: the frame timers (DEVILUTIONX_PERF_LOG) file the frames from now on under that name
		hd::perf::SetScene(command.args.empty() ? "-" : command.args[0]);
	} else if (command.verb == "level" && !command.args.empty()) {
		// level <n>: down to dungeon level n as the game makes it (its monsters and objects stay; nothing is cleared away)
		LevelLoaded = false;
		ShownMonster = nullptr;
		if (Int(command, 0) == 0) {
			MyPlayer->setLevel(0);
			StartNewLvl(*MyPlayer, WM_DIABRETOWN, 0);
		} else {
			StartNewLvl(*MyPlayer, WM_DIABNEXTLVL, Int(command, 0));
		}
	} else if (command.verb == "god") {
		God = true;
	} else if (command.verb == "decode" && !command.args.empty()) {
		// decode sync: the draws load the art they show (a shot never shows the 1997 sprite while its art loads); async: as the game plays
		hd::DecodeInBackground(command.args[0] != "sync");
	} else if (command.verb == "spawn" && command.args.size() >= 2) {
		// spawn <monster type> <count> [radius]: that many monsters of the type on free squares round the hero, the level's own left alone
		const auto type = static_cast<_monster_id>(Int(command, 0));
		const int count = Int(command, 1);
		const int radius = command.args.size() > 2 ? Int(command, 2) : 6;
		const auto typeIndex = AddMonsterType(type, PLACE_SCATTER);
		if (!typeIndex.has_value()) {
			LogError("HD showcase: spawn {}: {}", Int(command, 0), typeIndex.error());
		} else {
			CMonster &monsterType = LevelMonsterTypes[*typeIndex];
			if (monsterType.animData == nullptr) {
				if (const auto loaded = InitMonsterGFX(monsterType); !loaded.has_value()) LogError("HD showcase: monster graphics: {}", loaded.error());
			}
			int placed = 0;
			const Point hero = MyPlayer->position.tile;
			for (int r = 2; r <= radius && placed < count; ++r) {
				for (int dy = -r; dy <= r && placed < count; ++dy) {
					for (int dx = -r; dx <= r && placed < count; ++dx) {
						if (std::max(std::abs(dx), std::abs(dy)) != r) continue;
						const Point at = hero + Displacement { dx, dy };
						if (!InDungeonBounds(at) || IsTileSolid(at) || dMonster[at.x][at.y] != 0 || dPlayer[at.x][at.y] != 0 || dObject[at.x][at.y] != 0) continue;
						if (ActiveMonsterCount >= MaxMonsters) break;
						Monster *added = AddMonster(at, static_cast<Direction>((dx + dy) & 7), *typeIndex, true);
						if (added == nullptr) continue;
						if (placed++ == 0) ShownMonster = added; // ("hover monster" outlines the nearest one)
					}
				}
			}
			InitCorpses(); // (a type new to the level needs its corpse: its deaths would draw corpse -1)
			LogInfo("HD showcase: spawn {} x{} (placed {})", Int(command, 0), count, placed);
		}
	} else if (command.verb == "looks") {
		// looks: the HD looks of the level's monsters and corpses composed ahead, as a level load does (monster-variants: after "spawn" / "mset",
		// which add monsters a level load never saw), and what they took
		const auto start = SDL_GetTicks();
		PreloadHdMonsterLooks();
		const hd::LookUse use = hd::Looks();
		LogInfo("HD showcase: looks ahead {} waiting {} waiting_bytes {} taken {} on_draw {} ({} ms)", use.ahead, use.waiting, use.waitingBytes, use.taken, use.onDraw, SDL_GetTicks() - start);
	} else if (command.verb == "score") {
#ifdef DEVILUTIONX_SCORING
		ScoreBoardFlag = command.args.empty() || command.args[0] != "off";
#endif
	} else if (command.verb == "invoff") {
		invflag = false;
	} else if (command.verb == "light" && !command.args.empty()) {
		// anim-audit: light <n>: every square lit at light level n (0 full .. 15 black)
		std::memset(LightMap, static_cast<uint8_t>(std::clamp(Int(command, 0), 0, 15)), sizeof(LightMap));
		UseLightMap = true;
		std::memcpy(dLight, LightMap, sizeof(dLight));
	} else if (command.verb == "lightbox" && command.args.size() >= 5) {
		// anim-audit: lightbox <x0> <y0> <x1> <y1> <n>: squares in the box (inclusive) at light level n
		for (int x = std::max(Int(command, 0), 0); x <= std::min(Int(command, 2), MAXDUNX - 1); ++x)
			for (int y = std::max(Int(command, 1), 0); y <= std::min(Int(command, 3), MAXDUNY - 1); ++y)
				LightMap[x][y] = static_cast<uint8_t>(std::clamp(Int(command, 4), 0, 15));
		UseLightMap = true;
		std::memcpy(dLight, LightMap, sizeof(dLight));
	} else if (command.verb == "infra" && !command.args.empty()) {
		MyPlayer->_pInfraFlag = Int(command, 0) != 0;
	} else if (command.verb == "mset" && command.args.size() >= 7) {
		// anim-audit: mset <type> <unique|-1> <graphic> <frame> x y dir [x y dir ...]: those monsters, all of one type, frozen at that frame
		std::memset(dMonster, 0, sizeof(dMonster));
		ActiveMonsterCount = 0;
		KeepMonsters = true;
		ShownMonster = nullptr;
		const auto type = static_cast<_monster_id>(Int(command, 0));
		const int unique = Int(command, 1);
		const auto graphic = static_cast<MonsterGraphic>(std::clamp(Int(command, 2), 0, 5));
		const int frame = Int(command, 3);
		const auto typeIndex = AddMonsterType(type, PLACE_SCATTER);
		if (!typeIndex.has_value()) {
			LogError("HD showcase: mset type {}: {}", Int(command, 0), typeIndex.error());
		} else {
			CMonster &monsterType = LevelMonsterTypes[*typeIndex];
			if (monsterType.animData == nullptr) {
				if (const auto loaded = InitMonsterGFX(monsterType); !loaded.has_value()) LogError("HD showcase: monster graphics: {}", loaded.error());
			}
			int placed = 0, posed = 0;
			for (size_t i = 4; i + 2 < command.args.size() + 0 && i + 2 <= command.args.size() - 1; i += 3) {
				const auto dir = static_cast<Direction>(Int(command, i + 2) & 7);
				Monster *m = AddMonster({ Int(command, i), Int(command, i + 1) }, dir, *typeIndex, true);
				if (m == nullptr) continue;
				++placed;
				if (ShownMonster == nullptr) ShownMonster = m;
				if (unique >= 0) {
					m->uniqueType = static_cast<UniqueMonsterType>(unique);
					if (const auto trn = InitTRNForUniqueMonster(*m); !trn.has_value()) LogError("HD showcase: unique trn: {}", trn.error());
				}
				const AnimStruct &anim = monsterType.getAnimData(graphic);
				if (anim.frames > 0 && anim.spritesForDirection(dir)) {
					m->changeAnimationData(graphic, dir);
					m->animInfo.currentFrame = static_cast<int8_t>(frame % anim.frames);
					++posed;
				}
			}
			LogInfo("HD showcase: mset {} u{} g{} f{} placed {} posed {} frames {}", Int(command, 0), unique, static_cast<int>(graphic), frame, placed, posed,
			    monsterType.getAnimData(graphic).frames);
		}
	} else if (command.verb == "ui" && !command.args.empty()) {
		// ui store <TalkID> | grid <VisualStoreVendor> | qtext <speech id> | msg <diablo_message> | chat <words> | help | minimap | close: open
		// (or close) a dialogue whose box is drawn see-through over the game view (DrawHalfTransparentRectTo), or a vendor's store
		const std::string &what = command.args[0];
		if (what == "store") StartStore(static_cast<TalkID>(Int(command, 1)));
		if (what == "grid") OpenVisualStore(static_cast<VisualStoreVendor>(Int(command, 1)));
		if (what == "qtext") InitQTextMsg(static_cast<_speech_id>(Int(command, 1)));
		if (what == "msg") InitDiabloMsg(static_cast<diablo_message>(Int(command, 1)), 1000000);
		if (what == "chat") {
			std::string text;
			for (size_t i = 1; i < command.args.size(); ++i)
				text += (i > 1 ? " " : "") + command.args[i];
			EventPlrMsg(text);
		}
		if (what == "help") DisplayHelp();
		if (what == "minimap") {
			SetAutomapType(AutomapType::Minimap);
			AutomapActive = true;
		}
		if (what == "close") {
			if (IsPlayerInStore()) StartStore(TalkID::None);
			if (IsVisualStoreOpen) CloseVisualStore();
			qtextflag = false;
			HelpFlag = false;
			AutomapActive = false;
		}
	} else if (command.verb == "quit") {
		diablo_quit(0);
	} else {
		LogError("HD showcase: can't run '{}'", command.verb);
		diablo_quit(1);
	}
}

} // namespace devilution::hd_showcase
