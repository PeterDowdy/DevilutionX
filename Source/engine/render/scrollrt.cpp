/**
 * @file scrollrt.cpp
 *
 * Implementation of functionality for rendering the dungeons, monsters and calling other render routines.
 */
#include "engine/render/scrollrt.h"

#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>

#ifdef USE_SDL3
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_rect.h>
#include <SDL3/SDL_timer.h>
#else
#include <SDL.h>
#endif

#include <ankerl/unordered_dense.h>

#include "DiabloUI/ui_flags.hpp"
#include "automap.h"
#include "controls/control_mode.hpp"
#include "controls/plrctrls.h"
#include "cursor.h"
#include "dead.h"
#include "diablo_msg.hpp"
#include "doom.h"
#include "engine/backbuffer_state.hpp"
#include "engine/displacement.hpp"
#include "engine/dx.h"
#include "engine/palette.h"
#include "engine/player_colors.hpp"
#include "engine/point.hpp"
#include "engine/render/clx_render.hpp"
#include "engine/render/dun_render.hpp"
#include "engine/render/hd.hpp"
#include "engine/render/hd_perf.hpp"
#include "engine/render/light_render.hpp"
#include "engine/render/primitive_render.hpp"
#include "engine/render/text_render.hpp"
#include "engine/trn.hpp"
#include "engine/world_tile.hpp"
#include "game_mode.hpp"
#include "gmenu.h"
#include "headless_mode.hpp"
#include "help.h"
#include "init.hpp"
#include "inv.h"
#include "levels/dun_tile.hpp"
#include "levels/gendung.h"
#include "levels/tile_properties.hpp"
#include "levels/town.h"
#include "lighting.h"
#include "lua/lua_event.hpp"
#include "minitext.h"
#include "missiles.h"
#include "nthread.h"
#include "options.h"
#include "panels/charpanel.hpp"
#include "panels/console.hpp"
#include "panels/partypanel.hpp"
#include "panels/quest_log.hpp"
#include "panels/spell_list.hpp"
#include "plrmsg.h"
#include "qol/chatlog.h"
#include "qol/floatingnumbers.h"
#include "qol/itemlabels.h"
#include "qol/monhealthbar.h"
#include "qol/stash.h"
#include "qol/visual_store.h"
#include "qol/xpbar.h"
#include "score/score.h"
#include "stores.h"
#include "towners.h"
#include "utils/attributes.h"
#include "utils/display.h"
#include "utils/format.hpp"
#include "utils/format_int.hpp"
#include "utils/is_of.hpp"
#include "utils/language.h"
#include "utils/log.hpp"
#include "utils/palette_blending.hpp"
#include "utils/sdl_compat.h"
#include "utils/sdl_thread.h"
#include "utils/str_cat.hpp"
#include "utils/timer.hpp"

#ifndef USE_SDL1
#include "controls/touch/renderers.h"
#endif

#ifdef _DEBUG
#include "debug.h"
#endif

#ifdef DUN_RENDER_STATS
#include "utils/format_int.hpp"
#endif

namespace devilution {

enum OutlineColors : uint8_t {
	OutlineColorsPlayer1 = (PAL16_ORANGE + 7),
	OutlineColorsPlayer2 = (PAL16_YELLOW + 7),
	OutlineColorsPlayer3 = (PAL16_RED + 7),
	OutlineColorsPlayer4 = (PAL16_BLUE + 7),
	OutlineColorsObject = (PAL16_YELLOW + 2),
	OutlineColorsTowner = (PAL16_BEIGE + 6),
	OutlineColorsMonster = (PAL16_RED + 9),
};

bool AutoMapShowItems;
bool ZoomView = false;

// DevilutionX extension.
extern void DrawControllerModifierHints(const Surface &out);

bool frameflag;

namespace {

constexpr auto RightFrameDisplacement = Displacement { DunFrameWidth, 0 };

[[nodiscard]] DVL_ALWAYS_INLINE bool IsFloor(Point tilePosition)
{
	return !TileHasAny(tilePosition, TileProperties::Solid | TileProperties::BlockMissile);
}

[[nodiscard]] DVL_ALWAYS_INLINE bool IsWall(Point tilePosition)
{
	return !IsFloor(tilePosition) || dSpecial[tilePosition.x][tilePosition.y] != 0;
}

/**
 * The light each square is drawn with: dLight, except that a town interior's squares under their closed roof are lit as the street (the roof
 * is outside); see TownInterior. Set by DrawGame.
 */
const uint8_t (*RenderLights)[MAXDUNY] = dLight;
uint8_t RoofLights[MAXDUNX][MAXDUNY];

/** The light of the squares as drawn now (RenderLights): dLight, or a copy with the closed interiors' squares fully lit. */
void PrepareRenderLights()
{
	RenderLights = dLight;
	if (!HasTownInteriors())
		return;
	memcpy(RoofLights, dLight, sizeof(RoofLights));
	for (int x = 0; x < MAXDUNX; x++) {
		for (int y = 0; y < MAXDUNY; y++) {
			if (IsHiddenByTownRoof({ x, y }) && TownRoofPieceAt({ x, y }).has_value())
				RoofLights[x][y] = 0;
		}
	}
	RenderLights = RoofLights;
}

/**
 * @brief Contains all Missile at rendering position
 */
ankerl::unordered_dense::map<WorldTilePosition, std::vector<Missile *>> MissilesAtRenderingTile;

/**
 * @brief Could the missile (at the next game tick) collide? This method is a simplified version of CheckMissileCol (for example without random).
 */
bool CouldMissileCollide(Point tile, bool checkPlayerAndMonster)
{
	if (!InDungeonBounds(tile))
		return true;
	if (checkPlayerAndMonster) {
		if (dMonster[tile.x][tile.y] > 0)
			return true;
		if (dPlayer[tile.x][tile.y] > 0)
			return true;
	}

	return IsMissileBlockedByTile(tile);
}

void UpdateMissilePositionForRendering(Missile &m, int progress)
{
	DisplacementOf<int64_t> velocity = m.position.velocity;
	velocity *= progress;
	velocity /= AnimationInfo::baseValueFraction;
	const Displacement pixelsTravelled = (m.position.traveled + Displacement { static_cast<int>(velocity.deltaX), static_cast<int>(velocity.deltaY) }) >> 16;
	const Displacement tileOffset = pixelsTravelled.screenToMissile();

	// calculate the future missile position
	m.position.tileForRendering = m.position.start + tileOffset;
	m.position.offsetForRendering = pixelsTravelled + tileOffset.worldToScreen();
}

void UpdateMissileRendererData(Missile &m)
{
	m.position.tileForRendering = m.position.tile;
	m.position.offsetForRendering = m.position.offset;

	const MissileMovementDistribution missileMovement = GetMissileData(m._mitype).movementDistribution;
	// don't calculate missile position if they don't move
	if (missileMovement == MissileMovementDistribution::Disabled || m.position.velocity == Displacement {})
		return;

	int progress = ProgressToNextGameTick;
	UpdateMissilePositionForRendering(m, progress);

	// In some cases this calculated position is invalid.
	// For example a missile shouldn't move inside a wall.
	// In this case the game logic don't advance the missile position and removes the missile or shows an explosion animation at the old position.
	// For the animation distribution logic this means we are not allowed to move to a tile where the missile could collide, because this could be a invalid position.

	// If we are still at the current tile, this tile was already checked and is a valid tile
	if (m.position.tileForRendering == m.position.tile)
		return;

	// If no collision can happen at the new tile we can advance
	if (!CouldMissileCollide(m.position.tileForRendering, missileMovement == MissileMovementDistribution::Blockable))
		return;

	// The new tile could be invalid, so don't advance to it.
	// We search the last offset that is in the old (valid) tile.
	// Implementation note: If someone knows the correct math to calculate this without the loop, I would really appreciate it.
	while (m.position.tile != m.position.tileForRendering) {
		progress -= 1;

		if (progress <= 0) {
			m.position.tileForRendering = m.position.tile;
			m.position.offsetForRendering = m.position.offset;
			return;
		}

		UpdateMissilePositionForRendering(m, progress);
	}
}

void UpdateMissilesRendererData()
{
	MissilesAtRenderingTile.clear();

	for (auto &m : Missiles) {
		UpdateMissileRendererData(m);
		MissilesAtRenderingTile[m.position.tileForRendering].push_back(&m);
	}
}

uint32_t lastFpsUpdateInMs;

Rectangle PrevCursorRect;

void BlitCursor(uint8_t *dst, uint32_t dstPitch, uint8_t *src, uint32_t srcPitch, uint32_t srcWidth, uint32_t srcHeight)
{
	for (std::uint32_t i = 0; i < srcHeight; ++i, src += srcPitch, dst += dstPitch) {
		memcpy(dst, src, srcWidth);
	}
}

/**
 * @brief Remove the cursor from the buffer
 */
void UndrawCursor(const Surface &out)
{
	DrawnCursor &cursor = GetDrawnCursor();
	BlitCursor(&out[cursor.rect.position], out.pitch(), cursor.behindBuffer, cursor.rect.size.width, cursor.rect.size.width, cursor.rect.size.height);
	PrevCursorRect = cursor.rect;
}

bool ShouldShowCursor()
{
	if (ControlMode == ControlTypes::KeyboardAndMouse)
		return true;
	if (pcurs == CURSOR_TELEPORT)
		return true;
	if (invflag)
		return true;
	if (CharFlag && MyPlayer->_pStatPts > 0)
		return true;

	return false;
}

/**
 * @brief Blit CL2 sprite, and apply lighting, to the given buffer at the given coordinates
 * @param out Output buffer
 * @param position Target buffer coordinate
 * @param clx CLX frame
 */
inline void ClxDrawLight(const Surface &out, Point position, ClxSprite clx, int lightTableIndex)
{
	if (lightTableIndex != 0) {
		ClxDrawTRN(out, position, clx, LightTables[lightTableIndex].data());
	} else {
		ClxDraw(out, position, clx);
	}
}

/**
 * @brief Blit CL2 sprite, and apply lighting and transparency blending, to the given buffer at the given coordinates
 * @param out Output buffer
 * @param position Target buffer coordinate
 * @param clx CLX frame
 */
inline void ClxDrawLightBlended(const Surface &out, Point position, ClxSprite clx, int lightTableIndex)
{
	if (lightTableIndex != 0) {
		ClxDrawBlendedTRN(out, position, clx, LightTables[lightTableIndex].data());
	} else {
		ClxDrawBlended(out, position, clx);
	}
}

/**
 * @brief Save the content behind the cursor to a temporary buffer, then draw the cursor.
 */
void DrawCursor(const Surface &out)
{
	DrawnCursor &cursor = GetDrawnCursor();
	if (pcurs <= CURSOR_NONE || !ShouldShowCursor()) {
		cursor.rect.size = { 0, 0 };
		return;
	}

	const Size cursSize = GetInvItemSize(pcurs);
	if (cursSize.width == 0 || cursSize.height == 0) {
		cursor.rect.size = { 0, 0 };
		return;
	}

	constexpr auto Clip = [](int &pos, int &length, int posEnd) {
		if (pos + length <= 0 || pos >= posEnd) {
			pos = 0;
			length = 0;
		} else if (pos < 0) {
			length += pos;
			pos = 0;
		} else if (pos + length > posEnd) {
			length = posEnd - pos;
		}
	};

	// Copy the buffer before the item cursor and its 1px outline are drawn to a temporary buffer.
	const int outlineWidth = !MyPlayer->HoldItem.isEmpty() ? 1 : 0;
	const Displacement offset = !MyPlayer->HoldItem.isEmpty() ? Displacement { cursSize / 2 } : Displacement { 0 };
	const Point cursPosition = MousePosition - offset;

	Rectangle &rect = cursor.rect;
	rect.position.x = cursPosition.x - outlineWidth;
	rect.size.width = cursSize.width + 2 * outlineWidth;
	Clip(rect.position.x, rect.size.width, out.w());

	rect.position.y = cursPosition.y - outlineWidth;
	rect.size.height = cursSize.height + 2 * outlineWidth;
	Clip(rect.position.y, rect.size.height, out.h());

	if (rect.size.width == 0 || rect.size.height == 0)
		return;

	BlitCursor(cursor.behindBuffer, rect.size.width, &out[rect.position], out.pitch(), rect.size.width, rect.size.height);
	DrawSoftwareCursor(out, cursPosition + Displacement { 0, cursSize.height - 1 }, pcurs);
}

/**
 * @brief Render a missile sprite
 * @param out Output buffer
 * @param missile Pointer to Missile struct
 * @param targetBufferPosition Output buffer coordinate
 * @param pre Is the sprite in the background
 */
void DrawMissilePrivate(const Surface &out, const Missile &missile, Point targetBufferPosition, bool pre, int lightTableIndex)
{
	if (missile._miPreFlag != pre || !missile._miDrawFlag)
		return;

	const Point missileRenderPosition { targetBufferPosition + missile.position.offsetForRendering - Displacement { missile._miAnimWidth2, 0 } };
	const ClxSprite sprite = (*missile._miAnimData)[missile._miAnimFrame - 1];
	if (missile._miUniqTrans != 0) {
		ClxDrawTRN(out, missileRenderPosition, sprite, Monsters[missile._misource].uniqueMonsterTRN.get());
	} else if (missile._miLightFlag) {
		ClxDrawLight(out, missileRenderPosition, sprite, lightTableIndex);
	} else {
		ClxDraw(out, missileRenderPosition, sprite);
	}
}

/**
 * @brief Render a missile sprites for a given tile
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 * @param pre Is the sprite in the background
 */
void DrawMissile(const Surface &out, WorldTilePosition tilePosition, Point targetBufferPosition, bool pre, int lightTableIndex)
{
	const auto it = MissilesAtRenderingTile.find(tilePosition);
	if (it == MissilesAtRenderingTile.end()) return;
	for (Missile *missile : it->second) {
		DrawMissilePrivate(out, *missile, targetBufferPosition, pre, lightTableIndex);
	}
}

/**
 * @brief Render a monster sprite
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 * @param monster Monster reference
 */
void DrawMonster(const Surface &out, Point tilePosition, Point targetBufferPosition, const Monster &monster, int lightTableIndex)
{
	if (!monster.animInfo.sprites) {
		Log("Draw Monster \"{}\": NULL Cel Buffer", monster.name());
		return;
	}

	const ClxSprite sprite = monster.animInfo.currentSprite();
	const hd::MonsterLook look(monster.rndItemSeed, monster.isUnique()); // its HD look (a hash of its item seed; uniques keep their own)

	if (!IsTileLit(tilePosition)) {
		ClxDrawTRN(out, targetBufferPosition, sprite, GetInfravisionTRN());
		return;
	}
	uint8_t *trn = nullptr;
	if (monster.isUnique())
		trn = monster.uniqueMonsterTRN.get();
	if (monster.mode == MonsterMode::Petrified)
		trn = GetStoneTRN();
	if (MyPlayer->_pInfraFlag && lightTableIndex > 8)
		trn = GetInfravisionTRN();
	if (trn != nullptr)
		ClxDrawTRN(out, targetBufferPosition, sprite, trn);
	else
		ClxDrawLight(out, targetBufferPosition, sprite, lightTableIndex);
}

/**
 * @brief Helper for rendering a specific player icon (Mana Shield or Reflect)
 */
void DrawPlayerIconHelper(const Surface &out, MissileGraphicID missileGraphicId, Point position, const Player &player, bool infraVision, int lightTableIndex)
{
	const bool lighting = &player != MyPlayer;

	if (player.isWalking())
		position += GetOffsetForWalking(player.AnimInfo, player._pdir);

	position.x -= GetMissileSpriteData(missileGraphicId).animWidth2;

	const ClxSprite sprite = (*GetMissileSpriteData(missileGraphicId).sprites).list()[0];

	if (!lighting) {
		ClxDraw(out, position, sprite);
		return;
	}

	if (infraVision) {
		ClxDrawTRN(out, position, sprite, GetInfravisionTRN());
		return;
	}

	ClxDrawLight(out, position, sprite, lightTableIndex);
}

/**
 * @brief Helper for rendering player icons (Mana Shield and Reflect)
 * @param out Output buffer
 * @param player Player reference
 * @param position Output buffer coordinates
 * @param infraVision Should infravision be applied
 */
void DrawPlayerIcons(const Surface &out, const Player &player, Point position, bool infraVision, int lightTableIndex)
{
	if (player.pManaShield)
		DrawPlayerIconHelper(out, MissileGraphicID::ManaShield, position, player, infraVision, lightTableIndex);
	if (player.wReflections > 0)
		DrawPlayerIconHelper(out, MissileGraphicID::Reflect, position + Displacement { 0, 16 }, player, infraVision, lightTableIndex);
}

uint8_t GetPlayerOutlineColor(int id)
{
	static_assert(PlayerOutlineColors[0] == OutlineColorsPlayer1 && PlayerOutlineColors[3] == OutlineColorsPlayer4);
	if (id < 0 || id >= static_cast<int>(PlayerOutlineColors.size()))
		return OutlineColorsPlayer1;

	return PlayerOutlineColors[id];
}

/**
 * Whether ``player`` plays a cast animation now, and if so which (``kind``) and how strongly its light shines (``envelope``, hd::CastEnvelope:
 * up to the frame the spell is released, down to the animation's end). Read for the HD lights alone: the game's state is left as it is.
 */
bool HdCastOf(const Player &player, hd::CastKind &kind, float &envelope)
{
	if (player._pmode != PM_SPELL || player.AnimInfo.numberOfFrames <= 0) return false;
	switch (player.getGraphic()) {
	case player_graphic::Fire:
		kind = hd::CastKind::Fire;
		break;
	case player_graphic::Lightning:
		kind = hd::CastKind::Lightning;
		break;
	case player_graphic::Magic:
		kind = hd::CastKind::Magic;
		break;
	default:
		return false;
	}
	const float progress = static_cast<float>(player.AnimInfo.getAnimationProgress()) / AnimationInfo::baseValueFraction;
	const float release = (static_cast<float>(player._pSFNum) + 0.5f) / static_cast<float>(player.AnimInfo.numberOfFrames);
	envelope = hd::CastEnvelope(progress, release);
	return envelope > 0.0f;
}

/** The id of the HD light of ``player``'s cast (hd::CastLight), which its glow (hd::CastGlowOf) names. */
uint32_t HdCastLightId(const Player &player)
{
	return 0x6000U + static_cast<uint32_t>(player.getId());
}

/**
 * @brief Render a player sprite
 * @param out Output buffer
 * @param player Player reference
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 */
void DrawPlayer(const Surface &out, const Player &player, Point tilePosition, Point targetBufferPosition, int lightTableIndex)
{
	if (!IsTileLit(tilePosition) && !MyPlayer->_pInfraFlag && !MyPlayer->isOnArenaLevel() && leveltype != DTYPE_TOWN) {
		return;
	}

	const ClxSprite sprite = player.currentSprite();
	const Point spriteBufferPosition = targetBufferPosition + player.getRenderingOffset(sprite);
	const hd::HeldItem held = HdHeldItem(player); // the art of the weapon the hero holds, where the HD pack has it
	const Displacement walkOff = player.isWalking() ? GetOffsetForWalking(player.AnimInfo, player._pdir) : Displacement {};
	const float footWx = static_cast<float>(tilePosition.x) + 0.5f + static_cast<float>(walkOff.deltaX) / 64.0f + static_cast<float>(walkOff.deltaY) / 32.0f;
	const float footWy = static_cast<float>(tilePosition.y) + 0.5f - static_cast<float>(walkOff.deltaX) / 64.0f + static_cast<float>(walkOff.deltaY) / 32.0f;
	const hd::ShadowCasterScope hdCaster(footWx, footWy, targetBufferPosition.x + walkOff.deltaX + TILE_WIDTH / 2, targetBufferPosition.y + walkOff.deltaY - TILE_HEIGHT / 2);
	hd::CastKind castKind = hd::CastKind::Magic;
	float castEnvelope = 0.0f;
	const hd::CastGlowScope hdCastGlow(HdCastOf(player, castKind, castEnvelope) ? hd::CastGlowOf(castKind, castEnvelope, HdCastLightId(player)) : hd::CastGlow {});

	const bool wantOutline = &player == PlayerUnderCursor;
	const uint8_t outlineColor = wantOutline ? GetPlayerOutlineColor(player.getId()) : 0;
	hd::OutlineScope hdOutline(out, sprite, wantOutline, outlineColor, /*skipShadow=*/true);
	if (wantOutline && !hdOutline.active())
		ClxDrawOutlineSkipColorZero(out, outlineColor, spriteBufferPosition, sprite);

	if (&player == MyPlayer && IsNoneOf(leveltype, DTYPE_NEST, DTYPE_CRYPT)) {
		ClxDraw(out, spriteBufferPosition, sprite);
		hdOutline.finish();
		DrawPlayerIcons(out, player, targetBufferPosition, /*infraVision=*/false, lightTableIndex);
		return;
	}

	if (!IsTileLit(tilePosition) || ((MyPlayer->_pInfraFlag || MyPlayer->isOnArenaLevel()) && lightTableIndex > 8)) {
		ClxDrawTRN(out, spriteBufferPosition, sprite, GetInfravisionTRN());
		hdOutline.finish();
		DrawPlayerIcons(out, player, targetBufferPosition, /*infraVision=*/true, lightTableIndex);
		return;
	}

	lightTableIndex = std::max(lightTableIndex - 5, 0);
	ClxDrawLight(out, spriteBufferPosition, sprite, lightTableIndex);
	hdOutline.finish();
	DrawPlayerIcons(out, player, targetBufferPosition, /*infraVision=*/false, lightTableIndex);
}

/**
 * @brief Render a player sprite
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 */
void DrawDeadPlayer(const Surface &out, Point tilePosition, Point targetBufferPosition, int lightTableIndex)
{
	dFlags[tilePosition.x][tilePosition.y] &= ~DungeonFlag::DeadPlayer;

	for (const Player &player : Players) {
		if (player.plractive && player.hasNoLife() && player.isOnActiveLevel() && player.position.tile == tilePosition) {
			dFlags[tilePosition.x][tilePosition.y] |= DungeonFlag::DeadPlayer;
			const Point playerRenderPosition { targetBufferPosition };
			DrawPlayer(out, player, tilePosition, playerRenderPosition, lightTableIndex);
		}
	}
}

/**
 * @brief Render an object sprite
 * @param out Output buffer
 * @param objectToDraw Dungeone object to draw
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 * @param pre Is the sprite in the background
 */
void DrawObject(const Surface &out, const Object &objectToDraw, Point tilePosition, Point targetBufferPosition, int lightTableIndex)
{
	const ClxSprite sprite = objectToDraw.currentSprite();

	const Point screenPosition = targetBufferPosition + objectToDraw.getRenderingOffset(sprite, tilePosition);

	const bool wantOutline = &objectToDraw == ObjectUnderCursor;
	const hd::OutlineScope hdOutline(out, sprite, wantOutline, OutlineColorsObject, /*skipShadow=*/true);
	if (wantOutline && !hdOutline.active()) {
		ClxDrawOutlineSkipColorZero(out, OutlineColorsObject, screenPosition, sprite);
	}
	if (objectToDraw.applyLighting) {
		ClxDrawLight(out, screenPosition, sprite, lightTableIndex);
	} else {
		ClxDraw(out, screenPosition, sprite);
	}
}

static void DrawDungeon(const Surface & /*out*/, const Lightmap & /*lightmap*/, Point /*tilePosition*/, Point /*targetBufferPosition*/);
void DrawDungeonContent(const Surface &out, const Lightmap &lightmap, Point tilePosition, Point targetBufferPosition, int lightTableIndex);
void DrawTownLeaves(const Surface &out, Point tilePosition, Point targetBufferPosition);

/**
 * @brief Render a cell
 * @param out Target buffer
 * @param lightmap Per-pixel light buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Target buffer coordinates
 */
void DrawCell(const Surface &out, const Lightmap lightmap, Point tilePosition, Point targetBufferPosition, int lightTableIndex,
    uint16_t roofPiece = UINT16_MAX, bool roofHalf = false)
{
	// roofPiece: a town interior's closed building piece (TownInterior::roof), drawn whole (its floor blocks too) in place of the square's own;
	// roofHalf: half see-through over what is drawn there (the middle step of the roof's fade)
	const bool roof = roofPiece != UINT16_MAX;
	const uint16_t levelPieceId = roof ? roofPiece : dPiece[tilePosition.x][tilePosition.y];
	if (levelPieceId >= MAXTILES) return;
	if (!roof && hd::HasProps() && hd::PropFloorOnly(levelPieceId)) return; // what stands on it is the HD pack's props (DrawHdProps); its floor is drawn with the floor
	const MICROS *pMap = &DPieceMicros[levelPieceId];
	const hd::PillarScope hdPillar(out, targetBufferPosition, levelPieceId, MicroTileLen / 2, tilePosition);

	const uint8_t *tbl = LightTables[lightTableIndex].data();
	const uint8_t *foliageTbl = tbl;
#ifdef _DEBUG
	int walkpathIdx = -1;
	Point originalTargetBufferPosition;
	if (DebugPath) {
		walkpathIdx = MyPlayer->GetPositionPathIndex(tilePosition);
		if (walkpathIdx != -1) {
			originalTargetBufferPosition = targetBufferPosition;
			tbl = GetPauseTRN();
		}
	}
#endif

	bool transparency = roofHalf || (!roof && TileHasAny(tilePosition, TileProperties::Transparent) && TransList[dTransVal[tilePosition.x][tilePosition.y]]);
#ifdef _DEBUG
	if ((SDL_GetModState() & SDL_KMOD_ALT) != 0) {
		transparency = false;
	}
#endif

	const auto getFirstTileMaskLeft = [=](TileType tile) -> MaskType {
		if (roofHalf) return MaskType::Transparent;
		if (transparency) {
			switch (tile) {
			case TileType::LeftTrapezoid:
			case TileType::TransparentSquare:
				return TileHasAny(tilePosition, TileProperties::TransparentLeft)
				    ? MaskType::Left
				    : MaskType::Solid;
			case TileType::LeftTriangle:
				return MaskType::Solid;
			default:
				return MaskType::Transparent;
			}
		}
		return MaskType::Solid;
	};

	const auto getFirstTileMaskRight = [=](TileType tile) -> MaskType {
		if (roofHalf) return MaskType::Transparent;
		if (transparency) {
			switch (tile) {
			case TileType::RightTrapezoid:
			case TileType::TransparentSquare:
				return TileHasAny(tilePosition, TileProperties::TransparentRight)
				    ? MaskType::Right
				    : MaskType::Solid;
			case TileType::RightTriangle:
				return MaskType::Solid;
			default:
				return MaskType::Transparent;
			}
		}
		return MaskType::Solid;
	};

	// Create a special lightmap buffer to bleed light up walls
	uint8_t lightmapBuffer[TILE_WIDTH * TILE_HEIGHT];
	const Lightmap bleedLightmap = Lightmap::bleedUp(lightmap, targetBufferPosition, lightmapBuffer);

	// If the first micro tile is a floor tile, it may be followed
	// by foliage which should be rendered now. (A roof piece stands whole on its square: its floor blocks are the building's walls.)
	const bool isFloor = !roof && IsFloor(tilePosition);
	if (const LevelCelBlock levelCelBlock { pMap->mt[0] }; levelCelBlock.hasValue()) {
		const TileType tileType = levelCelBlock.type();
		if (!isFloor || tileType == TileType::TransparentSquare) {
			if (isFloor && tileType == TileType::TransparentSquare) {
				const hd::FoliageScope hdFoliage;
				RenderTileFoliage(out, bleedLightmap, targetBufferPosition,
				    pDungeonCels.get(), levelCelBlock, foliageTbl);
			} else if (tileType == TileType::LeftTriangle) {
				const hd::FloorPassScope hdFloorTri;
				RenderTile(out, bleedLightmap, targetBufferPosition,
				    pDungeonCels.get(), levelCelBlock, getFirstTileMaskLeft(tileType), tbl);
			} else {
				RenderTile(out, bleedLightmap, targetBufferPosition,
				    pDungeonCels.get(), levelCelBlock, getFirstTileMaskLeft(tileType), tbl);
			}
		}
	}
	if (const LevelCelBlock levelCelBlock { pMap->mt[1] }; levelCelBlock.hasValue()) {
		const TileType tileType = levelCelBlock.type();
		if (!isFloor || tileType == TileType::TransparentSquare) {
			if (isFloor && tileType == TileType::TransparentSquare) {
				const hd::FoliageScope hdFoliage;
				RenderTileFoliage(out, bleedLightmap, targetBufferPosition + RightFrameDisplacement,
				    pDungeonCels.get(), levelCelBlock, foliageTbl);
			} else if (tileType == TileType::RightTriangle) {
				const hd::FloorPassScope hdFloorTri;
				RenderTile(out, bleedLightmap, targetBufferPosition + RightFrameDisplacement,
				    pDungeonCels.get(), levelCelBlock, getFirstTileMaskRight(tileType), tbl);
			} else {
				RenderTile(out, bleedLightmap, targetBufferPosition + RightFrameDisplacement,
				    pDungeonCels.get(), levelCelBlock, getFirstTileMaskRight(tileType), tbl);
			}
		}
	}
	targetBufferPosition.y -= TILE_HEIGHT;

	for (uint_fast8_t i = 2, n = MicroTileLen; i < n; i += 2) {
		{
			const LevelCelBlock levelCelBlock { pMap->mt[i] };
			if (levelCelBlock.hasValue()) {
				RenderTile(out, bleedLightmap, targetBufferPosition,
				    pDungeonCels.get(), levelCelBlock,
				    transparency ? MaskType::Transparent : MaskType::Solid, foliageTbl);
			}
		}
		{
			const LevelCelBlock levelCelBlock { pMap->mt[i + 1] };
			if (levelCelBlock.hasValue()) {
				RenderTile(out, bleedLightmap, targetBufferPosition + RightFrameDisplacement,
				    pDungeonCels.get(), levelCelBlock,
				    transparency ? MaskType::Transparent : MaskType::Solid, foliageTbl);
			}
		}
		targetBufferPosition.y -= TILE_HEIGHT;
	}

#ifdef _DEBUG
	if (DebugPath && walkpathIdx != -1) {
		DrawString(out, StrCat(walkpathIdx),
		    Rectangle(originalTargetBufferPosition + Displacement { 0, -TILE_HEIGHT }, Size { TILE_WIDTH, TILE_HEIGHT }),
		    TextRenderOptions {
		        .flags = UiFlags::AlignCenter | UiFlags::VerticalCenter
		            | (IsTileSolid(tilePosition) ? UiFlags::ColorYellow : UiFlags::ColorWhite) });
	}
#endif
}

/**
 * @brief Render a floor tile.
 * @param out Target buffer
 * @param lightmap Per-pixel light buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Target buffer coordinate
 */
void DrawFloorTile(const Surface &out, const Lightmap &lightmap, Point tilePosition, Point targetBufferPosition)
{
	const int lightTableIndex = RenderLights[tilePosition.x][tilePosition.y];

	const uint8_t *tbl = LightTables[lightTableIndex].data();
#ifdef _DEBUG
	if (DebugPath && MyPlayer->GetPositionPathIndex(tilePosition) != -1)
		tbl = GetPauseTRN();
#endif

	const uint16_t levelPieceId = dPiece[tilePosition.x][tilePosition.y];
	if (levelPieceId >= MAXTILES) return;
	const hd::PillarScope hdPillar(out, targetBufferPosition, levelPieceId, MicroTileLen / 2, tilePosition);
	{
		const LevelCelBlock levelCelBlock { DPieceMicros[levelPieceId].mt[0] };
		if (levelCelBlock.hasValue()) {
			RenderTileFrame(out, lightmap, targetBufferPosition, TileType::LeftTriangle,
			    GetDunFrame(pDungeonCels.get(), levelCelBlock.frame()), DunFrameTriangleHeight, MaskType::Solid, tbl);
		}
	}
	{
		const LevelCelBlock levelCelBlock { DPieceMicros[levelPieceId].mt[1] };
		if (levelCelBlock.hasValue()) {
			RenderTileFrame(out, lightmap, targetBufferPosition + RightFrameDisplacement, TileType::RightTriangle,
			    GetDunFrame(pDungeonCels.get(), levelCelBlock.frame()), DunFrameTriangleHeight, MaskType::Solid, tbl);
		}
	}
}

/**
 * A pillar whose pieces above its floor are left to the HD pack's props (hd::PropFloorOnly): its floor diamond alone, whole, in the floor's
 * pass, as DrawFloorTile draws a floor's (what stands behind it is not cut off by it). The 1997 art of a prop often leaves part of a square's
 * diamond to the pieces of the pillars in front of it, which are not drawn now: hd::FloorOnlyScope draws that part from the pillar's art.
 */
void DrawPropFloorTile(const Surface &out, const Lightmap &lightmap, Point tilePosition, Point targetBufferPosition)
{
	const uint8_t *tbl = LightTables[RenderLights[tilePosition.x][tilePosition.y]].data();
	const uint16_t levelPieceId = dPiece[tilePosition.x][tilePosition.y];
	const hd::PillarScope hdPillar(out, targetBufferPosition, levelPieceId, MicroTileLen / 2, tilePosition);
	const hd::FloorOnlyScope floorOnly(out, targetBufferPosition, tbl);
	const bool floor = IsFloor(tilePosition); // its first pieces were made triangles when the level loaded (DrawFloorTile)
	if (const LevelCelBlock levelCelBlock { DPieceMicros[levelPieceId].mt[0] }; levelCelBlock.hasValue()) {
		if (floor)
			RenderTileFrame(out, lightmap, targetBufferPosition, TileType::LeftTriangle, GetDunFrame(pDungeonCels.get(), levelCelBlock.frame()), DunFrameTriangleHeight, MaskType::Solid, tbl);
		else
			RenderTile(out, lightmap, targetBufferPosition, pDungeonCels.get(), levelCelBlock, MaskType::Solid, tbl);
	}
	if (const LevelCelBlock levelCelBlock { DPieceMicros[levelPieceId].mt[1] }; levelCelBlock.hasValue()) {
		if (floor)
			RenderTileFrame(out, lightmap, targetBufferPosition + RightFrameDisplacement, TileType::RightTriangle, GetDunFrame(pDungeonCels.get(), levelCelBlock.frame()), DunFrameTriangleHeight, MaskType::Solid, tbl);
		else
			RenderTile(out, lightmap, targetBufferPosition + RightFrameDisplacement, pDungeonCels.get(), levelCelBlock, MaskType::Solid, tbl);
	}
}

/**
 * Draws the HD pack's props that stand on the square ``tilePosition`` (hd.hpp, "Props"), in its place in the back-to-front drawing of the level:
 * after its pillar, before what stands on it. Each is lit as the floor at its foot (column by column with per-pixel lighting), and drawn
 * see-through while its own pillar would be.
 */
void DrawHdProps(const Surface &out, const Lightmap &lightmap, Point tilePosition, Point targetBufferPosition, int lightTableIndex)
{
	const int rows = MicroTileLen / 2;
	for (const Displacement foot : hd::PropFeet()) {
		const Point pillar = tilePosition - foot;
		if (!InDungeonBounds(pillar)) continue;
		if (IsHiddenByTownRoof(pillar)) continue; // (a prop of an interior's piece: its square shows the closed building now)
		// a prop of a square outside a town's interior standing on one of its squares: the town's art from before the building was there
		if (TownInteriorAt(tilePosition) >= 0 && TownInteriorAt(pillar) < 0) continue;
		const hd::Prop *prop = hd::PropAt(dPiece[pillar.x][pillar.y], pillar, foot);
		if (prop == nullptr) continue;
		// the top-left of the pillar's picture: its square is ``foot`` squares behind this one
		const Point topLeft = targetBufferPosition
		    - Displacement { (foot.deltaX - foot.deltaY) * TILE_WIDTH / 2, (foot.deltaX + foot.deltaY) * TILE_HEIGHT / 2 }
		    - Displacement { 0, rows * TILE_HEIGHT - 1 };
		std::array<uint8_t, 4096> levels; // (ParseProp: w <= 4096)
		const int w = std::min(prop->w, static_cast<int>(levels.size()));
		if (out.w() > 0 && out.h() > 0) {
			const int footY = std::clamp(topLeft.y + prop->footY, 0, out.h() - 1);
			for (int i = 0; i < w; ++i)
				levels[i] = *lightmap.getLightingAt(out.at(std::clamp(topLeft.x + prop->dx + i, 0, out.w() - 1), footY));
		} else {
			std::fill_n(levels.begin(), w, static_cast<uint8_t>(lightTableIndex));
		}
		const bool seeThrough = TileHasAny(pillar, TileProperties::Transparent) && TransList[dTransVal[pillar.x][pillar.y]];
		hd::DrawProp(out, *prop, topLeft, levels.data(), LightTables[0].data(), static_cast<int>(LightTables.size()), seeThrough ? paletteTransparencyLookup : nullptr);
	}
}

/**
 * @brief Draw item for a given tile
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 * @param pre Is the sprite in the background
 */
void DrawItem(const Surface &out, int8_t itemIndex, Point targetBufferPosition, int lightTableIndex)
{
	const Item &item = Items[itemIndex];
	const ClxSprite sprite = item.AnimInfo.currentSprite();
	const Point position = targetBufferPosition + item.getRenderingOffset(sprite);
	{
		const hd::ItemGraphic itemGraphic = HdItemGraphic(item, true); // the item's own art for its drop animation, where the HD pack has it
		const bool wantOutline = !IsPlayerInStore() && (itemIndex == pcursitem || AutoMapShowItems);
		const uint8_t outlineColor = wantOutline ? GetOutlineColor(item, false) : 0;
		const hd::OutlineScope hdOutline(out, sprite, wantOutline, outlineColor, /*skipShadow=*/true);
		if (wantOutline && !hdOutline.active()) {
			ClxDrawOutlineSkipColorZero(out, outlineColor, position, sprite);
		}
		ClxDrawLight(out, position, sprite, lightTableIndex);
	}
	if (item.AnimInfo.isLastFrame() || item._iCurs == ICURS_MAGIC_ROCK)
		AddItemToLabelQueue(itemIndex, position);
}

/**
 * @brief Check if and how a monster should be rendered
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 */
/** An NPC of the town (Towners[index]) with its sprite's bottom-left at `position`, through the light of its square as a monster is. */
void DrawTownerAt(const Surface &out, const Towner &towner, size_t index, Point position, int lightTableIndex)
{
	const ClxSprite sprite = towner.currentSprite();
	const bool wantOutline = static_cast<int>(index) == pcursmonst;
	const hd::OutlineScope hdOutline(out, sprite, wantOutline, OutlineColorsTowner, /*skipShadow=*/true);
	if (wantOutline && !hdOutline.active()) {
		ClxDrawOutlineSkipColorZero(out, OutlineColorsTowner, position, sprite);
	}
	if (IsTownLit())
		ClxDrawLight(out, position, sprite, lightTableIndex); // a town with lights of its own lights its people as a dungeon its monsters
	else
		ClxDraw(out, position, sprite);
}

void DrawMonsterHelper(const Surface &out, Point tilePosition, Point targetBufferPosition, int lightTableIndex, bool townerDrawnLater = false)
{
	int mi = dMonster[tilePosition.x][tilePosition.y];

	mi = std::abs(mi) - 1;

	if (leveltype == DTYPE_TOWN) {
		const Towner *townerOnSquare = TownerOnSquare(tilePosition);
		if (townerOnSquare == nullptr)
			return; // (the square names no NPC of this town)
		const Towner &towner = *townerOnSquare;
		if ((towner.drawAfter != towner.position) != townerDrawnLater)
			return; // drawn with its later square instead (Towner::drawAfter, DrawDungeon)
		DrawTownerAt(out, towner, static_cast<size_t>(mi), targetBufferPosition + towner.getRenderingOffset(), lightTableIndex);
		return;
	}

	if (!IsTileLit(tilePosition) && !(MyPlayer->_pInfraFlag && IsFloor(tilePosition))) {
		return;
	}

	if (static_cast<size_t>(mi) >= MaxMonsters) {
		Log("Draw Monster: tried to draw illegal monster {}", mi);
		return;
	}

	const auto &monster = Monsters[mi];
	if ((monster.flags & MFLAG_HIDDEN) != 0) {
		return;
	}

	const ClxSprite sprite = monster.animInfo.currentSprite();
	const Displacement offset = monster.getRenderingOffset(sprite);

	const Point monsterRenderPosition = targetBufferPosition + offset;
	const float footWx = static_cast<float>(tilePosition.x) + 0.5f + static_cast<float>(offset.deltaX + CalculateSpriteTileCenterX(sprite.width())) / 64.0f + static_cast<float>(offset.deltaY) / 32.0f;
	const float footWy = static_cast<float>(tilePosition.y) + 0.5f - static_cast<float>(offset.deltaX + CalculateSpriteTileCenterX(sprite.width())) / 64.0f + static_cast<float>(offset.deltaY) / 32.0f;
	const hd::ShadowCasterScope hdCaster(footWx, footWy, monsterRenderPosition.x + sprite.width() / 2, monsterRenderPosition.y - TILE_HEIGHT / 2);
	const bool wantOutline = mi == pcursmonst;
	const uint8_t *uniqueTrn = monster.isUnique() ? monster.uniqueMonsterTRN.get() : nullptr;
	const hd::OutlineScope hdOutline(out, sprite, wantOutline, OutlineColorsMonster, /*skipShadow=*/true, uniqueTrn);
	if (wantOutline && !hdOutline.active()) {
		ClxDrawOutlineSkipColorZero(out, OutlineColorsMonster, monsterRenderPosition, sprite);
	}
	DrawMonster(out, tilePosition, monsterRenderPosition, monster, lightTableIndex);
}

/**
 * @brief Render object sprites
 * @param out Target buffer
 * @param lightmap Per-pixel light buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Target buffer coordinates
 */
void DrawDungeon(const Surface &out, const Lightmap &lightmap, Point tilePosition, Point targetBufferPosition)
{
	assert(InDungeonBounds(tilePosition));
	const int lightTableIndex = RenderLights[tilePosition.x][tilePosition.y];

	// A town interior's square (TownInterior), as the local viewer sees it: its closed building piece while the roof is closed (and nothing that
	// stands on it), its own piece with the roof half see-through over it in the middle of the fade, else its own
	const TownRoofStage roofStage = leveltype == DTYPE_TOWN && HasTownInteriors() ? TownRoofStageAt(tilePosition) : TownRoofStage::Open;
	const std::optional<uint16_t> roofPiece = roofStage != TownRoofStage::Open ? TownRoofPieceAt(tilePosition) : std::nullopt;
	// an open-sided interior (TownInterior::openSided): the roof is an overlay drawn after what stands on the square, nothing is hidden
	const bool overlay = roofPiece.has_value() && IsTownRoofOverlayAt(tilePosition);
	const bool hidden = roofStage == TownRoofStage::Closed && !overlay;
	if (hidden && roofPiece.has_value()) {
		DrawCell(out, lightmap, tilePosition, targetBufferPosition, 0, *roofPiece);
	} else {
		DrawCell(out, lightmap, tilePosition, targetBufferPosition, lightTableIndex);
		if (hd::HasProps()) DrawHdProps(out, lightmap, tilePosition, targetBufferPosition, lightTableIndex);
		// (a roof fading out or in is drawn over the whole inside afterwards: DrawTownRoofs)
	}
	if (!hidden)
		DrawDungeonContent(out, lightmap, tilePosition, targetBufferPosition, lightTableIndex);
	else if (leveltype == DTYPE_TOWN)
		DrawTownLeaves(out, tilePosition, targetBufferPosition);
	if (overlay && roofStage == TownRoofStage::Closed)
		DrawCell(out, lightmap, tilePosition, targetBufferPosition, lightTableIndex, *roofPiece);
}

/**
 * Tree leaves should always cover player when entering or leaving the tile, so they are drawn one square late (with the square in front of the
 * tree's), after the next row is being drawn. This could probably have been better solved by sprites in screen space.
 */
void DrawTownLeaves(const Surface &out, Point tilePosition, Point targetBufferPosition)
{
	if (tilePosition.x > 0 && tilePosition.y > 0 && targetBufferPosition.y > TILE_HEIGHT) {
		const int8_t bArch = dSpecial[tilePosition.x - 1][tilePosition.y - 1] - 1;
		if (bArch >= 0)
			ClxDraw(out, targetBufferPosition + Displacement { 0, -TILE_HEIGHT }, (*pSpecialCels)[bArch]);
	}
}

struct QueuedShelfDraw {
	ShelfDisplayItem entry;
	Point targetBufferPosition;
	int lightTableIndex = 0;
};
std::vector<QueuedShelfDraw> QueuedShelfDraws;

struct QueuedLedgerDraw {
	TownLedger config;
	Point targetBufferPosition;
	int lightTableIndex = 0;
};
std::vector<QueuedLedgerDraw> QueuedLedgerDraws;

/** Draws one live shop item at its place (TownShelf: its own picture folder, else the shared one, else its 1997 drop sprite) and records
 * where it went for hovering and clicking. */
void DrawShelfEntry(const Surface &out, const QueuedShelfDraw &q)
{
	const ShelfDisplayItem &entry = q.entry;
	const Item *item = GetShelfItem(entry.vendor, entry.itemIndex);
	if (item == nullptr)
		return;

	const Point anchor { q.targetBufferPosition.x + 32 + entry.offsetX, q.targetBufferPosition.y - 16 + entry.offsetY };
	const bool isHovered = IsShelfItemHovered(entry.vendor, entry.itemIndex);
	const uint8_t outlineColor = isHovered ? GetOutlineColor(*item, false) : 0;

	Rectangle dest {};
	bool drawn = false;
	if (hd::Enabled()) {
		char shelfPath[80];
		shelfPath[0] = '\0';
		if (item->_itype == ItemType::Sword && entry.category == ShelfCategory::Premium && entry.sprites.empty()) {
			std::snprintf(shelfPath, sizeof(shelfPath), "sprite/shelf/c%03d_table.png", item->_iCurs);
			if (!hd::HasPackImage(shelfPath))
				shelfPath[0] = '\0';
		}
		if (shelfPath[0] == '\0' && !entry.sprites.empty()) {
			std::snprintf(shelfPath, sizeof(shelfPath), "%.*s/c%03d.png", static_cast<int>(std::min<size_t>(entry.sprites.size(), 60)), entry.sprites.data(), item->_iCurs);
			if (!hd::HasPackImage(shelfPath))
				shelfPath[0] = '\0';
		}
		if (shelfPath[0] == '\0')
			std::snprintf(shelfPath, sizeof(shelfPath), "sprite/shelf/c%03d.png", item->_iCurs);
		drawn = hd::DrawShelfSprite(out, shelfPath, anchor, q.lightTableIndex,
		    LightTables[0].data(), NumLightingLevels, isHovered, outlineColor, dest);
	}

	if (!drawn) {
		const std::optional<ClxSprite> dropSprite = GetItemRestingDropSprite(*item);
		if (!dropSprite.has_value())
			return;
		const Point drawPos { anchor.x - dropSprite->width() / 2, anchor.y };
		const int hitW = std::min<int>(dropSprite->width(), 36);
		const int hitH = std::min<int>(dropSprite->height(), 32);
		dest = Rectangle { { anchor.x - hitW / 2, anchor.y - hitH + 1 }, { hitW, hitH } };

		const hd::ItemGraphic itemGraphic = HdItemGraphic(*item, true);
		const hd::OutlineScope hdOutline(out, *dropSprite, isHovered, outlineColor, /*skipShadow=*/true);
		if (isHovered && !hdOutline.active()) {
			ClxDrawOutlineSkipColorZero(out, outlineColor, drawPos, *dropSprite);
		}
		ClxDrawLight(out, drawPos, *dropSprite, q.lightTableIndex);
	}

	Rectangle screenBounds = dest;
	if (ZoomView) {
		const int viewportOffsetX = (CanPanelsCoverView() && IsLeftPanelOpen()) ? SidePanelSize.width : 0;
		screenBounds = {
			{ viewportOffsetX + dest.position.x * 2, dest.position.y * 2 },
			{ dest.size.width * 2, dest.size.height * 2 },
		};
	}
	RecordRenderedShelfItem(screenBounds, entry.isPremium, entry.itemIndex, entry.category, entry.vendor);
}

void DrawTownShelfItems(const Surface &out)
{
	// Draw interactive hanging wall ledgers first (mounted on walls behind shelf stands)
	for (const QueuedLedgerDraw &q : QueuedLedgerDraws) {
		const TownLedger &ledger = q.config;
		const Point anchor { q.targetBufferPosition.x + 32 + ledger.offsetX, q.targetBufferPosition.y - 16 + ledger.offsetY };
		const bool isHovered = IsTownLedgerHovered(ledger.square, ledger.isPremium);
		const uint8_t outlineColor = ledger.isPremium ? ICOL_YELLOW : ICOL_WHITE;

		Rectangle dest { { anchor.x - 16, anchor.y - 40 }, { 32, 40 } };
		if (hd::Enabled()) {
			hd::DrawShelfSprite(out, ledger.sprite, anchor, q.lightTableIndex,
			    LightTables[0].data(), NumLightingLevels, isHovered, outlineColor, dest);
		}

		Rectangle screenBounds = dest;
		if (ZoomView) {
			const int viewportOffsetX = (CanPanelsCoverView() && IsLeftPanelOpen()) ? SidePanelSize.width : 0;
			screenBounds = {
				{ viewportOffsetX + dest.position.x * 2, dest.position.y * 2 },
				{ dest.size.width * 2, dest.size.height * 2 },
			};
		}
		RecordRenderedTownLedger(screenBounds, ledger);
	}
	QueuedLedgerDraws.clear();

	if (QueuedShelfDraws.empty())
		return;
	// Draw back-to-front by screen Y (anchor.y) so nearer stands naturally overlap farther ones on the same table/counter,
	// and running after DrawTileContent prevents adjacent table squares or cutaway walls from slicing through stands.
	std::stable_sort(QueuedShelfDraws.begin(), QueuedShelfDraws.end(), [](const QueuedShelfDraw &a, const QueuedShelfDraw &b) {
		const int ay = a.targetBufferPosition.y - 16 + a.entry.offsetY;
		const int by = b.targetBufferPosition.y - 16 + b.entry.offsetY;
		return ay < by;
	});
	for (const QueuedShelfDraw &q : QueuedShelfDraws)
		DrawShelfEntry(out, q);
	QueuedShelfDraws.clear();
}

/** What stands on a square (DrawDungeon): its decorations, corpses, objects, items, heroes, monsters or NPCs, missiles, and arches or leaves. */
void DrawDungeonContent(const Surface &out, const Lightmap &lightmap, Point tilePosition, Point targetBufferPosition, int lightTableIndex)
{
	if (leveltype == DTYPE_TOWN) {
		// a town's animated decorations (a fire in its hearth) on this square, after its pillar and before what stands on it
		for (const LoadedTownDecoration &decoration : GetTownDecorations()) {
			if (decoration.config.position != tilePosition || !decoration.sprites)
				continue;
			if (!TownDecorationShown(decoration.config))
				continue;
			const ClxSprite sprite = TownDecorationFrame(decoration);
			const Point position = targetBufferPosition + decoration.config.offset;
			if (decoration.config.lit) // (through its light table even at full light: the HD layer lights it, it is not a flame)
				ClxDrawTRN(out, position, sprite, LightTables[lightTableIndex].data());
			else
				ClxDraw(out, position, sprite);
		}

		// Live shop shelf items: those over the whole view are queued (DrawTownShelfItems); those drawn with this square (a rack's, or the
		// square in front of a stand against the back wall: TownShelf::draw) go here, back to front, before what stands on the square.
		static std::vector<QueuedShelfDraw> hereDraws;
		hereDraws.clear();
		for (const ShelfDisplayItem &entry : GetFrameShelfItems()) {
			if (entry.draw == ShelfDraw::Over) {
				if (entry.tile == tilePosition)
					QueuedShelfDraws.push_back({ entry, targetBufferPosition, lightTableIndex });
				continue;
			}
			if (entry.drawTile != tilePosition)
				continue;
			const Displacement d = entry.tile - entry.drawTile; // (where its own square is drawn)
			hereDraws.push_back({ entry, targetBufferPosition + Displacement { 32 * (d.deltaX - d.deltaY), 16 * (d.deltaX + d.deltaY) }, lightTableIndex });
		}
		if (!hereDraws.empty()) {
			std::stable_sort(hereDraws.begin(), hereDraws.end(), [](const QueuedShelfDraw &a, const QueuedShelfDraw &b) {
				return a.targetBufferPosition.y + a.entry.offsetY < b.targetBufferPosition.y + b.entry.offsetY;
			});
			for (const QueuedShelfDraw &q : hereDraws)
				DrawShelfEntry(out, q);
		}
		for (const TownLedger &ledger : GetFrameTownLedgers()) {
			if (ledger.square != tilePosition)
				continue;
			QueuedLedgerDraws.push_back({ ledger, targetBufferPosition, lightTableIndex });
		}
	}

	const int8_t bDead = dCorpse[tilePosition.x][tilePosition.y];
	const int8_t bMap = dTransVal[tilePosition.x][tilePosition.y];

#ifdef _DEBUG
	if (DebugVision && IsTileLit(tilePosition)) {
		ClxDraw(out, targetBufferPosition, (*pSquareCel)[0]);
	}
#endif

	if (MissilePreFlag) {
		DrawMissile(out, tilePosition, targetBufferPosition, true, lightTableIndex);
	}

	if (lightTableIndex < LightsMax && bDead != 0) {
		const Corpse &corpse = Corpses[(bDead & 0x1F) - 1];
		const Point position { targetBufferPosition.x - CalculateSpriteTileCenterX(corpse.width), targetBufferPosition.y };
		const ClxSprite sprite = corpse.spritesForDirection(static_cast<Direction>((bDead >> 5) & 7))[corpse.frame];
		const hd::MonsterLook look(tilePosition, corpse.translationPaletteIndex != 0); // the HD look its monster had (not saved)
		if (corpse.translationPaletteIndex != 0) {
			const uint8_t *trn = Monsters[corpse.translationPaletteIndex - 1].uniqueMonsterTRN.get();
			ClxDrawTRN(out, position, sprite, trn);
		} else {
			ClxDrawLight(out, position, sprite, lightTableIndex);
		}
	}

	const int8_t bItem = dItem[tilePosition.x][tilePosition.y];
	const Object *object = lightTableIndex < LightsMax
	    ? FindObjectAtPosition(tilePosition)
	    : nullptr;
	if (object != nullptr && object->_oPreFlag) {
		DrawObject(out, *object, tilePosition, targetBufferPosition, lightTableIndex);
	}
	if (bItem > 0 && !Items[bItem - 1]._iPostDraw) {
		DrawItem(out, static_cast<int8_t>(bItem - 1), targetBufferPosition, lightTableIndex);
	}

	if (TileContainsDeadPlayer(tilePosition)) {
		DrawDeadPlayer(out, tilePosition, targetBufferPosition, lightTableIndex);
	}
	Player *player = PlayerAtPosition(tilePosition);
	if (player != nullptr) {
		const uint8_t pid = player->getId();
		assert(pid < MAX_PLRS);
		int playerId = static_cast<int>(pid) + 1;
		// If sprite is moving southwards or east, we want to draw it offset from the tile it's moving to, so we need negative ID
		// This respests the order that tiles are drawn. By using the negative id, we ensure that the sprite is drawn with priority
		if (player->_pmode == PM_WALK_SOUTHWARDS || (player->_pmode == PM_WALK_SIDEWAYS && player->_pdir == Direction::East))
			playerId = -playerId;
		if (dPlayer[tilePosition.x][tilePosition.y] == playerId) {
			auto tempTilePosition = tilePosition;
			auto tempTargetBufferPosition = targetBufferPosition;

			// Offset the sprite to the tile it's moving from
			if (player->_pmode == PM_WALK_SOUTHWARDS) {
				switch (player->_pdir) {
				case Direction::SouthWest:
					tempTargetBufferPosition += { TILE_WIDTH / 2, -TILE_HEIGHT / 2 };
					break;
				case Direction::South:
					tempTargetBufferPosition += { 0, -TILE_HEIGHT };
					break;
				case Direction::SouthEast:
					tempTargetBufferPosition += { -TILE_WIDTH / 2, -TILE_HEIGHT / 2 };
					break;
				default:
					DVL_UNREACHABLE();
				}
				tempTilePosition += Opposite(player->_pdir);
			} else if (player->_pmode == PM_WALK_SIDEWAYS && player->_pdir == Direction::East) {
				tempTargetBufferPosition += { -TILE_WIDTH, 0 };
				tempTilePosition += Opposite(player->_pdir);
			}
			DrawPlayer(out, *player, tempTilePosition, tempTargetBufferPosition, lightTableIndex);
		}
	}

	Monster *monster = FindMonsterAtPosition(tilePosition);
	if (monster != nullptr) {
		auto mid = monster->getId();
		assert(mid < MaxMonsters);
		int monsterId = static_cast<int>(mid) + 1;
		// If sprite is moving southwards or east, we want to draw it offset from the tile it's moving to, so we need negative ID
		// This respests the order that tiles are drawn. By using the negative id, we ensure that the sprite is drawn with priority
		if (monster->mode == MonsterMode::MoveSouthwards || (monster->mode == MonsterMode::MoveSideways && monster->direction == Direction::East))
			monsterId = -monsterId;
		if (dMonster[tilePosition.x][tilePosition.y] == monsterId) {
			auto tempTilePosition = tilePosition;
			auto tempTargetBufferPosition = targetBufferPosition;

			// Offset the sprite to the tile it's moving from
			if (monster->mode == MonsterMode::MoveSouthwards) {
				switch (monster->direction) {
				case Direction::SouthWest:
					tempTargetBufferPosition += { TILE_WIDTH / 2, -TILE_HEIGHT / 2 };
					break;
				case Direction::South:
					tempTargetBufferPosition += { 0, -TILE_HEIGHT };
					break;
				case Direction::SouthEast:
					tempTargetBufferPosition += { -TILE_WIDTH / 2, -TILE_HEIGHT / 2 };
					break;
				default:
					DVL_UNREACHABLE();
				}
				tempTilePosition += Opposite(monster->direction);
			} else if (monster->mode == MonsterMode::MoveSideways && monster->direction == Direction::East) {
				tempTargetBufferPosition += { -TILE_WIDTH, 0 };
				tempTilePosition += Opposite(monster->direction);
			}
			DrawMonsterHelper(out, tempTilePosition, tempTargetBufferPosition, lightTableIndex);
		}
	}

	if (leveltype == DTYPE_TOWN) {
		// A custom town's NPC drawn with this later square (TownNpc::drawAfter: arms on a counter), at its own place on screen
		for (const Towner &towner : Towners) {
			if (towner.drawAfter != tilePosition || towner.drawAfter == towner.position)
				continue;
			// only while its own square names it, as an NPC drawn with its own square: DrawMonsterHelper takes the NPC from that square,
			// and one cleared (0: it read Towners[-1]) or naming another NPC must not be drawn as this one
			if (TownerOnSquare(towner.position) != &towner)
				continue;
			const Displacement d = towner.position - towner.drawAfter;
			const Displacement screen { (d.deltaX - d.deltaY) * TILE_WIDTH / 2, (d.deltaX + d.deltaY) * TILE_HEIGHT / 2 };
			DrawMonsterHelper(out, towner.position, targetBufferPosition + screen, lightTableIndex, /*townerDrawnLater=*/true);
		}
		// an NPC walking its round (TownNpcWalk: in no square's dMonster), with the later square of its step, where its step has got to
		for (size_t i = 0; i < Towners.size(); i++) {
			const Towner &towner = Towners[i];
			if (towner.walk == nullptr || !towner.anim || TownerDrawSquare(towner) != tilePosition)
				continue;
			DrawTownerAt(out, towner, i, targetBufferPosition + towner.getRenderingOffset() + TownerWalkOffset(towner), lightTableIndex);
		}
	}

	DrawMissile(out, tilePosition, targetBufferPosition, false, lightTableIndex);

	if (object != nullptr && !object->_oPreFlag) {
		DrawObject(out, *object, tilePosition, targetBufferPosition, lightTableIndex);
	}
	if (bItem > 0 && Items[bItem - 1]._iPostDraw) {
		DrawItem(out, static_cast<int8_t>(bItem - 1), targetBufferPosition, lightTableIndex);
	}

	if (leveltype != DTYPE_TOWN) {
		const int8_t bArch = dSpecial[tilePosition.x][tilePosition.y] - 1;
		if (bArch >= 0) {
			bool transparency = TransList[bMap];
#ifdef _DEBUG
			// Turn transparency off here for debugging
			transparency = transparency && (SDL_GetModState() & SDL_KMOD_ALT) == 0;
#endif
			// Create a special lightmap buffer to bleed light up walls
			uint8_t lightmapBuffer[TILE_WIDTH * TILE_HEIGHT];
			const Lightmap bleedLightmap = Lightmap::bleedUp(lightmap, targetBufferPosition, lightmapBuffer);

			if (transparency)
				ClxDrawBlendedWithLightmap(out, targetBufferPosition, (*pSpecialCels)[bArch], bleedLightmap);
			else
				ClxDrawWithLightmap(out, targetBufferPosition, (*pSpecialCels)[bArch], bleedLightmap);
		}
	} else {
		DrawTownLeaves(out, tilePosition, targetBufferPosition);
	}
}

/**
 * @brief Render a row of tiles
 * @param out Buffer to render to
 * @param lightmap Per-pixel light buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Target buffer coordinates
 * @param rows Number of rows
 * @param columns Tile in a row
 */
void DrawFloor(const Surface &out, const Lightmap &lightmap, Point tilePosition, Point targetBufferPosition, int rows, int columns)
{
	for (int i = 0; i < rows; i++) {
		for (int j = 0; j < columns; j++, tilePosition += Direction::East, targetBufferPosition.x += TILE_WIDTH) {
			if (!InDungeonBounds(tilePosition))
				continue;
			if (IsHiddenByTownRoof(tilePosition) && TownRoofPieceAt(tilePosition).has_value()) {
				// a closed town interior's square: its building piece is drawn whole with the walls (DrawDungeon)
			} else if (hd::HasProps() && hd::PropFloorOnly(dPiece[tilePosition.x][tilePosition.y])) {
				DrawPropFloorTile(out, lightmap, tilePosition, targetBufferPosition);
			} else if (IsFloor(tilePosition)) {
				DrawFloorTile(out, lightmap, tilePosition, targetBufferPosition);
			}
		}
		// Return to start of row
		tilePosition += Displacement(Direction::West) * columns;
		targetBufferPosition.x -= columns * TILE_WIDTH;

		// Jump to next row
		targetBufferPosition.y += TILE_HEIGHT / 2;
		if ((i & 1) != 0) {
			tilePosition.x++;
			columns--;
			targetBufferPosition.x += TILE_WIDTH / 2;
		} else {
			tilePosition.y++;
			columns++;
			targetBufferPosition.x -= TILE_WIDTH / 2;
		}
	}
}

/**
 * @brief Renders the floor tiles
 * @param out Output buffer
 * @param lightmap Per-pixel light buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Buffer coordinates
 * @param rows Number of rows
 * @param columns Tile in a row
 */
void DrawTileContent(const Surface &out, const Lightmap &lightmap, Point tilePosition, Point targetBufferPosition, int rows, int columns)
{
	// Keep evaluating until MicroTiles can't affect screen
	rows += MicroTileLen;

#ifdef _DEBUG
	DebugCoordsMap.reserve(rows * columns);
#endif

	for (int i = 0; i < rows; i++) {
		bool skip = false;
		for (int j = 0; j < columns; j++) {
			if (InDungeonBounds(tilePosition)) {
				bool skipNext = false;
#ifdef _DEBUG
				DebugCoordsMap[tilePosition.x + (tilePosition.y * MAXDUNX)] = targetBufferPosition;
#endif
				// (not on a square an NPC draws with: the square east of it must not be drawn before the NPC, who stands behind it)
				if (tilePosition.x + 1 < MAXDUNX && tilePosition.y - 1 >= 0 && targetBufferPosition.x + TILE_WIDTH <= gnScreenWidth
				    && (leveltype != DTYPE_TOWN || !IsTownerDrawSquare(tilePosition))) {
					// Render objects behind walls first to prevent sprites, that are moving
					// between tiles, from poking through the walls as they exceed the tile bounds.
					// A proper fix for this would probably be to layout the scene and render by
					// sprite screen position rather than tile position.
					if (IsWall(tilePosition) && (IsWall(tilePosition + Displacement { 1, 0 }) || (tilePosition.x > 0 && IsWall(tilePosition + Displacement { -1, 0 })))) { // Part of a wall aligned on the x-axis
						if (IsTileNotSolid(tilePosition + Displacement { 1, -1 }) && IsTileNotSolid(tilePosition + Displacement { 0, -1 })) {                              // Has walkable area behind it
							DrawDungeon(out, lightmap, tilePosition + Direction::East, { targetBufferPosition.x + TILE_WIDTH, targetBufferPosition.y });
							skipNext = true;
						}
					}
				}
				if (!skip) {
					DrawDungeon(out, lightmap, tilePosition, targetBufferPosition);
				}
				skip = skipNext;
			}
			tilePosition += Direction::East;
			targetBufferPosition.x += TILE_WIDTH;
		}
		// Return to start of row
		tilePosition += Displacement(Direction::West) * columns;
		targetBufferPosition.x -= columns * TILE_WIDTH;

		// Jump to next row
		targetBufferPosition.y += TILE_HEIGHT / 2;
		if ((i & 1) != 0) {
			tilePosition.x++;
			columns--;
			targetBufferPosition.x += TILE_WIDTH / 2;
		} else {
			tilePosition.y++;
			columns++;
			targetBufferPosition.x -= TILE_WIDTH / 2;
		}
	}
}

/**
 * The roofs of a town's interiors while they fade (TownRoofStage::Half), over everything drawn inside: half see-through in the 8-bit frame, in
 * HD as much of the roof as is still closed (hd::BlendAlphaScope). Drawn after the level, square by square back to front as DrawTileContent
 * does, so that the inside's own pillars never cut into a roof drawn before them.
 */
void DrawTownRoofs(const Surface &out, const Lightmap &lightmap, Point tilePosition, Point targetBufferPosition, int rows, int columns)
{
	rows += MicroTileLen;
	for (int i = 0; i < rows; i++) {
		for (int j = 0; j < columns; j++) {
			if (InDungeonBounds(tilePosition) && TownRoofStageAt(tilePosition) == TownRoofStage::Half) {
				if (const std::optional<uint16_t> roof = TownRoofPieceAt(tilePosition); roof.has_value()) {
					const float closed = 1.F - TownInteriorOpenness(TownInteriorAt(tilePosition));
					const hd::BlendAlphaScope fade(static_cast<uint8_t>(std::clamp(closed * 255.F + 0.5F, 1.F, 254.F)));
					DrawCell(out, lightmap, tilePosition, targetBufferPosition, 0, *roof, /*roofHalf=*/true);
				}
			}
			tilePosition += Direction::East;
			targetBufferPosition.x += TILE_WIDTH;
		}
		tilePosition += Displacement(Direction::West) * columns;
		targetBufferPosition.x -= columns * TILE_WIDTH;
		targetBufferPosition.y += TILE_HEIGHT / 2;
		if ((i & 1) != 0) {
			tilePosition.x++;
			columns--;
			targetBufferPosition.x += TILE_WIDTH / 2;
		} else {
			tilePosition.y++;
			columns++;
			targetBufferPosition.x -= TILE_WIDTH / 2;
		}
	}
}

void DrawDirtTile(const Surface &out, const Lightmap &lightmap, Point tilePosition, Point targetBufferPosition)
{
	// This should be the *top-left* of the 2×2 dirt pattern in the actual dungeon.
	// You might need to tweak these to where your dirt patch actually lives.
	constexpr Point base { 0, 0 };

	// Decide which of the 4 tiles of the 2×2 block to use,
	// based on where this OOB tile is in the world grid.
	const int ox = (tilePosition.x & 1); // 0 or 1
	const int oy = (tilePosition.y & 1); // 0 or 1

	Point sample {
		base.x + ox,
		base.y + oy,
	};

	// Safety: clamp in case tilePosition is wildly outside and base+offset ever escapes
	sample.x = std::clamp(sample.x, 0, MAXDUNX - 1);
	sample.y = std::clamp(sample.y, 0, MAXDUNY - 1);

	if (!InDungeonBounds(sample) || dPiece[sample.x][sample.y] == 0) {
		// Failsafe: if our sample somehow isn't valid, fall back to black
		world_draw_black_tile(out, targetBufferPosition.x, targetBufferPosition.y);
		return;
	}

	const int lightTableIndex = dLight[sample.x][sample.y];

	// Let the normal dungeon tile renderer compose the full tile
	DrawCell(out, lightmap, sample, targetBufferPosition, lightTableIndex);
}

/**
 * @brief Render a row of tiles
 * @param out Buffer to render to
 * @param lightmap Per-pixel light buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Target buffer coordinates
 * @param rows Number of rows
 * @param columns Tile in a row
 */
void DrawOOB(const Surface &out, const Lightmap &lightmap, Point tilePosition, Point targetBufferPosition, int rows, int columns)
{
	for (int i = 0; i < rows + 5; i++) { // 5 extra rows needed to make sure everything gets rendered at the bottom half of the screen
		for (int j = 0; j < columns; j++, tilePosition += Direction::East, targetBufferPosition.x += TILE_WIDTH) {
			if (!InDungeonBounds(tilePosition)) {
				if (leveltype == DTYPE_TOWN) {
					world_draw_black_tile(out, targetBufferPosition.x, targetBufferPosition.y);
				} else {
					DrawDirtTile(out, lightmap, tilePosition, targetBufferPosition);
				}
			}
		}
		// Return to start of row
		tilePosition += Displacement(Direction::West) * columns;
		targetBufferPosition.x -= columns * TILE_WIDTH;

		// Jump to next row
		targetBufferPosition.y += TILE_HEIGHT / 2;
		if ((i & 1) != 0) {
			tilePosition.x++;
			columns--;
			targetBufferPosition.x += TILE_WIDTH / 2;
		} else {
			tilePosition.y++;
			columns++;
			targetBufferPosition.x -= TILE_WIDTH / 2;
		}
	}
}

/**
 * @brief Scale up the top left part of the buffer 2x.
 */
void Zoom(const Surface &out)
{
	int viewportWidth = out.w();
	int viewportOffsetX = 0;
	if (CanPanelsCoverView()) {
		if (IsLeftPanelOpen()) {
			viewportWidth -= SidePanelSize.width;
			viewportOffsetX = SidePanelSize.width;
		} else if (IsRightPanelOpen()) {
			viewportWidth -= SidePanelSize.width;
		}
	}

	// We round to even for the source width and height.
	// If the width / height was odd, we copy just one extra pixel / row later on.
	const int srcWidth = (viewportWidth + 1) / 2;
	const int doubleableWidth = viewportWidth / 2;
	const int srcHeight = (out.h() + 1) / 2;
	const int doubleableHeight = out.h() / 2;

	hd::BeforeZoom(out, { { 0, 0 }, { srcWidth, srcHeight } }); // (the HD layer keeps the half-size view, to show it in HD at twice its size)
	uint8_t *src = out.at(srcWidth - 1, srcHeight - 1);
	uint8_t *dst = out.at(viewportOffsetX + viewportWidth - 1, out.h() - 1);
	const bool oddViewportWidth = (viewportWidth % 2) == 1;

	for (int hgt = 0; hgt < doubleableHeight; hgt++) {
		// Double the pixels in the line.
		for (int i = 0; i < doubleableWidth; i++) {
			*dst-- = *src;
			*dst-- = *src;
			--src;
		}

		// Copy a single extra pixel if the output width is odd.
		if (oddViewportWidth) {
			*dst-- = *src;
			--src;
		}

		// Skip the rest of the source line.
		src -= (out.pitch() - srcWidth);

		// Double the line.
		memcpy(dst - out.pitch() + 1, dst + 1, viewportWidth);

		// Skip the rest of the destination line.
		dst -= 2 * out.pitch() - viewportWidth;
	}
	if ((out.h() % 2) == 1) {
		memcpy(dst - out.pitch() + 1, dst + 1, viewportWidth);
	}
	hd::AfterZoom(out, { { viewportOffsetX, 0 }, { viewportWidth, out.h() } });
}

Displacement tileOffset;
Displacement tileShift;
int tileColumns;
int tileRows;

void CalcFirstTilePosition(Point &position, Displacement &offset)
{
	// Adjust by player offset and tile grid alignment
	const Player &myPlayer = *MyPlayer;
	offset = tileOffset;
	if (myPlayer.isWalking())
		offset += GetOffsetForWalking(myPlayer.AnimInfo, myPlayer._pdir, true);

	position += tileShift;

	// Skip rendering parts covered by the panels
	if (CanPanelsCoverView() && (IsLeftPanelOpen() || IsRightPanelOpen())) {
		const int multiplier = ZoomView ? 1 : 2;
		position += Displacement(Direction::East) * multiplier;
		offset.deltaX += -TILE_WIDTH * multiplier / 2 / 2;

		if (IsLeftPanelOpen() && !ZoomView) {
			offset.deltaX += SidePanelSize.width;
			// SidePanelSize.width accounted for in Zoom()
		}
	}

	// Draw areas moving in and out of the screen
	if (myPlayer.isWalking()) {
		switch (myPlayer._pdir) {
		case Direction::North:
		case Direction::NorthEast:
			offset.deltaY -= TILE_HEIGHT;
			position += Direction::North;
			break;
		case Direction::SouthWest:
		case Direction::West:
			offset.deltaX -= TILE_WIDTH;
			position += Direction::West;
			break;
		case Direction::NorthWest:
			offset.deltaX -= TILE_WIDTH / 2;
			offset.deltaY -= TILE_HEIGHT / 2;
			position += Direction::NorthWest;
		default:
			break;
		}
	}
}

/**
 * @brief Configure render and process screen rows
 * @param fullOut Buffer to render to
 * @param position First tile of view in dPiece coordinate
 * @param offset Amount to offset the rendering in screen space
 */
void GatherHdDynamicLighting(Point firstTile, Displacement offset)
{
	static uint32_t frameTick = 0;
	++frameTick;
	// A town in daylight has no dynamic lights; a lit town's (IsTownLit) light the squares it gives (TownDynamicLightRegion: a dark inside
	// while the local view has its roof off), the rest stays in daylight
	const bool litTown = leveltype == DTYPE_TOWN && IsTownLit();
	const bool daylight = leveltype == DTYPE_TOWN && !litTown;
	hd::SetViewTransform(firstTile, offset, daylight, frameTick);
	static std::array<uint8_t, MAXDUNX * MAXDUNY> regionBuf;
	bool anyLitSquare = litTown && hd::Enabled() && TownDynamicLightRegion(regionBuf.data());
	if (anyLitSquare) {
		// Viewport-cull: if no square in the visible tile AABB (with headroom margin for tall walls/pillars)
		// has a dynamic light region, disable dynamic lighting for this frame so daylight Tristram has zero overhead.
		const float camTx = static_cast<float>(firstTile.x) + 0.5f;
		const float camTy = static_cast<float>(firstTile.y) + 0.5f;
		const float camCx = static_cast<float>(offset.deltaX) + 32.0f;
		const float camCy = static_cast<float>(offset.deltaY) - 16.0f;
		const float vw = static_cast<float>(gnScreenWidth);
		const float vh = static_cast<float>(gnViewportHeight);
		auto screenToTx = [&](float sx, float sy) {
			return camTx + (sx - camCx) * (1.0f / 64.0f) + (sy - camCy) * (1.0f / 32.0f);
		};
		auto screenToTy = [&](float sx, float sy) {
			return camTy - (sx - camCx) * (1.0f / 64.0f) + (sy - camCy) * (1.0f / 32.0f);
		};
		const int minTx = std::clamp(static_cast<int>(std::floor(std::min({ screenToTx(0.0f, 0.0f), screenToTx(vw, 0.0f), screenToTx(0.0f, vh), screenToTx(vw, vh) }))) - 4, 0, MAXDUNX - 1);
		const int maxTx = std::clamp(static_cast<int>(std::ceil(std::max({ screenToTx(0.0f, 0.0f), screenToTx(vw, 0.0f), screenToTx(0.0f, vh), screenToTx(vw, vh) }))) + 4, 0, MAXDUNX - 1);
		const int minTy = std::clamp(static_cast<int>(std::floor(std::min({ screenToTy(0.0f, 0.0f), screenToTy(vw, 0.0f), screenToTy(0.0f, vh), screenToTy(vw, vh) }))) - 4, 0, MAXDUNY - 1);
		const int maxTy = std::clamp(static_cast<int>(std::ceil(std::max({ screenToTy(0.0f, 0.0f), screenToTy(vw, 0.0f), screenToTy(0.0f, vh), screenToTy(vw, vh) }))) + 4, 0, MAXDUNY - 1);
		bool visibleLit = false;
		for (int y = minTy; y <= maxTy && !visibleLit; ++y) {
			const uint8_t *row = &regionBuf[static_cast<size_t>(y) * MAXDUNX];
			for (int x = minTx; x <= maxTx; ++x) {
				if (row[x] != 0) {
					visibleLit = true;
					break;
				}
			}
		}
		anyLitSquare = visibleLit;
	}
	hd::SetDynamicLightRegion(litTown ? regionBuf.data() : nullptr, MAXDUNX, MAXDUNY);
	if (!hd::Enabled() || daylight || (litTown && !anyLitSquare)) {
		hd::SetDynamicLights(nullptr, 0);
		return;
	}

	static std::array<uint8_t, MAXDUNX * MAXDUNY> solidBuf;
	static std::array<uint8_t, MAXDUNX * MAXDUNY> lightBuf;
	for (int y = 0; y < MAXDUNY; ++y) {
		for (int x = 0; x < MAXDUNX; ++x) {
			const size_t idx = static_cast<size_t>(y) * MAXDUNX + x;
			solidBuf[idx] = TileHasAny({ x, y }, TileProperties::BlockLight) ? 1 : 0;
			lightBuf[idx] = static_cast<uint8_t>(std::clamp<int>(dLight[x][y], 0, 15));
		}
	}
	hd::SetOcclusionGrid(solidBuf.data(), MAXDUNX, MAXDUNY);
	hd::SetDungeonLightGrid(lightBuf.data(), MAXDUNX, MAXDUNY);

	std::array<bool, MAXLIGHTS> claimed {};
	std::vector<hd::DynamicLight> dynLights;
	dynLights.reserve(32);

	auto nudgeOutOfWall = [](Point tile, float &wx, float &wy) {
		if (!InDungeonBounds(tile) || !TileHasAny(tile, TileProperties::BlockLight)) return;
		constexpr Displacement dirs[4] = { { 1, 0 }, { 0, 1 }, { -1, 0 }, { 0, -1 } };
		for (const Displacement &d : dirs) {
			const Point n = tile + d;
			if (InDungeonBounds(n) && !TileHasAny(n, TileProperties::BlockLight)) {
				wx += static_cast<float>(d.deltaX) * 0.42f;
				wy += static_cast<float>(d.deltaY) * 0.42f;
				return;
			}
		}
	};

	// 1. Active players on this level (warm neutral lantern)
	for (const Player &player : Players) {
		if (!player.plractive || !player.isOnActiveLevel()) continue;
		float wx = static_cast<float>(player.position.tile.x) + 0.5f;
		float wy = static_cast<float>(player.position.tile.y) + 0.5f;
		float rad = static_cast<float>(std::clamp<int>(player._pLightRad, 4, 14));
		if (player.lightId >= 0 && player.lightId < MAXLIGHTS) {
			claimed[player.lightId] = true;
			const Light &l = Lights[player.lightId];
			if (!l.isInvalid) {
				wx = static_cast<float>(l.position.tile.x) + 0.5f + static_cast<float>(l.position.offset.deltaX) / 8.0f;
				wy = static_cast<float>(l.position.tile.y) + 0.5f + static_cast<float>(l.position.offset.deltaY) / 8.0f;
				if (l.radius > 0) rad = std::max(rad, static_cast<float>(l.radius));
			}
		}
		hd::DynamicLight dl;
		dl.wx = wx + 0.35f;
		dl.wy = wy + 0.35f;
		dl.wz = 1.15f;
		dl.radius = std::max(rad, 6.0f);
		dl.r = 1.00f;
		dl.g = 0.85f;
		dl.b = 0.64f;
		dl.intensity = 1.18f;
		dl.flags = hd::LightFlagWallShadow | hd::LightFlagSpriteShadow | hd::LightFlagFlicker;
		dl.id = 0x1000U + player.getId();
		if (!litTown) dynLights.push_back(dl); // (in a lit town the room's own lights light it: no hero carries a lantern indoors)

		// A hero casting a spell: its cast is a light of its spell's colour, ramping up and down with the animation
		hd::CastKind castKind = hd::CastKind::Magic;
		float castEnvelope = 0.0f;
		if (HdCastOf(player, castKind, castEnvelope))
			dynLights.push_back(hd::CastLight(castKind, castEnvelope, wx, wy, HdCastLightId(player)));
	}

	// 2. Active light-emitting objects (torches, braziers, candles, shrines)
	for (int i = 0; i < ActiveObjectCount; ++i) {
		const int oi = ActiveObjects[i];
		const Object &obj = Objects[oi];
		if (obj._olid < 0 || obj._olid >= MAXLIGHTS) continue;
		const Light &l = Lights[obj._olid];
		if (l.isInvalid || l.radius == 0) continue;
		claimed[obj._olid] = true;
		float wx = static_cast<float>(obj.position.x) + 0.5f;
		float wy = static_cast<float>(obj.position.y) + 0.5f;
		nudgeOutOfWall(obj.position, wx, wy);
		hd::DynamicLight dl;
		dl.wx = wx;
		dl.wy = wy;
		dl.radius = std::max(static_cast<float>(l.radius), 5.5f);
		if (obj.IsShrine() || IsAnyOf(obj._otype, OBJ_CAULDRON, OBJ_BLOODFTN, OBJ_PURIFYINGFTN, OBJ_MURKYFTN, OBJ_TEARFTN)) {
			dl.wz = 1.05f;
			dl.r = 1.00f;
			dl.g = 0.94f;
			dl.b = 0.68f;
			dl.intensity = 1.45f;
		} else {
			dl.wz = 1.45f;
			dl.r = 1.00f;
			dl.g = 0.58f;
			dl.b = 0.22f;
			dl.intensity = 1.65f;
		}
		dl.flags = hd::LightFlagWallShadow | hd::LightFlagSpriteShadow | hd::LightFlagFlicker | hd::LightFlagStatic;
		dl.id = 0x2000U + static_cast<uint32_t>(oi);
		dynLights.push_back(dl);
	}

	// 2b. A lit town's own lights (its fires and candles: TownConfig::lights)
	for (const LitTownLight &lit : LitTownLights()) {
		if (lit.lightId < 0 || lit.lightId >= MAXLIGHTS) continue;
		claimed[lit.lightId] = true;
		// Skip lights inside a closed-roof interior (invisible from outside; avoids binning & evaluating closed-building lights)
		if (!lit.light->exterior && TownInteriorAt(lit.light->position) >= 0 && IsHiddenByTownRoof(lit.light->position))
			continue;
		hd::DynamicLight dl = TownHdLight(*lit.light, lit.index, lit.intensity);
		nudgeOutOfWall(lit.light->position, dl.wx, dl.wy);
		dynLights.push_back(dl);
	}

	// 3. Active light-emitting missiles (fire, lightning, holy, portals)
	uint32_t missileSeq = 0;
	for (const Missile &m : Missiles) {
		++missileSeq;
		if (m._miDelFlag) continue;
		float r = 0.0f, g = 0.0f, b = 0.0f, wz = 0.90f, rad = 5.0f, inten = 1.35f;
		uint8_t flags = hd::LightFlagWallShadow | hd::LightFlagSpriteShadow | hd::LightFlagFlicker;
		bool matched = true;
		switch (m._mitype) {
		case MissileID::Firebolt:
		case MissileID::Fireball:
		case MissileID::FireWall:
		case MissileID::FlameWave:
		case MissileID::Inferno:
		case MissileID::Apocalypse:
		case MissileID::ApocalypseBoom:
		case MissileID::DiabloApocalypse:
		case MissileID::DiabloApocalypseBoom:
		case MissileID::MagmaBall:
		case MissileID::MagmaBallExplosion:
		case MissileID::FireArrow:
		case MissileID::Guardian:
		case MissileID::Elemental:
		case MissileID::Immolation:
		case MissileID::FireballBow:
			r = hd::FireLightColour.r;
			g = hd::FireLightColour.g;
			b = hd::FireLightColour.b;
			wz = 0.85f;
			rad = 6.0f;
			inten = 1.55f;
			break;
		case MissileID::Lightning:
		case MissileID::ChainLightning:
		case MissileID::ThinLightning:
		case MissileID::ChargedBolt:
		case MissileID::Nova:
		case MissileID::NovaBall:
		case MissileID::LightningWall:
		case MissileID::LightningArrow:
			r = hd::LightningLightColour.r;
			g = hd::LightningLightColour.g;
			b = hd::LightningLightColour.b;
			wz = 0.90f;
			rad = 6.5f;
			inten = 1.65f;
			break;
		case MissileID::HolyBolt:
		case MissileID::FlashBottom:
		case MissileID::FlashTop:
		case MissileID::Healing:
		case MissileID::HealOther:
		case MissileID::ResurrectBeam:
			r = hd::HolyLightColour.r;
			g = hd::HolyLightColour.g;
			b = hd::HolyLightColour.b;
			wz = 0.95f;
			rad = 5.5f;
			inten = 1.35f;
			break;
		case MissileID::TownPortal:
			r = 0.24f;
			g = 0.58f;
			b = 1.00f;
			wz = 1.10f;
			rad = 6.5f;
			inten = 1.45f;
			flags |= hd::LightFlagStatic;
			break;
		case MissileID::RedPortal:
			r = 1.00f;
			g = 0.18f;
			b = 0.14f;
			wz = 1.10f;
			rad = 6.5f;
			inten = 1.45f;
			flags |= hd::LightFlagStatic;
			break;
		default:
			matched = false;
			break;
		}
		if (!matched && (m._mlid < 0 || m._mlid >= MAXLIGHTS)) continue;
		if (m._mlid >= 0 && m._mlid < MAXLIGHTS) {
			claimed[m._mlid] = true;
			if (!matched) {
				r = 1.00f;
				g = 0.72f;
				b = 0.38f;
				rad = std::max(4.0f, static_cast<float>(Lights[m._mlid].radius));
			}
		}
		hd::DynamicLight dl;
		dl.wx = static_cast<float>(m.position.tile.x) + 0.5f + static_cast<float>(m.position.offset.deltaX) / 64.0f + static_cast<float>(m.position.offset.deltaY) / 32.0f;
		dl.wy = static_cast<float>(m.position.tile.y) + 0.5f - static_cast<float>(m.position.offset.deltaX) / 64.0f + static_cast<float>(m.position.offset.deltaY) / 32.0f;
		dl.wz = wz;
		dl.radius = rad;
		dl.r = r;
		dl.g = g;
		dl.b = b;
		dl.intensity = inten;
		dl.flags = flags;
		dl.id = 0x3000U + missileSeq;
		dynLights.push_back(dl);
	}

	// 4. Glowing monsters: the pack's glow of his type or his own (hd::TypeGlow / hd::UniqueGlow), fading out as he dies, in place of any
	// light the game gives him; else the game's light (MonsterLight / UniqueMonsterLight)
	static std::array<std::optional<Point>, MAXLIGHTS> glowLightTiles; // a glowing monster's game light, where he last was: his corpse keeps it
	for (size_t li = 0; li < MAXLIGHTS; ++li) {
		if (Lights[li].isInvalid) glowLightTiles[li] = std::nullopt;
	}
	std::array<std::optional<hd::MonsterGlow>, MaxLvlMTypes> typeGlows;
	for (size_t i = 0; i < ActiveMonsterCount; ++i) {
		const int mi = ActiveMonsters[i];
		const Monster &mon = Monsters[mi];
		hd::MonsterGlow glow;
		if (mon.isInvalid) {
			// (no glow: he is gone)
		} else if (mon.isUnique()) {
			const UniqueMonsterData &unique = UniqueMonstersData[static_cast<size_t>(mon.uniqueType)];
			glow = hd::UniqueGlow(mon.data().spritePath(), mon.data().trnFile, unique.mTrnName, unique.mName);
		} else {
			std::optional<hd::MonsterGlow> &ofType = typeGlows[mon.levelType];
			if (!ofType) ofType = hd::TypeGlow(mon.data().spritePath(), mon.data().trnFile);
			glow = *ofType;
		}
		if (glow.radius > 0.0f) {
			if (mon.lightId >= 0 && mon.lightId < MAXLIGHTS) {
				claimed[mon.lightId] = true;
				glowLightTiles[mon.lightId] = Lights[mon.lightId].position.tile;
			}
			float fade = 1.0f;
			if (mon.mode == MonsterMode::Death && mon.animInfo.numberOfFrames > 0)
				fade = hd::DyingGlow(static_cast<float>(mon.animInfo.getAnimationProgress()) / AnimationInfo::baseValueFraction);
			if (fade <= 0.0f) continue;
			// (where his walk has taken him, as his game light: SyncLightPosition)
			const DisplacementOf<int8_t> walk = mon.isWalking() ? mon.position.CalculateWalkingOffset(mon.direction, mon.animInfo) : DisplacementOf<int8_t> {};
			hd::DynamicLight dl;
			dl.wx = static_cast<float>(mon.position.tile.x) + 0.5f + static_cast<float>(walk.deltaX) / 64.0f + static_cast<float>(walk.deltaY) / 32.0f;
			dl.wy = static_cast<float>(mon.position.tile.y) + 0.5f - static_cast<float>(walk.deltaX) / 64.0f + static_cast<float>(walk.deltaY) / 32.0f;
			dl.wz = 0.90f;
			dl.radius = glow.radius;
			dl.r = glow.r;
			dl.g = glow.g;
			dl.b = glow.b;
			dl.intensity = glow.intensity * fade;
			dl.flags = hd::LightFlagWallShadow | hd::LightFlagFlicker;
			dl.id = 0x4000U + static_cast<uint32_t>(mi);
			dynLights.push_back(dl);
			continue;
		}
		if (mon.lightId < 0 || mon.lightId >= MAXLIGHTS) continue;
		const Light &l = Lights[mon.lightId];
		if (l.isInvalid || l.radius == 0) continue;
		claimed[mon.lightId] = true;
		hd::DynamicLight dl;
		dl.wx = static_cast<float>(mon.position.tile.x) + 0.5f;
		dl.wy = static_cast<float>(mon.position.tile.y) + 0.5f;
		dl.wz = 0.90f;
		dl.radius = std::max(3.5f, static_cast<float>(l.radius));
		dl.r = 1.00f;
		dl.g = 0.30f;
		dl.b = 0.12f;
		dl.intensity = 1.15f;
		dl.flags = hd::LightFlagWallShadow | hd::LightFlagSpriteShadow | hd::LightFlagFlicker;
		dl.id = 0x4000U + static_cast<uint32_t>(mi);
		dynLights.push_back(dl);
	}

	// 5. Any remaining active engine Lights[] entries
	for (int i = 0; i < ActiveLightCount; ++i) {
		const int li = ActiveLights[i];
		if (li < 0 || li >= MAXLIGHTS || claimed[li]) continue;
		const Light &l = Lights[li];
		if (l.isInvalid || l.radius == 0) continue;
		if (glowLightTiles[li] == l.position.tile) continue; // (a glowing monster's, on his corpse: his glow went out as he died)
		float wx = static_cast<float>(l.position.tile.x) + 0.5f + static_cast<float>(l.position.offset.deltaX) / 8.0f;
		float wy = static_cast<float>(l.position.tile.y) + 0.5f + static_cast<float>(l.position.offset.deltaY) / 8.0f;
		nudgeOutOfWall(l.position.tile, wx, wy);
		hd::DynamicLight dl;
		dl.wx = wx;
		dl.wy = wy;
		dl.wz = 1.25f;
		dl.radius = std::max(4.0f, static_cast<float>(l.radius));
		dl.r = 1.00f;
		dl.g = 0.62f;
		dl.b = 0.28f;
		dl.intensity = 1.15f;
		dl.flags = hd::LightFlagWallShadow | hd::LightFlagSpriteShadow | hd::LightFlagFlicker;
		dl.id = 0x5000U + static_cast<uint32_t>(li);
		dynLights.push_back(dl);
	}

	hd::SetDynamicLights(dynLights.data(), dynLights.size());
}

void DrawGame(const Surface &fullOut, Point position, Displacement offset)
{
	// Limit rendering to the view area
	const Surface &out = !ZoomView
	    ? fullOut.subregionY(0, gnViewportHeight)
	    : fullOut.subregionY(0, (gnViewportHeight + 1) / 2);

	int columns = tileColumns;
	int rows = tileRows;

	// Skip rendering parts covered by the panels
	if (CanPanelsCoverView() && (IsLeftPanelOpen() || IsRightPanelOpen())) {
		columns -= ZoomView ? 2 : 4;
	}

	UpdateMissilesRendererData();
	hd::NewScene();
	hd::ForgetView(fullOut.subregionY(0, gnViewportHeight)); // the whole view, also when zoom draws half of it and doubles that
	hd::SetLightTables(LightTables[0].data(), sizeof(LightTables));
	const PaletteRange cycled = CycledColors(leveltype);
	hd::SetCycledColors(cycled.first, cycled.last);
	hd::SetLevelColours(logical_palette.data(), static_cast<int>(leveltype));
	GatherHdDynamicLighting(position, offset);

	// Draw areas moving in and out of the screen
	if (MyPlayer->isWalking()) {
		switch (MyPlayer->_pdir) {
		case Direction::NoDirection:
			break;
		case Direction::North:
		case Direction::South:
			rows += 2;
			break;
		case Direction::NorthEast:
			columns++;
			rows += 2;
			break;
		case Direction::East:
		case Direction::West:
			columns++;
			break;
		case Direction::SouthEast:
		case Direction::SouthWest:
		case Direction::NorthWest:
			columns++;
			rows++;
			break;
		}
	}

#ifdef DUN_RENDER_STATS
	DunRenderStats.clear();
#endif

	// the roofs of a town's interiors as the local hero's view has them now (TownInterior), and the light the squares are drawn with
	UpdateTownInteriorViews(GetMillisecondsSinceStartup());
	BeginTownShelfFrame();
	QueuedShelfDraws.clear();
	QueuedLedgerDraws.clear();
	PrepareRenderLights();

	Lightmap lightmap = Lightmap::build(position, Point {} + offset,
	    gnScreenWidth, gnViewportHeight, rows, columns,
	    out.at(0, 0), out.pitch(), LightTables, FullyLitLightTable, FullyDarkLightTable,
	    RenderLights, MicroTileLen);

	{
		const hd::FloorPassScope floorPass;
		DrawFloor(out, lightmap, position, Point {} + offset, rows, columns);
	}
	DrawTileContent(out, lightmap, position, Point {} + offset, rows, columns);
	if (HasTownInteriors()) {
		DrawTownShelfItems(out);
		DrawTownRoofs(out, lightmap, position, Point {} + offset, rows, columns);
	}
	DrawOOB(out, lightmap, position, Point {} + offset, rows, columns);

	if (ZoomView) {
		Zoom(fullOut.subregionY(0, gnViewportHeight));
		hd::NewScene(); // the view was drawn at half size and doubled: its effect layers went with its half-size picture (hd::BeforeZoom)
	}

#ifdef DUN_RENDER_STATS
	std::vector<std::pair<DunRenderType, size_t>> sortedStats(DunRenderStats.begin(), DunRenderStats.end());
	c_sort(sortedStats, [](const std::pair<DunRenderType, size_t> &a, const std::pair<DunRenderType, size_t> &b) {
		return a.first.maskType == b.first.maskType
		    ? static_cast<uint8_t>(a.first.tileType) < static_cast<uint8_t>(b.first.tileType)
		    : static_cast<uint8_t>(a.first.maskType) < static_cast<uint8_t>(b.first.maskType);
	});
	Point pos { 100, 20 };
	for (size_t i = 0; i < sortedStats.size(); ++i) {
		const auto &stat = sortedStats[i];
		DrawString(out, StrCat(i, "."), Rectangle(pos, Size { 20, 16 }), { .flags = UiFlags::AlignRight });
		DrawString(out, MaskTypeToString(stat.first.maskType), { pos.x + 24, pos.y });
		DrawString(out, TileTypeToString(stat.first.tileType), { pos.x + 184, pos.y });
		DrawString(out, FormatInteger(stat.second), Rectangle({ pos.x + 354, pos.y }, Size(40, 16)), { .flags = UiFlags::AlignRight });
		pos.y += 16;
	}
#endif
}

void DrawShelfItemTooltip(const Surface &out)
{
	const bool canHoverShelf = leveltype == DTYPE_TOWN
	    && HasTownInteriors()
	    && !IsPlayerInStore()
	    && !IsVisualStoreOpen
	    && !IsStashOpen
	    && !qtextflag
	    && !gmenu_is_active()
	    && !HelpFlag
	    && !ChatLogFlag
	    && !SpellSelectFlag
	    && MyPlayer != nullptr
	    && MyPlayer->HoldItem.isEmpty()
	    && pcurs == CURSOR_HAND
	    && !GetMainPanel().contains(MousePosition)
	    && !(IsLeftPanelOpen() && GetLeftPanel().contains(MousePosition))
	    && !(IsRightPanelOpen() && GetRightPanel().contains(MousePosition));
	if (!canHoverShelf) {
		ClearHoveredShelfItem();
		ClearHoveredTownLedger();
		return;
	}

	UpdateHoveredShelfItem(MousePosition);
	const std::optional<RenderedShelfItem> &hovered = GetHoveredShelfItem();
	if (!hovered.has_value()) {
		UpdateHoveredTownLedger(MousePosition);
		const std::optional<RenderedTownLedger> &hoveredLedger = GetHoveredTownLedger();
		if (!hoveredLedger.has_value())
			return;
		const TownLedger &ledger = hoveredLedger->config;
		const int lineHeight = IsSmallFontTall() ? 18 : 14;
		constexpr int PadX = 10;
		constexpr int PadY = 6;
		const int maxTextWidth = std::max({ GetLineWidth(ledger.title), GetLineWidth(ledger.hint), 140 });
		const int boxW = std::min(maxTextWidth + PadX * 2, std::max(140, gnScreenWidth - 16));
		const int boxH = PadY * 2 + 2 * lineHeight;
		int boxX = hoveredLedger->bounds.position.x + hoveredLedger->bounds.size.width / 2 - boxW / 2;
		int boxY = hoveredLedger->bounds.position.y - boxH - 8;
		if (boxY < 4)
			boxY = hoveredLedger->bounds.position.y + hoveredLedger->bounds.size.height + 8;
		boxX = std::clamp(boxX, 4, std::max(4, gnScreenWidth - boxW - 4));
		boxY = std::clamp(boxY, 4, std::max(4, gnViewportHeight - boxH - 4));

		const Rectangle box { { boxX, boxY }, { boxW, boxH } };
		DrawHalfTransparentRectTo(out, box.position.x, box.position.y, box.size.width, box.size.height);
		DrawHalfTransparentRectTo(out, box.position.x, box.position.y, box.size.width, box.size.height);
		UnsafeDrawBorder2px(out, box, PAL8_YELLOW + 2);

		const int textX = box.position.x + PadX;
		const int textW = box.size.width - PadX * 2;
		const UiFlags titleColor = ledger.isPremium ? UiFlags::ColorGold : UiFlags::ColorWhite;
		DrawString(out, ledger.title, { { textX, box.position.y + PadY }, { textW, lineHeight } }, { .flags = titleColor | UiFlags::AlignCenter });
		DrawString(out, ledger.hint, { { textX, box.position.y + PadY + lineHeight }, { textW, lineHeight } }, { .flags = UiFlags::ColorWhitegold | UiFlags::AlignCenter });
		return;
	}
	ClearHoveredTownLedger();

	const Item *item = GetShelfItem(hovered->vendor, hovered->itemIndex);
	if (item == nullptr)
		return;

	const ShelfTooltipData tooltip = BuildShelfTooltipData(*item);
	const std::string priceText = FormatRuntime(_("Price: {:s} gold"), FormatInteger(tooltip.price));
	const std::string_view hintText = _("Click to buy");

	const int lineHeight = IsSmallFontTall() ? 18 : 14;
	constexpr int PadX = 10;
	constexpr int PadY = 6;
	constexpr int PriceGap = 4;

	int maxTextWidth = std::max({ GetLineWidth(tooltip.title), GetLineWidth(priceText), GetLineWidth(hintText), 120 });
	for (const ShelfTooltipLine &line : tooltip.lines) {
		maxTextWidth = std::max(maxTextWidth, GetLineWidth(line.text));
	}

	const int boxW = std::min(maxTextWidth + PadX * 2, std::max(140, gnScreenWidth - 16));
	const int totalLines = 1 + static_cast<int>(tooltip.lines.size()) + 2;
	const int boxH = PadY * 2 + totalLines * lineHeight + PriceGap;

	int boxX = hovered->bounds.position.x + hovered->bounds.size.width / 2 - boxW / 2;
	int boxY = hovered->bounds.position.y - boxH - 8;
	if (boxY < 4) {
		boxY = hovered->bounds.position.y + hovered->bounds.size.height + 8;
	}
	boxX = std::clamp(boxX, 4, std::max(4, gnScreenWidth - boxW - 4));
	boxY = std::clamp(boxY, 4, std::max(4, gnViewportHeight - boxH - 4));

	const Rectangle box { { boxX, boxY }, { boxW, boxH } };
	DrawHalfTransparentRectTo(out, box.position.x, box.position.y, box.size.width, box.size.height);
	DrawHalfTransparentRectTo(out, box.position.x, box.position.y, box.size.width, box.size.height);
	UnsafeDrawBorder2px(out, box, PAL8_YELLOW + 2);

	const int textX = box.position.x + PadX;
	const int textW = box.size.width - PadX * 2;
	int curY = box.position.y + PadY;

	DrawString(out, tooltip.title, { { textX, curY }, { textW, lineHeight } }, { .flags = tooltip.titleColor | UiFlags::AlignCenter });
	curY += lineHeight;

	for (const ShelfTooltipLine &line : tooltip.lines) {
		DrawString(out, line.text, { { textX, curY }, { textW, lineHeight } }, { .flags = line.color | UiFlags::AlignCenter });
		curY += lineHeight;
	}

	curY += PriceGap;
	const UiFlags priceColor = tooltip.canAfford ? UiFlags::ColorGold : UiFlags::ColorRed;
	DrawString(out, priceText, { { textX, curY }, { textW, lineHeight } }, { .flags = priceColor | UiFlags::AlignCenter });
	curY += lineHeight;

	DrawString(out, hintText, { { textX, curY }, { textW, lineHeight } }, { .flags = UiFlags::ColorWhitegold | UiFlags::AlignCenter });
}

/**
 * @brief Start rendering of screen, town variation
 * @param out Buffer to render to
 * @param startPosition Center of view in dPiece coordinates
 */
void DrawView(const Surface &out, Point startPosition)
{
#ifdef _DEBUG
	DebugCoordsMap.clear();
#endif
	Displacement offset = {};
	CalcFirstTilePosition(startPosition, offset);
	DrawGame(out, startPosition, offset);
	if (AutomapActive) {
		DrawAutomap(out.subregionY(0, gnViewportHeight));
	}
#ifdef _DEBUG
	bool debugGridTextNeeded = IsDebugGridTextNeeded();
	if (debugGridTextNeeded || DebugGrid) {
		// force redrawing or debug stuff stays on panel on 640x480 resolution
		RedrawEverything();
		std::string debugGridText;
		bool megaTiles = IsDebugGridInMegatiles();

		for (auto [dunCoordVal, pixelCoords] : DebugCoordsMap) {
			Point dunCoords = { dunCoordVal % MAXDUNX, dunCoordVal / MAXDUNX };
			if (megaTiles && (dunCoords.x % 2 == 1 || dunCoords.y % 2 == 1))
				continue;
			if (megaTiles)
				pixelCoords += Displacement { 0, TILE_HEIGHT / 2 };
			if (ZoomView)
				pixelCoords *= 2;
			if (debugGridTextNeeded && GetDebugGridText(dunCoords, debugGridText)) {
				Size tileSize = { TILE_WIDTH, TILE_HEIGHT };
				if (ZoomView)
					tileSize *= 2;
				DrawString(out, debugGridText, { pixelCoords - Displacement { 0, tileSize.height }, tileSize },
				    { .flags = UiFlags::ColorRed | UiFlags::AlignCenter | UiFlags::VerticalCenter });
			}
			if (DebugGrid) {
				int halfTileWidth = TILE_WIDTH / 2;
				int halfTileHeight = TILE_HEIGHT / 2;
				if (ZoomView) {
					halfTileWidth *= 2;
					halfTileHeight *= 2;
				}
				const Point center { pixelCoords.x + halfTileWidth, pixelCoords.y - halfTileHeight };

				if (megaTiles) {
					halfTileWidth *= 2;
					halfTileHeight *= 2;
				}

				const uint8_t col = PAL16_BEIGE;
				for (const auto &[originX, dx] : { std::pair(center.x - halfTileWidth, 1), std::pair(center.x + halfTileWidth, -1) }) {
					// We only need to draw half of the grid cell boundaries (one triangle).
					// The other triangle will be drawn when drawing the adjacent grid cells.
					const int dy = 1;
					Point from { originX, center.y };
					int height = halfTileHeight;
					if (out.InBounds(from) && out.InBounds(from + Displacement { 2 * dx * height, dy * height })) {
						uint8_t *dst = out.at(from.x, from.y);
						const int pitch = out.pitch();
						while (height-- > 0) {
							*dst = col;
							dst += dx;
							*dst = col;
							dst += dx;
							dst += static_cast<ptrdiff_t>(dy * pitch);
						}
					} else {
						while (height-- > 0) {
							out.SetPixel(from, col);
							from.x += dx;
							out.SetPixel(from, col);
							from.x += dx;
							from.y += dy;
						}
					}
				}
			}
		}
	}
#endif
	DrawItemNameLabels(out);
	DrawShelfItemTooltip(out);
	DrawMonsterHealthBar(out);
	DrawFloatingNumbers(out, startPosition, offset);

	if (IsPlayerInStore() && !qtextflag)
		DrawSText(out);
	if (invflag) {
		DrawInv(out);
	} else if (SpellbookFlag) {
		DrawSpellBook(out);
	}

	DrawDurIcon(out);

	DrawLevelButton(out);

	if (CharFlag) {
		DrawChr(out);
	} else if (QuestLogIsOpen) {
		DrawQuestLog(out);
	} else if (IsStashOpen) {
		DrawStash(out);
	} else if (IsVisualStoreOpen) {
		DrawVisualStore(out);
	}

	if (ShowUniqueItemInfoBox) {
		DrawUniqueInfo(out);
	}
	if (qtextflag) {
		DrawQText(out);
	}
	if (SpellSelectFlag) {
		DrawSpellList(out);
	}
	if (DropGoldFlag) {
		DrawGoldSplit(out);
	}
	DrawGoldWithdraw(out);
	if (HelpFlag) {
		DrawHelp(out);
	}
	if (ChatLogFlag) {
		DrawChatLog(out);
	}
#ifdef DEVILUTIONX_SCORING
	if (ScoreBoardFlag) {
		DrawScoreBoard(out);
	}
#endif
	if (MyPlayerIsDead) {
		RedBack(out);
		DrawDeathText(out);
	} else if (PauseMode != 0) {
		gmenu_draw_pause(out);
	}
	if (IsDiabloMsgAvailable()) {
		DrawDiabloMsg(out.subregionY(0, out.h() - GetMainPanel().size.height));
	}

	DrawControllerModifierHints(out);
	DrawPlrMsg(out);
	gmenu_draw(out);
	doom_draw(out);
	DrawInfoBox(out);
	UpdateLifeManaPercent(); // Update life/mana totals before rendering any portion of the flask.
	DrawLifeFlaskUpper(out);
	DrawManaFlaskUpper(out);
}

/**
 * @brief Display the current average FPS over 1 sec
 */
void DrawFPS(const Surface &out)
{
	static int framesSinceLastUpdate = 0;
	static std::string_view formatted {};

	if (!frameflag || !gbActive) {
		return;
	}

	framesSinceLastUpdate++;
	const uint32_t runtimeInMs = SDL_GetTicks();
	const uint32_t msSinceLastUpdate = runtimeInMs - lastFpsUpdateInMs;
	if (msSinceLastUpdate >= 1000) {
		lastFpsUpdateInMs = runtimeInMs;
		constexpr int FpsPow10 = 10;
		const uint32_t fps = 1000 * FpsPow10 * framesSinceLastUpdate / msSinceLastUpdate;
		framesSinceLastUpdate = 0;

		static char buf[15] {};
		const char *end = fps >= 100 * FpsPow10
		    ? BufCopy(buf, fps / FpsPow10, " FPS")
		    : BufCopy(buf, fps / FpsPow10, ".", fps % FpsPow10, " FPS");
		formatted = { buf, static_cast<std::string_view::size_type>(end - buf) };
	};
	DrawString(out, formatted, Point { 8, 8 }, { .flags = UiFlags::ColorRed });
}

/**
 * @brief Update part of the screen from the back buffer
 */
void DoBlitScreen(Rectangle area)
{
#ifdef DEBUG_DO_BLIT_SCREEN
	const Surface &out = GlobalBackBuffer();
	const uint8_t debugColor = PAL8_RED;
	DrawHorizontalLine(out, area.position, area.size.width, debugColor);
	DrawHorizontalLine(out, area.position + Displacement { 0, area.size.height - 1 }, area.size.width, debugColor);
	DrawVerticalLine(out, area.position, area.size.height, debugColor);
	DrawVerticalLine(out, area.position + Displacement { area.size.width - 1, 0 }, area.size.height, debugColor);
#endif
	SDL_Rect srcRect = MakeSdlRect(area);
	SDL_Rect dstRect = MakeSdlRect(area);
	BltFast(&srcRect, &dstRect);
}

/**
 * @brief Check render pipeline and update individual screen parts
 * @param out Output surface.
 * @param dwHgt Section of screen to update from top to bottom
 * @param drawDesc Render info box
 * @param drawHp Render health bar
 * @param drawMana Render mana bar
 * @param drawSbar Render belt
 * @param drawBtn Render panel buttons
 */
void DrawMain(int dwHgt, bool drawDesc, bool drawHp, bool drawMana, bool drawSbar, bool drawBtn)
{
	if (!gbActive) {
		return;
	}

	assert(dwHgt >= 0 && dwHgt <= gnScreenHeight);

	if (dwHgt > 0) {
		DoBlitScreen({ { 0, 0 }, { gnScreenWidth, dwHgt } });
	}
	if (dwHgt < gnScreenHeight) {
		const Point mainPanelPosition = GetMainPanel().position;
		if (drawSbar) {
			DoBlitScreen({ mainPanelPosition + Displacement { 204, 5 }, { 232, 28 } });
		}
		if (drawDesc) {
			if (ChatFlag) {
				// When chat input is displayed, the belt is hidden and the chat moves up.
				DoBlitScreen({ mainPanelPosition + Displacement { 171, 6 }, { 298, 116 } });
			} else {
				DoBlitScreen({ mainPanelPosition + Displacement { InfoBoxRect.position.x, InfoBoxRect.position.y }, { InfoBoxRect.size } });
			}
		}
		if (drawMana) {
			DoBlitScreen({ mainPanelPosition + Displacement { 460, 0 }, { 88, 72 } });
			DoBlitScreen({ mainPanelPosition + Displacement { 564, 64 }, { 56, 56 } });
		}
		if (drawHp) {
			DoBlitScreen({ mainPanelPosition + Displacement { 96, 0 }, { 88, 72 } });
		}
		if (drawBtn) {
			DoBlitScreen({ mainPanelPosition + Displacement { 8, 7 }, { 74, 114 } });
			DoBlitScreen({ mainPanelPosition + Displacement { 559, 7 }, { 74, 48 } });
			if (gbIsMultiplayer) {
				DoBlitScreen({ mainPanelPosition + Displacement { 86, 91 }, { 34, 32 } });
				DoBlitScreen({ mainPanelPosition + Displacement { 526, 91 }, { 34, 32 } });
			}
		}
		if (PrevCursorRect.size.width != 0 && PrevCursorRect.size.height != 0) {
			DoBlitScreen(PrevCursorRect);
		}
		const Rectangle &cursorRect = GetDrawnCursor().rect;
		if (cursorRect.size.width != 0 && cursorRect.size.height != 0) {
			DoBlitScreen(cursorRect);
		}
	}
}

void OptionShowFPSChanged()
{
	if (*GetOptions().Graphics.showFPS)
		EnableFrameCount();
	else
		frameflag = false;
}
const auto OptionChangeHandlerShowFPS = (GetOptions().Graphics.showFPS.SetValueChangedCallback(OptionShowFPSChanged), true);

} // namespace

Displacement GetOffsetForWalking(const AnimationInfo &animationInfo, const Direction dir, bool cameraMode /*= false*/)
{
	// clang-format off
	//                                           South,        SouthWest,    West,         NorthWest,    North,        NorthEast,     East,         SouthEast,
	constexpr Displacement MovingOffset[8]   = { {   0,  32 }, { -32,  16 }, { -64,   0 }, { -32, -16 }, {   0, -32 }, {  32, -16 },  {  64,   0 }, {  32,  16 } };
	// clang-format on

	const uint8_t animationProgress = animationInfo.getAnimationProgress();
	Displacement offset = MovingOffset[static_cast<size_t>(dir)];
	offset *= animationProgress;
	offset /= AnimationInfo::baseValueFraction;

	if (cameraMode) {
		offset = -offset;
	}

	return offset;
}

void ClearCursor() // CODE_FIX: this was supposed to be in cursor.cpp
{
	PrevCursorRect = {};
}

void ShiftGrid(Point *offset, int horizontal, int vertical)
{
	offset->x += vertical + horizontal;
	offset->y += vertical - horizontal;
}

int RowsCoveredByPanel()
{
	const auto &mainPanelSize = GetMainPanel().size;
	if (GetScreenWidth() <= mainPanelSize.width) {
		return 0;
	}

	int rows = mainPanelSize.height / TILE_HEIGHT;
	if (ZoomView) {
		rows /= 2;
	}

	return rows;
}

void CalcTileOffset(int *offsetX, int *offsetY)
{
	const uint16_t screenWidth = GetScreenWidth();
	const uint16_t viewportHeight = GetViewportHeight();

	int x;
	int y;

	if (!ZoomView) {
		x = screenWidth % TILE_WIDTH;
		y = viewportHeight % TILE_HEIGHT;
	} else {
		x = (screenWidth / 2) % TILE_WIDTH;
		y = (viewportHeight / 2) % TILE_HEIGHT;
	}

	if (x != 0)
		x = (TILE_WIDTH - x) / 2;
	if (y != 0)
		y = (TILE_HEIGHT - y) / 2;

	*offsetX = x;
	*offsetY = y;
}

void TilesInView(int *rcolumns, int *rrows)
{
	const uint16_t screenWidth = GetScreenWidth();
	const uint16_t viewportHeight = GetViewportHeight();

	int columns = screenWidth / TILE_WIDTH;
	if ((screenWidth % TILE_WIDTH) != 0) {
		columns++;
	}
	int rows = viewportHeight / TILE_HEIGHT;
	if ((viewportHeight % TILE_HEIGHT) != 0) {
		rows++;
	}

	if (ZoomView) {
		// Half the number of tiles, rounded up
		if ((columns & 1) != 0) {
			columns++;
		}
		columns /= 2;
		if ((rows & 1) != 0) {
			rows++;
		}
		rows /= 2;
	}

	*rcolumns = columns;
	*rrows = rows;
}

void CalcViewportGeometry()
{
	const int zoomFactor = ZoomView ? 2 : 1;
	const int screenWidth = GetScreenWidth() / zoomFactor;
	const int screenHeight = GetScreenHeight() / zoomFactor;
	const int panelHeight = GetMainPanel().size.height / zoomFactor;
	const int pixelsToPanel = screenHeight - panelHeight;
	Point playerPosition { screenWidth / 2, pixelsToPanel / 2 };

	if (ZoomView)
		playerPosition.y += TILE_HEIGHT / 4;

	const int tilesToTop = (playerPosition.y + TILE_HEIGHT - 1) / TILE_HEIGHT;
	const int tilesToLeft = (playerPosition.x + TILE_WIDTH - 1) / TILE_WIDTH;

	// Location of the center of the tile from which to start rendering, relative to the viewport origin
	Point startPosition = playerPosition - Displacement { tilesToLeft * TILE_WIDTH, tilesToTop * TILE_HEIGHT };

	// Position of the tile from which to start rendering in tile space,
	// relative to the tile the player character occupies
	tileShift = { 0, 0 };
	tileShift += Displacement(Direction::North) * tilesToTop;
	tileShift += Displacement(Direction::West) * tilesToLeft;

	// The rendering loop expects to start on a row with fewer columns
	if (tilesToLeft * TILE_WIDTH >= playerPosition.x) {
		startPosition += Displacement { TILE_WIDTH / 2, -TILE_HEIGHT / 2 };
		tileShift += Displacement(Direction::NorthEast);
	} else if (tilesToTop * TILE_HEIGHT < playerPosition.y) {
		// There is one row above the current row that needs to be rendered,
		// but we skip to the row above it because it has too many columns
		startPosition += Displacement { 0, -TILE_HEIGHT };
		tileShift += Displacement(Direction::North);
	}

	// Location of the bottom-left corner of the bounding box around the
	// tile from which to start rendering, relative to the viewport origin
	tileOffset = { startPosition.x - (TILE_WIDTH / 2), startPosition.y + (TILE_HEIGHT / 2) - 1 };

	// Compute the number of rows to be rendered as well as
	// the number of columns to be rendered in the first row
	const int viewportHeight = GetViewportHeight() / zoomFactor;
	const Point renderStart = startPosition - Displacement { TILE_WIDTH / 2, TILE_HEIGHT / 2 };
	tileRows = (viewportHeight - renderStart.y + TILE_HEIGHT / 2 - 1) / (TILE_HEIGHT / 2);
	tileColumns = (screenWidth - renderStart.x + TILE_WIDTH - 1) / TILE_WIDTH;
}

Point GetScreenPosition(Point tile)
{
	Point firstTile = ViewPosition;
	Displacement offset = {};
	CalcFirstTilePosition(firstTile, offset);

	const Displacement delta = firstTile - tile;

	Point position {};
	position += delta.worldToScreen();
	position += offset;
	return position;
}

extern SDL_Surface *PalSurface;

void ClearScreenBuffer()
{
	if (HeadlessMode)
		return;

	assert(PalSurface != nullptr);
	SDL_FillSurfaceRect(PalSurface, nullptr, 0);
	hd::NewScene();
}

#ifdef _DEBUG
void ScrollView()
{
	if (!MyPlayer->HoldItem.isEmpty())
		return;

	if (MousePosition.x < 20) {
		if (dmaxPosition.y - 1 <= ViewPosition.y || dminPosition.x >= ViewPosition.x) {
			if (dmaxPosition.y - 1 > ViewPosition.y) {
				ViewPosition.y++;
			}
			if (dminPosition.x < ViewPosition.x) {
				ViewPosition.x--;
			}
		} else {
			ViewPosition.y++;
			ViewPosition.x--;
		}
	}
	if (MousePosition.x > gnScreenWidth - 20) {
		if (dmaxPosition.x - 1 <= ViewPosition.x || dminPosition.y >= ViewPosition.y) {
			if (dmaxPosition.x - 1 > ViewPosition.x) {
				ViewPosition.x++;
			}
			if (dminPosition.y < ViewPosition.y) {
				ViewPosition.y--;
			}
		} else {
			ViewPosition.y--;
			ViewPosition.x++;
		}
	}
	if (MousePosition.y < 20) {
		if (dminPosition.y >= ViewPosition.y || dminPosition.x >= ViewPosition.x) {
			if (dminPosition.y < ViewPosition.y) {
				ViewPosition.y--;
			}
			if (dminPosition.x < ViewPosition.x) {
				ViewPosition.x--;
			}
		} else {
			ViewPosition.x--;
			ViewPosition.y--;
		}
	}
	if (MousePosition.y > gnScreenHeight - 20) {
		if (dmaxPosition.y - 1 <= ViewPosition.y || dmaxPosition.x - 1 <= ViewPosition.x) {
			if (dmaxPosition.y - 1 > ViewPosition.y) {
				ViewPosition.y++;
			}
			if (dmaxPosition.x - 1 > ViewPosition.x) {
				ViewPosition.x++;
			}
		} else {
			ViewPosition.x++;
			ViewPosition.y++;
		}
	}
}
#endif

void EnableFrameCount()
{
	frameflag = true;
	lastFpsUpdateInMs = SDL_GetTicks();
}

void scrollrt_draw_game_screen()
{
	if (HeadlessMode)
		return;

	int hgt = 0;

	if (IsRedrawEverything()) {
		RedrawComplete();
		hgt = gnScreenHeight;
	}

	const Surface &out = GlobalBackBuffer();
	UndrawCursor(out);
	DrawCursor(out);
	DrawMain(hgt, false, false, false, false, false);

	RenderPresent();
}

void DrawAndBlit()
{
	if (!gbRunGame || HeadlessMode) {
		return;
	}

	int hgt = 0;
	bool drawHealth = IsRedrawComponent(PanelDrawComponent::Health);
	bool drawMana = IsRedrawComponent(PanelDrawComponent::Mana);
	bool drawControlButtons = IsRedrawComponent(PanelDrawComponent::ControlButtons);
	bool drawBelt = IsRedrawComponent(PanelDrawComponent::Belt);
	const bool drawChatInput = ChatFlag;
	bool drawInfoBox = false;
	bool drawCtrlPan = false;

	const Rectangle &mainPanel = GetMainPanel();

	if (gnScreenWidth > mainPanel.size.width || IsRedrawEverything()) {
		drawHealth = true;
		drawMana = true;
		drawControlButtons = true;
		drawBelt = true;
		drawInfoBox = false;
		drawCtrlPan = true;
		hgt = gnScreenHeight;
	} else if (IsRedrawViewport()) {
		drawInfoBox = true;
		drawCtrlPan = false;
		hgt = gnViewportHeight;
	}

	const Surface &out = GlobalBackBuffer();
	UndrawCursor(out);

	nthread_UpdateProgressToNextGameTick();

	this_sdl_thread::yield();
	using PerfClock = std::chrono::steady_clock;
	PerfClock::time_point perfAt;
	if (hd::perf::On) perfAt = PerfClock::now();
	DrawView(out, ViewPosition);
	if (hd::perf::On) {
		hd::perf::Add(hd::perf::DrawView, perfAt);
		perfAt = PerfClock::now();
	}
	if (drawCtrlPan) {
		DrawMainPanel(out);
	}
	if (drawHealth) {
		DrawLifeFlaskLower(out, !drawCtrlPan);
	}
	if (drawMana) {
		DrawManaFlaskLower(out, !drawCtrlPan);

		DrawSpell(out);
	}
	if (drawControlButtons) {
		DrawMainPanelButtons(out);
	}
	if (drawBelt) {
		DrawInvBelt(out);
	}
	if (drawChatInput) {
		DrawChatBox(out);
	}
	DrawXPBar(out);
	if (*GetOptions().Gameplay.showHealthValues)
		DrawFlaskValues(out, { mainPanel.position.x + 134, mainPanel.position.y + 28 }, MyPlayer->_pHitPoints >> 6, MyPlayer->_pMaxHP >> 6);
	if (*GetOptions().Gameplay.showManaValues)
		DrawFlaskValues(out, { mainPanel.position.x + mainPanel.size.width - 138, mainPanel.position.y + 28 },
		    (HasAnyOf(InspectPlayer->_pIFlags, ItemSpecialEffect::NoMana) || MyPlayer->hasNoMana()) ? 0 : MyPlayer->_pMana >> 6,
		    HasAnyOf(InspectPlayer->_pIFlags, ItemSpecialEffect::NoMana) ? 0 : MyPlayer->_pMaxMana >> 6);
	if (*GetOptions().Gameplay.floatingInfoBox)
		DrawFloatingInfoBox(out);

	if (*GetOptions().Gameplay.showMultiplayerPartyInfo && PartySidePanelOpen)
		DrawPartyMemberInfoPanel(out);

	DrawCursor(out);

	DrawFPS(out);

	lua::GameDrawComplete();

	if (hd::perf::On) hd::perf::Add(hd::perf::DrawUi, perfAt);
	this_sdl_thread::yield();
	{
		const hd::perf::Timer timer(hd::perf::DrawMain);
		DrawMain(hgt, drawInfoBox, drawHealth, drawMana, drawBelt, drawControlButtons);
	}

#ifdef _DEBUG
	DrawConsole(out);
#endif

	RedrawComplete();
	for (const PanelDrawComponent component : enum_values<PanelDrawComponent>()) {
		if (IsRedrawComponent(component)) {
			RedrawComponentComplete(component);
		}
	}

	RenderPresent();
}

} // namespace devilution
