/*
 * LRRP / data menu: every DMR data message received (see functions/dmrData.h) and the positions found in them.
 * While these screens are open "Auto CC/TS" (on unless switched off in the list) turns the colour code and timeslot
 * filters off, exactly as the DMR finder does: the firmware's own CC scan then follows the colour code on the channel
 * and both timeslots are heard. Leaving the menu puts the filters and the channel's colour code back. The settings
 * are changed in RAM only, not marked for saving.
 * "Debug" shows the receiver's counters live (see dmrDataDebug_t); # there clears them.
 * Three screens:
 *
 *  - menuLRRP(): the list. Compass, Debug, Auto CC/TS, Found, Clear (forget everything) and a line of receive counters.
 *    The data log itself is in the main menu: Logs > DMR Data (uiTxScreen.c).
 *    "Rx:headers/blocks/messages/positions" to see how far a message gets when nothing shows up.
 *  - menuLRRPLog(): the live log, newest first, one line per message: age, sending ID > receiving ID, what it is
 *    (LRRP, TMS, ARS, SD-GPS, RESP, ...), '*' when it held a position. Up/Down choose, Green / Right opens the
 *    message (ports, position, text, the first bytes in hex), Up/Down then step through the log, Red / Left back.
 *  - menuLRRPCompass(): north up, this radio in the centre (its saved location, or GPS fix), the stations whose
 *    messages held a position as dots with their ID on three rings, and the list of ID - distance on the left.
 *
 * All of the data is temporary (RAM only). Everything here lives in .hiconst after the AMBE codec (DMRDATA_COLD).
 */
#include <math.h>
#include <string.h>
#include "user_interface/uiGlobals.h"
#include "user_interface/menuSystem.h"
#include "user_interface/uiLocalisation.h"
#include "user_interface/uiUtilities.h"
#include "functions/settings.h"
#include "functions/dmrData.h"
#include "functions/ticks.h"
#include "functions/trx.h"
#include "hardware/HR-C6000.h"
#include "user_interface/heardLog.h"

#define LRRP_MENU_ITEMS      6
#define LRRP_DEBUG_ROW       8
#define LRRP_REFRESH_MS      500U
#define LRRP_LOG_ROWS        11
#define LRRP_LOG_FIRST_Y     18
#define LRRP_LOG_ROW_HEIGHT  9
#define LRRP_HEX_PER_LINE    8
#define LRRP_HEX_BYTES       32// bytes of the message shown in hex
#define LRRP_X               6// left margin: the first pixels of the display are hidden by the bezel
#define LRRP_TEXT_LINE       24// characters of a message text per line

#define CMP_CX               112
#define CMP_CY               74
#define CMP_R                40
#define CMP_MAX_STATIONS     6
#define KM_PER_DEGREE        111.195

static uint8_t lrrpSel = 0;// message chosen in the log (0 = newest)
static uint8_t lrrpTop = 0;// first message shown in the list
static bool lrrpDetail = false;// the log shows one message in full
static bool lrrpDump = false;// ...on its second page: IP addresses and a hex / ASCII dump
static uint32_t lrrpLastDraw = 0;
static bool lrrpAutoOff = false;// Auto CC/TS switched off by the user
static bool lrrpFiltersOff = false;// the filters are off now, lrrpSavedFilter holds the user's setting
static uint8_t lrrpSavedFilter = 0;
static bool lrrpDebug = false;// the list shows the debug screen

// ---- helpers ----

// degrees x 10^5 -> "49.85485" (sign in front)
DMRDATA_COLD static void lrrpCoordText(char *out, size_t len, int32_t v5)
{
	long a = ((v5 < 0) ? -(long)v5 : (long)v5);

	snprintf(out, len, "%s%ld.%05ld", ((v5 < 0) ? "-" : ""), (a / 100000L), (a % 100000L));
}

DMRDATA_COLD static void lrrpAgeText(char *out, size_t len, uint32_t secs)
{
	uint32_t now = (uint32_t)uiDataGlobal.dateTimeSecs;
	uint32_t age = ((now >= secs) ? (now - secs) : 0U);

	if (age < 60U)
	{
		snprintf(out, len, "%lus", (unsigned long)age);
	}
	else if (age < 3600U)
	{
		snprintf(out, len, "%lum", (unsigned long)(age / 60U));
	}
	else if (age < 86400U)
	{
		snprintf(out, len, "%luh", (unsigned long)(age / 3600U));
	}
	else
	{
		snprintf(out, len, "%lud", (unsigned long)(age / 86400U));
	}
}

// Auto CC/TS: the CC and TS filters off while the LRRP screens are open (the way the DMR finder does it)
DMRDATA_COLD static void lrrpAutoSet(bool on)
{
	if (on == lrrpFiltersOff)
	{
		return;
	}

	if (on)
	{
		lrrpSavedFilter = nonVolatileSettings.dmrCcTsFilter;
		nonVolatileSettings.dmrCcTsFilter = DMR_CCTS_FILTER_NONE;
	}
	else
	{
		nonVolatileSettings.dmrCcTsFilter = lrrpSavedFilter;
		if (trxGetMode() == RADIO_MODE_DIGITAL)
		{
			trxSetDMRColourCode(currentChannelData->txColor);// the CC scan may have moved it
		}
	}
	lrrpFiltersOff = on;

	if (trxGetMode() == RADIO_MODE_DIGITAL)
	{
		HRC6000ClearColorCodeSynchronisation();
	}
}

void heardLogScannerPowerOffRestore(void);

void menuLRRPPowerOffRestore(void)
{
	heardLogScannerPowerOffRestore();// first: it saved what Auto CC/TS had set
	if (lrrpFiltersOff)
	{
		nonVolatileSettings.dmrCcTsFilter = lrrpSavedFilter;
		lrrpFiltersOff = false;
	}
}

DMRDATA_COLD static void lrrpExitCallback(void *data)
{
	(void)data;
	lrrpAutoSet(false);
}

DMRDATA_COLD static const char *lrrpOnOff(bool on)
{
	return (on ? "on" : "off");
}

DMRDATA_COLD static void lrrpDebugLine(int row, const char *text)
{
	displayPrintAt(2, (uint16_t)(14 + (row * LRRP_DEBUG_ROW)), text, FONT_SIZE_1);
}

DMRDATA_COLD static void lrrpDebugDraw(void)
{
	const dmrData_t *d = dmrDataGet();
	const dmrDataDebug_t *g = &dmrDataDebug;
	uint32_t now = ticksGetMillis();
	char buf[27];// 26 characters fill the width of the screen, snprintf() cuts the rest
	int mode = HRC6000DebugValue(4);

	displayClearBuf();
	menuDisplayTitle("DATA DEBUG");
	displayThemeApply(THEME_ITEM_FG_MENU_ITEM, THEME_ITEM_BG);

	snprintf(buf, sizeof(buf), "%s %s RSSI %d", ((trxGetMode() == RADIO_MODE_DIGITAL) ? "DMR" : "FM"),
			((mode == DMR_MODE_RMO) ? "RMO" : ((mode == DMR_MODE_DMO) ? "DMO" : "---")), trxGetRSSIdBm(RADIO_DEVICE_PRIMARY));
	lrrpDebugLine(0, buf);
	snprintf(buf, sizeof(buf), "CC:%s TS:%s A:%s P:%s", lrrpOnOff((nonVolatileSettings.dmrCcTsFilter & DMR_CC_FILTER_PATTERN) != 0),
			lrrpOnOff((nonVolatileSettings.dmrCcTsFilter & DMR_TS_FILTER_PATTERN) != 0), lrrpOnOff(lrrpFiltersOff), lrrpOnOff(promiscuousIsOn()));
	lrrpDebugLine(1, buf);
	snprintf(buf, sizeof(buf), "CC set %u rx %u hold %u n %d", trxGetDMRColourCode(), g->lastRxCc, (HRC6000CCIsHeld() ? 1U : 0U), HRC6000DebugValue(3));
	lrrpDebugLine(2, buf);
	snprintf(buf, sizeof(buf), "TS%d tc%d ag%d lk%d cp%d s%d", (trxGetDMRTimeSlot() + 1), HRC6000DebugValue(0), HRC6000DebugValue(1),
			HRC6000DebugValue(2), dmrMonitorCapturedTS, slotState);
	lrrpDebugLine(3, buf);
	snprintf(buf, sizeof(buf), "Int %lu Rx %lu", (unsigned long)g->sysInts, (unsigned long)g->rxInts);
	lrrpDebugLine(4, buf);
	snprintf(buf, sizeof(buf), "CRC ok %lu bad %lu", (unsigned long)g->crcOk, (unsigned long)g->crcBad);
	lrrpDebugLine(5, buf);
	snprintf(buf, sizeof(buf), "Voice %lu Data %lu", (unsigned long)g->voice, (unsigned long)g->data);
	lrrpDebugLine(6, buf);
	snprintf(buf, sizeof(buf), "CC same %lu other %lu", (unsigned long)g->ccSame, (unsigned long)g->ccOther);
	lrrpDebugLine(7, buf);
	snprintf(buf, sizeof(buf), "Hdr%u R12:%u R34:%u R1:%u", g->dataType[6], g->dataType[7], g->dataType[8], g->dataType[10]);
	lrrpDebugLine(8, buf);
	snprintf(buf, sizeof(buf), "CSBK%u Idle%u Term%u PI%u", g->dataType[3], g->dataType[9], g->dataType[2], g->dataType[0]);
	lrrpDebugLine(9, buf);
	snprintf(buf, sizeof(buf), "Msg%u Pos%u Left%u Dpf%u", d->messages, d->positions, d->blocksLeft, d->lastDpf);
	lrrpDebugLine(10, buf);
	snprintf(buf, sizeof(buf), "Orph%u Size%u Oth%u Ext%u", d->orphanBlocks, d->sizeChanged, d->otherDpf, d->extHeaders);
	lrrpDebugLine(11, buf);
	if (g->lastDataMs != 0U)
	{
		snprintf(buf, sizeof(buf), "Data %lus ago 51:%02X 5F:%02X", (unsigned long)((now - g->lastDataMs) / 1000U), g->lastReg51, g->lastReg5F);
	}
	else
	{
		snprintf(buf, sizeof(buf), "No data yet  51:%02X 5F:%02X", g->lastReg51, g->lastReg5F);
	}
	lrrpDebugLine(12, buf);
	for (int i = 0; i < 12; i++)
	{
		snprintf(&buf[i * 2], 3, "%02X", g->lastHeader[i]);
	}
	displayThemeApply(THEME_ITEM_FG_DECORATION, THEME_ITEM_BG);
	lrrpDebugLine(13, buf);

	displayThemeResetToDefault();
	displayRender();
}

// ---- the list ----

DMRDATA_COLD static void lrrpListDraw(void)
{
	const dmrData_t *d = dmrDataGet();
	char buf[24];

	displayClearBuf();
	menuDisplayTitle("LRRP / DATA");

	for (int i = MENU_START_ITERATION_VALUE; i <= MENU_END_ITERATION_VALUE; i++)
	{
		int mNum = menuGetMenuOffset(LRRP_MENU_ITEMS, i);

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
				snprintf(buf, sizeof(buf), "Compass:");
				break;
			case 1:
				snprintf(buf, sizeof(buf), "Debug:");
				break;
			case 2:
				snprintf(buf, sizeof(buf), "Auto CC/TS:%s", (lrrpAutoOff ? "Off" : "On"));
				break;
			case 3:
				if (d->headers != 0U)
				{
					snprintf(buf, sizeof(buf), "Found:CC%u TS%c", d->foundCc, ((d->foundSlot < 2U) ? (char)('1' + d->foundSlot) : '-'));
				}
				else
				{
					snprintf(buf, sizeof(buf), "Found:-");
				}
				break;
			case 4:
				snprintf(buf, sizeof(buf), "Clear data:");
				break;
			default:
				snprintf(buf, sizeof(buf), "Rx:%u/%u/%u/%u", d->headers, d->blocks, d->messages, d->positions);
				break;
		}

		menuDisplayEntry(i, mNum, buf, (int32_t)((strchr(buf, ':') - buf) + 1), THEME_ITEM_FG_MENU_ITEM, THEME_ITEM_FG_OPTIONS_VALUE, THEME_ITEM_BG);
	}

	displayRender();
}

DMRDATA_COLD menuStatus_t menuLRRP(uiEvent_t *ev, bool isFirstRun)
{
	menuStatus_t status = MENU_STATUS_SUCCESS;

	if (isFirstRun)
	{
		menuDataGlobal.menuOptionsTimeout = 0;
		menuDataGlobal.newOptionSelected = true;
		menuDataGlobal.numItems = LRRP_MENU_ITEMS;
		menuSystemRegisterExitCallback(lrrpExitCallback, NULL);
		lrrpAutoSet(lrrpAutoOff == false);
		lrrpDebug = false;
		lrrpListDraw();
		return (MENU_STATUS_LIST_TYPE | MENU_STATUS_SUCCESS);
	}

	if (lrrpDebug)
	{
		if (ev->hasEvent && (ev->events & KEY_EVENT))
		{
			if (KEYCHECK_SHORTUP(ev->keys, KEY_RED) || KEYCHECK_SHORTUP(ev->keys, KEY_GREEN) || KEYCHECK_SHORTUP(ev->keys, KEY_LEFT))
			{
				lrrpDebug = false;
				lrrpListDraw();
				return status;
			}

			if (KEYCHECK_SHORTUP(ev->keys, KEY_HASH))
			{
				dmrDataClear();
			}
			lrrpDebugDraw();
			lrrpLastDraw = ev->time;
		}
		else if ((ev->time - lrrpLastDraw) >= 250U)
		{
			lrrpDebugDraw();
			lrrpLastDraw = ev->time;
		}
		return status;
	}

	if ((ev->events & FUNCTION_EVENT) && (ev->function == FUNC_REDRAW))
	{
		lrrpListDraw();
	}
	else if (ev->hasEvent && (ev->events & KEY_EVENT))
	{
		if (KEYCHECK_PRESS(ev->keys, KEY_DOWN))
		{
			menuSystemMenuIncrement(&menuDataGlobal.currentItemIndex, LRRP_MENU_ITEMS);
			lrrpListDraw();
			status |= MENU_STATUS_LIST_TYPE;
		}
		else if (KEYCHECK_PRESS(ev->keys, KEY_UP))
		{
			menuSystemMenuDecrement(&menuDataGlobal.currentItemIndex, LRRP_MENU_ITEMS);
			lrrpListDraw();
			status |= MENU_STATUS_LIST_TYPE;
		}
		else if (KEYCHECK_SHORTUP(ev->keys, KEY_GREEN) || KEYCHECK_SHORTUP(ev->keys, KEY_RIGHT))
		{
			if (menuDataGlobal.currentItemIndex == 0)
			{
				menuSystemPushNewMenu(UI_LRRP_COMPASS);
			}
			else if (menuDataGlobal.currentItemIndex == 1)
			{
				lrrpDebug = true;
				lrrpDebugDraw();
				lrrpLastDraw = ev->time;
			}
			else if (menuDataGlobal.currentItemIndex == 2)
			{
				lrrpAutoOff = !lrrpAutoOff;
				lrrpAutoSet(lrrpAutoOff == false);
				lrrpListDraw();
			}
			else if (menuDataGlobal.currentItemIndex == 4)
			{
				dmrDataClear();
				lrrpListDraw();
			}
		}
		else if (KEYCHECK_SHORTUP(ev->keys, KEY_RED))
		{
			menuSystemPopPreviousMenu();
		}
	}
	else if ((ev->time - lrrpLastDraw) >= LRRP_REFRESH_MS)
	{
		// the counters move while a message is coming in
		lrrpListDraw();
		lrrpLastDraw = ev->time;
	}

	return status;
}

// ---- the log ----

// The text of a TMS (port 4007) or ETSI (port 5016) message: UTF-16LE, shown as far as it is plain ASCII, anything
// else as '?'. A TMS message has a header of varying length in front of the text (A0 00 82 04 0D 00 0A 00 in the
// sample: 10 bytes with the 2 byte length), so the text is taken to start at the first printable character that is
// followed by a 00 byte and by another such pair (or the end of the message).
DMRDATA_COLD static void lrrpTextPreview(char *out, size_t len, const dmrDataMsg_t *m)
{
	uint32_t n = ((m->len < DMRDATA_HEAD_BYTES) ? m->len : DMRDATA_HEAD_BYTES);
	uint32_t o = ((m->port == 4007U) ? 2U : 0U);
	size_t j = 0;

	out[0] = 0;
	if ((m->port != 4007U) && (m->port != 5016U))
	{
		return;
	}

	for (; (o + 1U) < n; o++)
	{
		if ((m->head[o] >= 32U) && (m->head[o] < 127U) && (m->head[o + 1U] == 0U) && (((o + 3U) >= n) || (m->head[o + 3U] == 0U)))
		{
			break;
		}
	}

	for (; ((o + 1U) < n) && ((j + 1U) < len); o += 2U)
	{
		uint8_t c = m->head[o];

		out[j++] = ((m->head[o + 1U] == 0U) && (c >= 32U) && (c < 127U)) ? (char)c : '?';
	}
	out[j] = 0;
}

DMRDATA_COLD static void lrrpIpText(char *out, size_t len, uint32_t ip)
{
	snprintf(out, len, "%u.%u.%u.%u", (unsigned)(ip >> 24), (unsigned)((ip >> 16) & 0xFFU), (unsigned)((ip >> 8) & 0xFFU), (unsigned)(ip & 0xFFU));
}

// Second page of a message: the IPv4 addresses (and the UDP port) and the kept bytes as hex with an ASCII column,
// 8 bytes a line ("4E00610064007A00 N.a.d.z."; anything not printable is a dot).
DMRDATA_COLD static void lrrpDumpDraw(const dmrDataMsg_t *m)
{
	static const char hexDigits[] = "0123456789ABCDEF";
	char buf[32];
	char a[16];
	uint32_t n = ((m->len < DMRDATA_HEAD_BYTES) ? m->len : DMRDATA_HEAD_BYTES);
	int y = LRRP_LOG_FIRST_Y;

	if ((m->ipSrc | m->ipDst) != 0U)
	{
		displayThemeApply(THEME_ITEM_FG_CHANNEL_CONTACT_INFO, THEME_ITEM_BG);
		lrrpIpText(a, sizeof(a), m->ipSrc);
		snprintf(buf, sizeof(buf), "src %s", a);
		displayPrintAt(LRRP_X, (uint16_t)y, buf, FONT_SIZE_1);
		y += LRRP_LOG_ROW_HEIGHT;

		lrrpIpText(a, sizeof(a), m->ipDst);
		if (m->port != 0U)
		{
			snprintf(buf, sizeof(buf), "dst %s:%u", a, m->port);
		}
		else
		{
			snprintf(buf, sizeof(buf), "dst %s", a);
		}
		displayPrintAt(LRRP_X, (uint16_t)y, buf, FONT_SIZE_1);
		y += LRRP_LOG_ROW_HEIGHT;
	}

	displayThemeApply(THEME_ITEM_FG_DECORATION, THEME_ITEM_BG);
	for (uint32_t i = 0; i < n; i += 8U)
	{
		for (uint32_t k = 0; k < 8U; k++)
		{
			bool have = ((i + k) < n);
			uint8_t c = m->head[i + k];// i + k < 64: the head is zero padded

			buf[2U * k] = (have ? hexDigits[c >> 4] : ' ');
			buf[(2U * k) + 1U] = (have ? hexDigits[c & 0x0FU] : ' ');
			buf[17U + k] = (have ? (((c >= 32U) && (c < 127U)) ? (char)c : '.') : ' ');
		}
		buf[16] = ' ';
		buf[25] = 0;
		displayPrintAt(LRRP_X, (uint16_t)y, buf, FONT_SIZE_1);
		y += LRRP_LOG_ROW_HEIGHT;
	}
}

DMRDATA_COLD static void lrrpDetailDraw(const dmrData_t *d)
{
	const dmrDataMsg_t *m = dmrDataNewest(lrrpSel);
	char buf[32];
	char text[(DMRDATA_HEAD_BYTES / 2) + 1];
	char a[12];
	char b[12];
	int y = LRRP_LOG_FIRST_Y;

	snprintf(buf, sizeof(buf), "MSG %d/%u%s", (lrrpSel + 1), d->count, (lrrpDump ? " ASCII" : ""));
	menuDisplayTitle(buf);

	if (m == NULL)
	{
		return;
	}

	if (lrrpDump)
	{
		lrrpDumpDraw(m);
		return;
	}

	displayThemeApply(THEME_ITEM_FG_CHANNEL_CONTACT_INFO, THEME_ITEM_BG);
	snprintf(buf, sizeof(buf), "%lu>%lu %s%s%s", (unsigned long)m->src, (unsigned long)m->dst, dmrDataTypeName(m),
			((m->flags & DMRDATA_F_ENC) ? " ENC" : ""), ((m->flags & DMRDATA_F_CONF) ? " conf" : ""));
	displayPrintAt(LRRP_X, (uint16_t)y, buf, FONT_SIZE_1);
	y += LRRP_LOG_ROW_HEIGHT;

	displayThemeApply(THEME_ITEM_FG_MENU_ITEM, THEME_ITEM_BG);
	lrrpAgeText(a, sizeof(a), m->secs);
	snprintf(buf, sizeof(buf), "%s ago %uB SAP%u CC%u TS%c", a, m->len, m->sap, m->cc, ((m->slot < 2U) ? (char)('1' + m->slot) : '?'));
	displayPrintAt(LRRP_X, (uint16_t)y, buf, FONT_SIZE_1);
	y += LRRP_LOG_ROW_HEIGHT;

	if (m->port != 0U)
	{
		snprintf(buf, sizeof(buf), "UDP port %u", m->port);
		displayPrintAt(LRRP_X, (uint16_t)y, buf, FONT_SIZE_1);
		y += LRRP_LOG_ROW_HEIGHT;
	}

	if (m->flags & DMRDATA_F_POS)
	{
		lrrpCoordText(a, sizeof(a), m->lat5);
		lrrpCoordText(b, sizeof(b), m->lon5);
		snprintf(buf, sizeof(buf), "%s %s", a, b);
		displayThemeApply(THEME_ITEM_FG_RSSI_BAR_S9P, THEME_ITEM_BG);
		displayPrintAt(LRRP_X, (uint16_t)y, buf, FONT_SIZE_1);
		displayThemeApply(THEME_ITEM_FG_MENU_ITEM, THEME_ITEM_BG);
		y += LRRP_LOG_ROW_HEIGHT;
	}

	lrrpTextPreview(text, sizeof(text), m);
	for (size_t k = 0; (k < strlen(text)) && (k < (2U * LRRP_TEXT_LINE)); k += LRRP_TEXT_LINE)
	{
		displayThemeApply(THEME_ITEM_FG_CHANNEL_CONTACT_INFO, THEME_ITEM_BG);
		snprintf(buf, sizeof(buf), "%.*s", LRRP_TEXT_LINE, &text[k]);
		displayPrintAt(LRRP_X, (uint16_t)y, buf, FONT_SIZE_1);
		y += LRRP_LOG_ROW_HEIGHT;
	}

	// the first bytes (the UDP payload for UDP, the message from its start otherwise)
	displayThemeApply(THEME_ITEM_FG_DECORATION, THEME_ITEM_BG);
	for (uint32_t i = 0; (i < LRRP_HEX_BYTES) && (i < m->len); i += LRRP_HEX_PER_LINE)
	{
		size_t j = 0;

		for (uint32_t k = i; (k < (i + LRRP_HEX_PER_LINE)) && (k < LRRP_HEX_BYTES) && (k < m->len); k++)
		{
			j += (size_t)snprintf(&buf[j], (sizeof(buf) - j), "%02X ", m->head[k]);
		}
		displayPrintAt(LRRP_X, (uint16_t)y, buf, FONT_SIZE_1);
		y += LRRP_LOG_ROW_HEIGHT;
	}

	displayPrintAt(LRRP_X, (uint16_t)(LRRP_LOG_FIRST_Y + (10 * LRRP_LOG_ROW_HEIGHT)), "Right: IP + ASCII", FONT_SIZE_1);
}

DMRDATA_COLD static void lrrpLogDraw(void)
{
	const dmrData_t *d = dmrDataGet();
	char buf[40];
	char text[(DMRDATA_HEAD_BYTES / 2) + 1];
	char age[8];

	displayClearBuf();

	if (d->count == 0)
	{
		lrrpSel = 0;
	}
	else if (lrrpSel >= d->count)
	{
		lrrpSel = (uint8_t)(d->count - 1U);
	}

	if (lrrpDetail)
	{
		lrrpDetailDraw(d);
		displayThemeResetToDefault();
		displayRender();
		return;
	}

	if (lrrpSel < lrrpTop)
	{
		lrrpTop = lrrpSel;
	}
	else if (lrrpSel >= (lrrpTop + LRRP_LOG_ROWS))
	{
		lrrpTop = (uint8_t)(lrrpSel - LRRP_LOG_ROWS + 1);
	}

	snprintf(buf, sizeof(buf), "DATA LOG %u", d->count);
	menuDisplayTitle(buf);

	if (d->count == 0)
	{
		displayThemeApply(THEME_ITEM_FG_DECORATION, THEME_ITEM_BG);
		displayPrintAt(LRRP_X, LRRP_LOG_FIRST_Y, "Waiting for data...", FONT_SIZE_1);
	}

	for (int i = 0; i < LRRP_LOG_ROWS; i++)
	{
		int idx = (lrrpTop + i);
		const dmrDataMsg_t *m = dmrDataNewest(idx);

		if (m == NULL)
		{
			break;
		}

		lrrpAgeText(age, sizeof(age), m->secs);
		lrrpTextPreview(text, sizeof(text), m);// the message text follows for TMS / ETSI
		snprintf(buf, sizeof(buf), "%c%s %lu>%lu %s%c%.10s", ((idx == lrrpSel) ? '>' : ' '), age, (unsigned long)m->src, (unsigned long)m->dst,
				dmrDataTypeName(m), ((m->flags & DMRDATA_F_POS) ? '*' : ' '), text);
		displayThemeApply(((idx == lrrpSel) ? THEME_ITEM_FG_CHANNEL_CONTACT_INFO : THEME_ITEM_FG_MENU_ITEM), THEME_ITEM_BG);
		displayPrintAt(LRRP_X, (uint16_t)(LRRP_LOG_FIRST_Y + (i * LRRP_LOG_ROW_HEIGHT)), buf, FONT_SIZE_1);
	}

	displayThemeResetToDefault();
	displayRender();
}

DMRDATA_COLD menuStatus_t menuLRRPLog(uiEvent_t *ev, bool isFirstRun)
{
	if (isFirstRun)
	{
		lrrpSel = 0;
		lrrpTop = 0;
		lrrpDetail = false;
		lrrpDump = false;
		lrrpLogDraw();
		lrrpLastDraw = ticksGetMillis();
		return MENU_STATUS_SUCCESS;
	}

	if ((ev->events & FUNCTION_EVENT) && (ev->function == FUNC_REDRAW))
	{
		lrrpLogDraw();
		lrrpLastDraw = ev->time;
		return MENU_STATUS_SUCCESS;
	}

	if (ev->hasEvent && (ev->events & KEY_EVENT))
	{
		if (lrrpDetail && (KEYCHECK_SHORTUP(ev->keys, KEY_RED) || KEYCHECK_SHORTUP(ev->keys, KEY_LEFT) || KEYCHECK_SHORTUP(ev->keys, KEY_GREEN)))
		{
			lrrpDetail = false;
		}
		else if (KEYCHECK_SHORTUP(ev->keys, KEY_RED))
		{
			menuSystemPopPreviousMenu();
			return MENU_STATUS_SUCCESS;
		}
		else if ((lrrpDetail == false) && (KEYCHECK_SHORTUP(ev->keys, KEY_GREEN) || KEYCHECK_SHORTUP(ev->keys, KEY_RIGHT)))
		{
			lrrpDetail = (dmrDataGet()->count != 0);
		}
		else if (lrrpDetail && KEYCHECK_SHORTUP(ev->keys, KEY_RIGHT))
		{
			lrrpDump = !lrrpDump;
		}
		else if (KEYCHECK_PRESS(ev->keys, KEY_DOWN))
		{
			if ((lrrpSel + 1) < dmrDataGet()->count)
			{
				lrrpSel++;
			}
		}
		else if (KEYCHECK_PRESS(ev->keys, KEY_UP))
		{
			if (lrrpSel > 0)
			{
				lrrpSel--;
			}
		}
		lrrpLogDraw();
		lrrpLastDraw = ev->time;
	}
	else if ((ev->time - lrrpLastDraw) >= LRRP_REFRESH_MS)
	{
		lrrpLogDraw();
		lrrpLastDraw = ev->time;
	}

	return MENU_STATUS_SUCCESS;
}

// ---- the compass ----

DMRDATA_COLD static void lrrpCompassDraw(void)
{
	static const double steps[] = { 0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 20.0, 50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0, 5000.0, 10000.0, 20000.0 };
	uint32_t ids[CMP_MAX_STATIONS];
	double east[CMP_MAX_STATIONS];
	double north[CMP_MAX_STATIONS];
	double km[CMP_MAX_STATIONS];
	double ownLat;
	double ownLon;
	double kmMax = 0.0;
	double scale = steps[0];
	bool own = aprsLogOwnPosition(&ownLat, &ownLon);
	char buf[24];
	char dist[12];
	int n = 0;
	int i;
	int j;

	displayClearBuf();
	menuDisplayTitle("LRRP COMPASS");

	// the newest position of each station, up to what fits on the screen
	for (i = 0; own && (n < CMP_MAX_STATIONS); i++)
	{
		const dmrDataMsg_t *e = dmrDataNewest(i);
		double lat;
		double lon;

		if (e == NULL)
		{
			break;
		}

		if ((e->flags & DMRDATA_F_POS) == 0U)
		{
			continue;
		}

		for (j = 0; (j < n) && (ids[j] != e->src); j++)
		{
		}

		if (j < n)
		{
			continue;
		}

		lat = ((double)e->lat5 / 100000.0);
		lon = ((double)e->lon5 / 100000.0);
		north[n] = ((lat - ownLat) * KM_PER_DEGREE);
		east[n] = ((lon - ownLon) * KM_PER_DEGREE * cos(((lat + ownLat) / 2.0) * 0.017453292519943295));
		km[n] = sqrt((east[n] * east[n]) + (north[n] * north[n]));
		ids[n] = e->src;

		if (km[n] > kmMax)
		{
			kmMax = km[n];
		}
		n++;
	}

	// outer ring = the first round number that holds the farthest station
	for (i = 0; (i < (int)((sizeof(steps) / sizeof(steps[0])) - 1)) && (steps[i] < kmMax); i++)
	{
	}
	scale = steps[i];

	// rings (a third each), cross hair, this radio in the middle
	displayThemeApply(THEME_ITEM_FG_DECORATION, THEME_ITEM_BG);
	for (i = 1; i <= 3; i++)
	{
		displayDrawCircle(CMP_CX, CMP_CY, ((CMP_R * i) / 3), true);
	}
	displayDrawFastHLine((CMP_CX - CMP_R - 4), CMP_CY, ((2 * CMP_R) + 9), true);
	displayDrawFastVLine(CMP_CX, (CMP_CY - CMP_R - 4), ((2 * CMP_R) + 9), true);
	displayPrintAt((CMP_CX - 2), (CMP_CY - CMP_R - 14), "N", FONT_SIZE_1);

	// the stations: dot + ID on the map, ID - distance in the list
	for (i = 0; i < n; i++)
	{
		int px = (CMP_CX + (int)(((east[i] / scale) * CMP_R) + ((east[i] < 0.0) ? -0.5 : 0.5)));
		int py = (CMP_CY - (int)(((north[i] / scale) * CMP_R) + ((north[i] < 0.0) ? -0.5 : 0.5)));
		int lenPx;

		snprintf(buf, sizeof(buf), "%lu", (unsigned long)ids[i]);
		lenPx = ((int)strlen(buf) * 6);
		displayThemeApply(THEME_ITEM_FG_RSSI_BAR_S9P, THEME_ITEM_BG);
		displayFillCircle(px, py, 3, true);
		displayThemeApply(THEME_ITEM_FG_CHANNEL_CONTACT_INFO, THEME_ITEM_BG);
		displayPrintAt((uint16_t)((px + 5 + lenPx) > 159 ? (px - 4 - lenPx) : (px + 5)), (uint16_t)(py - 3), buf, FONT_SIZE_1);

		aprsLogDistanceText(dist, sizeof(dist), km[i], true);
		snprintf(buf, sizeof(buf), "%lu %s", (unsigned long)ids[i], dist);
		displayPrintAt(LRRP_X, (uint16_t)(20 + (i * 10)), buf, FONT_SIZE_1);
	}

	displayThemeApply(THEME_ITEM_FG_DECORATION, THEME_ITEM_BG);
	if (own == false)
	{
		displayPrintAt(LRRP_X, 20, "Set own position", FONT_SIZE_1);
		displayPrintAt(LRRP_X, 30, "in Radio Info", FONT_SIZE_1);
	}
	else if (n == 0)
	{
		displayPrintAt(LRRP_X, 20, "No positions yet", FONT_SIZE_1);
	}
	else
	{
		aprsLogDistanceText(dist, sizeof(dist), scale, true);
		snprintf(buf, sizeof(buf), "ring %s", dist);
		displayPrintAt(LRRP_X, 104, buf, FONT_SIZE_1);
		displayPrintAt(LRRP_X, 114, "N up", FONT_SIZE_1);
	}

	displayThemeResetToDefault();
	displayRender();
}

DMRDATA_COLD menuStatus_t menuLRRPCompass(uiEvent_t *ev, bool isFirstRun)
{
	if (isFirstRun)
	{
		lrrpCompassDraw();
		lrrpLastDraw = ticksGetMillis();
		return MENU_STATUS_SUCCESS;
	}

	if ((ev->events & FUNCTION_EVENT) && (ev->function == FUNC_REDRAW))
	{
		lrrpCompassDraw();
		lrrpLastDraw = ev->time;
		return MENU_STATUS_SUCCESS;
	}

	if (ev->hasEvent && (ev->events & KEY_EVENT))
	{
		if (KEYCHECK_SHORTUP(ev->keys, KEY_RED) || KEYCHECK_SHORTUP(ev->keys, KEY_GREEN))
		{
			menuSystemPopPreviousMenu();
			return MENU_STATUS_SUCCESS;
		}
	}

	if ((ev->time - lrrpLastDraw) >= LRRP_REFRESH_MS)
	{
		lrrpCompassDraw();
		lrrpLastDraw = ev->time;
	}

	return MENU_STATUS_SUCCESS;
}

// Heard log and DMR scanner
#include "user_interface/heardLogImpl.h"

// Sending TMS / LRRP
#include "user_interface/dataSendImpl.h"
