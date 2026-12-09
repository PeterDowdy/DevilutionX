#include "DiabloUI/hero/selhero.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#ifdef USE_SDL3
#include <SDL3/SDL_rect.h>
#include <SDL3/SDL_timer.h>
#else
#include <SDL.h>
#endif

#include "DiabloUI/diabloui.h"
#include "DiabloUI/dialogs.h"
#include "DiabloUI/hero/hero_panels.hpp"
#include "DiabloUI/multi/selgame.h"
#include "DiabloUI/scrollbar.h"
#include "DiabloUI/selok.h"
#include "DiabloUI/selyesno.h"
#include "DiabloUI/ui_flags.hpp"
#include "DiabloUI/ui_item.h"
#include "controls/control_mode.hpp"
#include "diablo.h"
#include "engine/assets.hpp"
#include "engine/point.hpp"
#include "engine/render/hd.hpp"
#include "engine/render/primitive_render.hpp"
#include "engine/render/text_render.hpp"
#include "engine/surface.hpp"
#include "game_mode.hpp"
#include "levels/gendung.h"
#include "options.h"
#include "pfile.h"
#include "tables/playerdat.hpp"
#include "utils/display.h"
#include "utils/enum_traits.h"
#include "utils/format.hpp"
#include "utils/is_of.hpp"
#include "utils/language.h"
#include "utils/sdl_compat.h"
#include "utils/sdl_geometry.h"
#include "utils/str_cat.hpp"
#include "utils/ui_fwd.h"
#include "utils/utf8.hpp"

namespace devilution {

bool selhero_endMenu;
bool selhero_isMultiPlayer;

bool (*gfnHeroInfo)(bool (*fninfofunc)(_uiheroinfo *));
bool (*gfnHeroCreate)(_uiheroinfo *);
void (*gfnHeroStats)(HeroClass, _uidefaultstats *);

namespace {

std::size_t selhero_SaveCount = 0;
_uiheroinfo selhero_heros[MAX_CHARACTERS];
_uiheroinfo selhero_heroInfo;
char textStats[6][4];
const char *title = "";
_selhero_selections selhero_result;
bool selhero_navigateYesNo;
bool selhero_isSavegame;

std::vector<std::unique_ptr<UiItemBase>> vecSelHeroDialog;
std::vector<std::unique_ptr<UiListItem>> vecSelHeroDlgItems;
std::vector<std::unique_ptr<UiItemBase>> vecSelDlgItems;

UiImageClx *SELHERO_DIALOG_HERO_IMG;

void SelheroListFocus(size_t value);
void SelheroListSelect(size_t value);
void SelheroListEsc();
void SelheroLoadFocus(size_t value);
void SelheroLoadSelect(size_t value);
void SelheroNameSelect(size_t value);
void SelheroNameEsc();
void SelheroClassSelectorFocus(size_t value);
void SelheroClassSelectorSelect(size_t value);
void SelheroClassSelectorEsc();
const char *SelheroGenerateName(HeroClass heroClass);

/*
 * Hero select panels (hero_panels.hpp): where the shown HD pack has a hero shot ("ui/heroselect/<class>.png") for every class the new-hero
 * step lists, the step shows one tall panel per class side by side instead of the class list (Diablo's three classes; a Hellfire game lists
 * the monk too, who has no shot, so it keeps the list). The list stays, hidden: it holds the focus and the choice, so Enter, Esc, the
 * gamepad and the focus callbacks work as before; left/right move along the row, the mouse focuses the panel it hovers and chooses the one
 * it clicks. The setting Graphics "Hero Panels" (on by default) or DEVILUTIONX_HEROPANELS=0 keeps the list. The shots are loaded on entering the step and let go of when the screen closes.
 */
bool HeroPanels;             ///< the new-hero step shows the panels
bool HeroPanelsNameStep;     ///< ... and is at the name entry, with the chosen class's panel
std::size_t HeroPanelChosen; ///< the panel chosen for the name entry
std::size_t HeroPanelFocus;  ///< the panel the next new-hero step starts on (back from the name entry, a deep link)
std::vector<HeroClass> HeroPanelClasses;
std::vector<_uidefaultstats> HeroPanelStats;
heropanels::Layout HeroPanelLayout;
heropanels::NameLayout HeroPanelNameLayout;

constexpr std::string_view HeroShotPrefix = "ui/heroselect/";
constexpr uint8_t PanelFocusColor = 243; ///< ui_art/diablo.pal: (212, 176, 104), the menus' gold
constexpr uint8_t PanelColor = 105;      ///< (80, 80, 72)

std::string_view HeroClassKey(HeroClass heroClass)
{
	switch (heroClass) {
	case HeroClass::Warrior: return "warrior";
	case HeroClass::Rogue: return "rogue";
	case HeroClass::Sorcerer: return "sorcerer";
	case HeroClass::Monk: return "monk";
	case HeroClass::Bard: return "bard";
	case HeroClass::Barbarian: return "barbarian";
	}
	return "";
}

void ForgetHeroPanels()
{
	HeroPanels = false;
	HeroPanelsNameStep = false;
	hd::ForgetPackImages(HeroShotPrefix);
}

/** Whether the new-hero step shows panels for ``classes``: a shot for each in the shown pack. Loads the shots (they are shown next). */
bool WantHeroPanels(const std::vector<HeroClass> &classes)
{
	if (!*GetOptions().Graphics.heroPanels) return false;
	const char *setting = SDL_getenv("DEVILUTIONX_HEROPANELS"); // tests: off whatever the setting
	if (setting != nullptr && setting[0] == '0') return false;
	if (classes.empty()) return false;
	for (const HeroClass heroClass : classes) {
		if (!hd::HasPackImage(heropanels::HeroShotPath(HeroClassKey(heroClass)))) return false;
	}
	return true;
}

/**
 * One panel: the shot (HD, under whatever the 8-bit frame draws over it), its frame, the class's name and, with ``withStats``, its starting
 * stats (the name entry shows them beside the name field instead).
 */
void RenderHeroPanel(const Surface &out, Rectangle rect, std::size_t index, bool focused, bool withStats = true)
{
	FillRect(out, rect.position.x, rect.position.y, rect.size.width, rect.size.height, 0);
	hd::PackImageOptions options;
	options.brightness = focused ? 256 : 150;
	options.behind = true;
	hd::DrawPackImage(out, heropanels::HeroShotPath(HeroClassKey(HeroPanelClasses[index])), rect, options);
	UnsafeDrawBorder2px(out, rect, focused ? PanelFocusColor : PanelColor);

	const Rectangle band = heropanels::TextBand(rect);
	// without the stats, the name sits in the middle of the band
	const Rectangle nameRect { { band.position.x, band.position.y + (withStats ? 0 : (band.size.height - 33) / 2) }, { band.size.width, 33 } };
	const PlayerData &playerData = GetPlayerDataForClass(HeroPanelClasses[index]);
	DrawString(out, _(playerData.className), nameRect,
	    { .flags = UiFlags::AlignCenter | UiFlags::FontSize30 | (focused ? UiFlags::ColorUiGold : UiFlags::ColorUiSilver), .spacing = 3 });
	if (focused)
		DrawSelector(MakeSdlRect(nameRect.position.x, nameRect.position.y, nameRect.size.width, nameRect.size.height));
	if (!withStats) return;

	const _uidefaultstats &stats = HeroPanelStats[index];
	const std::string_view labels[] = { _("Strength"), _("Magic"), _("Dexterity"), _("Vitality") };
	const int values[] = { stats.strength, stats.magic, stats.dexterity, stats.vitality };
	const int rowH = 14;
	const int colW = band.size.width / 2;
	const int statsY = nameRect.position.y + nameRect.size.height + 2;
	const UiFlags statFlags = UiFlags::FontSize12 | UiFlags::AlignCenter | (focused ? UiFlags::ColorUiSilver : UiFlags::ColorUiSilverDark);
	for (int i = 0; i < 4; ++i) {
		const int x = band.position.x + (i % 2) * colW;
		const int y = statsY + (i / 2) * rowH;
		DrawString(out, StrCat(labels[i], " ", values[i]), Rectangle { { x, y }, { colW, rowH } }, { .flags = statFlags });
	}
}

void RenderHeroPanels()
{
	SDL_FillSurfaceRect(DiabloUiSurface(), nullptr, 0);
	const Surface out(DiabloUiSurface());
	if (HeroPanelsNameStep) {
		RenderHeroPanel(out, HeroPanelNameLayout.panel, HeroPanelChosen, true, /*withStats=*/false);
		// the chosen class's starting stats under the name field
		const _uidefaultstats &stats = HeroPanelStats[HeroPanelChosen];
		const std::string_view labels[] = { _("Strength:"), _("Magic:"), _("Dexterity:"), _("Vitality:") };
		const int values[] = { stats.strength, stats.magic, stats.dexterity, stats.vitality };
		const Rectangle &area = HeroPanelNameLayout.stats;
		const int labelW = area.size.width * 2 / 3;
		for (int i = 0; i < heropanels::StatRows; ++i) {
			const int y = area.position.y + i * heropanels::StatRowHeight;
			DrawString(out, labels[i], Rectangle { { area.position.x, y }, { labelW - 12, heropanels::StatRowHeight } },
			    { .flags = UiFlags::FontSize24 | UiFlags::ColorUiSilver | UiFlags::AlignRight });
			DrawString(out, StrCat(values[i]), Rectangle { { area.position.x + labelW, y }, { area.size.width - labelW, heropanels::StatRowHeight } },
			    { .flags = UiFlags::FontSize24 | UiFlags::ColorUiGold });
		}
		return;
	}
	for (std::size_t i = 0; i < HeroPanelLayout.panels.size(); ++i)
		RenderHeroPanel(out, HeroPanelLayout.panels[i], i, i == SelectedItem);
}

/** The mouse on the panels: hovering focuses a panel, a click on it chooses it. */
bool HeroPanelsEvent(SDL_Event &event)
{
	if (!HeroPanels || HeroPanelsNameStep) return false;
	const bool motion = event.type == SDL_EVENT_MOUSE_MOTION;
	if (!motion && !IsAnyOf(event.type, SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_BUTTON_UP)) return false;
	SDL_Event converted = event;
	SDLC_ConvertEventToRenderCoordinates(renderer, &converted);
	const Point point = motion ? Point { SDLC_EventMotionIntX(converted), SDLC_EventMotionIntY(converted) }
	                           : Point { SDLC_EventButtonIntX(converted), SDLC_EventButtonIntY(converted) };
	const std::optional<std::size_t> panel = heropanels::PanelAt(HeroPanelLayout, point);
	if (!panel) return false;
	if (motion) {
		if (*panel != SelectedItem) UiFocusListItem(*panel);
		return false; // the menu still tracks the mouse position
	}
	if (converted.button.button != SDL_BUTTON_LEFT) return false;
	if (event.type == SDL_EVENT_MOUSE_BUTTON_UP) {
		if (*panel != SelectedItem) UiFocusListItem(*panel);
		UiFocusNavigationSelect();
	}
	return true;
}

/** DEVILUTIONX_UI_DEEPLINK (hero_panels.hpp DeepLink), applied once; DEVILUTIONX_UI_DEEPLINK_DUMP names an HD dump taken there, then quits. */
struct {
	bool read = false;
	std::optional<heropanels::DeepLink> link;
	uint32_t shownAt = 0;
	bool dumped = false;
} UiDeepLink;

void ReadDeepLink()
{
	if (UiDeepLink.read) return;
	UiDeepLink.read = true;
	const char *text = SDL_getenv("DEVILUTIONX_UI_DEEPLINK");
	if (text != nullptr) UiDeepLink.link = heropanels::ParseDeepLink(text);
}

/** Each frame of the screen: the deep link's dump once the fade-in is over, then quit. */
void DeepLinkTick()
{
	if (UiDeepLink.shownAt == 0) return;
	const char *dump = SDL_getenv("DEVILUTIONX_UI_DEEPLINK_DUMP");
	if (dump == nullptr || dump[0] == '\0') return;
	const uint32_t elapsed = SDL_GetTicks() - UiDeepLink.shownAt;
	if (!UiDeepLink.dumped && elapsed > 1500) {
		hd::RequestDump(dump);
		UiDeepLink.dumped = true;
	} else if (UiDeepLink.dumped && elapsed > 2500) {
		diablo_quit(0);
	}
}

void SelheroUiFocusNavigationYesNo()
{
	if (selhero_isSavegame)
		UiFocusNavigationYesNo();
}

void SelheroFree()
{
	ForgetHeroPanels();
	ArtBackground = std::nullopt;

	vecSelHeroDialog.clear();

	vecSelDlgItems.clear();
	vecSelHeroDlgItems.clear();
	UnloadScrollBar();
}

void SelheroSetStats()
{
	SELHERO_DIALOG_HERO_IMG->setSprite(UiGetHeroDialogSprite(static_cast<size_t>(selhero_heroInfo.heroclass)));
	CopyUtf8(textStats[0], StrCat(selhero_heroInfo.level), sizeof(textStats[0]));
	CopyUtf8(textStats[1], StrCat(selhero_heroInfo.strength), sizeof(textStats[1]));
	CopyUtf8(textStats[2], StrCat(selhero_heroInfo.magic), sizeof(textStats[2]));
	CopyUtf8(textStats[3], StrCat(selhero_heroInfo.dexterity), sizeof(textStats[3]));
	CopyUtf8(textStats[4], StrCat(selhero_heroInfo.vitality), sizeof(textStats[4]));
	CopyUtf8(textStats[5], StrCat(selhero_heroInfo.saveNumber), sizeof(textStats[5]));
}

void RenderDifficultyIndicators()
{
	if (!selhero_isSavegame)
		return;
	const uint16_t width = (*DifficultyIndicator)[0].width();
	const uint16_t height = (*DifficultyIndicator)[0].height();
	SDL_Rect rect = MakeSdlRect(
	    SELHERO_DIALOG_HERO_IMG->m_rect.x + 1,
	    SELHERO_DIALOG_HERO_IMG->m_rect.y + SELHERO_DIALOG_HERO_IMG->m_rect.h - height - 1,
	    width,
	    height);
	for (int i = 0; i <= DIFF_LAST; i++) {
		if (i >= selhero_heroInfo.herorank)
			break;
		UiRenderItem(UiImageClx((*DifficultyIndicator)[0], rect, UiFlags::None));
		rect.x += width;
	}
}

UiArtTextButton *SELLIST_DIALOG_DELETE_BUTTON;

bool SelHeroGetHeroInfo(_uiheroinfo *pInfo)
{
	selhero_heros[selhero_SaveCount] = *pInfo;

	selhero_SaveCount++;

	return true;
}

void SelheroListFocus(size_t value)
{
	const UiFlags baseFlags = UiFlags::AlignCenter | UiFlags::FontSize30;
	if (selhero_SaveCount != 0 && value < selhero_SaveCount) {
		memcpy(&selhero_heroInfo, &selhero_heros[value], sizeof(selhero_heroInfo));
		SelheroSetStats();
		SELLIST_DIALOG_DELETE_BUTTON->SetFlags(baseFlags | UiFlags::ColorUiGold);
		selhero_isSavegame = true;
		return;
	}

	SELHERO_DIALOG_HERO_IMG->setSprite(UiGetHeroDialogSprite(GetNumPlayerClasses()));
	for (char *textStat : textStats)
		strcpy(textStat, "--");
	SELLIST_DIALOG_DELETE_BUTTON->SetFlags(baseFlags | UiFlags::ColorUiSilver | UiFlags::ElementDisabled);
	selhero_isSavegame = false;
}

bool SelheroListDeleteYesNo()
{
	selhero_navigateYesNo = selhero_isSavegame;

	return selhero_navigateYesNo;
}

void SelheroListSelect(size_t value)
{
	const Point uiPosition = GetUIRectangle().position;

	if (static_cast<std::size_t>(value) == selhero_SaveCount) {
		vecSelDlgItems.clear();

		const SDL_Rect rect1 = { (Sint16)(uiPosition.x + 242), (Sint16)(uiPosition.y + 211), 365, 33 };
		vecSelDlgItems.push_back(std::make_unique<UiArtText>(_("Choose Class").data(), rect1, UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiSilver, 3));

		vecSelHeroDlgItems.clear();
		int itemH = 33;
		for (size_t i = 0; i < GetNumPlayerClasses(); ++i) {
			const auto heroClass = static_cast<HeroClass>(i);

			if (heroClass == HeroClass::Monk && !gbIsHellfire) {
				continue;
			}

			if (heroClass == HeroClass::Bard && !HaveBardAssets() && !(*GetOptions().Gameplay.testBard)) {
				continue;
			}

			if (heroClass == HeroClass::Barbarian && !HaveBarbarianAssets() && !(*GetOptions().Gameplay.testBarbarian)) {
				continue;
			}

			const PlayerData &playerData = GetPlayerDataForClass(heroClass);
			vecSelHeroDlgItems.push_back(std::make_unique<UiListItem>(_(playerData.className), static_cast<int>(heroClass)));
		}

		HeroPanelClasses.clear();
		HeroPanelStats.clear();
		for (const auto &item : vecSelHeroDlgItems) {
			HeroPanelClasses.push_back(static_cast<HeroClass>(item->m_value));
			_uidefaultstats defaults;
			gfnHeroStats(HeroPanelClasses.back(), &defaults);
			HeroPanelStats.push_back(defaults);
		}
		const std::size_t focus = std::min(HeroPanelFocus, vecSelHeroDlgItems.size() - 1);
		HeroPanelFocus = 0;
		HeroPanelsNameStep = false;
		HeroPanels = WantHeroPanels(HeroPanelClasses);
		if (HeroPanels) {
			const Size screen { gnScreenWidth, gnScreenHeight };
			HeroPanelLayout = heropanels::LayOut(screen, HeroPanelClasses.size());
			HeroPanelNameLayout = heropanels::LayOutNameEntry(screen, HeroPanelClasses.size());
			HeroPanels = !HeroPanelLayout.panels.empty();
		}
		if (HeroPanels) {
			vecSelDlgItems.clear(); // the title says it all
			title = selhero_isMultiPlayer ? _("New Multi Player Hero").data() : _("New Single Player Hero").data();
			vecSelDlgItems.push_back(std::make_unique<UiArtText>(&title, MakeSdlRect(HeroPanelLayout.title), UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiSilver, 3));
			const Rectangle &first = HeroPanelLayout.panels.front();
			auto list = std::make_unique<UiList>(vecSelHeroDlgItems, vecSelHeroDlgItems.size(), first.position.x, first.position.y, first.size.width, 26, UiFlags::AlignCenter | UiFlags::FontSize24 | UiFlags::ColorUiGold);
			list->Hide(); // the panels show it
			vecSelDlgItems.push_back(std::move(list));
			vecSelDlgItems.push_back(std::make_unique<UiArtTextButton>(_("OK"), &UiFocusNavigationSelect, MakeSdlRect(HeroPanelLayout.ok), UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiGold));
			vecSelDlgItems.push_back(std::make_unique<UiArtTextButton>(_("Cancel"), &UiFocusNavigationEsc, MakeSdlRect(HeroPanelLayout.cancel), UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiGold));
			UiInitList(SelheroClassSelectorFocus, SelheroClassSelectorSelect, SelheroClassSelectorEsc, vecSelDlgItems, true, nullptr, nullptr, focus);
			UiSetListHorizontal(true);
			memset(&selhero_heroInfo.name, 0, sizeof(selhero_heroInfo.name));
			selhero_heroInfo.saveNumber = pfile_ui_get_first_unused_save_num();
			SelheroSetStats();
			selhero_isSavegame = false;
			return;
		}
		hd::ForgetPackImages(HeroShotPrefix); // the shots WantHeroPanels found before one was missing

		if (vecSelHeroDlgItems.size() > 4)
			itemH = 26;
		const int itemY = static_cast<int>(246 + ((176 - std::min<size_t>(vecSelHeroDlgItems.size(), 6) * itemH) / 2));
		vecSelDlgItems.push_back(std::make_unique<UiList>(vecSelHeroDlgItems, std::min<size_t>(vecSelHeroDlgItems.size(), 6), uiPosition.x + 264, (uiPosition.y + itemY), 320, itemH, UiFlags::AlignCenter | UiFlags::FontSize24 | UiFlags::ColorUiGold));

		const SDL_Rect rectScrollBar = { (Sint16)(uiPosition.x + 585), (Sint16)(uiPosition.y + 244), 25, 178 };
		vecSelDlgItems.push_back(std::make_unique<UiScrollbar>((*ArtScrollBarBackground)[0], (*ArtScrollBarThumb)[0], *ArtScrollBarArrow, rectScrollBar));

		const SDL_Rect rect2 = { (Sint16)(uiPosition.x + 279), (Sint16)(uiPosition.y + 429), 140, 35 };
		vecSelDlgItems.push_back(std::make_unique<UiArtTextButton>(_("OK"), &UiFocusNavigationSelect, rect2, UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiGold));

		const SDL_Rect rect3 = { (Sint16)(uiPosition.x + 429), (Sint16)(uiPosition.y + 429), 144, 35 };
		vecSelDlgItems.push_back(std::make_unique<UiArtTextButton>(_("Cancel"), &UiFocusNavigationEsc, rect3, UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiGold));

		UiInitList(SelheroClassSelectorFocus, SelheroClassSelectorSelect, SelheroClassSelectorEsc, vecSelDlgItems, true, nullptr, nullptr, focus);
		memset(&selhero_heroInfo.name, 0, sizeof(selhero_heroInfo.name));
		selhero_heroInfo.saveNumber = pfile_ui_get_first_unused_save_num();
		SelheroSetStats();
		title = selhero_isMultiPlayer ? _("New Multi Player Hero").data() : _("New Single Player Hero").data();
		selhero_isSavegame = false;
		return;
	}

	if (selhero_heroInfo.hassaved) {
		vecSelDlgItems.clear();

		const SDL_Rect rect1 = { (Sint16)(uiPosition.x + 242), (Sint16)(uiPosition.y + 211), 365, 33 };
		vecSelDlgItems.push_back(std::make_unique<UiArtText>(_("Save File Exists").data(), rect1, UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiSilver, 3));

		vecSelHeroDlgItems.clear();
		vecSelHeroDlgItems.push_back(std::make_unique<UiListItem>(_("Load Game"), 0));
		vecSelHeroDlgItems.push_back(std::make_unique<UiListItem>(_("New Game"), 1));
		vecSelDlgItems.push_back(std::make_unique<UiList>(vecSelHeroDlgItems, vecSelHeroDlgItems.size(), uiPosition.x + 265, (uiPosition.y + 285), 320, 33, UiFlags::AlignCenter | UiFlags::FontSize24 | UiFlags::ColorUiGold));

		const SDL_Rect rect2 = { (Sint16)(uiPosition.x + 279), (Sint16)(uiPosition.y + 427), 140, 35 };
		vecSelDlgItems.push_back(std::make_unique<UiArtTextButton>(_("OK"), &UiFocusNavigationSelect, rect2, UiFlags::AlignCenter | UiFlags::VerticalCenter | UiFlags::FontSize30 | UiFlags::ColorUiGold));

		const SDL_Rect rect3 = { (Sint16)(uiPosition.x + 429), (Sint16)(uiPosition.y + 427), 144, 35 };
		vecSelDlgItems.push_back(std::make_unique<UiArtTextButton>(_("Cancel"), &UiFocusNavigationEsc, rect3, UiFlags::AlignCenter | UiFlags::VerticalCenter | UiFlags::FontSize30 | UiFlags::ColorUiGold));

		UiInitList(SelheroLoadFocus, SelheroLoadSelect, selhero_List_Init, vecSelDlgItems, true);
		title = _("Single Player Characters").data();
		return;
	}

	SelheroLoadSelect(1);
}

void SelheroListEsc()
{
	UiInitList_clear();

	selhero_endMenu = true;
	selhero_result = SELHERO_PREVIOUS;
}

void SelheroClassSelectorFocus(size_t value)
{
	const auto heroClass = static_cast<HeroClass>(vecSelHeroDlgItems[value]->m_value);

	_uidefaultstats defaults;
	gfnHeroStats(heroClass, &defaults);

	selhero_heroInfo.level = 1;
	selhero_heroInfo.heroclass = heroClass;
	selhero_heroInfo.strength = defaults.strength;
	selhero_heroInfo.magic = defaults.magic;
	selhero_heroInfo.dexterity = defaults.dexterity;
	selhero_heroInfo.vitality = defaults.vitality;

	SelheroSetStats();
}

bool ShouldPrefillHeroName()
{
#if defined(PREFILL_PLAYER_NAME)
	return true;
#else
	return ControlMode != ControlTypes::KeyboardAndMouse;
#endif
}

void RemoveSelHeroBackground()
{
	vecSelHeroDialog.erase(vecSelHeroDialog.begin());
	ArtBackground = std::nullopt;
}

void AddSelHeroBackground()
{
	LoadBackgroundArt("ui_art\\selhero");
	vecSelHeroDialog.insert(vecSelHeroDialog.begin(),
	    std::make_unique<UiImageClx>((*ArtBackground)[0], MakeSdlRect(0, GetUIRectangle().position.y, 0, 0), UiFlags::AlignCenter));
}

void SelheroClassSelectorSelect(size_t value)
{
	auto hClass = static_cast<HeroClass>(vecSelHeroDlgItems[value]->m_value);
	if (gbIsSpawn && (hClass == HeroClass::Rogue || hClass == HeroClass::Sorcerer || (hClass == HeroClass::Bard && !HaveBardAssets()))) {
		RemoveSelHeroBackground();
		UiSelOkDialog(nullptr, _("The Rogue and Sorcerer are only available in the full retail version of Diablo. Visit https://www.gog.com/game/diablo to purchase.").data(), false);
		AddSelHeroBackground();
		SelheroListSelect(selhero_SaveCount);
		return;
	}

	const Point uiPosition = GetUIRectangle().position;

	title = selhero_isMultiPlayer ? _("New Multi Player Hero").data() : _("New Single Player Hero").data();
	memset(selhero_heroInfo.name, '\0', sizeof(selhero_heroInfo.name));
	if (ShouldPrefillHeroName() || (UiDeepLink.link && UiDeepLink.link->step == heropanels::DeepLink::Step::Name))
		strcpy(selhero_heroInfo.name, SelheroGenerateName(selhero_heroInfo.heroclass));
	vecSelDlgItems.clear();
	if (HeroPanels) {
		// the chosen class's panel stays, the name field beside it
		HeroPanelsNameStep = true;
		HeroPanelChosen = value;
		vecSelDlgItems.push_back(std::make_unique<UiArtText>(&title, MakeSdlRect(HeroPanelLayout.title), UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiSilver, 3));
		vecSelDlgItems.push_back(std::make_unique<UiArtText>(_("Enter Name").data(), MakeSdlRect(HeroPanelNameLayout.label), UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiSilver, 3));
		vecSelDlgItems.push_back(std::make_unique<UiEdit>(_("Enter Name"), selhero_heroInfo.name, 15, false, MakeSdlRect(HeroPanelNameLayout.edit), UiFlags::FontSize24 | UiFlags::ColorUiGold));
		vecSelDlgItems.push_back(std::make_unique<UiArtTextButton>(_("OK"), &UiFocusNavigationSelect, MakeSdlRect(HeroPanelLayout.ok), UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiGold));
		vecSelDlgItems.push_back(std::make_unique<UiArtTextButton>(_("Cancel"), &UiFocusNavigationEsc, MakeSdlRect(HeroPanelLayout.cancel), UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiGold));
		UiInitList(nullptr, SelheroNameSelect, SelheroNameEsc, vecSelDlgItems);
		return;
	}
	const SDL_Rect rect1 = { (Sint16)(uiPosition.x + 242), (Sint16)(uiPosition.y + 211), 365, 33 };
	vecSelDlgItems.push_back(std::make_unique<UiArtText>(_("Enter Name").data(), rect1, UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiSilver, 3));

	const SDL_Rect rect2 = { (Sint16)(uiPosition.x + 265), (Sint16)(uiPosition.y + 317), 320, 33 };
	vecSelDlgItems.push_back(std::make_unique<UiEdit>(_("Enter Name"), selhero_heroInfo.name, 15, false, rect2, UiFlags::FontSize24 | UiFlags::ColorUiGold));

	const SDL_Rect rect3 = { (Sint16)(uiPosition.x + 279), (Sint16)(uiPosition.y + 429), 140, 35 };
	vecSelDlgItems.push_back(std::make_unique<UiArtTextButton>(_("OK"), &UiFocusNavigationSelect, rect3, UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiGold));

	const SDL_Rect rect4 = { (Sint16)(uiPosition.x + 429), (Sint16)(uiPosition.y + 429), 144, 35 };
	vecSelDlgItems.push_back(std::make_unique<UiArtTextButton>(_("Cancel"), &UiFocusNavigationEsc, rect4, UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiGold));

	UiInitList(nullptr, SelheroNameSelect, SelheroNameEsc, vecSelDlgItems);
}

void SelheroClassSelectorEsc()
{
	ForgetHeroPanels();
	vecSelDlgItems.clear();
	vecSelHeroDlgItems.clear();

	if (selhero_SaveCount != 0) {
		selhero_List_Init();
		return;
	}

	SelheroListEsc();
}

void SelheroNameSelect(size_t /*value*/)
{
	// only check names in multiplayer, we don't care about them in single
	if (selhero_isMultiPlayer && !UiValidPlayerName(selhero_heroInfo.name)) {
		RemoveSelHeroBackground();
		UiSelOkDialog(title, _("Invalid name. A name cannot contain spaces, reserved characters, or reserved words.\n").data(), false);
		AddSelHeroBackground();
	} else {
		if (gfnHeroCreate(&selhero_heroInfo)) {
			SelheroLoadSelect(1);
			return;
		}
		UiErrorOkDialog(_(/* TRANSLATORS: Error Message */ "Unable to create character."), vecSelHeroDialog);
	}

	memset(selhero_heroInfo.name, '\0', sizeof(selhero_heroInfo.name));
	SelheroClassSelectorSelect(0);
}

void SelheroNameEsc()
{
	if (HeroPanelsNameStep) HeroPanelFocus = HeroPanelChosen; // back on the panel that was chosen
	SelheroListSelect(selhero_SaveCount);
}

void SelheroLoadFocus(size_t value)
{
}

void SelheroLoadSelect(size_t value)
{
	UiInitList_clear();
	selhero_endMenu = true;
	if (vecSelHeroDlgItems[value]->m_value == 0) {
		selhero_result = SELHERO_CONTINUE;
		return;
	}

	if (!selhero_isMultiPlayer) {
		// This is part of a dangerous hack to enable difficulty selection in single-player.
		// FIXME: Dialogs should not refer to each other's variables.

		// We disable `selhero_endMenu` and replace the background and art
		// and the item list with the difficulty selection ones.
		//
		// This means selhero's render loop will render selgame's items,
		// which happens to work because the render loops are similar.
		selhero_endMenu = false;

		// Set this to false so that we do not attempt to render difficulty indicators.
		selhero_isSavegame = false;

		SelheroFree();
		LoadBackgroundArt("ui_art\\selgame");
		selgame_GameSelection_Select(0);
	}

	selhero_result = SELHERO_NEW_DUNGEON;
}

const char *SelheroGenerateName(HeroClass heroClass)
{
	static const char *const Names[6][10] = {
		{
		    // Warrior
		    "Aidan",
		    "Qarak",
		    "Born",
		    "Cathan",
		    "Halbu",
		    "Lenalas",
		    "Maximus",
		    "Vane",
		    "Myrdgar",
		    "Rothat",
		},
		{
		    // Rogue
		    "Moreina",
		    "Akara",
		    "Kashya",
		    "Flavie",
		    "Divo",
		    "Oriana",
		    "Iantha",
		    "Shikha",
		    "Basanti",
		    "Elexa",
		},
		{
		    // Sorcerer
		    "Jazreth",
		    "Drognan",
		    "Armin",
		    "Fauztin",
		    "Jere",
		    "Kazzulk",
		    "Ranslor",
		    "Sarnakyle",
		    "Valthek",
		    "Horazon",
		},
		{
		    // Monk
		    "Akyev",
		    "Dvorak",
		    "Kekegi",
		    "Kharazim",
		    "Mikulov",
		    "Shenlong",
		    "Vedenin",
		    "Vhalit",
		    "Vylnas",
		    "Zhota",
		},
		{
		    // Bard (uses Rogue names)
		    "Moreina",
		    "Akara",
		    "Kashya",
		    "Flavie",
		    "Divo",
		    "Oriana",
		    "Iantha",
		    "Shikha",
		    "Basanti",
		    "Elexa",
		},
		{
		    // Barbarian
		    "Alaric",
		    "Barloc",
		    "Egtheow",
		    "Guthlaf",
		    "Heorogar",
		    "Hrothgar",
		    "Oslaf",
		    "Qual-Kehk",
		    "Ragnar",
		    "Ulf",
		},
	};

	const int iRand = rand() % 10;

	return Names[static_cast<std::size_t>(heroClass) % 6][iRand];
}

} // namespace

void selhero_Init()
{
	AddSelHeroBackground();
	UiAddLogo(&vecSelHeroDialog);
	LoadScrollBar();

	selhero_SaveCount = 0;
	gfnHeroInfo(SelHeroGetHeroInfo);
	std::reverse(selhero_heros, selhero_heros + selhero_SaveCount);

	const Point uiPosition = GetUIRectangle().position;

	vecSelDlgItems.clear();
	SDL_Rect rect = MakeSdlRect(uiPosition.x + 24, uiPosition.y + 161, 590, 35);
	vecSelHeroDialog.push_back(std::make_unique<UiArtText>(&title, rect, UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiSilver, 3));

	rect = MakeSdlRect(uiPosition.x + 30, uiPosition.y + 211, 180, 76);
	auto heroImg = std::make_unique<UiImageClx>(UiGetHeroDialogSprite(0), rect, UiFlags::None);
	SELHERO_DIALOG_HERO_IMG = heroImg.get();
	vecSelHeroDialog.push_back(std::move(heroImg));

	const UiFlags labelFlags = UiFlags::FontSize12 | UiFlags::ColorUiSilverDark | UiFlags::AlignRight;
	const UiFlags valueFlags = UiFlags::FontSize12 | UiFlags::ColorUiSilverDark | UiFlags::AlignCenter;
	const int labelX = uiPosition.x + 39;
	const int valueX = uiPosition.x + 159;
	const int labelWidth = 110;
	const int valueWidth = 40;
	const int statHeight = 21;

	vecSelHeroDialog.push_back(std::make_unique<UiArtText>(_("Level:").data(), MakeSdlRect(labelX, uiPosition.y + 323, labelWidth, statHeight), labelFlags));
	vecSelHeroDialog.push_back(std::make_unique<UiArtText>(textStats[0], MakeSdlRect(valueX, uiPosition.y + 323, valueWidth, statHeight), valueFlags));

	const char *statLabels[] {
		_("Strength:").data(), _("Magic:").data(), _("Dexterity:").data(), _("Vitality:").data(),
#ifdef _DEBUG
		_("Savegame:").data()
#endif
	};
	int statY = uiPosition.y + 358;
	for (size_t i = 0; i < sizeof(statLabels) / sizeof(statLabels[0]); ++i) {
		vecSelHeroDialog.push_back(std::make_unique<UiArtText>(statLabels[i], MakeSdlRect(labelX, statY, labelWidth, statHeight), labelFlags));
		vecSelHeroDialog.push_back(std::make_unique<UiArtText>(textStats[i + 1], MakeSdlRect(valueX, statY, valueWidth, statHeight), valueFlags));
		statY += statHeight;
	}
}

void selhero_List_Init()
{
	const Point uiPosition = GetUIRectangle().position;

	size_t selectedItem = 0;
	vecSelDlgItems.clear();

	const SDL_Rect rect1 = { (Sint16)(uiPosition.x + 242), (Sint16)(uiPosition.y + 211), 365, 33 };
	vecSelDlgItems.push_back(std::make_unique<UiArtText>(_("Select Hero").data(), rect1, UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiSilver, 3));

	vecSelHeroDlgItems.clear();
	for (std::size_t i = 0; i < selhero_SaveCount; i++) {
		vecSelHeroDlgItems.push_back(std::make_unique<UiListItem>(std::string_view(selhero_heros[i].name), static_cast<int>(i)));
		if (selhero_heros[i].saveNumber == selhero_heroInfo.saveNumber)
			selectedItem = i;
	}
	vecSelHeroDlgItems.push_back(std::make_unique<UiListItem>(_("New Hero"), static_cast<int>(selhero_SaveCount)));

	vecSelDlgItems.push_back(std::make_unique<UiList>(vecSelHeroDlgItems, 6, uiPosition.x + 265, (uiPosition.y + 256), 320, 26, UiFlags::AlignCenter | UiFlags::FontSize24 | UiFlags::ColorUiGold));

	const SDL_Rect rect2 = { (Sint16)(uiPosition.x + 585), (Sint16)(uiPosition.y + 244), 25, 178 };
	vecSelDlgItems.push_back(std::make_unique<UiScrollbar>((*ArtScrollBarBackground)[0], (*ArtScrollBarThumb)[0], *ArtScrollBarArrow, rect2));

	const SDL_Rect rect3 = { (Sint16)(uiPosition.x + 239), (Sint16)(uiPosition.y + 429), 120, 35 };
	vecSelDlgItems.push_back(std::make_unique<UiArtTextButton>(_("OK"), &UiFocusNavigationSelect, rect3, UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiGold));

	const SDL_Rect rect4 = { (Sint16)(uiPosition.x + 364), (Sint16)(uiPosition.y + 429), 120, 35 };
	auto setlistDialogDeleteButton = std::make_unique<UiArtTextButton>(_("Delete"), &SelheroUiFocusNavigationYesNo, rect4, UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiSilver | UiFlags::ElementDisabled);
	SELLIST_DIALOG_DELETE_BUTTON = setlistDialogDeleteButton.get();
	vecSelDlgItems.push_back(std::move(setlistDialogDeleteButton));

	const SDL_Rect rect5 = { (Sint16)(uiPosition.x + 489), (Sint16)(uiPosition.y + 429), 144, 35 };
	vecSelDlgItems.push_back(std::make_unique<UiArtTextButton>(_("Cancel"), &UiFocusNavigationEsc, rect5, UiFlags::AlignCenter | UiFlags::FontSize30 | UiFlags::ColorUiGold));

	UiInitList(SelheroListFocus, SelheroListSelect, SelheroListEsc, vecSelDlgItems, false, nullptr, SelheroListDeleteYesNo, selectedItem);
	if (selhero_isMultiPlayer) {
		title = _("Multi Player Characters").data();
	} else {
		title = _("Single Player Characters").data();
	}
}

namespace {

/** Takes the screen where the deep link points (once). */
void ApplyDeepLink()
{
	ReadDeepLink();
	if (!UiDeepLink.link || UiDeepLink.shownAt != 0) return;
	const heropanels::DeepLink link = *UiDeepLink.link;
	SelheroListSelect(selhero_SaveCount); // the new-hero step, which lists the classes
	std::size_t index = 0;
	for (std::size_t i = 0; i < vecSelHeroDlgItems.size(); ++i) {
		if (HeroClassKey(static_cast<HeroClass>(vecSelHeroDlgItems[i]->m_value)) == link.classKey) index = i;
	}
	if (index != 0) {
		HeroPanelFocus = index;
		SelheroListSelect(selhero_SaveCount);
	}
	if (link.step == heropanels::DeepLink::Step::Name) {
		SelheroClassSelectorFocus(index);
		SelheroClassSelectorSelect(index);
	}
	UiDeepLink.shownAt = std::max<uint32_t>(1, SDL_GetTicks());
}

} // namespace

bool UiDeepLinkPending()
{
	ReadDeepLink();
	return UiDeepLink.link.has_value() && UiDeepLink.shownAt == 0;
}

static void UiSelHeroDialog(
    bool (*fninfo)(bool (*fninfofunc)(_uiheroinfo *)),
    bool (*fncreate)(_uiheroinfo *),
    void (*fnstats)(HeroClass, _uidefaultstats *),
    bool (*fnremove)(_uiheroinfo *),
    _selhero_selections *dlgresult,
    uint32_t *saveNumber)
{
	do {
		gfnHeroInfo = fninfo;
		gfnHeroCreate = fncreate;
		gfnHeroStats = fnstats;
		selhero_result = *dlgresult;

		selhero_navigateYesNo = false;

		selhero_Init();

		if (selhero_SaveCount != 0) {
			selhero_heroInfo = {};
			// Search last used save and remember it as selected item
			for (size_t i = 0; i < selhero_SaveCount; i++) {
				if (selhero_heros[i].saveNumber == *saveNumber) {
					memcpy(&selhero_heroInfo, &selhero_heros[i], sizeof(selhero_heroInfo));
					break;
				}
			}
			selhero_List_Init();
		} else {
			SelheroListSelect(selhero_SaveCount);
		}
		ApplyDeepLink();

		selhero_endMenu = false;
		while (!selhero_endMenu && !selhero_navigateYesNo) {
			UiClearScreen();
			if (HeroPanels) {
				RenderHeroPanels();
			} else {
				UiRenderItems(vecSelHeroDialog);
				RenderDifficultyIndicators();
			}
			UiPollAndRender(HeroPanelsEvent);
			DeepLinkTick();
		}
		SelheroFree();

		if (selhero_navigateYesNo) {
			char dialogTitle[128];
			char dialogText[256];
			if (selhero_isMultiPlayer) {
				CopyUtf8(dialogTitle, _("Delete Multi Player Hero"), sizeof(dialogTitle));
			} else {
				CopyUtf8(dialogTitle, _("Delete Single Player Hero"), sizeof(dialogTitle));
			}
			strcpy(dialogText, FormatRuntime(_("Are you sure you want to delete the character \"{:s}\"?"), selhero_heroInfo.name).c_str());

			if (UiSelHeroYesNoDialog(dialogTitle, dialogText))
				fnremove(&selhero_heroInfo);
		}
	} while (selhero_navigateYesNo);

	*dlgresult = selhero_result;
	*saveNumber = selhero_heroInfo.saveNumber;
}

void UiSelHeroSingDialog(
    bool (*fninfo)(bool (*fninfofunc)(_uiheroinfo *)),
    bool (*fncreate)(_uiheroinfo *),
    bool (*fnremove)(_uiheroinfo *),
    void (*fnstats)(HeroClass, _uidefaultstats *),
    _selhero_selections *dlgresult,
    uint32_t *saveNumber,
    _difficulty *difficulty)
{
	selhero_isMultiPlayer = false;
	UiSelHeroDialog(fninfo, fncreate, fnstats, fnremove, dlgresult, saveNumber);
	*difficulty = nDifficulty;
}

void UiSelHeroMultDialog(
    bool (*fninfo)(bool (*fninfofunc)(_uiheroinfo *)),
    bool (*fncreate)(_uiheroinfo *),
    bool (*fnremove)(_uiheroinfo *),
    void (*fnstats)(HeroClass, _uidefaultstats *),
    _selhero_selections *dlgresult,
    uint32_t *saveNumber)
{
	selhero_isMultiPlayer = true;
	UiSelHeroDialog(fninfo, fncreate, fnstats, fnremove, dlgresult, saveNumber);
}

} // namespace devilution
