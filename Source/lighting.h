/**
 * @file lighting.h
 *
 * Interface of light and vision.
 */
#pragma once

#include <array>
#include <cstdint>
#include <expected>

#include "automap.h"
#include "engine/displacement.hpp"
#include "engine/light_tables.hpp"
#include "engine/lighting_defs.hpp"
#include "engine/point.hpp"
#include "engine/world_tile.hpp"
#include "utils/attributes.h"

namespace devilution {

struct LightPosition {
	WorldTilePosition tile;
	/** Pixel offset from tile. */
	DisplacementOf<int8_t> offset;
	/** Previous position. */
	WorldTilePosition old;
};

struct Light {
	LightPosition position;
	uint8_t radius;
	uint8_t oldRadius;
	bool isInvalid;
	bool hasChanged;
	/** How bright the light is, 1..LightsMax (LightsMax: as bright as the game's lights; a dimmer light lifts every level it reaches toward dark). */
	uint8_t intensity;
	/** A light fixed in a town's room (AddFixtureLight): it lights from a solid square too (a candle on a table, a fire in a hearth). */
	bool fixture;
};

extern Light VisionList[MAXVISION];
extern std::array<bool, MAXVISION> VisionActive;
extern Light Lights[MAXLIGHTS];
extern std::array<uint8_t, MAXLIGHTS> ActiveLights;
extern int ActiveLightCount;
extern std::array<uint8_t, 256> InfravisionTable;
extern std::array<uint8_t, 256> StoneTable;
extern std::array<uint8_t, 256> PauseTable;
#ifdef _DEBUG
extern bool DisableLighting;
#endif
extern bool UpdateLighting;

void DoUnLight(Point position, uint8_t radius);
/** ``intensity`` (1..LightsMax) dims the light: level v becomes LightsMax - (LightsMax - v) * intensity / LightsMax; LightsMax leaves it as it was. */
void DoLighting(Point position, uint8_t radius, DisplacementOf<int8_t> offset, uint8_t intensity = LightsMax);
void DoUnVision(Point position, uint8_t radius);
void DoVision(Point position, uint8_t radius, MapExplorationType doAutomap, bool visible);
std::expected<void, std::string> LoadTrns();
#ifdef _DEBUG
void ToggleLighting();
#endif
void InitLighting();
int AddLight(Point position, uint8_t radius);
/** A town's placed light (TownConfig::lights): as AddLight, of the given intensity, and lighting from a solid square too (Light::fixture). */
int AddFixtureLight(Point position, uint8_t radius, uint8_t intensity);
/** Changes a light's radius and intensity (a flickering flame), as ChangeLightRadius does its radius. */
void ChangeLightRadiusAndIntensity(int i, uint8_t radius, uint8_t intensity);
void AddUnLight(int i);
void ChangeLightRadius(int i, uint8_t radius);
void ChangeLightXY(int i, Point position);
void ChangeLightOffset(int i, DisplacementOf<int8_t> offset);
void ChangeLight(int i, Point position, uint8_t radius);
void ProcessLightList();
void SavePreLighting();
void ActivateVision(Point position, int r, size_t id);
void ChangeVisionRadius(size_t id, int r);
void ChangeVisionXY(size_t id, Point position);
void ProcessVisionList();
void lighting_color_cycling();

constexpr int MaxCrawlRadius = 18;

} // namespace devilution
