#include "levels/town_data.h"

#include <algorithm>

#include "utils/log.hpp"

namespace devilution {

namespace {

TownRegistry g_townRegistry;

/** @brief Spawn used when no TownEntryPoint matches (matches legacy hard-coded default). */
constexpr Point DefaultTownEntryPoint = { 75, 68 };

} // namespace

TownRegistry &GetTownRegistry()
{
	return g_townRegistry;
}

const TownConfig *GetCurrentTownConfig()
{
	const TownRegistry &registry = GetTownRegistry();
	const std::optional<uint8_t> townId = registry.GetCurrentTown();
	if (townId.has_value() && registry.HasTown(*townId))
		return &registry.GetTown(*townId);
	return nullptr;
}

const TownConfig &GetActiveTownConfigForTileLoad()
{
	const TownConfig *config = GetCurrentTownConfig();
	if (config != nullptr)
		return *config;
	return GetTownRegistry().GetTown(TristramTownId);
}

void TownRegistry::RegisterTown(const TownConfig &config)
{
	const auto existing = towns.find(config.townId);
	if (existing != towns.end() && config.townId != TristramTownId)
		LogWarn("RegisterTown: overwriting town {} ({})", config.townId, existing->second.name);
	TownConfig &town = towns.insert_or_assign(config.townId, config).first->second;
	const auto added = additions.find(config.townId);
	if (added != additions.end()) {
		town.triggers.insert(town.triggers.end(), added->second.triggers.begin(), added->second.triggers.end());
		town.entries.insert(town.entries.end(), added->second.entries.begin(), added->second.entries.end());
	}
	LogVerbose("Registered town {} ({})", config.townId, config.name);
}

void TownRegistry::AddTrigger(uint8_t townId, const TownTrigger &trigger)
{
	additions[townId].triggers.push_back(trigger);
	const auto town = towns.find(townId);
	if (town != towns.end())
		town->second.triggers.push_back(trigger);
}

void TownRegistry::AddEntry(uint8_t townId, const TownEntryPoint &entry)
{
	additions[townId].entries.push_back(entry);
	const auto town = towns.find(townId);
	if (town != towns.end())
		town->second.entries.push_back(entry);
}

void TownRegistry::PlaceNpc(uint8_t townId, std::string_view role, std::optional<Point> position)
{
	additions[townId].npcPlacements.push_back({ std::string(role), position });
}

const std::vector<TownNpcPlacement> &TownRegistry::GetNpcPlacements(uint8_t townId) const
{
	static const std::vector<TownNpcPlacement> None;
	const auto it = additions.find(townId);
	return it != additions.end() ? it->second.npcPlacements : None;
}

void TownRegistry::ResetModTowns()
{
	additions.clear();
	for (auto it = towns.begin(); it != towns.end();) {
		if (it->first == TristramTownId)
			++it;
		else
			it = towns.erase(it);
	}
	if (currentTownId.has_value() && !towns.contains(*currentTownId))
		currentTownId = TristramTownId;
	if (towns.contains(TristramTownId))
		InitializeTristram();
}

const TownConfig &TownRegistry::GetTown(uint8_t townId) const
{
	return towns.at(townId);
}

TownConfig &TownRegistry::GetTown(uint8_t townId)
{
	return towns.at(townId);
}

std::vector<uint8_t> TownRegistry::GetTownIds() const
{
	std::vector<uint8_t> ids;
	ids.reserve(towns.size());
	for (const auto &[id, config] : towns)
		ids.push_back(id);
	std::sort(ids.begin(), ids.end());
	return ids;
}

bool TownRegistry::HasTown(uint8_t townId) const
{
	return towns.contains(townId);
}

void TownRegistry::SetCurrentTown(uint8_t townId)
{
	currentTownId = townId;
}

const std::optional<uint8_t> &TownRegistry::GetCurrentTown() const
{
	return currentTownId;
}

uint8_t GetCurrentTownId()
{
	return GetTownRegistry().GetCurrentTown().value_or(TristramTownId);
}

std::string_view GetTownName(uint8_t townId)
{
	const TownRegistry &registry = GetTownRegistry();
	if (registry.HasTown(townId))
		return registry.GetTown(townId).name;
	return "Tristram";
}

Point GetPortalTownPosition(size_t portalIndex)
{
	if (portalIndex >= NumTownPortalSlots)
		return DefaultTristramPortalPositions[0];
	const TownConfig *config = GetCurrentTownConfig();
	if (config != nullptr)
		return config->portalPositions[portalIndex];
	return DefaultTristramPortalPositions[portalIndex];
}

Point TownConfig::GetEntryPoint(lvl_entry entry, int warpFrom) const
{
	if (entry == ENTRY_TWARPUP || entry == ENTRY_TOWNSWITCH) {
		// Match both entry type and source (dungeon level, or the town travelled from)
		for (const auto &ep : entries) {
			if (ep.entryType == entry && ep.warpFromLevel == warpFrom) {
				return ep.viewPosition;
			}
		}
		if (entry == ENTRY_TOWNSWITCH) {
			for (const auto &ep : entries) {
				if (ep.entryType == entry && ep.warpFromLevel == -1)
					return ep.viewPosition;
			}
		}
	} else {
		// For other entry types, just match the type
		for (const auto &ep : entries) {
			if (ep.entryType == entry) {
				return ep.viewPosition;
			}
		}
	}

	// The town's main entry, else the legacy default
	for (const auto &ep : entries) {
		if (ep.entryType == ENTRY_MAIN)
			return ep.viewPosition;
	}
	return DefaultTownEntryPoint;
}

void InitializeTristram()
{
	TownConfig tristram;
	tristram.name = "Tristram";
	tristram.townId = TristramTownId;
	tristram.sectors = {
		{ "levels\\towndata\\sector1s.dun", 46, 46 },
		{ "levels\\towndata\\sector2s.dun", 46, 0 },
		{ "levels\\towndata\\sector3s.dun", 0, 46 },
		{ "levels\\towndata\\sector4s.dun", 0, 0 },
	};
	// Spawn positions (view): one tile stepped from matching town triggers / stairs.
	tristram.entries = {
		{ ENTRY_MAIN, { 75, 68 }, -1 },
		{ ENTRY_PREV, { 25, 31 }, -1 },
		{ ENTRY_TWARPUP, { 49, 22 }, 5 },
		{ ENTRY_TWARPUP, { 18, 69 }, 9 },
		{ ENTRY_TWARPUP, { 41, 81 }, 13 },
		{ ENTRY_TWARPUP, { 36, 25 }, 21 },
		{ ENTRY_TWARPUP, { 79, 62 }, 17 },
		{ ENTRY_TOWNSWITCH, { 75, 68 }, -1 },
	};
	tristram.triggers = {
		// Cathedral stairs (down to dungeon level 1)
		{ { 25, 29 }, WM_DIABNEXTLVL, 0, std::nullopt, {} },
		// Town warp portals (active only when the respective warp is open)
		{ { 49, 21 }, WM_DIABTOWNWARP, 5, DTYPE_CATACOMBS, {} },
		{ { 17, 69 }, WM_DIABTOWNWARP, 9, DTYPE_CAVES, {} },
		{ { 41, 80 }, WM_DIABTOWNWARP, 13, DTYPE_HELL, {} },
		{ { 80, 62 }, WM_DIABTOWNWARP, 17, DTYPE_NEST, {} },
		{ { 36, 24 }, WM_DIABTOWNWARP, 21, DTYPE_CRYPT, {} },
	};
	tristram.automapPath = "levels\\towndata\\automap.dun";
	TownRegistry &registry = GetTownRegistry();
	registry.RegisterTown(tristram);
	const std::optional<uint8_t> current = registry.GetCurrentTown();
	if (!current.has_value() || !registry.HasTown(*current))
		registry.SetCurrentTown(TristramTownId);
}

} // namespace devilution
