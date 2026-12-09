#pragma once

#include <cstdint>

namespace devilution {

extern bool selhero_isMultiPlayer;
extern bool selhero_endMenu;

void selhero_Init();
void selhero_List_Init();

/** Whether DEVILUTIONX_UI_DEEPLINK points into the hero select screen and was not taken yet: the main menu goes straight there. */
bool UiDeepLinkPending();

} // namespace devilution
