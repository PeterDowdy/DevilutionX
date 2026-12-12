// Stubbed implementations of effects for the NOSOUND mode.
#include "effects.h"

#include <expected>
#include <string>
#include <string_view>

#include <magic_enum/magic_enum.hpp>

#include "appfat.h"
#include "data/file.hpp"
#include "data/record_reader.hpp"
#include "engine/random.hpp"
#include "utils/format.hpp"
#include "utils/language.h"

namespace devilution {
int sfxdelay;
SfxID sfxdnum;

namespace {
bool EffectsDataLoaded = false;
} // namespace

bool effect_is_playing(SfxID nSFX) { return false; }
void stream_stop() { }
void PlaySFX(SfxID psfx)
{
	switch (psfx) {
	case SfxID::Warrior69:
	case SfxID::Sorceror69:
	case SfxID::Rogue69:
	case SfxID::Monk69:
	case SfxID::Swing:
	case SfxID::SpellAcid:
	case SfxID::OperateShrine:
	case SfxID::Warrior14:
	case SfxID::Warrior15:
	case SfxID::Warrior16:
	case SfxID::Warrior2:
	case SfxID::Rogue14:
	case SfxID::Sorceror14:
	case SfxID::Monk14:
		AdvanceRndSeed();
		break;
	default:
		break;
	}
}
void PlaySfxLoc(SfxID psfx, Point position, bool randomizeByCategory)
{
	if (!randomizeByCategory)
		return;

	PlaySFX(psfx);
}
void sound_stop() { }
void sound_update() { }
void effects_cleanup_sfx(bool fullUnload)
{
	if (fullUnload) EffectsDataLoaded = false;
}
void sound_init() { }
void ui_sound_init() { }
void EnsureEffectsDataLoaded()
{
	if (EffectsDataLoaded) return;
	// Without sound only the IDs matter: textdat.tsv may name the ones effects.tsv adds.
	const std::string_view filename = "txtdata\\sound\\effects.tsv";
	DataFile dataFile = DataFile::loadOrDie(filename);
	dataFile.skipHeaderOrDie(filename);
	ClearAdditionalSfxIds();
	for (DataFileRecord record : dataFile) {
		RecordReader reader { record, filename };
		std::string id;
		reader.readString("id", id);
		const std::expected<SfxID, std::string> sfxId = RegisterSfxId(id);
		if (!sfxId.has_value()) {
			DisplayFatalErrorAndExit(_("Loading Sound Effects Failed"), FormatRuntime("{}: {}", id, sfxId.error()));
		}
	}
	EffectsDataLoaded = true;
}
void effects_play_sound(SfxID id) { }
int GetSFXLength(SfxID nSFX) { return 0; }

std::expected<HeroSpeech, std::string> ParseHeroSpeech(std::string_view value)
{
	const std::optional<HeroSpeech> enumValueOpt = magic_enum::enum_cast<HeroSpeech>(value);
	if (enumValueOpt.has_value()) {
		return enumValueOpt.value();
	}
	return std::unexpected("Unknown enum value.");
}
} // namespace devilution
