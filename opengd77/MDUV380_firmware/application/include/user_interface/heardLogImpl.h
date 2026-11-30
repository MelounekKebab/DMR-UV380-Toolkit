/*
 * Heard log and DMR scanner, see user_interface/heardLog.h. Included once, by menuLRRP.c (it uses the helpers there).
 * Code and constants in .hiconst (DMRDATA_COLD), state in CCM RAM (.ccmbss, set up by hlEnsure()).
 */
#ifndef _OPENGD77_HEARDLOGIMPL_H_
#define _OPENGD77_HEARDLOGIMPL_H_

#include "user_interface/heardLog.h"
#include <stddef.h>
#include "functions/rxPowerSaving.h"
#include "hardware/SPI_Flash.h"
#include "functions/dmrPrivacy.h"

#define HL_MAGIC              0x48524C47U// "HRLG"
#define HL_TICK_MS            100U
#define HL_ROWS               11
#define HL_ROW_H              9
#define HL_FIRST_Y            18

#define SC_SETTLE_MS          18U// after tuning, before the RSSI means anything
#define SC_LISTEN_MS          300U// time to find DMR sync on a frequency with signal (it normally takes ~125 ms)
#define SC_HOLD_MIN_MS        800U
#define SC_HOLD_MAX_MS        3500U// time to find the colour code / talkgroup
#define SC_KNOWN_HOLD_MS      300U// a frequency already logged in the last minute: just note it was there again
#define SC_KNOWN_SECS         60U
#define SC_MENU_ITEMS         5

enum { SC_IDLE = 0, SC_SETTLE, SC_LISTEN, SC_HOLD, SC_PAUSED };

typedef struct
{
	// --- saved to the flash as it is (up to dirty)
	uint32_t magic;
	uint32_t sum;// of e[]
	heardLogEntry_t e[HEARD_LOG_SIZE];
	// --- RAM only
	bool     dirty;// changed since it was saved
	uint32_t lastSave;
	uint32_t lastTick;
	uint32_t activeDst;// voice call in progress
	uint32_t activeSrc;
	uint16_t lastMessages;// dmrData messages already filed
	uint32_t lastFiledFreq;// frequency / time of the newest voice or data entry, for the scanner
	uint32_t lastFiledMs;
	// list screen
	uint8_t  sel;
	uint8_t  top;
	bool     detail;
	uint32_t clearAskMs;
	uint32_t lastDraw;
	// scanner
	uint32_t scStart;
	uint32_t scEnd;
	uint32_t scStep;
	int8_t   scRssiMin;
	uint8_t  scState;
	uint32_t scFreq;
	uint32_t scStateMs;
	uint32_t scSnapshot;
	uint32_t scFound;
	uint32_t scPasses;
	int      scRssi;
	bool     scFiltersOff;
	uint8_t  scSavedCcTs;
	uint8_t  scSavedDest;
	char     scEdit[10];
	uint8_t  scEditLen;
} heardLog_t;

static heardLog_t hl __attribute__((section(".ccmbss")));
static int8_t hlBootState = 0;// 0: not looked yet, 1: RAM was empty at boot, the flash copy is loaded when it is safe, 2: done
_Static_assert(offsetof(heardLog_t, dirty) <= 4096U, "heard log does not fit a flash sector");

// The radio's clock, in seconds
DMRDATA_COLD static uint32_t hlNow(void)
{
	return (uint32_t)uiDataGlobal.dateTimeSecs;
}

DMRDATA_COLD static uint32_t hlSum(const uint8_t *p, uint32_t n)
{
	uint32_t s = 0x48524C47U;

	for (uint32_t i = 0; i < n; i++)
	{
		s = ((s << 3) | (s >> 29)) ^ p[i];
	}
	return s;
}

// The 16MB flash that has room for it (the receive recorder makes the same check)
DMRDATA_COLD static bool hlFlashOk(void)
{
	return ((flashChipPartNumber == 0x4018U) || (flashChipPartNumber == 0x7018U));
}

// What happened with the copy in the flash, shown on the heard log screen (main RAM: survives hlLoad())
enum { HLF_NONE = 0, HLF_OK, HLF_EMPTY, HLF_BAD, HLF_NO_CHIP, HLF_WRITE_FAIL, HLF_VERIFY_FAIL };
static uint8_t hlLoadState = HLF_NONE;
static uint8_t hlSaveState = HLF_NONE;
static uint8_t hlLoadedCount = 0;

DMRDATA_COLD static void hlSave(void)
{
	uint32_t check[2];

	if (hlFlashOk() == false)
	{
		hlSaveState = HLF_NO_CHIP;
		return;
	}
	hl.magic = HL_MAGIC;
	hl.sum = hlSum((const uint8_t *)hl.e, sizeof(hl.e));
	if (SPI_Flash_write(HEARD_LOG_FLASH_ADDR, (uint8_t *)&hl, offsetof(heardLog_t, dirty)) == false)
	{
		hlSaveState = HLF_WRITE_FAIL;
	}
	else
	{
		// read back what the flash now holds: magic and sum
		check[0] = 0;
		check[1] = 0;
		SPI_Flash_read(HEARD_LOG_FLASH_ADDR, (uint8_t *)check, sizeof(check));
		if ((check[0] == HL_MAGIC) && (check[1] == hl.sum))
		{
			hlSaveState = HLF_OK;
			hl.dirty = false;
		}
		else
		{
			hlSaveState = HLF_VERIFY_FAIL;
		}
	}
	dmrDataSaveToFlash(DMR_DATA_FLASH_ADDR);
	hl.lastSave = ticksGetMillis();
}

DMRDATA_COLD static void hlLoad(void)
{
	if (hlFlashOk() == false)
	{
		hlLoadState = HLF_NO_CHIP;
	}
	else if (SPI_Flash_read(HEARD_LOG_FLASH_ADDR, (uint8_t *)&hl, offsetof(heardLog_t, dirty)) == false)
	{
		hlLoadState = HLF_BAD;
	}
	else
	{
		hlLoadState = ((hl.magic != HL_MAGIC) ? HLF_EMPTY : ((hl.sum != hlSum((const uint8_t *)hl.e, sizeof(hl.e))) ? HLF_BAD : HLF_OK));
	}

	if (hlLoadState == HLF_OK)
	{
		// what was heard before the power-off is back; the rest of the block starts clean
		memset(&hl.dirty, 0, (sizeof(hl) - offsetof(heardLog_t, dirty)));
		hl.scStart = 43000000U;// the scanner settings as hlEnsure() sets them
		hl.scEnd = 44000000U;
		hl.scStep = 1250U;
		hl.scRssiMin = -115;
		hlLoadedCount = 0;
		for (int i = 0; i < HEARD_LOG_SIZE; i++)
		{
			hlLoadedCount += (hl.e[i].used ? 1U : 0U);
		}
	}
	else
	{
		hl.magic = 0;// not valid: hlEnsure() clears it
	}
	hl.lastSave = ticksGetMillis();
	if (hlFlashOk())
	{
		dmrDataLoadFromFlash(DMR_DATA_FLASH_ADDR);
	}
}

DMRDATA_COLD void heardLogPowerOffSave(void)
{
	if ((hlBootState == 2) && (hl.magic == HL_MAGIC) && (hl.dirty || dmrDataChangedSinceSave()))
	{
		hlSave();
	}
}

static const uint32_t SC_STEPS[] __attribute__((section(".hiconst.rodata_heard"))) = { 625U, 1250U, 2500U, 10000U };

DMRDATA_COLD static void hlEnsure(void)
{
	if (hl.magic != HL_MAGIC)
	{
		memset(&hl, 0, sizeof(hl));
		hl.magic = HL_MAGIC;
		hl.scStart = 43000000U;
		hl.scEnd = 44000000U;
		hl.scStep = 1250U;
		hl.scRssiMin = -115;
	}
}

DMRDATA_COLD static void hlFreqText(char *out, size_t len, uint32_t f)
{
	snprintf(out, len, "%lu.%04lu", (unsigned long)(f / 100000U), (unsigned long)((f % 100000U) / 10U));
}

// "TG2302", "PC2300123", "-" for none
DMRDATA_COLD static void hlDstText(char *out, size_t len, const heardLogEntry_t *e)
{
	if (e->kind == HEARD_KIND_SCAN)
	{
		snprintf(out, len, "DMR");
	}
	else
	{
		snprintf(out, len, "%s%lu", (((e->dst >> 24) == PC_CALL_FLAG) ? "PC" : "TG"), (unsigned long)(e->dst & 0x00FFFFFFU));
	}
}

DMRDATA_COLD static char hlTsChar(uint8_t ts)
{
	return ((ts < 2U) ? (char)('1' + ts) : '-');
}

// File a call / message / scanner hit. isNew: one more call, otherwise only the time is brought up to date.
DMRDATA_COLD static void hlNote(uint8_t kind, uint32_t dst, uint32_t src, uint8_t cc, uint8_t ts, bool isNew)
{
	uint32_t secs = hlNow();
	uint32_t freq = trxGetFrequency();
	int rssi = trxGetRSSIdBm(RADIO_DEVICE_PRIMARY);
	heardLogEntry_t *e = NULL;
	heardLogEntry_t *oldest = &hl.e[0];

	if (rssi < -127)
	{
		rssi = -127;
	}
	else if (rssi > 0)
	{
		rssi = 0;
	}

	for (int i = 0; i < HEARD_LOG_SIZE; i++)
	{
		heardLogEntry_t *c = &hl.e[i];

		if (c->used && (c->freq == freq) && (c->dst == dst) && (c->ts == ts) && (c->kind == kind))
		{
			e = c;
			break;
		}

		// the replacement: a free slot, else the one heard longest ago
		if ((oldest->used != 0U) && ((c->used == 0U) || (c->lastSecs < oldest->lastSecs)))
		{
			oldest = c;
		}
	}

	if (e == NULL)
	{
		e = oldest;// a free slot, or the one heard longest ago
		memset(e, 0, sizeof(*e));
		e->used = 1;
		e->freq = freq;
		e->dst = dst;
		e->ts = ts;
		e->kind = kind;
		e->firstSecs = secs;
		e->rssi = (int8_t)rssi;
		isNew = true;
	}

	if (isNew && (e->count < 0xFFFFU))
	{
		e->count++;
	}
	if (src != 0U)
	{
		e->src = src;
	}
	e->cc = cc;
	{
		uint8_t st = dmrDataSystemType();
		if ((st != DMR_SYS_UNKNOWN) && ((e->sysType == DMR_SYS_UNKNOWN) || (e->sysType == DMR_SYS_TIER2) || (st == DMR_SYS_ENCRYPTED)))
		{
			e->sysType = st;
		}
	}
	e->lastSecs = secs;
	if (rssi > e->rssi)
	{
		e->rssi = (int8_t)rssi;
	}

	hl.dirty = true;

	if (kind != HEARD_KIND_SCAN)
	{
		hl.lastFiledFreq = freq;
		hl.lastFiledMs = ticksGetMillis();
	}
}

DMRDATA_COLD void heardLogTick(void)
{
	uint32_t now = ticksGetMillis();
	const dmrData_t *d;

	// At the first call: was the log still in RAM (a reset without power loss)? If not, the copy in the flash is
	// loaded a few seconds later, when the boot is done (the same wait the receive recorder has).
	if (hlBootState == 0)
	{
		hlBootState = ((hl.magic == HL_MAGIC) ? 2 : 1);
	}
	if ((hlBootState == 1) && (now >= 3000U))
	{
		hlLoad();
		hlBootState = 2;
	}
	if (now >= 3000U)
	{
		dmrCryptoEnsureLoaded();// the encryption key / channel table (dmrPrivacy.c)
	}

	hlEnsure();
	if ((now - hl.lastTick) < HL_TICK_MS)
	{
		return;
	}
	hl.lastTick = now;

	if ((hlBootState == 2) && ((now - hl.lastSave) >= HEARD_LOG_SAVE_MS) && (hl.dirty || dmrDataChangedSinceSave()))
	{
		hlSave();
	}

	if ((trxGetMode() != RADIO_MODE_DIGITAL) || trxTransmissionEnabled || (settingsUsbMode == USB_MODE_HOTSPOT))
	{
		hl.activeDst = 0;
		hl.activeSrc = 0;
		return;
	}

	// voice: the destination and source of the call being received
	{
		uint32_t dst = HRC6000GetReceivedTgOrPcId();
		uint32_t src = HRC6000GetReceivedSrcId();

		if ((dst != 0U) && (src != 0U))
		{
			uint8_t ts = 2;

			if (HRC6000DebugValue(4) == DMR_MODE_RMO)
			{
				ts = (uint8_t)((dmrMonitorCapturedTS >= 0) ? dmrMonitorCapturedTS : trxGetDMRTimeSlot());
			}

			hlNote(HEARD_KIND_VOICE, dst, src, trxGetDMRColourCode(), ts, ((dst != hl.activeDst) || (src != hl.activeSrc)));
			hl.activeDst = dst;
			hl.activeSrc = src;
		}
		else
		{
			hl.activeDst = 0;
			hl.activeSrc = 0;
		}
	}

	// data: the messages completed since the last look
	d = dmrDataGet();
	if (d->messages != hl.lastMessages)
	{
		int n = (int)(uint16_t)(d->messages - hl.lastMessages);

		if (n > d->count)
		{
			n = d->count;
		}

		for (int i = (n - 1); i >= 0; i--)
		{
			const dmrDataMsg_t *m = dmrDataNewest(i);

			if (m != NULL)
			{
				uint32_t dst = (m->dst | ((m->flags & DMRDATA_F_GROUP) ? 0U : ((uint32_t)PC_CALL_FLAG << 24)));

				hlNote(HEARD_KIND_DATA, dst, m->src, m->cc, m->slot, true);
			}
		}
		hl.lastMessages = d->messages;
	}
}

DMRDATA_COLD int heardLogCount(void)
{
	int n = 0;

	hlEnsure();
	for (int i = 0; i < HEARD_LOG_SIZE; i++)
	{
		n += (hl.e[i].used ? 1 : 0);
	}
	return n;
}

// i-th most recently heard
DMRDATA_COLD static int hlIndexOfNewest(int i)
{
	uint8_t taken[HEARD_LOG_SIZE];

	hlEnsure();
	memset(taken, 0, sizeof(taken));

	for (int k = 0; k <= i; k++)
	{
		int best = -1;

		for (int j = 0; j < HEARD_LOG_SIZE; j++)
		{
			if (hl.e[j].used && (taken[j] == 0U) &&
					((best < 0) || (hl.e[j].lastSecs > hl.e[best].lastSecs) || ((hl.e[j].lastSecs == hl.e[best].lastSecs) && (j > best))))
			{
				best = j;
			}
		}

		if (best < 0)
		{
			return -1;
		}

		if (k == i)
		{
			return best;
		}
		taken[best] = 1;
	}

	return -1;
}

DMRDATA_COLD const heardLogEntry_t *heardLogNewest(int i)
{
	int j = (((i >= 0) && (i < HEARD_LOG_SIZE)) ? hlIndexOfNewest(i) : -1);

	return ((j < 0) ? NULL : &hl.e[j]);
}

DMRDATA_COLD void heardLogDelete(int i)
{
	int j = (((i >= 0) && (i < HEARD_LOG_SIZE)) ? hlIndexOfNewest(i) : -1);

	if (j >= 0)
	{
		memset(&hl.e[j], 0, sizeof(hl.e[j]));
		hl.dirty = true;
	}
}

DMRDATA_COLD void heardLogClear(void)
{
	hlEnsure();
	memset(hl.e, 0, sizeof(hl.e));
	hl.dirty = true;
}

DMRDATA_COLD bool heardLogCpsRead(uint8_t area, uint32_t address, uint8_t *out, uint32_t *length)
{
	hlEnsure();

	if (area == HEARD_LOG_CPS_CLEAR)
	{
		heardLogClear();
		*length = 0;
		return true;
	}

	if (area != HEARD_LOG_CPS_AREA)
	{
		return false;
	}

	if (address == 0xFFFFFFFFU)
	{
		heardLogHeader_t h;

		memset(&h, 0, sizeof(h));
		h.version = HEARD_LOG_VERSION;
		h.count = (uint16_t)heardLogCount();
		h.nowSecs = hlNow();
		h.entrySize = sizeof(heardLogEntry_t);
		memcpy(out, &h, sizeof(h));
		*length = sizeof(h);
		return true;
	}

	{
		const heardLogEntry_t *e = heardLogNewest((int)address);

		if (e == NULL)
		{
			return false;
		}
		memcpy(out, e, sizeof(*e));
		*length = sizeof(*e);
		return true;
	}
}

// ---- the heard log screen ----

DMRDATA_COLD static void hlDrawDetail(const heardLogEntry_t *e, int n)
{
	char buf[28];
	char a[16];
	int y = HL_FIRST_Y;
	uint32_t now = hlNow();
	static const char *const kinds[] = { "Voice", "Data", "Scan (DMR seen)" };

	snprintf(buf, sizeof(buf), "HEARD %d/%d", (hl.sel + 1), n);
	menuDisplayTitle(buf);
	displayThemeApply(THEME_ITEM_FG_MENU_ITEM, THEME_ITEM_BG);

	hlFreqText(a, sizeof(a), e->freq);
	snprintf(buf, sizeof(buf), "Freq %s MHz", a);
	displayPrintAt(LRRP_X, (uint16_t)y, buf, FONT_SIZE_1);
	y += HL_ROW_H;
	snprintf(buf, sizeof(buf), "Kind %s", kinds[(e->kind < 3U) ? e->kind : 2U]);
	displayPrintAt(LRRP_X, (uint16_t)y, buf, FONT_SIZE_1);
	y += HL_ROW_H;
	hlDstText(a, sizeof(a), e);
	snprintf(buf, sizeof(buf), "To   %s", a);
	displayPrintAt(LRRP_X, (uint16_t)y, buf, FONT_SIZE_1);
	y += HL_ROW_H;
	snprintf(buf, sizeof(buf), "From %lu", (unsigned long)e->src);
	displayPrintAt(LRRP_X, (uint16_t)y, buf, FONT_SIZE_1);
	y += HL_ROW_H;
	snprintf(buf, sizeof(buf), "CC %u  TS %c  %s", e->cc, hlTsChar(e->ts), dmrDataSystemName(e->sysType));
	displayPrintAt(LRRP_X, (uint16_t)y, buf, FONT_SIZE_1);
	y += HL_ROW_H;
	snprintf(buf, sizeof(buf), "Count %u  RSSI %d", e->count, e->rssi);
	displayPrintAt(LRRP_X, (uint16_t)y, buf, FONT_SIZE_1);
	y += HL_ROW_H;
	lrrpAgeText(a, sizeof(a), e->lastSecs);
	snprintf(buf, sizeof(buf), "Last %s ago", a);
	displayPrintAt(LRRP_X, (uint16_t)y, buf, FONT_SIZE_1);
	y += HL_ROW_H;
	lrrpAgeText(a, sizeof(a), e->firstSecs);
	snprintf(buf, sizeof(buf), "First %s ago", a);
	displayPrintAt(LRRP_X, (uint16_t)y, buf, FONT_SIZE_1);
	(void)now;

	displayThemeApply(THEME_ITEM_FG_DECORATION, THEME_ITEM_BG);
	displayPrintAt(LRRP_X, (uint16_t)(HL_FIRST_Y + (10 * HL_ROW_H)), "#: delete  Red: back", FONT_SIZE_1);
}

DMRDATA_COLD static const char *hlStateText(uint8_t st)
{
	static const char *const t[] = { "-", "ok", "empty", "BAD", "NOCHIP", "WFAIL", "VFAIL" };

	return ((st < 7U) ? t[st] : "?");
}

// "Ld ok 12 Sv ok id4018": what the copy in the flash did at boot / at the last save, and the flash chip
DMRDATA_COLD static void hlStatusText(char *out, size_t len)
{
	if (hlLoadState == HLF_OK)
	{
		snprintf(out, len, "Ld ok%u Sv %s id%04lX", hlLoadedCount, hlStateText(hlSaveState), (unsigned long)(flashChipPartNumber & 0xFFFFU));
	}
	else
	{
		snprintf(out, len, "Ld %s Sv %s id%04lX", hlStateText(hlLoadState), hlStateText(hlSaveState), (unsigned long)(flashChipPartNumber & 0xFFFFU));
	}
}

DMRDATA_COLD static void hlDraw(void)
{
	char buf[32];
	char f[16];
	char t[16];
	int n = heardLogCount();
	uint32_t now = ticksGetMillis();

	displayClearBuf();

	if (n == 0)
	{
		hl.sel = 0;
	}
	else if (hl.sel >= n)
	{
		hl.sel = (uint8_t)(n - 1);
	}

	if (hl.detail && (n != 0))
	{
		hlDrawDetail(heardLogNewest(hl.sel), n);
		displayThemeResetToDefault();
		displayRender();
		return;
	}
	hl.detail = false;

	if (hl.sel < hl.top)
	{
		hl.top = hl.sel;
	}
	else if (hl.sel >= (hl.top + (HL_ROWS - 1)))
	{
		hl.top = (uint8_t)(hl.sel - (HL_ROWS - 1) + 1);
	}

	if ((hl.clearAskMs != 0U) && ((now - hl.clearAskMs) < 3000U))
	{
		menuDisplayTitle("* AGAIN: CLEAR");
	}
	else
	{
		hl.clearAskMs = 0;
		snprintf(buf, sizeof(buf), "HEARD %d", n);
		menuDisplayTitle(buf);
	}

	if (n == 0)
	{
		displayThemeApply(THEME_ITEM_FG_DECORATION, THEME_ITEM_BG);
		displayPrintAt(LRRP_X, HL_FIRST_Y, "Nothing heard yet", FONT_SIZE_1);
		displayPrintAt(LRRP_X, (HL_FIRST_Y + (2 * HL_ROW_H)), "Long 9: promiscuous", FONT_SIZE_1);
	}

	{
		char st[28];

		hlStatusText(st, 27);
		displayThemeApply(THEME_ITEM_FG_DECORATION, THEME_ITEM_BG);
		displayPrintAt(LRRP_X, (uint16_t)(HL_FIRST_Y + ((HL_ROWS - 1) * HL_ROW_H)), st, FONT_SIZE_1);
	}

	for (int i = 0; i < (HL_ROWS - 1); i++)
	{
		int idx = (hl.top + i);
		const heardLogEntry_t *e = heardLogNewest(idx);

		if (e == NULL)
		{
			break;
		}

		hlFreqText(f, sizeof(f), e->freq);
		hlDstText(t, sizeof(t), e);
		f[8] = 0;// 438.1500
		snprintf(buf, 27, "%s %s C%u T%c %c%u", f, t, e->cc, hlTsChar(e->ts), ((e->kind == HEARD_KIND_DATA) ? 'd' : 'x'), e->count);
		displayThemeApply(((idx == hl.sel) ? THEME_ITEM_FG_CHANNEL_CONTACT_INFO : THEME_ITEM_FG_MENU_ITEM), THEME_ITEM_BG);
		if (idx == hl.sel)
		{
			displayFillRect(0, (int16_t)(HL_FIRST_Y + (i * HL_ROW_H) + 2), 3, 3, false);
		}
		displayPrintAt(LRRP_X, (uint16_t)(HL_FIRST_Y + (i * HL_ROW_H)), buf, FONT_SIZE_1);
	}

	displayThemeResetToDefault();
	displayRender();
}

DMRDATA_COLD menuStatus_t menuHeardLog(uiEvent_t *ev, bool isFirstRun)
{
	if (isFirstRun)
	{
		hlEnsure();
		hl.sel = 0;
		hl.top = 0;
		hl.detail = false;
		hl.clearAskMs = 0;
		hlDraw();
		hl.lastDraw = ticksGetMillis();
		return MENU_STATUS_SUCCESS;
	}

	if (ev->hasEvent && (ev->events & KEY_EVENT))
	{
		int n = heardLogCount();

		if (KEYCHECK_SHORTUP(ev->keys, KEY_RED) || (hl.detail && KEYCHECK_SHORTUP(ev->keys, KEY_LEFT)))
		{
			if (hl.detail)
			{
				hl.detail = false;
			}
			else
			{
				menuSystemPopPreviousMenu();
				return MENU_STATUS_SUCCESS;
			}
		}
		else if (KEYCHECK_SHORTUP(ev->keys, KEY_GREEN) || KEYCHECK_SHORTUP(ev->keys, KEY_RIGHT))
		{
			hl.detail = ((hl.detail == false) && (n != 0));
		}
		else if (KEYCHECK_SHORTUP(ev->keys, KEY_HASH) && (n != 0))
		{
			heardLogDelete(hl.sel);
			hl.detail = false;
		}
		else if (KEYCHECK_SHORTUP(ev->keys, KEY_0))
		{
			// save now (and read it back): for checking that the log survives a power-off
			hlSave();
			uiNotificationShow(NOTIFICATION_TYPE_MESSAGE, NOTIFICATION_ID_MESSAGE, 2000,
					((hlSaveState == HLF_OK) ? "Saved to flash" : ((hlSaveState == HLF_NO_CHIP) ? "No 16MB flash" : "SAVE FAILED")), true);
		}
		else if (KEYCHECK_SHORTUP(ev->keys, KEY_STAR))
		{
			if ((hl.clearAskMs != 0U) && ((ev->time - hl.clearAskMs) < 3000U))
			{
				heardLogClear();
				hl.clearAskMs = 0;
				hl.detail = false;
			}
			else
			{
				hl.clearAskMs = ev->time;
			}
		}
		else if (KEYCHECK_PRESS(ev->keys, KEY_DOWN))
		{
			if ((hl.sel + 1) < n)
			{
				hl.sel++;
			}
		}
		else if (KEYCHECK_PRESS(ev->keys, KEY_UP))
		{
			if (hl.sel > 0)
			{
				hl.sel--;
			}
		}
		hlDraw();
		hl.lastDraw = ev->time;
	}
	else if ((ev->time - hl.lastDraw) >= 500U)
	{
		hlDraw();
		hl.lastDraw = ev->time;
	}

	return MENU_STATUS_SUCCESS;
}

// ---- the DMR scanner ----

DMRDATA_COLD static bool scInBand(uint32_t f)
{
	return (trxGetBandFromFrequency(f) != FREQUENCY_OUT_OF_BAND);
}

DMRDATA_COLD static void scFilters(bool off)
{
	if (off == hl.scFiltersOff)
	{
		return;
	}

	if (off)
	{
		hl.scSavedCcTs = nonVolatileSettings.dmrCcTsFilter;
		hl.scSavedDest = nonVolatileSettings.dmrDestinationFilter;
		nonVolatileSettings.dmrCcTsFilter = DMR_CCTS_FILTER_NONE;
		nonVolatileSettings.dmrDestinationFilter = DMR_DESTINATION_FILTER_NONE;
	}
	else
	{
		nonVolatileSettings.dmrCcTsFilter = hl.scSavedCcTs;
		nonVolatileSettings.dmrDestinationFilter = hl.scSavedDest;
	}
	hl.scFiltersOff = off;
}

DMRDATA_COLD static void scTune(uint32_t now)
{
	// skip what the radio cannot receive
	for (int guard = 0; (guard < 100000) && (scInBand(hl.scFreq) == false); guard++)
	{
		hl.scFreq += hl.scStep;
		if (hl.scFreq > hl.scEnd)
		{
			hl.scFreq = hl.scStart;
			hl.scPasses++;
		}
	}

	rxPowerSavingSetState(ECOPHASE_POWERSAVE_INACTIVE);
	dmrDataSystemReset();// a fresh system-type guess for this frequency
	trxSetFrequency(hl.scFreq, hl.scFreq, DMR_MODE_AUTO);
	HRC6000ClearActiveDMRID();
	HRC6000ClearColorCodeSynchronisation();
	HRC6000ResyncTimeSlot();
	hl.scState = SC_SETTLE;
	hl.scStateMs = now;
	hl.scRssi = -127;
}

DMRDATA_COLD static void scNext(uint32_t now)
{
	hl.scFreq += hl.scStep;
	if (hl.scFreq > hl.scEnd)
	{
		hl.scFreq = hl.scStart;
		hl.scPasses++;
	}
	scTune(now);
}

DMRDATA_COLD static void scStop(void)
{
	if (hl.scState == SC_IDLE)
	{
		return;
	}

	hl.scState = SC_IDLE;
	scFilters(false);
	// back to the channel / VFO
	if (menuSystemGetRootMenuNumber() == UI_VFO_MODE)
	{
		uiVFOModeLoadChannelData(false);
	}
	else
	{
		uiChannelModeLoadChannelData(true, false);
	}
}

DMRDATA_COLD static void scStart(uint32_t now)
{
	bool any = false;

	// some of the range has to be in a band the radio can receive
	for (int b = 0; b < RADIO_BANDS_TOTAL_NUM; b++)
	{
		if ((hl.scStart <= RADIO_HARDWARE_FREQUENCY_BANDS[b].maxFreq) && (hl.scEnd >= RADIO_HARDWARE_FREQUENCY_BANDS[b].minFreq))
		{
			any = true;
		}
	}

	if ((hl.scEnd < hl.scStart) || (any == false))
	{
		uiNotificationShow(NOTIFICATION_TYPE_MESSAGE, NOTIFICATION_ID_MESSAGE, 2000, "Range out of band", true);
		return;
	}

	scFilters(true);
	if (trxGetMode() != RADIO_MODE_DIGITAL)
	{
		trxSetModeAndBandwidth(RADIO_MODE_DIGITAL, false);
	}
	hl.scFound = 0;
	hl.scPasses = 0;
	// snap the start down to the step grid, so round frequencies (e.g. 435.000) are always landed on
	hl.scFreq = ((hl.scStep != 0U) ? ((hl.scStart / hl.scStep) * hl.scStep) : hl.scStart);
	if (hl.scFreq < hl.scStart)
	{
		hl.scFreq += hl.scStep;
	}
	scTune(now);
}

DMRDATA_COLD void heardLogScannerPowerOffRestore(void)
{
	if (hl.magic == HL_MAGIC)
	{
		scFilters(false);
	}
}

// Was DMR on this frequency logged in the last minute? Then the scanner does not stay long.
DMRDATA_COLD static bool scKnownFrequency(uint32_t freq)
{
	uint32_t secs = hlNow();

	for (int i = 0; i < HEARD_LOG_SIZE; i++)
	{
		if (hl.e[i].used && (hl.e[i].freq == freq) && ((secs - hl.e[i].lastSecs) < SC_KNOWN_SECS))
		{
			return true;
		}
	}
	return false;
}

// One step of the scan, from the menu tick
DMRDATA_COLD static void scRun(uint32_t now)
{
	uint32_t t = (now - hl.scStateMs);
	uint32_t sync = (dmrDataDebug.voice + dmrDataDebug.data);

	switch (hl.scState)
	{
		case SC_SETTLE:
			if (t >= SC_SETTLE_MS)
			{
				trxReadRSSIAndNoise(true);
				hl.scRssi = trxGetRSSIdBm(RADIO_DEVICE_PRIMARY);
				if (hl.scRssi < hl.scRssiMin)
				{
					scNext(now);
				}
				else
				{
					hl.scState = SC_LISTEN;
					hl.scSnapshot = sync;
				}
			}
			break;

		case SC_LISTEN:
			if ((sync - hl.scSnapshot) >= 2U)
			{
				hl.scState = SC_HOLD;
				hl.scStateMs = now;
				hl.scFound++;
			}
			else if (t >= SC_LISTEN_MS)
			{
				scNext(now);
			}
			break;

		case SC_HOLD:
			{
				bool filed = ((hl.lastFiledFreq == hl.scFreq) && ((now - hl.lastFiledMs) < t));
				bool known = ((t >= SC_KNOWN_HOLD_MS) && scKnownFrequency(hl.scFreq));

				if (known)
				{
					// seen in the last minute: only bring its time up to date (a voice / data entry is updated by the
					// heard log itself while a call is on), and go on
					if (filed == false)
					{
						hlNote(HEARD_KIND_SCAN, 0U, 0U, dmrDataDebug.lastRxCc, 2U, false);
					}
					scNext(now);
				}
				else if ((filed && (t >= SC_HOLD_MIN_MS)) || (t >= SC_HOLD_MAX_MS))
				{
					if (filed == false)
					{
						// DMR is there, but no call or message showed who: log the frequency and the colour code
						hlNote(HEARD_KIND_SCAN, 0U, 0U, dmrDataDebug.lastRxCc, 2U, true);
					}
					scNext(now);
				}
			}
			break;

		default:
			break;
	}
}

DMRDATA_COLD static void scParseEdit(void)
{
	uint32_t mhz = 0;
	uint32_t frac = 0;
	uint32_t scale = 10000U;// 10 Hz units per first decimal digit
	bool dot = false;

	hl.scEdit[hl.scEditLen] = 0;
	for (int i = 0; i < hl.scEditLen; i++)
	{
		char c = hl.scEdit[i];

		if (c == '.')
		{
			dot = true;
		}
		else if (dot == false)
		{
			mhz = (mhz * 10U) + (uint32_t)(c - '0');
		}
		else if (scale != 0U)
		{
			frac += ((uint32_t)(c - '0') * scale);
			scale /= 10U;
		}
	}

	if ((mhz > 0U) && (mhz < 1000U))
	{
		uint32_t f = ((mhz * 100000U) + frac);

		if (menuDataGlobal.currentItemIndex == 0)
		{
			hl.scStart = f;
		}
		else
		{
			hl.scEnd = f;
		}
	}
	hl.scEditLen = 0;
}

DMRDATA_COLD static void scDraw(void)
{
	char buf[32];
	char f[16];

	displayClearBuf();

	if (hl.scState == SC_IDLE)
	{
		menuDisplayTitle("DMR SCANNER");
		for (int i = MENU_START_ITERATION_VALUE; i <= MENU_END_ITERATION_VALUE; i++)
		{
			int mNum = menuGetMenuOffset(SC_MENU_ITEMS, i);

			if (mNum == MENU_OFFSET_BEFORE_FIRST_ENTRY)
			{
				continue;
			}
			else if (mNum == MENU_OFFSET_AFTER_LAST_ENTRY)
			{
				break;
			}

			switch (mNum)
			{
				case 0:
				case 1:
					if ((hl.scEditLen != 0U) && (mNum == menuDataGlobal.currentItemIndex))
					{
						hl.scEdit[hl.scEditLen] = 0;
						snprintf(buf, sizeof(buf), "%s:%s_", ((mNum == 0) ? "Start" : "End"), hl.scEdit);
					}
					else
					{
						hlFreqText(f, sizeof(f), ((mNum == 0) ? hl.scStart : hl.scEnd));
						snprintf(buf, sizeof(buf), "%s:%s", ((mNum == 0) ? "Start" : "End"), f);
					}
					break;
				case 2:
					snprintf(buf, sizeof(buf), "Step:%lu.%02lukHz", (unsigned long)(hl.scStep / 100U), (unsigned long)(hl.scStep % 100U));
					break;
				case 3:
					snprintf(buf, sizeof(buf), "Min RSSI:%d", hl.scRssiMin);
					break;
				default:
					snprintf(buf, sizeof(buf), "Scan:Green");
					break;
			}

			menuDisplayEntry(i, mNum, buf, (int32_t)((strchr(buf, ':') - buf) + 1), THEME_ITEM_FG_MENU_ITEM, THEME_ITEM_FG_OPTIONS_VALUE, THEME_ITEM_BG);
		}
	}
	else
	{
		static const char *const states[] = { "", "tune", "listen", "DMR! wait", "paused" };
		const heardLogEntry_t *e = heardLogNewest(0);

		menuDisplayTitle((hl.scState == SC_PAUSED) ? "DMR SCAN PAUSED" : "DMR SCAN");
		hlFreqText(f, sizeof(f), hl.scFreq);
		snprintf(buf, sizeof(buf), "%s", f);
		displayThemeApply(THEME_ITEM_FG_CHANNEL_CONTACT_INFO, THEME_ITEM_BG);
		displayPrintCentered(22, buf, FONT_SIZE_3);
		displayThemeApply(THEME_ITEM_FG_MENU_ITEM, THEME_ITEM_BG);
		snprintf(buf, sizeof(buf), "RSSI %d  %s", hl.scRssi, states[(hl.scState < 5U) ? hl.scState : 0U]);
		displayPrintAt(LRRP_X, 44, buf, FONT_SIZE_1);
		snprintf(buf, sizeof(buf), "Found %lu  Pass %lu  %s", (unsigned long)hl.scFound, (unsigned long)hl.scPasses, dmrDataSystemName(dmrDataSystemType()));
		displayPrintAt(LRRP_X, 54, buf, FONT_SIZE_1);
		if (e != NULL)
		{
			char t[16];

			hlFreqText(f, sizeof(f), e->freq);
			hlDstText(t, sizeof(t), e);
			f[8] = 0;
			snprintf(buf, 27, "%s %s", f, t);
			displayPrintAt(LRRP_X, 70, buf, FONT_SIZE_1);
			snprintf(buf, 27, "CC%u TS%c from %lu", e->cc, hlTsChar(e->ts), (unsigned long)e->src);
			displayPrintAt(LRRP_X, 80, buf, FONT_SIZE_1);
		}
		displayThemeApply(THEME_ITEM_FG_DECORATION, THEME_ITEM_BG);
		displayPrintAt(LRRP_X, 104, "Green: pause  5: skip", FONT_SIZE_1);
		displayPrintAt(LRRP_X, 114, "Red: stop", FONT_SIZE_1);
	}

	displayThemeResetToDefault();
	displayRender();
}

DMRDATA_COLD static void scExitCallback(void *data)
{
	(void)data;
	scStop();
}

DMRDATA_COLD menuStatus_t menuDmrScanner(uiEvent_t *ev, bool isFirstRun)
{
	if (isFirstRun)
	{
		hlEnsure();
		if ((hl.scStart == 0U) || (scInBand(hl.scStart) == false))
		{
			hl.scStart = trxGetFrequency();
			hl.scEnd = (hl.scStart + 100000U);
		}
		hl.scState = SC_IDLE;
		hl.scEditLen = 0;
		menuDataGlobal.menuOptionsTimeout = 0;
		menuDataGlobal.newOptionSelected = true;
		menuDataGlobal.numItems = SC_MENU_ITEMS;
		menuSystemRegisterExitCallback(scExitCallback, NULL);
		scDraw();
		hl.lastDraw = ticksGetMillis();
		return (MENU_STATUS_LIST_TYPE | MENU_STATUS_SUCCESS);
	}

	if (hl.scState != SC_IDLE)
	{
		if (ev->hasEvent && (ev->events & KEY_EVENT))
		{
			if (KEYCHECK_SHORTUP(ev->keys, KEY_RED))
			{
				scStop();
			}
			else if (KEYCHECK_SHORTUP(ev->keys, KEY_GREEN))
			{
				if (hl.scState == SC_PAUSED)
				{
					scTune(ev->time);
				}
				else
				{
					hl.scState = SC_PAUSED;// stays on the frequency, the heard log keeps collecting
				}
			}
			else if (KEYCHECK_SHORTUP(ev->keys, KEY_5) && (hl.scState != SC_PAUSED))
			{
				scNext(ev->time);
			}
			scDraw();
			hl.lastDraw = ev->time;
			return MENU_STATUS_SUCCESS;
		}

		if ((hl.scState != SC_PAUSED) && (trxTransmissionEnabled == false))
		{
			scRun(ev->time);
		}

		if ((ev->time - hl.lastDraw) >= 200U)
		{
			scDraw();
			hl.lastDraw = ev->time;
		}
		return MENU_STATUS_SUCCESS;
	}

	if (ev->hasEvent && (ev->events & KEY_EVENT))
	{
		int item = menuDataGlobal.currentItemIndex;

		if ((hl.scEditLen != 0U) && (KEYCHECK_SHORTUP(ev->keys, KEY_RED)))
		{
			hl.scEditLen = 0;
		}
		else if (KEYCHECK_SHORTUP(ev->keys, KEY_RED))
		{
			menuSystemPopPreviousMenu();
			return MENU_STATUS_SUCCESS;
		}
		else if (((item == 0) || (item == 1)) && (KEYCHECK_SHORTUP_NUMBER(ev->keys) || KEYCHECK_SHORTUP(ev->keys, KEY_STAR)))
		{
			bool hasDot = false;

			for (int k = 0; k < hl.scEditLen; k++)
			{
				hasDot = (hasDot || (hl.scEdit[k] == '.'));
			}

			// '*' is the dot; also, after 3 digits with no dot one is added for you (type 46663125 -> 466.63125)
			if (ev->keys.key == KEY_STAR)
			{
				if ((hasDot == false) && (hl.scEditLen != 0U) && (hl.scEditLen < (sizeof(hl.scEdit) - 1U)))
				{
					hl.scEdit[hl.scEditLen++] = '.';
				}
			}
			else
			{
				if ((hasDot == false) && (hl.scEditLen == 3U) && (hl.scEditLen < (sizeof(hl.scEdit) - 2U)))
				{
					hl.scEdit[hl.scEditLen++] = '.';
				}
				if (hl.scEditLen < (sizeof(hl.scEdit) - 1U))
				{
					hl.scEdit[hl.scEditLen++] = ev->keys.key;
				}
			}
		}
		else if ((hl.scEditLen != 0U) && (KEYCHECK_SHORTUP(ev->keys, KEY_GREEN) || KEYCHECK_PRESS(ev->keys, KEY_DOWN) || KEYCHECK_PRESS(ev->keys, KEY_UP)))
		{
			scParseEdit();
		}
		else if (KEYCHECK_PRESS(ev->keys, KEY_DOWN))
		{
			menuSystemMenuIncrement(&menuDataGlobal.currentItemIndex, SC_MENU_ITEMS);
		}
		else if (KEYCHECK_PRESS(ev->keys, KEY_UP))
		{
			menuSystemMenuDecrement(&menuDataGlobal.currentItemIndex, SC_MENU_ITEMS);
		}
		else if (KEYCHECK_PRESS(ev->keys, KEY_RIGHT) || KEYCHECK_PRESS(ev->keys, KEY_LEFT))
		{
			bool up = (ev->keys.key == KEY_RIGHT);

			if (item == 2)
			{
				int s = 0;

				while ((s < 3) && (SC_STEPS[s] != hl.scStep))
				{
					s++;
				}
				s = ((s + (up ? 1 : 3)) % 4);
				hl.scStep = SC_STEPS[s];
			}
			else if (item == 3)
			{
				hl.scRssiMin = (int8_t)(hl.scRssiMin + (up ? 2 : -2));
				if (hl.scRssiMin < -126)
				{
					hl.scRssiMin = -126;
				}
				else if (hl.scRssiMin > -60)
				{
					hl.scRssiMin = -60;
				}
			}
		}
		else if (KEYCHECK_SHORTUP(ev->keys, KEY_GREEN) && (item == 4))
		{
			scStart(ev->time);
		}
		scDraw();
		hl.lastDraw = ev->time;
	}

	return MENU_STATUS_SUCCESS;
}

#endif
