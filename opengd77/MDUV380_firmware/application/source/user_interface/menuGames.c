/*
 * Games removed (TA8BMO) to free flash for the DMR features. The full version is kept in the repository history
 * (scratchpad menuGames_full.c.bak / gameJammer.h). The menu slots stay so no other menu number moves; the screens
 * are unreachable because the "Games" entry was taken out of the main menu (menuSystem.c).
 */
#include "user_interface/uiGlobals.h"
#include "user_interface/menuSystem.h"

static menuStatus_t gamesGone(uiEvent_t *ev, bool isFirstRun)
{
	if (isFirstRun)
	{
		displayClearBuf();
		menuDisplayTitle("GAMES");
		displayPrintCentered((DISPLAY_SIZE_Y / 2) - 4, "Not in this build", FONT_SIZE_1);
		displayRender();
		return MENU_STATUS_SUCCESS;
	}

	if (ev->hasEvent && (ev->events & KEY_EVENT))
	{
		menuSystemPopPreviousMenu();
	}
	return MENU_STATUS_SUCCESS;
}

menuStatus_t menuGames(uiEvent_t *ev, bool isFirstRun)      { return gamesGone(ev, isFirstRun); }
menuStatus_t menuGameSnake(uiEvent_t *ev, bool isFirstRun)  { return gamesGone(ev, isFirstRun); }
menuStatus_t menuGameTetris(uiEvent_t *ev, bool isFirstRun) { return gamesGone(ev, isFirstRun); }
menuStatus_t menuGameJammer(uiEvent_t *ev, bool isFirstRun) { return gamesGone(ev, isFirstRun); }
menuStatus_t menuGameDino(uiEvent_t *ev, bool isFirstRun)   { return gamesGone(ev, isFirstRun); }
menuStatus_t menuGameScores(uiEvent_t *ev, bool isFirstRun) { return gamesGone(ev, isFirstRun); }
