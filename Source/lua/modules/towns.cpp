#include "lua/modules/towns.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <sol/sol.hpp>

#include "interfac.h"
#include "levels/gendung.h"
#include "levels/gendung_defs.hpp"
#include "levels/town.h"
#include "levels/town_data.h"
#include "lua/metadoc.hpp"
#include "msg.h"
#include "player.h"
#include "towners.h"
#include "utils/log.hpp"

namespace devilution {

namespace {

std::optional<dungeon_type> ParseWarpGateString(std::string_view w)
{
	if (w == "catacombs")
		return DTYPE_CATACOMBS;
	if (w == "caves")
		return DTYPE_CAVES;
	if (w == "hell")
		return DTYPE_HELL;
	if (w == "nest")
		return DTYPE_NEST;
	if (w == "crypt")
		return DTYPE_CRYPT;
	return std::nullopt;
}

std::optional<TownEntryPoint> ParseTownEntry(const sol::table &entry)
{
	TownEntryPoint ep;
	sol::optional<std::string> typeStr = entry["type"];
	std::string type = typeStr.value_or("main");
	if (type == "prev")
		ep.entryType = ENTRY_PREV;
	else if (type == "twarpdn")
		ep.entryType = ENTRY_TWARPDN;
	else if (type == "twarpup")
		ep.entryType = ENTRY_TWARPUP;
	else if (type == "townswitch")
		ep.entryType = ENTRY_TOWNSWITCH;
	else if (type == "main")
		ep.entryType = ENTRY_MAIN;
	else {
		LogError("towns: unknown entries[].type '{}'", type);
		return std::nullopt;
	}
	sol::optional<int> ex = entry["x"];
	sol::optional<int> ey = entry["y"];
	sol::optional<int> warpFrom = entry["warpFrom"];
	sol::optional<int> fromTown = entry["fromTown"];
	ep.viewPosition = { ex.value_or(75), ey.value_or(68) };
	ep.warpFromLevel = fromTown.has_value() ? *fromTown : warpFrom.value_or(-1);
	return ep;
}

std::optional<TownTrigger> ParseTownTrigger(const sol::table &t)
{
	TownTrigger tr;
	sol::optional<int> tx = t["x"];
	sol::optional<int> ty = t["y"];
	tr.position = { tx.value_or(0), ty.value_or(0) };
	if (!InDungeonBounds(tr.position)) {
		LogError("towns: trigger at {}, {} is outside the map", tr.position.x, tr.position.y);
		return std::nullopt;
	}
	if (sol::optional<std::string> label = t["label"])
		tr.label = *label;
	sol::optional<std::string> kindStr = t["kind"];
	const std::string kind = kindStr.value_or("nextlevel");
	if (kind == "townwarp") {
		tr.msg = WM_DIABTOWNWARP;
		sol::optional<int> lvl = t["level"];
		tr.level = lvl.value_or(0);
		sol::optional<std::string> warpStr = t["warp"];
		if (warpStr.has_value() && !warpStr->empty()) {
			std::optional<dungeon_type> gate = ParseWarpGateString(*warpStr);
			if (!gate.has_value()) {
				LogError("towns: unknown triggers[].warp '{}'", *warpStr);
				return std::nullopt;
			}
			tr.warpGate = gate;
		}
	} else if (kind == "nextlevel") {
		tr.msg = WM_DIABNEXTLVL;
		tr.level = 0;
	} else if (kind == "town") {
		sol::optional<int> town = t["town"];
		if (!town.has_value() || *town < static_cast<int>(TristramTownId) || *town > MaxTownId) {
			LogError("towns: a town trigger needs town = 0..{}", MaxTownId);
			return std::nullopt;
		}
		tr.msg = WM_DIABTOWNSWITCH;
		tr.level = *town;
	} else {
		LogError("towns: unknown triggers[].kind '{}', expected nextlevel, townwarp or town", kind);
		return std::nullopt;
	}
	return tr;
}

std::optional<TownLight> ParseTownLight(const sol::table &t)
{
	sol::optional<int> lx = t["x"];
	sol::optional<int> ly = t["y"];
	sol::optional<int> radius = t["radius"];
	if (!lx || !ly || !radius || !InDungeonBounds({ *lx, *ly }) || *radius < 1 || *radius > 15) {
		LogError("registerTown: lights[] needs x, y on the map and radius 1..15");
		return std::nullopt;
	}
	TownLight light;
	light.position = { *lx, *ly };
	light.radius = static_cast<uint8_t>(*radius);
	if (sol::optional<int> intensity = t["intensity"])
		light.intensity = static_cast<uint8_t>(std::clamp(*intensity, 1, 15));
	const std::string flicker = t["flicker"].get_or<std::string>("none");
	if (flicker == "fire")
		light.flicker = TownLightFlicker::Fire;
	else if (flicker == "candle")
		light.flicker = TownLightFlicker::Candle;
	else if (flicker != "none") {
		LogError("registerTown: lights[].flicker '{}': expected none, candle or fire", flicker);
		return std::nullopt;
	}
	if (sol::optional<std::string> name = t["quest"]) {
		light.quest = ParseTownQuestName(*name);
		if (!light.quest) {
			LogError("registerTown: lights[].quest '{}' is not a known quest", *name);
			return std::nullopt;
		}
	} else if (sol::optional<int> id = t["quest"]) {
		light.quest = static_cast<int8_t>(*id);
	}
	if (sol::optional<sol::table> color = t["color"]) {
		const auto channel = [&](int i) { return static_cast<uint8_t>(std::clamp((*color)[i].get_or(255), 0, 255)); };
		light.color = std::array<uint8_t, 3> { channel(1), channel(2), channel(3) };
	}
	light.exterior = t["exterior"].get_or(false);
	return light;
}

std::optional<HeroClass> ParseHeroClassName(std::string_view name)
{
	if (name == "warrior")
		return HeroClass::Warrior;
	if (name == "rogue")
		return HeroClass::Rogue;
	if (name == "sorcerer")
		return HeroClass::Sorcerer;
	if (name == "monk")
		return HeroClass::Monk;
	if (name == "bard")
		return HeroClass::Bard;
	if (name == "barbarian")
		return HeroClass::Barbarian;
	return std::nullopt;
}

std::optional<TownDecoration> ParseTownDecoration(const sol::table &t)
{
	sol::optional<int> dx = t["x"];
	sol::optional<int> dy = t["y"];
	sol::optional<std::string> sprite = t["sprite"];
	sol::optional<int> width = t["width"];
	if (!dx || !dy || !sprite || !width || !InDungeonBounds({ *dx, *dy }) || *width < 1 || *width > 1024) {
		LogError("registerTown: decorations[] needs x, y on the map, sprite and width");
		return std::nullopt;
	}
	TownDecoration decoration;
	decoration.position = { *dx, *dy };
	decoration.spritePath = *sprite;
	decoration.width = static_cast<uint16_t>(*width);
	decoration.delay = static_cast<uint8_t>(std::clamp(t["delay"].get_or(2), 1, 255));
	decoration.offset = { t["offsetX"].get_or(0), t["offsetY"].get_or(0) };
	decoration.lit = t["lit"].get_or(false);
	if (sol::optional<std::string> patron = t["patron"]) {
		decoration.patron = ParseHeroClassName(*patron);
		if (!decoration.patron) {
			LogError("registerTown: decorations[] patron \"{}\" is not a hero class (warrior, rogue, sorcerer, monk, bard, barbarian)", *patron);
			return std::nullopt;
		}
	}
	if (sol::optional<std::string> name = t["quest"]) {
		decoration.quest = ParseTownQuestName(*name);
		if (!decoration.quest) {
			LogError("registerTown: decorations[] quest '{}' is not a known quest", *name);
			return std::nullopt;
		}
	} else if (sol::optional<int> id = t["quest"]) {
		decoration.quest = static_cast<int8_t>(*id);
	}
	if (sol::optional<sol::table> hidePos = t["hideWhenRoofOpen"]) {
		sol::optional<int> hx = (*hidePos)["x"];
		sol::optional<int> hy = (*hidePos)["y"];
		if (!hx || !hy) {
			hx = (*hidePos)[1];
			hy = (*hidePos)[2];
		}
		if (hx && hy && InDungeonBounds({ *hx, *hy })) {
			decoration.hideWhenRoofOpen = Point { *hx, *hy };
		}
	}
	return decoration;
}

void ParseTownAssets(const sol::table &t, TownAssets &assets)
{
	if (sol::optional<std::string> v = t["dungeonCel"])
		assets.dungeonCelPath = *v;
	if (sol::optional<std::string> v = t["megaTile"])
		assets.megaTilePath = *v;
	if (sol::optional<std::string> v = t["min"])
		assets.pieceMinPath = *v;
	if (sol::optional<std::string> v = t["specialCels"])
		assets.specialCelsPath = *v;
	if (sol::optional<std::string> v = t["sol"])
		assets.solPath = *v;
	if (sol::optional<std::string> v = t["palette"])
		assets.palettePath = *v;
	if (sol::optional<int> v = t["microTileLen"])
		assets.microTileLen = static_cast<uint_fast8_t>(*v);
	if (sol::optional<std::string> v = t["loadingScreen"])
		assets.loadingScreenPath = *v;
	if (sol::optional<std::string> v = t["hdTileset"])
		assets.hdTileset = *v;
	if (sol::optional<sol::table> added = t["added"]) {
		TownAssets::Added a;
		a.celPath = (*added)["cel"].get_or<std::string>("");
		a.minPath = (*added)["min"].get_or<std::string>("");
		a.solPath = (*added)["sol"].get_or<std::string>("");
		a.tilPath = (*added)["til"].get_or<std::string>("");
		a.firstPiece = static_cast<uint16_t>(std::clamp((*added)["firstPiece"].get_or(0), 0, 0xFFFF));
		a.firstMegaTile = static_cast<uint16_t>(std::clamp((*added)["firstMegaTile"].get_or(0), 0, 0xFFFF));
		if (a.celPath.empty() || a.minPath.empty() || a.solPath.empty() || a.tilPath.empty() || a.firstPiece == 0 || a.firstMegaTile == 0)
			LogError("towns: assets.added needs cel, min, sol, til, firstPiece and firstMegaTile");
		else
			assets.added = std::move(a);
	}
}

std::optional<TownQuestPiece> ParseTownQuestPiece(const sol::table &t)
{
	sol::optional<int> qx = t["x"];
	sol::optional<int> qy = t["y"];
	sol::optional<int> piece = t["piece"];
	std::optional<int8_t> quest;
	if (sol::optional<std::string> name = t["quest"])
		quest = ParseTownQuestName(*name);
	else if (sol::optional<int> id = t["quest"])
		quest = static_cast<int8_t>(*id);
	if (!qx || !qy || !piece || !quest) {
		LogError("towns: questPieces[] needs x, y, piece and a known quest");
		return std::nullopt;
	}
	return TownQuestPiece { { *qx, *qy }, static_cast<uint16_t>(*piece), *quest };
}

/** An NPC's round (npcs[].walk / setNpc's walk: TownNpcWalk): { anim, frames?, delay?, path = { {x, y}, ... }, pauses? = { {x, y, ticks}, ... } }. */
std::shared_ptr<const TownNpcWalk> ParseTownNpcWalk(const sol::table &t)
{
	auto walk = std::make_shared<TownNpcWalk>();
	sol::optional<std::string> anim = t["anim"];
	if (!anim) {
		LogError("towns: an NPC's walk needs anim (its 8-direction walk sheet)");
		return nullptr;
	}
	walk->animPath = *anim;
	if (sol::optional<int> v = t["frames"])
		walk->animFrames = static_cast<uint8_t>(std::clamp(*v, 1, 255));
	if (sol::optional<int> v = t["delay"])
		walk->animDelay = static_cast<int16_t>(std::clamp(*v, 1, 100));
	const auto point = [](const sol::table &p) -> std::optional<Point> {
		sol::optional<int> x = p["x"];
		sol::optional<int> y = p["y"];
		if (!x || !y) {
			x = p[1];
			y = p[2];
		}
		if (!x || !y || !InDungeonBounds({ *x, *y }))
			return std::nullopt;
		return Point { *x, *y };
	};
	if (sol::optional<sol::table> path = t["path"]) {
		for (const auto &kv : *path) {
			std::optional<Point> p = point(kv.second.as<sol::table>());
			if (!p) {
				LogError("towns: an NPC's walk path has a square that is not x, y on the map");
				return nullptr;
			}
			walk->path.push_back(*p);
		}
	}
	if (walk->path.size() < 2) {
		LogError("towns: an NPC's walk path needs at least 2 squares");
		return nullptr;
	}
	for (size_t i = 0; i < walk->path.size(); i++) {
		const Point a = walk->path[i];
		const Point b = walk->path[(i + 1) % walk->path.size()];
		if (a.WalkingDistance(b) != 1) {
			LogError("towns: an NPC's walk path steps from {}, {} to {}, {}: each square must be one step from the one before (and the last from the first)", a.x, a.y, b.x, b.y);
			return nullptr;
		}
	}
	if (sol::optional<sol::table> pauses = t["pauses"]) {
		for (const auto &kv : *pauses) {
			const sol::table p = kv.second.as<sol::table>();
			std::optional<Point> at = point(p);
			sol::optional<int> ticks = p["ticks"];
			if (!ticks)
				ticks = p[3];
			if (!at || !ticks || *ticks < 0) {
				LogError("towns: an NPC's walk pause needs x, y and ticks");
				continue;
			}
			TownNpcWalk::Pause pause;
			pause.position = *at;
			pause.ticks = static_cast<uint16_t>(std::min(*ticks, 65535));
			if (sol::optional<std::string> pauseAnim = p["anim"]; pauseAnim && !pauseAnim->empty())
				pause.animPath = std::move(*pauseAnim);
			if (sol::optional<int> v = p["frames"])
				pause.animFrames = static_cast<uint8_t>(std::clamp(*v, 1, 255));
			if (sol::optional<int> v = p["delay"])
				pause.animDelay = static_cast<int16_t>(std::clamp(*v, 1, 100));
			if (sol::optional<sol::table> order = p["order"]) {
				std::vector<uint8_t> frames;
				const size_t n = order->size();
				frames.reserve(n);
				for (size_t i = 1; i <= n; i++) {
					if (sol::optional<int> frame = (*order)[i]; frame && *frame >= 0)
						frames.push_back(static_cast<uint8_t>(std::min(*frame, 255)));
				}
				if (!frames.empty())
					pause.animOrder = std::move(frames);
			}
			pause.offset = {
				std::clamp(p["offsetX"].get_or(0), -256, 256),
				std::clamp(p["offsetY"].get_or(0), -256, 256),
			};
			walk->pauses.push_back(std::move(pause));
		}
	}
	return walk;
}

std::optional<TownNpc> ParseTownNpc(const sol::table &t)
{
	TownNpc npc;
	sol::optional<std::string> role = t["role"];
	if (!role.has_value() || !ParseTownerRole(*role).has_value()) {
		LogError("towns: npcs[] has unknown or missing role '{}'", role.value_or(""));
		return std::nullopt;
	}
	npc.role = *role;
	sol::optional<int> nx = t["x"];
	sol::optional<int> ny = t["y"];
	npc.position = { nx.value_or(0), ny.value_or(0) };
	if (sol::optional<std::string> v = t["name"])
		npc.name = *v;
	if (sol::optional<std::string> v = t["anim"])
		npc.animPath = *v;
	if (sol::optional<int> v = t["frames"])
		npc.animFrames = static_cast<uint8_t>(*v);
	if (sol::optional<int> v = t["delay"])
		npc.animDelay = static_cast<int16_t>(*v);
	if (sol::optional<sol::table> order = t["order"]) {
		std::vector<uint8_t> frames;
		for (const auto &f : *order)
			frames.push_back(static_cast<uint8_t>(f.second.as<int>()));
		npc.animOrder = std::move(frames);
	}
	if (sol::optional<sol::table> after = t["drawAfter"]) {
		sol::optional<int> ax = (*after)["x"];
		sol::optional<int> ay = (*after)["y"];
		if (ax && ay)
			npc.drawAfter = Point { *ax, *ay };
		else
			LogError("towns: npcs[].drawAfter needs x and y");
	}
	if (sol::optional<sol::table> gossip = t["gossip"]) {
		std::vector<std::string> ids;
		for (const auto &g : *gossip)
			ids.push_back(g.second.as<std::string>());
		npc.gossip = std::move(ids);
	}
	if (sol::optional<sol::table> walk = t["walk"])
		npc.walk = ParseTownNpcWalk(*walk);
	return npc;
}

std::optional<uint8_t> LuaRegisterTown(const sol::table &config)
{
	sol::optional<int> townId = config["townId"];
	if (!townId.has_value() || *townId < MinModTownId || *townId > MaxTownId) {
		LogError("registerTown: townId must be in {}..{}", MinModTownId, MaxTownId);
		return std::nullopt;
	}

	TownConfig townConfig;
	townConfig.townId = static_cast<uint8_t>(*townId);
	sol::optional<std::string> name = config["name"];
	townConfig.name = name.value_or("Town");

	if (sol::optional<sol::table> assets = config["assets"])
		ParseTownAssets(*assets, townConfig.assets);

	if (sol::optional<sol::table> automap = config["automap"]) {
		sol::optional<std::string> path = (*automap)["path"];
		sol::optional<int> ax = (*automap)["x"];
		sol::optional<int> ay = (*automap)["y"];
		townConfig.automapPath = path.value_or("");
		townConfig.automapOrigin = { ax.value_or(0), ay.value_or(0) };
	} else if (sol::optional<std::string> automapPath = config["automap"]) {
		townConfig.automapPath = *automapPath;
	}
	if (sol::optional<std::string> music = config["music"])
		townConfig.musicPath = *music;
	if (sol::optional<int> fill = config["fillPiece"])
		townConfig.fillPiece = static_cast<uint16_t>(*fill);
	if (sol::optional<int> empty = config["emptyPiece"])
		townConfig.emptyPiece = static_cast<uint16_t>(*empty);

	if (sol::optional<sol::table> bounds = config["bounds"]) {
		if (sol::optional<sol::table> min = (*bounds)["min"]) {
			sol::optional<int> minX = (*min)["x"];
			sol::optional<int> minY = (*min)["y"];
			townConfig.dminPosition = { minX.value_or(10), minY.value_or(10) };
		}
		if (sol::optional<sol::table> max = (*bounds)["max"]) {
			sol::optional<int> maxX = (*max)["x"];
			sol::optional<int> maxY = (*max)["y"];
			townConfig.dmaxPosition = { maxX.value_or(84), maxY.value_or(84) };
		}
	}

	if (sol::optional<sol::table> sectors = config["sectors"]) {
		for (const auto &kv : *sectors) {
			sol::table sector = kv.second.as<sol::table>();
			TownSector s;
			sol::optional<std::string> path = sector["path"];
			s.filePath = path.value_or("");
			sol::optional<int> sx = sector["x"];
			sol::optional<int> sy = sector["y"];
			s.x = sx.value_or(0);
			s.y = sy.value_or(0);
			townConfig.sectors.push_back(s);
		}
	}

	if (sol::optional<sol::table> entries = config["entries"]) {
		for (const auto &kv : *entries) {
			if (std::optional<TownEntryPoint> ep = ParseTownEntry(kv.second.as<sol::table>()))
				townConfig.entries.push_back(*ep);
		}
	}

	if (sol::optional<sol::table> questPieces = config["questPieces"]) {
		for (const auto &kv : *questPieces) {
			if (std::optional<TownQuestPiece> qp = ParseTownQuestPiece(kv.second.as<sol::table>()))
				townConfig.questPieces.push_back(*qp);
		}
	}

	if (sol::optional<int> ambient = config["ambient"]) {
		if (*ambient < 0 || *ambient > 15)
			LogError("registerTown: ambient must be 0 (fully lit) .. 15 (dark)");
		else
			townConfig.ambientLight = static_cast<uint8_t>(*ambient);
	}
	if (sol::optional<sol::table> tint = config["tint"]) {
		const auto channel = [&](int i) { return static_cast<uint8_t>(std::clamp((*tint)[i].get_or(255), 0, 255)); };
		townConfig.tint = std::array<uint8_t, 3> { channel(1), channel(2), channel(3) };
	}
	if (sol::optional<sol::table> lights = config["lights"]) {
		for (const auto &kv : *lights) {
			if (std::optional<TownLight> light = ParseTownLight(kv.second.as<sol::table>()))
				townConfig.lights.push_back(*light);
		}
		if (!townConfig.lights.empty() && !townConfig.ambientLight)
			LogWarn("registerTown: town {} has lights but no ambient: it is drawn fully lit and they show nothing", *townId);
	}
	if (sol::optional<sol::table> decorations = config["decorations"]) {
		for (const auto &kv : *decorations) {
			if (std::optional<TownDecoration> decoration = ParseTownDecoration(kv.second.as<sol::table>()))
				townConfig.decorations.push_back(std::move(*decoration));
		}
	}

	if (sol::optional<sol::table> npcs = config["npcs"]) {
		townConfig.ownNpcs = true;
		for (const auto &kv : *npcs) {
			if (std::optional<TownNpc> npc = ParseTownNpc(kv.second.as<sol::table>()))
				townConfig.npcs.push_back(std::move(*npc));
		}
	}

	if (sol::optional<sol::table> triggerList = config["triggers"]) {
		for (const auto &kv : *triggerList) {
			if (std::optional<TownTrigger> tr = ParseTownTrigger(kv.second.as<sol::table>()))
				townConfig.triggers.push_back(*tr);
		}
	}

	if (sol::optional<sol::table> portals = config["portals"]) {
		size_t slot = 0;
		for (const auto &kv : *portals) {
			if (slot >= NumTownPortalSlots) {
				LogWarn("registerTown: portals list has more than {} entries; ignoring extras", NumTownPortalSlots);
				break;
			}
			sol::table t = kv.second.as<sol::table>();
			sol::optional<int> px = t["x"];
			sol::optional<int> py = t["y"];
			townConfig.portalPositions[slot] = { px.value_or(0), py.value_or(0) };
			++slot;
		}
		// Fewer spots than players: the others take the given spots in turn (portals then share a square).
		for (size_t i = slot; slot > 0 && i < NumTownPortalSlots; ++i)
			townConfig.portalPositions[i] = townConfig.portalPositions[i % slot];
	}

	GetTownRegistry().RegisterTown(townConfig);
	return townConfig.townId;
}

void LuaTravelToTown(int townId)
{
	if (townId < static_cast<int>(TristramTownId) || townId > MaxTownId) {
		LogError("Town id {} is out of range", townId);
		return;
	}
	const auto id = static_cast<uint8_t>(townId);
	if (!GetTownRegistry().HasTown(id)) {
		LogError("Town id {} is not registered", id);
		return;
	}

	if (MyPlayer == nullptr || MyPlayer->_pLvlChanging || MyPlayer->_pmode == PM_NEWLVL) {
		LogError("towns.travel: the player is not in a game or already changing level");
		return;
	}

	// The local player alone, as on a walk-over town trigger (in multiplayer the others are told by CMD_NEWLVL).
	StartNewLvl(*MyPlayer, WM_DIABTOWNSWITCH, id);
}

bool LuaAddTrigger(int townId, const sol::table &trigger)
{
	if (townId < static_cast<int>(TristramTownId) || townId > MaxTownId) {
		LogError("towns.addTrigger: town id {} is out of range", townId);
		return false;
	}
	std::optional<TownTrigger> tr = ParseTownTrigger(trigger);
	if (!tr.has_value())
		return false;
	GetTownRegistry().AddTrigger(static_cast<uint8_t>(townId), *tr);
	return true;
}

bool LuaMoveNpc(int townId, std::string_view role, int x, int y)
{
	if (townId < static_cast<int>(TristramTownId) || townId > MaxTownId || !ParseTownerRole(role).has_value() || !InDungeonBounds({ x, y })) {
		LogError("towns.moveNpc: bad town id {}, role '{}' or square {}, {}", townId, role, x, y);
		return false;
	}
	GetTownRegistry().PlaceNpc(static_cast<uint8_t>(townId), role, Point { x, y });
	return true;
}

bool LuaRemoveNpc(int townId, std::string_view role)
{
	if (townId < static_cast<int>(TristramTownId) || townId > MaxTownId || !ParseTownerRole(role).has_value()) {
		LogError("towns.removeNpc: bad town id {} or role '{}'", townId, role);
		return false;
	}
	GetTownRegistry().PlaceNpc(static_cast<uint8_t>(townId), role, std::nullopt);
	return true;
}

bool LuaAddEntry(int townId, const sol::table &entry)
{
	if (townId < static_cast<int>(TristramTownId) || townId > MaxTownId) {
		LogError("towns.addEntry: town id {} is out of range", townId);
		return false;
	}
	std::optional<TownEntryPoint> ep = ParseTownEntry(entry);
	if (!ep.has_value())
		return false;
	GetTownRegistry().AddEntry(static_cast<uint8_t>(townId), *ep);
	return true;
}

bool LuaSetNpc(int townId, const sol::table &npc)
{
	if (townId < static_cast<int>(TristramTownId) || townId > MaxTownId) {
		LogError("towns.setNpc: town id {} is out of range", townId);
		return false;
	}
	std::optional<TownNpc> parsed = ParseTownNpc(npc);
	if (!parsed.has_value() || !InDungeonBounds(parsed->position)) {
		LogError("towns.setNpc: needs a known role and x, y on the map");
		return false;
	}
	GetTownRegistry().SetNpc(static_cast<uint8_t>(townId), *parsed);
	return true;
}

bool LuaSetAssets(int townId, const sol::table &assets)
{
	if (townId < static_cast<int>(TristramTownId) || townId > MaxTownId) {
		LogError("towns.setAssets: town id {} is out of range", townId);
		return false;
	}
	// over the town's own (Tristram's defaults while Tristram isn't registered yet)
	const uint8_t id = static_cast<uint8_t>(townId);
	TownAssets parsed = GetTownRegistry().HasTown(id) ? GetTownRegistry().GetTown(id).assets : TownAssets {};
	ParseTownAssets(assets, parsed);
	GetTownRegistry().SetAssets(static_cast<uint8_t>(townId), parsed);
	return true;
}

bool LuaAddSector(int townId, const sol::table &sector)
{
	sol::optional<std::string> path = sector["path"];
	sol::optional<int> sx = sector["x"];
	sol::optional<int> sy = sector["y"];
	if (townId < static_cast<int>(TristramTownId) || townId > MaxTownId || !path || !sx || !sy || !InDungeonBounds({ *sx, *sy })) {
		LogError("towns.addSector: needs a town id, path and x, y on the map");
		return false;
	}
	GetTownRegistry().AddSector(static_cast<uint8_t>(townId), { *path, *sx, *sy, /*overlay=*/true });
	return true;
}

bool LuaAddWalls(int townId, const sol::table &walls)
{
	if (townId < static_cast<int>(TristramTownId) || townId > MaxTownId) {
		LogError("towns.addWalls: town id {} is out of range", townId);
		return false;
	}
	std::vector<TownWall> parsed;
	const auto addSegment = [&parsed](Point from, Point to) {
		// (vertices run 0..MAXDUNX: the far edge of the last square)
		const auto onMap = [](Point v) { return v.x >= 0 && v.y >= 0 && v.x <= MAXDUNX && v.y <= MAXDUNY; };
		if ((from.x != to.x && from.y != to.y) || !onMap(from) || !onMap(to)) {
			LogError("towns.addWalls: a wall runs along a grid line (same x or same y) on the map: {},{} to {},{}", from.x, from.y, to.x, to.y);
			return false;
		}
		parsed.push_back({ from, to });
		return true;
	};
	for (const auto &[key, value] : walls) {
		if (value.get_type() != sol::type::table)
			continue;
		const sol::table wall = value.as<sol::table>();
		if (sol::optional<sol::table> path = wall["path"]) {
			// a polyline: { path = { { x, y }, { x, y }, ... } }
			std::optional<Point> last;
			for (size_t i = 1; i <= path->size(); i++) {
				sol::optional<sol::table> v = (*path)[i];
				if (!v || !(*v)[1].valid() || !(*v)[2].valid())
					continue;
				const Point p { (*v)[1].get_or(0), (*v)[2].get_or(0) };
				if (last.has_value() && !addSegment(*last, p))
					return false;
				last = p;
			}
		} else {
			// a segment: { x0, y0, x1, y1 }
			if (!addSegment({ wall[1].get_or(0), wall[2].get_or(0) }, { wall[3].get_or(0), wall[4].get_or(0) }))
				return false;
		}
	}
	GetTownRegistry().AddWalls(static_cast<uint8_t>(townId), parsed);
	return true;
}

bool LuaSetSolidity(int townId, const sol::table &solidity)
{
	sol::optional<int> sx = solidity["x"];
	sol::optional<int> sy = solidity["y"];
	sol::optional<sol::table> rows = solidity["rows"];
	if (townId < static_cast<int>(TristramTownId) || townId > MaxTownId || !sx || !sy || !rows || !InDungeonBounds({ *sx, *sy })) {
		LogError("towns.setSolidity: needs a town id, x, y on the map and rows");
		return false;
	}
	TownSolidity parsed { { *sx, *sy }, {} };
	for (size_t i = 1; i <= rows->size(); i++)
		parsed.rows.push_back((*rows)[i].get_or(std::string {}));
	GetTownRegistry().AddSolidity(static_cast<uint8_t>(townId), parsed);
	return true;
}

bool LuaSetAutomap(int townId, const sol::table &automap)
{
	sol::optional<std::string> path = automap["path"];
	if (townId < static_cast<int>(TristramTownId) || townId > MaxTownId || !path) {
		LogError("towns.setAutomap: needs a town id and path");
		return false;
	}
	GetTownRegistry().SetAutomap(static_cast<uint8_t>(townId), *path, { automap["x"].get_or(0), automap["y"].get_or(0) });
	return true;
}

std::optional<ShelfCategory> ParseShelfCategory(std::string_view name)
{
	if (name == "sword")
		return ShelfCategory::Sword;
	if (name == "axe")
		return ShelfCategory::Axe;
	if (name == "mace")
		return ShelfCategory::Mace;
	if (name == "bow")
		return ShelfCategory::Bow;
	if (name == "shield")
		return ShelfCategory::Shield;
	if (name == "helm")
		return ShelfCategory::Helm;
	if (name == "armor")
		return ShelfCategory::Armor;
	if (name == "premium")
		return ShelfCategory::Premium;
	if (name == "healing")
		return ShelfCategory::Healing;
	if (name == "rejuv")
		return ShelfCategory::Rejuv;
	if (name == "elixir")
		return ShelfCategory::Elixir;
	if (name == "scroll")
		return ShelfCategory::Scroll;
	return std::nullopt;
}

std::optional<TownShelf> ParseTownShelf(const sol::table &t)
{
	sol::optional<std::string> catStr = t["category"];
	if (!catStr.has_value()) {
		LogError("towns.addInterior: shelves[] needs category");
		return std::nullopt;
	}
	std::optional<ShelfCategory> category = ParseShelfCategory(*catStr);
	if (!category.has_value()) {
		LogError("towns.addInterior: unknown shelves[].category '{}' (expected sword, axe, mace, bow, shield, helm, armor, or premium)", *catStr);
		return std::nullopt;
	}
	TownShelf shelf;
	shelf.category = *category;
	shelf.offsetY = static_cast<int16_t>(std::clamp(t["offsetY"].get_or(-10), -256, 256));
	shelf.spread = std::clamp(t["spread"].get_or(1.F), 0.F, 1.F);
	if (sol::optional<sol::table> squares = t["squares"]) {
		for (const auto &kv : *squares) {
			const sol::table p = kv.second.as<sol::table>();
			sol::optional<int> x = p["x"];
			sol::optional<int> y = p["y"];
			if (!x || !y) {
				x = p[1];
				y = p[2];
			}
			if (!x || !y || !InDungeonBounds({ *x, *y })) {
				LogError("towns.addInterior: shelves[].squares has a square that is not x, y on the map");
				return std::nullopt;
			}
			shelf.squares.push_back({ *x, *y });
		}
	}
	// slots = { { x, y }, ... }: fixed places on the furniture in map squares with fractions (65.5, 56.5 = the middle of square 65, 56)
	if (sol::optional<sol::table> slots = t["slots"]) {
		for (const auto &kv : *slots) {
			const sol::table p = kv.second.as<sol::table>();
			sol::optional<double> x = p["x"];
			sol::optional<double> y = p["y"];
			if (!x || !y) {
				x = p[1];
				y = p[2];
			}
			const Point square { static_cast<int>(std::floor(x.value_or(-1.0))), static_cast<int>(std::floor(y.value_or(-1.0))) };
			if (!x || !y || !InDungeonBounds(square)) {
				LogError("towns.addInterior: shelves[].slots has a place that is not x, y on the map");
				return std::nullopt;
			}
			const double fu = *x - square.x - 0.5;
			const double fv = *y - square.y - 0.5;
			shelf.slots.push_back({ square, static_cast<int16_t>(std::lround(32.0 * (fu - fv))), static_cast<int16_t>(std::lround(16.0 * (fu + fv))) });
			if (std::find(shelf.squares.begin(), shelf.squares.end(), square) == shelf.squares.end())
				shelf.squares.push_back(square);
		}
	}
	if (shelf.squares.empty()) {
		LogError("towns.addInterior: shelves[] '{}' has no squares", *catStr);
		return std::nullopt;
	}
	shelf.sprites = t["sprites"].get_or<std::string>("");
	const std::string drawStr = t["draw"].get_or<std::string>("over");
	if (drawStr == "square") {
		shelf.draw = ShelfDraw::Square;
	} else if (drawStr == "front") {
		shelf.draw = ShelfDraw::Front;
	} else if (drawStr != "over") {
		LogError("towns.addInterior: unknown shelves[].draw '{}' (expected over, square or front)", drawStr);
	}
	return shelf;
}

std::optional<TownLedger> ParseTownLedger(const sol::table &t)
{
	sol::optional<int> lx = t["x"];
	sol::optional<int> ly = t["y"];
	sol::optional<std::string> sprite = t["sprite"];
	if (!lx || !ly || !sprite || sprite->empty() || !InDungeonBounds({ *lx, *ly })) {
		LogError("towns.addInterior: ledgers[] needs x, y on the map and a sprite path");
		return std::nullopt;
	}
	TownLedger ledger;
	ledger.square = { *lx, *ly };
	ledger.offsetX = static_cast<int16_t>(std::clamp(t["offsetX"].get_or(0), -256, 256));
	ledger.offsetY = static_cast<int16_t>(std::clamp(t["offsetY"].get_or(-36), -256, 256));
	ledger.isPremium = t["premium"].get_or(false);
	const std::string vendorStr = t["vendor"].get_or<std::string>("smith");
	if (vendorStr == "healer") {
		ledger.vendor = ShelfVendor::Healer;
		ledger.isPremium = false;
	} else {
		ledger.vendor = ledger.isPremium ? ShelfVendor::SmithPremium : ShelfVendor::Smith;
	}
	ledger.sprite = *sprite;
	ledger.title = t["title"].get_or<std::string>(ledger.vendor == ShelfVendor::Healer ? "Pepin's Apothecary Ledger"
	                                                                                   : (ledger.isPremium ? "Griswold's Premium Ledger" : "Griswold's Stock Ledger"));
	ledger.hint = t["hint"].get_or<std::string>(ledger.vendor == ShelfVendor::Healer ? "Click to browse potions, elixirs & scrolls"
	                                                                                 : (ledger.isPremium ? "Click to browse premium items" : "Click to browse regular items"));
	return ledger;
}

bool LuaAddInterior(int townId, const sol::table &config)
{
	if (townId < static_cast<int>(TristramTownId) || townId > MaxTownId) {
		LogError("towns.addInterior: town id {} is out of range", townId);
		return false;
	}
	TownInterior interior;
	interior.name = config["name"].get_or<std::string>("");
	if (sol::optional<sol::table> squares = config["squares"]) {
		for (const auto &kv : *squares) {
			sol::table r = kv.second.as<sol::table>();
			sol::optional<int> x0 = r["x0"], y0 = r["y0"], x1 = r["x1"], y1 = r["y1"];
			if (!x0 || !y0 || !x1 || !y1 || *x0 > *x1 || *y0 > *y1 || !InDungeonBounds({ *x0, *y0 }) || !InDungeonBounds({ *x1, *y1 })) {
				LogError("towns.addInterior: squares[] needs x0 <= x1, y0 <= y1 on the map");
				return false;
			}
			interior.squares.push_back({ { *x0, *y0 }, { *x1, *y1 } });
		}
	}
	if (interior.squares.empty()) {
		LogError("towns.addInterior: no squares");
		return false;
	}
	if (sol::optional<sol::table> roof = config["roof"]) {
		sol::optional<std::string> path = (*roof)["path"];
		interior.roof = { path.value_or(""), (*roof)["x"].get_or(0), (*roof)["y"].get_or(0) };
	}
	interior.fadeMs = static_cast<uint16_t>(std::clamp(config["fade"].get_or(250), 0, 5000));
	interior.openSided = config["openSided"].get_or(false);
	if (sol::optional<int> ambient = config["ambient"]) {
		if (*ambient < 0 || *ambient > 15) {
			LogError("towns.addInterior: ambient must be 0 (fully lit) .. 15 (dark)");
			return false;
		}
		interior.ambientLight = static_cast<uint8_t>(*ambient);
	}
	if (sol::optional<sol::table> tint = config["tint"]) {
		const auto channel = [&](int i) { return static_cast<uint8_t>(std::clamp((*tint)[i].get_or(255), 0, 255)); };
		interior.tint = std::array<uint8_t, 3> { channel(1), channel(2), channel(3) };
	}
	std::vector<TownLight> lights;
	if (sol::optional<sol::table> list = config["lights"]) {
		for (const auto &kv : *list) {
			if (std::optional<TownLight> light = ParseTownLight(kv.second.as<sol::table>()))
				lights.push_back(*light);
		}
	}
	std::vector<TownDecoration> decorations;
	if (sol::optional<sol::table> list = config["decorations"]) {
		for (const auto &kv : *list) {
			if (std::optional<TownDecoration> decoration = ParseTownDecoration(kv.second.as<sol::table>()))
				decorations.push_back(std::move(*decoration));
		}
	}
	std::vector<TownQuestPiece> questPieces;
	if (sol::optional<sol::table> list = config["questPieces"]) {
		for (const auto &kv : *list) {
			if (std::optional<TownQuestPiece> qp = ParseTownQuestPiece(kv.second.as<sol::table>()))
				questPieces.push_back(*qp);
		}
	}
	if (sol::optional<sol::table> list = config["shelves"]) {
		for (const auto &kv : *list) {
			if (std::optional<TownShelf> shelf = ParseTownShelf(kv.second.as<sol::table>()))
				interior.shelves.push_back(std::move(*shelf));
		}
	}
	if (sol::optional<sol::table> list = config["ledgers"]) {
		for (const auto &kv : *list) {
			if (std::optional<TownLedger> ledger = ParseTownLedger(kv.second.as<sol::table>()))
				interior.ledgers.push_back(std::move(*ledger));
		}
	}
	if (sol::optional<sol::table> extLight = config["exteriorLightSquares"]) {
		for (const auto &kv : *extLight) {
			sol::table r = kv.second.as<sol::table>();
			sol::optional<int> x0 = r["x0"], y0 = r["y0"], x1 = r["x1"], y1 = r["y1"];
			if (!x0 || !y0 || !x1 || !y1 || *x0 > *x1 || *y0 > *y1 || !InDungeonBounds({ *x0, *y0 }) || !InDungeonBounds({ *x1, *y1 })) {
				LogError("towns.addInterior: exteriorLightSquares[] needs x0 <= x1, y0 <= y1 on the map");
				continue;
			}
			interior.exteriorLightSquares.push_back({ { *x0, *y0 }, { *x1, *y1 } });
		}
	}
	GetTownRegistry().AddInterior(static_cast<uint8_t>(townId), interior, lights, decorations, questPieces);
	return true;
}

bool LuaAddLight(int townId, const sol::table &config)
{
	if (townId < static_cast<int>(TristramTownId) || townId > MaxTownId) {
		LogError("towns.addLight: town id {} is out of range", townId);
		return false;
	}
	std::optional<TownLight> light = ParseTownLight(config);
	if (!light)
		return false;
	GetTownRegistry().AddLight(static_cast<uint8_t>(townId), *light);
	return true;
}

bool LuaAddDecoration(int townId, const sol::table &config)
{
	if (townId < static_cast<int>(TristramTownId) || townId > MaxTownId) {
		LogError("towns.addDecoration: town id {} is out of range", townId);
		return false;
	}
	std::optional<TownDecoration> decoration = ParseTownDecoration(config);
	if (!decoration)
		return false;
	GetTownRegistry().AddDecoration(static_cast<uint8_t>(townId), *decoration);
	return true;
}

std::optional<uint8_t> LuaGetCurrentTown()
{
	return GetTownRegistry().GetCurrentTown();
}

bool LuaHasTown(int townId)
{
	if (townId < static_cast<int>(TristramTownId) || townId > MaxTownId)
		return false;
	return GetTownRegistry().HasTown(static_cast<uint8_t>(townId));
}

} // namespace

sol::table LuaTownsModule(sol::state_view &lua)
{
	sol::table table = lua.create_table();

	LuaSetDocFn(table, "register", "(config: table) -> integer|nil",
	    "Registers a town from a config table. Returns its town id, or nil if townId is missing or out of range.\n"
	    "Required townId: integer 1..99. Registering the same townId again replaces that town. 0 is reserved for Tristram.\n"
	    "Optional name: display name. Defaults to \"Town\".\n"
	    "Optional assets: { dungeonCel, megaTile, min, specialCels, sol, palette, microTileLen } — paths for the tile gfx/palette.\n"
	    "  microTileLen: sub-tile count per mega-tile (16 for town.cel, 10 for L1/L2/L3/L6 CEL, 12 for L4). Default: 16.\n"
	    "  Omitted path keys keep the Tristram default. On load failure the engine falls back through Tristram's full path chain.\n"
	    "  Omitting palette uses levels\\towndata\\town.pal regardless of other assets.\n"
	    "  loadingScreen: path without extension to the town's loading screen: <path>.cel (640x480), <path>.pal,\n"
	    "  and optionally <path>w.clx for widescreen. Shown on new/loaded games in this town and on arriving in it.\n"
	    "  hdTileset: the HD pack's tileset name for this town's pillars (tile/<name>/...); default \"town\"/\"hftown\" with\n"
	    "  Tristram's pieces, else \"town<id>\".\n"
	    "Optional bounds: { min = { x, y }, max = { x, y } } — the squares the camera and automap keep to (default 10..84).\n"
	    "Optional sectors: array of { path, x, y } — .dun files placed with their top-left at square x, y.\n"
	    "Optional entries: array of { type, x, y, warpFrom?, fromTown? } — where a hero arrives: type \"main\" (new game,\n"
	    "  respawn), \"prev\" (up from dungeon level 1), \"twarpup\" (up a town warp; warpFrom = dungeon level),\n"
	    "  \"townswitch\" (from another town; fromTown = that town's id, omitted = from any town).\n"
	    "Optional triggers: array of tables with x, y, kind (\"nextlevel\", \"townwarp\" or \"town\") and an optional label.\n"
	    "For townwarp, set level (dungeon level) and warp (\"catacombs\", \"caves\", \"hell\", \"nest\", \"crypt\") for IsWarpOpen gating.\n"
	    "For town, set town (the destination town id): standing on the square takes the hero there.\n"
	    "Optional portals: up to eight { x, y } tables for town portal spell positions, one per player (defaults match\n"
	    "  Tristram); with fewer, the other players take the given spots in turn.\n"
	    "Optional automap: { path, x, y } — a .dun of automap tiles (as levels\\towndata\\automap.dun), placed at x, y.\n"
	    "Optional music: path of the town's music track (default: the stock town music).\n"
	    "Optional fillPiece, emptyPiece: the pieces (0-based .min entries) for squares outside the sectors (default 426) and\n"
	    "  for a sector's empty tiles (default 218); a town with its own tileset names a solid blank piece of its own.\n"
	    "Optional questPieces: array of { x, y, piece, quest }: once the quest (\"butcher\", \"skeletonking\", \"warlord\",\n"
	    "  \"lazarus\", \"diablo\", ... or a quest id) is done, square x, y gets that piece (0-based .min entry) when the town is built.\n"
	    "Optional ambient: 0 (fully lit) .. 15 (dark): the town is lit as a dungeon level, its light where no light reaches this.\n"
	    "  Without it the town is drawn fully lit (as Tristram) and lights are unused.\n"
	    "Optional tint: { r, g, b }, the colour of the town's light (firelight), given to its squares as they get darker.\n"
	    "Optional lights: array of { x, y, radius, intensity?, flicker?, quest?, color? }: radius 1..15 (the hero's is 10), intensity\n"
	    "  1..15 (15, the default: full light on its square), flicker \"none\", \"candle\" or \"fire\", quest: lit once that quest is\n"
	    "  done, color = { r, g, b }: its colour in the HD lights (default: by its flicker, firelight, candlelight or white).\n"
	    "Optional decorations: array of { x, y, sprite, width, delay?, offsetX?, offsetY?, lit?, patron? }: an animated CL2 (sprite =\n"
	    "  its path without .cl2, width = its frames' width) drawn on square x, y after its pillar, a frame every delay game ticks (2),\n"
	    "  offset from the pillar's bottom-left; lit = drawn through the square's light (default: fully lit, as a flame);\n"
	    "  patron = a hero class (\"warrior\", \"rogue\", \"sorcerer\", ...): drawn only while no player in the game plays that class.\n"
	    "Optional npcs: array of tables { role, x, y, name?, anim?, frames?, delay?, gossip? }.\n"
	    "  role selects the behavior: smith, healer, deadguy, tavern, storyteller, drunk, witch, barmaid, boy, cow, farmer, girl, cowfarmer.\n"
	    "  Omitted fields fall back to Tristram's data for that role. gossip is a list of speech ids such as \"TEXT_PEPIN2\".\n"
	    "  anim, frames, delay: the NPC's sprite in this town (a CEL path such as \"towners\\\\twnf\\\\twnflean\", its frame count and\n"
	    "  ticks per frame); also order: its frame sequence (0-based frames, as towners.tsv's animOrder). Also drawAfter = { x, y }: the\n"
	    "  sprite is drawn when that later square is drawn (at the NPC's own place), so it can overlap what stands there, e.g. arms on a\n"
	    "  counter; the sprite must leave out what that square hides.\n"
	    "  A renamed NPC is addressed by its name in menus (\"Talk to ...\"). Without npcs, the default Tristram NPCs are used.",
	    LuaRegisterTown);

	LuaSetDocFn(table, "travel", "(townId: integer)",
	    "Takes the local player to the town with this id (as a town trigger does; others stay where they are).",
	    LuaTravelToTown);

	LuaSetDocFn(table, "addTrigger", "(townId: integer, trigger: table) -> boolean",
	    "Adds a trigger (as in register's triggers) to a town, Tristram (0) included; kept when the town is registered again.",
	    LuaAddTrigger);

	LuaSetDocFn(table, "moveNpc", "(townId: integer, role: string, x: integer, y: integer) -> boolean",
	    "Moves the NPC of this role (as in register's npcs) in a town, Tristram (0) included, to square x, y.",
	    LuaMoveNpc);

	LuaSetDocFn(table, "removeNpc", "(townId: integer, role: string) -> boolean",
	    "Takes the NPC of this role out of a town, Tristram (0) included (e.g. to have it stand in another town).",
	    LuaRemoveNpc);

	LuaSetDocFn(table, "addEntry", "(townId: integer, entry: table) -> boolean",
	    "Adds an entry point (as in register's entries) to a town, Tristram (0) included; kept when the town is registered again.",
	    LuaAddEntry);

	LuaSetDocFn(table, "setNpc", "(townId: integer, npc: table) -> boolean",
	    "Moves the NPC of npc.role in a town, Tristram (0) included, to npc.x, npc.y, with the optional fields of register's npcs\n"
	    "(name, anim, frames, delay, order, drawAfter, gossip, walk): e.g. Ogden leaning on the bar of a tavern built into Tristram;\n"
	    "walk = { anim, frames, delay, path = { {x, y}, ... }, pauses = { {x, y, ticks, anim?, frames?, delay?, order?, offsetX?, offsetY?}, ... } } has it walk a round (cosmetic, local).\n"
	    "Kept when the town is registered again. In Tristram not in a Hellfire game (its map has no such building).",
	    LuaSetNpc);

	LuaSetDocFn(table, "setAssets", "(townId: integer, assets: table) -> boolean",
	    "Replaces a registered town's tileset (register's assets keys; omitted keys keep the town's): for Tristram, a tileset\n"
	    "made of Tristram's own pieces with new ones after them (pieces 0..1257 must stay as they are). Name hdTileset \"town\"\n"
	    "so the HD pack's Tristram art stays in use. Kept when the town is registered again; not in a Hellfire game.",
	    LuaSetAssets);

	LuaSetDocFn(table, "addSector", "(townId: integer, sector: table) -> boolean",
	    "Places a .dun { path, x, y } over a town's own sectors (Tristram included): its megatiles replace the squares it covers\n"
	    "(an empty tile, 0, gets the town's emptyPiece). Kept when the town is registered again; in Tristram not in a Hellfire game.",
	    LuaAddSector);

	LuaSetDocFn(table, "addWalls", "(townId: integer, walls: table) -> boolean",
	    "Adds walls on the grid lines between squares (a building drawn with thin walls on its squares' edges): each entry is a\n"
	    "segment { x0, y0, x1, y1 } or a polyline { path = { { x, y }, ... } } of grid vertices (vertex x, y = the top-left corner\n"
	    "of square x, y), horizontal or vertical. Nobody steps across a wall, nor diagonally past a corner it touches; a door is a\n"
	    "gap. Kept when the town is registered again; in Tristram not in a Hellfire game.",
	    LuaAddWalls);

	LuaSetDocFn(table, "setSolidity", "(townId: integer, solidity: table) -> boolean",
	    "Sets squares' solidity over their pieces' { x, y, rows = { \"..#+\", ... } }, one character a square from x, y on:\n"
	    "'#' solid and blocks light and missiles, '+' solid only (low things seen and shot over), '.' open, ' ' as the piece\n"
	    "says. Applied in call order after the sectors. Kept when the town is registered again; in Tristram not in a Hellfire game.",
	    LuaSetSolidity);

	LuaSetDocFn(table, "setAutomap", "(townId: integer, automap: table) -> boolean",
	    "Replaces a town's automap .dun { path, x, y } (as register's automap). Kept; in Tristram not in a Hellfire game.",
	    LuaSetAutomap);

	LuaSetDocFn(table, "addInterior", "(townId: integer, interior: table) -> boolean",
	    "Adds a building's inside to a town (Tristram included): its squares are part of the town's map for every player, under a\n"
	    "roof each player's own view takes away while that player's hero is inside (render only: nothing is saved or sent).\n"
	    "squares: array of { x0, y0, x1, y1 } (inclusive) - the inside. roof: { path, x, y } - a .dun of the town's megatiles\n"
	    "giving each square its closed building piece (seen from outside, drawn fully lit). fade: milliseconds the roof takes to\n"
	    "open or close (250). From outside, nothing standing on the squares is drawn or can be clicked (players, NPCs, items).\n"
	    "ambient: 0..15, the inside's own light where no light reaches (the town around stays as it is); tint = { r, g, b }: the\n"
	    "colour of its light, given to its squares as they get darker (firelight); lights, decorations, questPieces: as register's,\n"
	    "added to the town's; shelves: array of { category, squares = { { x, y }, ... }, offsetY?, spread? (0..1, scales the slot offsets) } displaying live shop\n"
	    "items (sword, axe, mace, bow, shield, helm, armor, premium, healing, rejuv, elixir, scroll). Kept when the town is registered again; in Tristram not in a Hellfire game.",
	    LuaAddInterior);

	LuaSetDocFn(table, "addLight", "(townId: integer, light: table) -> boolean",
	    "Adds a light { x, y, radius?, intensity?, flicker?, quest?, color?, exterior? } to a town (not in Hellfire).",
	    LuaAddLight);

	LuaSetDocFn(table, "addDecoration", "(townId: integer, decoration: table) -> boolean",
	    "Adds a decoration { x, y, sprite, width, delay?, offsetX?, offsetY?, lit?, patron?, quest?, hideWhenRoofOpen? } to a town (not in Hellfire).",
	    LuaAddDecoration);

	LuaSetDocFn(table, "current", "() -> integer|nil",
	    "Returns the current town id, or nil if none is set.",
	    LuaGetCurrentTown);

	LuaSetDocFn(table, "exists", "(townId: integer) -> boolean",
	    "Checks if this town id is registered.",
	    LuaHasTown);

	return table;
}

} // namespace devilution
