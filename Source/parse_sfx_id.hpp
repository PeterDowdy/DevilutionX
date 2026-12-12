#pragma once

#include <cstddef>
#include <expected>
#include <string>
#include <string_view>

#include "sound_effect_enums.h"

namespace devilution {

/**
 * @brief The sound effect an effects.tsv ID names: an SfxID, or an ID that effects.tsv added after SfxID::LAST.
 */
std::expected<SfxID, std::string> ParseSfxId(std::string_view value);

/**
 * @brief The slot of an effects.tsv row: its SfxID when the ID names one, otherwise the next free ID after SfxID::LAST.
 *
 * This lets data and mods add sound effects (e.g. voice lines for textdat.tsv) by name, with no C++ change.
 * The 1997 sound effects keep their IDs.
 */
std::expected<SfxID, std::string> RegisterSfxId(std::string_view name);

/** @brief Forgets the IDs effects.tsv added after SfxID::LAST, before it is loaded again. */
void ClearAdditionalSfxIds();

/** @brief The number of sound effect IDs: the SfxID values and the IDs effects.tsv added. */
size_t NumSfxIds();

} // namespace devilution
