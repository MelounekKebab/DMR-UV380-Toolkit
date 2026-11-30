/*
 * DMR decrypt (receive only, Motorola 40-bit ARC4 / "Enhanced Privacy") - two screens:
 *
 *  - menuDMRPrivacy(): the settings menu. Algorithm: Off / Force ARC4, and the 40 bit key entered one byte
 *    (two hex digits) at a time like any other numeric setting: LEFT/RIGHT step the highlighted byte by 1,
 *    SK2+LEFT/RIGHT by 16. Force ARC4 decrypts every call that carries a Motorola ARC4 PI header
 *    (see source/functions/dmrPrivacy.c); a call without one cannot be decrypted (its MI is unknown) and is
 *    played as received.
 *    Below the key bytes there is a small key book: "Save key" stores the key set above, "Key #n" browses the
 *    saved keys (LEFT/RIGHT loads the shown one, then steps through the list) and "Delete" removes the shown
 *    one (RIGHT twice). Saving and deleting are written to the EEPROM at once; the algorithm and the active key
 *    follow the usual Green = apply, Red = revert.
 *
 *  - menuDMRDecryptDebug(): the live DMR decrypt / RX debug screen, opened by a long press of '*' on the
 *    VFO / channel screen. It redraws continuously: Up/Down (or Left/Right) change page, '*' resets the
 *    counters, Red/Green leave. Pages: 1 status, 2 raw PI header, 3 burst counters, 4 alignment check.
 *
 * Everything in this file lives in the .hiconst section after the AMBE codec (DMR_PRIVACY_COLD): the flash
 * below the codec is full and none of this is time critical.
 */
#include <string.h>
#include "user_interface/uiGlobals.h"
#include "user_interface/menuSystem.h"
#include "user_interface/uiLocalisation.h"
#include "user_interface/uiUtilities.h"
#include "functions/settings.h"
#include "functions/dmrPrivacy.h"
#include "functions/ticks.h"
#include "hardware/EEPROM.h"

static void updateScreen(bool isFirstRun);
static void handleEvent(uiEvent_t *ev);
static void applySettings(void);
static void exitCallback(void *data);

static menuStatus_t menuDMRPrivacyExitCode = MENU_STATUS_SUCCESS;

enum
{
	DMR_PRIVACY_MENU_RX_DECRYPT = 0,// receive: decrypt calls (with the key below that the call's KID or the channel names)
	DMR_PRIVACY_MENU_KEY_SLOT,// the 5 keys (dmrCryptoConfig_t, dmrPrivacy.c), for receiving and sending
	DMR_PRIVACY_MENU_KEY_USE,
	DMR_PRIVACY_MENU_KEY_VALUE,
	DMR_PRIVACY_MENU_KEY_KID,
	DMR_PRIVACY_MENU_CH_KEY,// the key of the channel / VFO in use (sending encrypted, and receiving when the KID is unknown)
	NUM_DMR_PRIVACY_MENU_ITEMS
};

// ---- the old key book ----
// Earlier builds kept up to 16 receive keys here (and the active one in the settings). They are moved into the 5 keys
// the first time this menu opens while none of the 5 is set; the book itself is left alone.
#define DMR_KEYS_EEPROM_ADDR   0x6380
#define DMR_KEYS_MAGIC         0xA45C
#define DMR_KEYS_MAX           16
#define DMR_KEY_BYTES          5

typedef struct
{
	uint16_t magic;
	uint8_t count;
	uint8_t checksum;// 0x5A + count + all key bytes
	uint8_t keys[DMR_KEYS_MAX][DMR_KEY_BYTES];// unused entries are zero
} dmrKeyStore_t;// 84 bytes: 0x6380..0x63D3

_Static_assert(sizeof(dmrKeyStore_t) == 84, "dmrKeyStore_t must stay 84 bytes, it is a stored format");

static uint8_t slot = 0;// 0..4, the key the rows show
static char hexBuf[11];// the key being typed
static uint8_t hexLen = 0;
static uint32_t hexStarMs = 0;// '*' again within a second: the next letter (A..F)
static bool keysChanged = false;

DMR_PRIVACY_COLD static uint8_t dmrKeyStoreSum(const dmrKeyStore_t *ks)
{
	const uint8_t *p = &ks->keys[0][0];
	uint8_t sum = (uint8_t)(0x5A + ks->count);

	for (int i = 0; i < (DMR_KEYS_MAX * DMR_KEY_BYTES); i++)
	{
		sum = (uint8_t)(sum + p[i]);
	}
	return sum;
}

// The active key of the settings and the keys of the old book into free slots (only while no slot is in use)
static void importOldKeys(void)
{
	dmrCryptoConfig_t *c = dmrCryptoEdit();
	dmrKeyStore_t ks;
	static const uint8_t zero[5] = { 0, 0, 0, 0, 0 };
	int n = 0;

	for (int i = 0; i < DMR_CRYPTO_KEYS; i++)
	{
		if (c->keys[i].used)
		{
			return;
		}
	}

	if (memcmp(nonVolatileSettings.dmrPrivacyARC4Key, zero, 5) != 0)
	{
		memcpy(c->keys[n].key, nonVolatileSettings.dmrPrivacyARC4Key, 5);
		c->keys[n].used = 1;
		n++;
	}

	if (EEPROM_Read(DMR_KEYS_EEPROM_ADDR, (uint8_t *)&ks, sizeof(ks)) && (ks.magic == DMR_KEYS_MAGIC) && (ks.count <= DMR_KEYS_MAX) &&
			(ks.checksum == dmrKeyStoreSum(&ks)))
	{
		for (int b = 0; (b < ks.count) && (n < DMR_CRYPTO_KEYS); b++)
		{
			if ((n > 0) && (memcmp(ks.keys[b], c->keys[0].key, 5) == 0))
			{
				continue;// the active key is in the book as well
			}
			memcpy(c->keys[n].key, ks.keys[b], 5);
			c->keys[n].used = 1;
			n++;
		}
	}

	if (n != 0)
	{
		dmrCryptoCpsSave();
	}
}

// The typed hex digits -> the key of the slot (once all 10 are there)
static void hexApply(void)
{
	dmrCryptoKey_t *k = &dmrCryptoEdit()->keys[slot];

	if (hexLen == 10)
	{
		for (int i = 0; i < 5; i++)
		{
			char h = hexBuf[2 * i];
			char l = hexBuf[(2 * i) + 1];

			k->key[i] = (uint8_t)((((h <= '9') ? (h - '0') : (h - 'A' + 10)) << 4) | ((l <= '9') ? (l - '0') : (l - 'A' + 10)));
		}
		k->used = 1;
		hexLen = 0;
		keysChanged = true;
	}
}

// Digits / * / # on the "Key" row: typing a key in hex
static void hexTyping(uiEvent_t *ev)
{
	char c = ev->keys.key;

	if ((c >= '0') && (c <= '9'))
	{
		if (hexLen < 10)
		{
			hexBuf[hexLen++] = c;
		}
		hexStarMs = 0;
	}
	else if (c == '*')
	{
		// A, then B, C ... F while '*' is pressed again within a second
		if ((hexLen > 0) && (hexStarMs != 0) && ((ev->time - hexStarMs) < 1000U) && (hexBuf[hexLen - 1] >= 'A') && (hexBuf[hexLen - 1] < 'F'))
		{
			hexBuf[hexLen - 1]++;
		}
		else if (hexLen < 10)
		{
			hexBuf[hexLen++] = 'A';
		}
		hexStarMs = ev->time;
	}
	else if (c == '#')
	{
		if (hexLen > 0)
		{
			hexLen--;
		}
		hexStarMs = 0;
	}
	hexApply();
}

// A row as "label" and "value"
static void rowText(int mNum, char *label, size_t labelLen, char *value, size_t valueLen)
{
	dmrCryptoConfig_t *c = dmrCryptoEdit();
	dmrCryptoKey_t *k = &c->keys[slot];

	switch (mNum)
	{
		case DMR_PRIVACY_MENU_RX_DECRYPT:
			snprintf(label, labelLen, "RX decrypt");
			snprintf(value, valueLen, "%s", (dmrPrivacyIsEnabled() ? "on" : "off"));
			break;
		case DMR_PRIVACY_MENU_KEY_SLOT:
			snprintf(label, labelLen, "Key");
			snprintf(value, valueLen, "%u %.10s", (slot + 1U), (k->name[0] ? k->name : (k->used ? "" : "(empty)")));
			break;
		case DMR_PRIVACY_MENU_KEY_USE:
			snprintf(label, labelLen, " Use");
			snprintf(value, valueLen, "%s", (k->used ? "on" : "off"));
			break;
		case DMR_PRIVACY_MENU_KEY_VALUE:
			snprintf(label, labelLen, " Hex");
			if (hexLen != 0)
			{
				hexBuf[hexLen] = 0;
				snprintf(value, valueLen, "%s_", hexBuf);
			}
			else
			{
				snprintf(value, valueLen, "%02X%02X%02X%02X%02X", k->key[0], k->key[1], k->key[2], k->key[3], k->key[4]);
			}
			break;
		case DMR_PRIVACY_MENU_KEY_KID:
			snprintf(label, labelLen, " KID");
			snprintf(value, valueLen, "%u", k->kid);
			break;
		default:
			{
				uint8_t *e = dmrCryptoCurrentChannelEntry();

				snprintf(label, labelLen, "Ch key");
				if (e == NULL)
				{
					snprintf(value, valueLen, "-");
				}
				else if ((*e == 0) || (*e > DMR_CRYPTO_KEYS))
				{
					snprintf(value, valueLen, "none");
				}
				else
				{
					snprintf(value, valueLen, "%u %.10s", *e, c->keys[*e - 1].name);
				}
			}
			break;
	}
}

// LEFT / RIGHT on a row
static void rowStep(int mNum, int dir, int step)
{
	dmrCryptoConfig_t *c = dmrCryptoEdit();
	dmrCryptoKey_t *k = &c->keys[slot];

	switch (mNum)
	{
		case DMR_PRIVACY_MENU_RX_DECRYPT:
			settingsSet(nonVolatileSettings.dmrPrivacyAlgo, (uint8_t)(dmrPrivacyIsEnabled() ? DMR_PRIVACY_ALGO_RX_OFF : DMR_PRIVACY_ALGO_FORCE_ARC4));
			break;
		case DMR_PRIVACY_MENU_KEY_SLOT:
			slot = (uint8_t)((slot + DMR_CRYPTO_KEYS + dir) % DMR_CRYPTO_KEYS);
			hexLen = 0;
			break;
		case DMR_PRIVACY_MENU_KEY_USE:
			k->used = (uint8_t)(k->used ? 0 : 1);
			keysChanged = true;
			break;
		case DMR_PRIVACY_MENU_KEY_KID:
			k->kid = (uint8_t)(k->kid + (dir * step));
			keysChanged = true;
			break;
		case DMR_PRIVACY_MENU_CH_KEY:
			{
				uint8_t *e = dmrCryptoCurrentChannelEntry();

				if (e != NULL)
				{
					*e = (uint8_t)((*e + (DMR_CRYPTO_KEYS + 1) + dir) % (DMR_CRYPTO_KEYS + 1));// none, 1..5
					keysChanged = true;
				}
			}
			break;
		default:
			break;
	}
}

DMR_PRIVACY_COLD menuStatus_t menuDMRPrivacy(uiEvent_t *ev, bool isFirstRun)
{
	if (isFirstRun)
	{
		menuDataGlobal.menuOptionsTimeout = 0;
		menuDataGlobal.newOptionSelected = true;
		menuDataGlobal.numItems = NUM_DMR_PRIVACY_MENU_ITEMS;
		hexLen = 0;
		keysChanged = false;
		importOldKeys();

		// start on the key the channel uses
		{
			uint8_t *e = dmrCryptoCurrentChannelEntry();

			if ((e != NULL) && (*e >= 1) && (*e <= DMR_CRYPTO_KEYS))
			{
				slot = (uint8_t)(*e - 1);
			}
		}

		if (originalNonVolatileSettings.magicNumber == 0xDEADBEEF)
		{
			// Store original settings, used on cancel event.
			memcpy(&originalNonVolatileSettings, &nonVolatileSettings, sizeof(settingsStruct_t));
		}

		voicePromptsInit();
		voicePromptsAppendPrompt(PROMPT_SILENCE);
		voicePromptsAppendLanguageString(currentLanguage->dmr_privacy);
		voicePromptsAppendLanguageString(currentLanguage->menu);
		voicePromptsAppendPrompt(PROMPT_SILENCE);

		menuSystemRegisterExitCallback(exitCallback, NULL);

		updateScreen(true);
		return (MENU_STATUS_LIST_TYPE | MENU_STATUS_SUCCESS);
	}
	else
	{
		menuDMRPrivacyExitCode = MENU_STATUS_SUCCESS;

		if (ev->hasEvent || (menuDataGlobal.menuOptionsTimeout > 0))
		{
			handleEvent(ev);
		}
	}
	return menuDMRPrivacyExitCode;
}

DMR_PRIVACY_COLD static void updateScreen(bool isFirstRun)
{
	int mNum = 0;
	char buf[28];
	char value[SCREEN_LINE_BUFFER_SIZE];
	char label[12];

	displayClearBuf();
	menuDisplayTitle(currentLanguage->dmr_privacy);

	for (int i = MENU_START_ITERATION_VALUE; i <= MENU_END_ITERATION_VALUE; i++)
	{
		mNum = menuGetMenuOffset(NUM_DMR_PRIVACY_MENU_ITEMS, i);
		if (mNum == MENU_OFFSET_BEFORE_FIRST_ENTRY)
		{
			continue;
		}
		else if (mNum == MENU_OFFSET_AFTER_LAST_ENTRY)
		{
			break;
		}

		rowText(mNum, label, sizeof(label), value, sizeof(value));
		snprintf(buf, sizeof(buf), "%s:%s", label, value);

		if (i == 0)
		{
			bool wasPlaying = voicePromptsIsPlaying();

			if (!isFirstRun)
			{
				voicePromptsInit();
			}

			if (!wasPlaying || menuDataGlobal.newOptionSelected)
			{
				voicePromptsAppendString(label);
			}
			voicePromptsAppendString(value);
			promptsPlayNotAfterTx();
		}

		menuDisplayEntry(i, mNum, buf, (strlen(label) + 1), THEME_ITEM_FG_MENU_ITEM, THEME_ITEM_FG_OPTIONS_VALUE, THEME_ITEM_BG);
	}

	displayRender();
}

DMR_PRIVACY_COLD static void applySettings(void)
{
	if (keysChanged)
	{
		dmrCryptoCpsSave();// the keys and the channel's key to the flash
		keysChanged = false;
	}
	settingsSaveIfNeeded(true);
	resetOriginalSettingsData();
}

DMR_PRIVACY_COLD static void exitCallback(void *data)
{
	if (originalNonVolatileSettings.magicNumber != 0xDEADBEEF)
	{
		// Restore original settings (the user backed out without confirming with GREEN).
		memcpy(&nonVolatileSettings, &originalNonVolatileSettings, sizeof(settingsStruct_t));
		settingsSaveIfNeeded(true);

		resetOriginalSettingsData();
	}

	if (keysChanged)
	{
		dmrCryptoReload();// the key changes were not confirmed with GREEN
		keysChanged = false;
	}
	hexLen = 0;
}

DMR_PRIVACY_COLD static void handleEvent(uiEvent_t *ev)
{
	if (ev->events & BUTTON_EVENT)
	{
		if (repeatVoicePromptOnSK1(ev))
		{
			return;
		}
	}

	if (ev->events & FUNCTION_EVENT)
	{
		if (ev->function == FUNC_REDRAW)
		{
			updateScreen(false);
			return;
		}
	}

	if (!(ev->events & KEY_EVENT))
	{
		return;
	}

	if (KEYCHECK_PRESS(ev->keys, KEY_DOWN) && (menuDataGlobal.numItems != 0))
	{
		hexLen = 0;
		menuSystemMenuIncrement(&menuDataGlobal.currentItemIndex, NUM_DMR_PRIVACY_MENU_ITEMS);
		menuDataGlobal.newOptionSelected = true;
		updateScreen(false);
		menuDMRPrivacyExitCode |= MENU_STATUS_LIST_TYPE;
	}
	else if (KEYCHECK_PRESS(ev->keys, KEY_UP))
	{
		hexLen = 0;
		menuSystemMenuDecrement(&menuDataGlobal.currentItemIndex, NUM_DMR_PRIVACY_MENU_ITEMS);
		menuDataGlobal.newOptionSelected = true;
		updateScreen(false);
		menuDMRPrivacyExitCode |= MENU_STATUS_LIST_TYPE;
	}
	else if (KEYCHECK_PRESS(ev->keys, KEY_RIGHT) || KEYCHECK_PRESS(ev->keys, KEY_LEFT))
	{
		menuDataGlobal.newOptionSelected = false;
		rowStep(menuDataGlobal.currentItemIndex, (KEYCHECK_PRESS(ev->keys, KEY_RIGHT) ? 1 : -1), (BUTTONCHECK_DOWN(ev, BUTTON_SK2) ? 16 : 1));
		updateScreen(false);
		menuDMRPrivacyExitCode |= MENU_STATUS_INPUT_TYPE;
	}
	else if ((menuDataGlobal.currentItemIndex == DMR_PRIVACY_MENU_KEY_VALUE) &&
			(KEYCHECK_SHORTUP_NUMBER(ev->keys) || KEYCHECK_SHORTUP(ev->keys, KEY_STAR) || KEYCHECK_SHORTUP(ev->keys, KEY_HASH)))
	{
		menuDataGlobal.newOptionSelected = false;
		hexTyping(ev);
		updateScreen(false);
		menuDMRPrivacyExitCode |= MENU_STATUS_INPUT_TYPE;
	}
	else if (KEYCHECK_SHORTUP(ev->keys, KEY_GREEN))
	{
		applySettings();
		menuSystemPopAllAndDisplayRootMenu();
		return;
	}
	else if (KEYCHECK_SHORTUP(ev->keys, KEY_RED))
	{
		menuSystemPopPreviousMenu();
		return;
	}
}

// =====================================================================================================
// DMR decrypt / RX debug screen
// =====================================================================================================

#define DBG_NUM_PAGES        4
#define DBG_FIRST_ROW_Y      18
#define DBG_ROW_HEIGHT       10
#define DBG_LABEL_CHARS      8// labels are at most 8 chars; the screen is 160 px = 26 chars of the 6 px font, so a value has 18
#define DBG_REFRESH_MS       200U

static uint8_t dbgPage = 0;
static bool dbgSelfTestResult = false;
static uint32_t dbgLastDraw = 0;

// The whole debug screen is compiled into the .hiconst section (after the AMBE codec): flash below the
// codec is full, and this is diagnostic code that doesn't need to live there. See DMR_PRIVACY_COLD.
DMR_PRIVACY_COLD static void dbgRow(int row, const char *label, const char *value, themeItem_t valueColour)
{
	int16_t y = (int16_t)(DBG_FIRST_ROW_Y + (row * DBG_ROW_HEIGHT));

	displayThemeApply(THEME_ITEM_FG_MENU_ITEM, THEME_ITEM_BG);
	displayPrintAt(2, y, label, FONT_SIZE_1);
	displayThemeApply(valueColour, THEME_ITEM_BG);
	displayPrintAt((uint16_t)(2 + (6 * DBG_LABEL_CHARS)), y, value, FONT_SIZE_1);
}

DMR_PRIVACY_COLD static void dbgHint(int row, const char *text)
{
	displayThemeApply(THEME_ITEM_FG_DECORATION, THEME_ITEM_BG);
	displayPrintAt(2, (uint16_t)(DBG_FIRST_ROW_Y + (row * DBG_ROW_HEIGHT)), text, FONT_SIZE_1);
}

DMR_PRIVACY_COLD static void dbgDraw(void)
{
	const dmrPrivacyDiag_t *d = dmrPrivacyGetDiag();
	char title[24];
	char v[40];
	themeItem_t good = THEME_ITEM_FG_OPTIONS_VALUE;
	themeItem_t bad = THEME_ITEM_FG_ERROR_NOTIFICATION;

	displayClearBuf();
	snprintf(title, sizeof(title), "DMR DECRYPT %u/%u", (dbgPage + 1U), DBG_NUM_PAGES);
	menuDisplayTitle(title);

	switch (dbgPage)
	{
		case 0:// status
			dbgRow(0, "Mode", (dmrPrivacyIsEnabled() ? "RX DECRYPT" : "OFF"), (dmrPrivacyIsEnabled() ? good : bad));
			{
				const uint8_t *k = dmrPrivacyRxKey();

				if (k != NULL)
				{
					snprintf(v, sizeof(v), "%02X%02X%02X%02X%02X", k[0], k[1], k[2], k[3], k[4]);
				}
				else
				{
					snprintf(v, sizeof(v), "none for KID");
				}
				dbgRow(1, "Key", v, ((k != NULL) ? good : bad));
			}
			if (d->callValid)
			{
				snprintf(v, sizeof(v), "PI ok sf %u seq %u", d->sf, d->lastSeq);
			}
			else
			{
				snprintf(v, sizeof(v), "no PI header");
			}
			dbgRow(2, "Call", v, (d->callValid ? good : bad));
			snprintf(v, sizeof(v), "%02X%02X%02X%02X", d->mi0[0], d->mi0[1], d->mi0[2], d->mi0[3]);
			dbgRow(3, "MI 0", v, good);
			snprintf(v, sizeof(v), "%02X%02X%02X%02X", d->mi[0], d->mi[1], d->mi[2], d->mi[3]);
			dbgRow(4, "MI now", v, good);
			snprintf(v, sizeof(v), "dec %lu gate %lu", (unsigned long)d->framesDecrypted, (unsigned long)d->framesGated);
			dbgRow(5, "Frames", v, good);
			{
				static const char sfSymbol[3] = { ' ', 'O', 'X' };
				int h;

				for (h = 0; h < 8; h++)
				{
					v[h] = sfSymbol[(d->sfHistory[h] <= 2U) ? d->sfHistory[h] : 0U];
				}
				v[8] = 0;
			}
			dbgRow(6, "SF ok", v, good);
			snprintf(v, sizeof(v), "ok %lu  bad %lu", (unsigned long)d->sfOk, (unsigned long)d->sfBad);
			dbgRow(7, "Total", v, ((d->sfBad > d->sfOk) ? bad : good));
			snprintf(v, sizeof(v), "%ld /frame", (long)d->lastSfScore);
			dbgRow(8, "Score", v, ((d->lastSfScore > 0) ? good : bad));
			dbgRow(9, "Selftest", (dbgSelfTestResult ? "PASS" : "FAIL"), (dbgSelfTestResult ? good : bad));
			dbgHint(10, "O=speech X=noise (+30/-33)");
			break;

		case 1:// raw PI header
			snprintf(v, sizeof(v), "%lu", (unsigned long)d->piBursts);
			dbgRow(0, "PI seen", v, good);
			snprintf(v, sizeof(v), "%lu new call %lu", (unsigned long)d->piArc4, (unsigned long)d->piAccepted);
			dbgRow(1, "PI RC4", v, good);
			snprintf(v, sizeof(v), "%02X d%X p%u c%u s%u", d->piReg51, ((d->piReg51 >> 4) & 0x0F), ((d->piReg51 >> 3) & 1U),
					((d->piReg51 >> 2) & 1U), (d->piReg51 & 3U));
			dbgRow(2, "reg 51", v, good);
			snprintf(v, sizeof(v), "%02X %02X %02X %02X %02X %02X", d->piRaw[0], d->piRaw[1], d->piRaw[2], d->piRaw[3], d->piRaw[4], d->piRaw[5]);
			dbgRow(3, "bytes0-5", v, good);
			snprintf(v, sizeof(v), "%02X %02X %02X %02X %02X %02X", d->piRaw[6], d->piRaw[7], d->piRaw[8], d->piRaw[9], d->piRaw[10], d->piRaw[11]);
			dbgRow(4, "bytes6-11", v, good);
			snprintf(v, sizeof(v), "%02X %s", d->piRaw[0], (((d->piRaw[0] & 7) == 1) ? "RC4" : "not RC4"));
			dbgRow(5, "ALG", v, good);
			snprintf(v, sizeof(v), "%02X %s", d->piRaw[1], ((d->piRaw[1] == 0x10) ? "Motorola" : "other"));
			dbgRow(6, "FID", v, good);
			snprintf(v, sizeof(v), "%02X", d->piRaw[2]);
			dbgRow(7, "KID", v, good);
			snprintf(v, sizeof(v), "%02X%02X%02X%02X", d->piRaw[3], d->piRaw[4], d->piRaw[5], d->piRaw[6]);
			dbgRow(8, "MI", v, good);
			snprintf(v, sizeof(v), "%lu", (unsigned long)(((uint32_t)d->piRaw[7] << 16) | ((uint32_t)d->piRaw[8] << 8) | d->piRaw[9]));
			dbgRow(9, "DST", v, good);
			dbgHint(10, "d=type p=PI c=crc s=sync");
			break;

		case 2:// burst counters
			snprintf(v, sizeof(v), "%lu", (unsigned long)d->voiceBursts);
			dbgRow(0, "Voice", v, good);
			snprintf(v, sizeof(v), "%lu", (unsigned long)d->cryptoBursts);
			dbgRow(1, "Keyed", v, good);
			snprintf(v, sizeof(v), "%lu", (unsigned long)d->noPiBursts);
			dbgRow(2, "No PI", v, ((d->noPiBursts != 0) ? bad : good));
			snprintf(v, sizeof(v), "%lu", (unsigned long)d->burstsConsumed);
			dbgRow(3, "Decoded", v, good);
			snprintf(v, sizeof(v), "%lu", (unsigned long)d->superframes);
			dbgRow(4, "SF roll", v, good);
			snprintf(v, sizeof(v), "%lu", (unsigned long)d->seqJumps);
			dbgRow(5, "Jumps", v, ((d->seqJumps != 0) ? bad : good));
			snprintf(v, sizeof(v), "%lu", (unsigned long)d->callTimeouts);
			dbgRow(6, "Timeout", v, good);
			snprintf(v, sizeof(v), "%lu", (unsigned long)d->events[DMR_PRIVACY_EVENT_AUDIO_OVERRUN]);
			dbgRow(7, "Overrun", v, ((d->events[DMR_PRIVACY_EVENT_AUDIO_OVERRUN] != 0) ? bad : good));
			snprintf(v, sizeof(v), "%lu", (unsigned long)d->events[DMR_PRIVACY_EVENT_ABNORMAL_EXIT]);
			dbgRow(8, "AbnExit", v, ((d->events[DMR_PRIVACY_EVENT_ABNORMAL_EXIT] != 0) ? bad : good));
			snprintf(v, sizeof(v), "sil %lu  drop %lu", (unsigned long)d->events[DMR_PRIVACY_EVENT_SILENCE_INSERT], (unsigned long)d->events[DMR_PRIVACY_EVENT_DECODE_DROP]);
			dbgRow(9, "Other", v, good);
			dbgHint(10, "* = reset counters");
			break;

		case 3:// alignment check
		{
			dmrPrivacyAlign_t a;

			dmrPrivacyDiagAlign(&a);
			if (a.valid)
			{
				bool aligned = ((a.bestMiIdx == 0) && (a.bestShift == 0));

				snprintf(v, sizeof(v), "%u of 18", a.frames);
				dbgRow(0, "Frames", v, good);
				snprintf(v, sizeof(v), "%d /frame", a.stdScore);
				dbgRow(1, "Normal", v, ((a.stdScore > 0) ? good : bad));
				snprintf(v, sizeof(v), "%d /frame", a.bestScore);
				dbgRow(2, "Best", v, good);
				snprintf(v, sizeof(v), "MI+%d shift %d fr", a.bestMiIdx, a.bestShift);
				dbgRow(3, "Where", v, (aligned ? good : bad));
				dbgRow(4, "Result", (aligned ? "aligned" : ((a.bestScore > 0) ? "MISALIGNED" : "no match")), (aligned ? good : bad));
			}
			else
			{
				dbgRow(0, "Frames", "too few captured", bad);
				dbgHint(1, "needs a call with a PI hdr");
			}
			dbgHint(6, "Tries other MI/offsets on");
			dbgHint(7, "the first superframe of");
			dbgHint(8, "the last call. Speech");
			dbgHint(9, "scores ~+30, noise ~-33.");
			break;
		}

		default:
			break;
	}

	displayThemeResetToDefault();
	displayRender();
}

DMR_PRIVACY_COLD menuStatus_t menuDMRDecryptDebug(uiEvent_t *ev, bool isFirstRun)
{
	if (isFirstRun)
	{
		menuDataGlobal.numItems = 0;
		dbgSelfTestResult = dmrPrivacySelfTest();
		dbgDraw();
		dbgLastDraw = ticksGetMillis();
		return MENU_STATUS_SUCCESS;
	}

	if ((ev->events & FUNCTION_EVENT) && (ev->function == FUNC_REDRAW))
	{
		dbgDraw();
		dbgLastDraw = ev->time;
		return MENU_STATUS_SUCCESS;
	}

	if (ev->hasEvent && (ev->events & KEY_EVENT))
	{
		if (KEYCHECK_SHORTUP(ev->keys, KEY_RED) || KEYCHECK_SHORTUP(ev->keys, KEY_GREEN))
		{
			menuSystemPopPreviousMenu();
			return MENU_STATUS_SUCCESS;
		}
		else if (KEYCHECK_SHORTUP(ev->keys, KEY_DOWN) || KEYCHECK_SHORTUP(ev->keys, KEY_RIGHT))
		{
			dbgPage = (uint8_t)((dbgPage + 1U) % DBG_NUM_PAGES);
			dbgDraw();
			dbgLastDraw = ev->time;
		}
		else if (KEYCHECK_SHORTUP(ev->keys, KEY_UP) || KEYCHECK_SHORTUP(ev->keys, KEY_LEFT))
		{
			dbgPage = (uint8_t)((dbgPage + DBG_NUM_PAGES - 1U) % DBG_NUM_PAGES);
			dbgDraw();
			dbgLastDraw = ev->time;
		}
		else if (KEYCHECK_SHORTUP(ev->keys, KEY_STAR))
		{
			dmrPrivacyResetDiag();
			dbgDraw();
			dbgLastDraw = ev->time;
		}
	}

	if ((ev->time - dbgLastDraw) >= DBG_REFRESH_MS)
	{
		dbgDraw();
		dbgLastDraw = ev->time;
	}

	return MENU_STATUS_SUCCESS;
}
