#pragma once

/**
 * Layout and input of the hero select panels: the new-hero step of the hero select screen shows one tall panel per class side by side,
 * each with the class's hero shot from the HD pack ("ui/heroselect/<class>.png"), its name and starting stats, in place of the class list.
 * Pure functions of the screen size, so tests can check them for any window (hero_panels_test).
 */

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "engine/point.hpp"
#include "engine/rectangle.hpp"

namespace devilution::heropanels {

/** The hero shots' size in the pack (pixels); panels keep its aspect, so a shot is never cropped or stretched. */
inline constexpr int ShotWidth = 1024;
inline constexpr int ShotHeight = 1600;

/** Height of the text band at the bottom of a panel (class name and stats), in screen pixels. */
inline constexpr int TextBandHeight = 64;

struct Layout {
	Rectangle title;               ///< the screen's title ("New Single Player Hero")
	std::vector<Rectangle> panels; ///< one per class, left to right
	Rectangle ok;                  ///< the OK button
	Rectangle cancel;              ///< the Cancel button
};

/**
 * Lays out ``count`` panels on a screen of ``screen`` pixels (the menus' surface): the title along the top, the buttons along the bottom,
 * the panels between them as large as the space allows at the shots' aspect, centred, with gaps between them. Empty panels when ``count``
 * is 0 or the screen is too small for panels of at least 32 pixels across.
 */
Layout LayOut(Size screen, std::size_t count);

/** The panel under ``point`` (screen pixels), if any; gaps between panels belong to none. */
std::optional<std::size_t> PanelAt(const Layout &layout, Point point);

/**
 * The panel that gets the focus after moving ``delta`` panels from ``current`` (left -1, right +1): wraps around at either end when ``wrap``,
 * else stops there. ``current`` past the end counts as the last panel.
 */
std::size_t MoveFocus(std::size_t current, int delta, std::size_t count, bool wrap);

/** The text band at the bottom of ``panel`` (inset from its frame): class name above, stats below. */
Rectangle TextBand(Rectangle panel);

/**
 * Where a panel's four starting stats go under its class name (strength, magic in the first row; dexterity, vitality in the second), from the
 * width of each one's text (``widths``, screen pixels, in that order): two columns, each as wide as its widest text, side by side with a gap
 * of StatMinGap to StatGap and centred in ``band``, rows ``rowHeight`` apart from ``top``. A cell is never narrower than its text unless the
 * band can't hold both columns and the smallest gap; then each column gets its share of the band (the caller squeezes the text's spacing).
 * Two halves of the band cut "Dexterity 20" to "Dexterity 2" on panels of a 480-high screen: the text wrapped and its second line fell
 * outside the cell.
 */
std::array<Rectangle, 4> StatCells(Rectangle band, int top, int rowHeight, const std::array<int, 4> &widths);

/** Most and least space between the two columns of StatCells. */
inline constexpr int StatGap = 12;
inline constexpr int StatMinGap = 4;

/** The pack path of a class's hero shot ("warrior" -> "ui/heroselect/warrior.png"). */
std::string HeroShotPath(std::string_view classKey);

/** The name entry after a class was chosen: that class's panel in the row's first place, the name field to its right. */
struct NameLayout {
	Rectangle panel; ///< the chosen class's panel
	Rectangle label; ///< "Enter Name"
	Rectangle edit;  ///< the name field
	Rectangle stats; ///< the class's starting stats, StatRows rows under the field
};

/** Rows of stats beside the name field (strength, magic, dexterity, vitality) and their height. */
inline constexpr int StatRows = 4;
inline constexpr int StatRowHeight = 26;

/** NameLayout on a screen of ``screen`` pixels whose row has ``count`` panels (LayOut); all empty when LayOut has no panels. */
NameLayout LayOutNameEntry(Size screen, std::size_t count);

/**
 * A deep link into the hero select screen (DEVILUTIONX_UI_DEEPLINK), so a test or a screenshot reaches a state in one step:
 * "heroselect:classes[:<class>]" opens the new-hero step with that class focused, "heroselect:name[:<class>]" its name entry.
 */
struct DeepLink {
	enum class Step : uint8_t {
		Classes,
		Name,
	};
	Step step = Step::Classes;
	std::string classKey; ///< "warrior", "rogue", ...; empty: the first class
};

/** Parses a deep link; nullopt when ``text`` is not one (empty, another screen, an unknown step). */
std::optional<DeepLink> ParseDeepLink(std::string_view text);

} // namespace devilution::heropanels
