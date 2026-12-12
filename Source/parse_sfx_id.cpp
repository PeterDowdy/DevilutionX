#include "parse_sfx_id.hpp"

#include <cstdint>
#include <limits>
#include <optional>

#include <ankerl/unordered_dense.h>
#include <magic_enum/magic_enum.hpp>

namespace devilution {

namespace {

constexpr size_t NumDefaultSfxIds = static_cast<size_t>(SfxID::LAST) + 1;

/** effects.tsv IDs that are not SfxID names, mapped to the IDs they were given after SfxID::LAST. */
ankerl::unordered_dense::map<std::string, int16_t> AdditionalSfxIdStringsToIndices;

} // namespace

std::expected<SfxID, std::string> ParseSfxId(std::string_view value)
{
	const std::optional<SfxID> enumValueOpt = magic_enum::enum_cast<SfxID>(value);
	if (enumValueOpt.has_value()) {
		return enumValueOpt.value();
	}
	const auto findIt = AdditionalSfxIdStringsToIndices.find(std::string(value));
	if (findIt != AdditionalSfxIdStringsToIndices.end()) {
		return static_cast<SfxID>(findIt->second);
	}
	return std::unexpected("Unknown enum value.");
}

std::expected<SfxID, std::string> RegisterSfxId(std::string_view name)
{
	const std::optional<SfxID> enumValueOpt = magic_enum::enum_cast<SfxID>(name);
	if (enumValueOpt.has_value()) {
		if (*enumValueOpt == SfxID::None)
			return std::unexpected("None is not a sound effect.");
		return enumValueOpt.value();
	}
	if (name.empty())
		return std::unexpected("A sound effect needs an ID.");
	const size_t index = NumSfxIds();
	if (index > static_cast<size_t>(std::numeric_limits<int16_t>::max()))
		return std::unexpected("Too many sound effects.");
	const auto [it, inserted] = AdditionalSfxIdStringsToIndices.emplace(std::string(name), static_cast<int16_t>(index));
	if (!inserted)
		return std::unexpected("A sound effect with this ID already exists.");
	return static_cast<SfxID>(it->second);
}

void ClearAdditionalSfxIds()
{
	AdditionalSfxIdStringsToIndices.clear();
}

size_t NumSfxIds()
{
	return NumDefaultSfxIds + AdditionalSfxIdStringsToIndices.size();
}

} // namespace devilution
