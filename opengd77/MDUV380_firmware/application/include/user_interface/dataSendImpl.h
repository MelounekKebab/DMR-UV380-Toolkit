/*
 * Send data screen (main menu, TA8BMO): a Motorola TMS text message or an LRRP position report, to all radios (all call)
 * or to one radio ID, on the current DMR channel. Included once, by menuLRRP.c. The packets: functions/dmrDataTx.h,
 * sending them: HRC6000DataTxLoad() in HR-C6000.c, in place of a voice call (repeater wake up and timing as for voice).
 *
 *  Up / Down     choose the line
 *  Type          Left / Right: TMS text, LRRP position, or LRRP request (ask a radio for its position)
 *  To            digits: radio ID, #: delete a digit, *: all radios
 *  Text          multi-tap on the digit keys (2 abc ... 9 wxyz, 1 .,?!-1, 0 space 0), #: delete, *: upper / lower case
 *  Green         send
 *  Red           back (or stop the sending)
 */
#ifndef _OPENGD77_DATASENDIMPL_H_
#define _OPENGD77_DATASENDIMPL_H_

#define DMRDATATX_COLD DMRDATA_COLD
#define DMRDATATX_IMPLEMENTATION
#include "functions/dmrDataTx.h"
#include "functions/voicePrompts.h"

#define DS_TEXT_MAX      100
#define DS_ITEMS         4
#define DS_TAP_MS        1000U// the same key again within this: the next letter on it
#define DS_TIMEOUT_MS    10000U
#define DS_MAGIC         0x44535431U// "DST1"

enum { DS_IDLE = 0, DS_SENDING, DS_STOPPING };

typedef struct
{
	uint32_t magic;
	uint32_t dst;// 0 = all radios
	uint8_t  kind;// DMRDATATX_TMS / DMRDATATX_LRRP
	uint8_t  seq;
	bool     upper;
	uint8_t  posSrc;// LRRP position: 0 = GPS fix, 1 = own (saved in Radio Info)
	char     text[DS_TEXT_MAX + 1];
	uint8_t  textLen;
	char     lastKey;
	uint8_t  tap;
	uint32_t lastKeyMs;
	uint8_t  state;
	uint32_t stateMs;
	uint32_t lastDraw;
	uint8_t  bursts[DMRDATATX_MAX_BURSTS * DMRDATATX_BURST_BYTES];
} dataSend_t;

static dataSend_t ds __attribute__((section(".ccmbss")));

// The position to send: the chosen source (GPS fix, or the saved own position). false if that source has none.
DMRDATA_COLD static bool dsPosition(double *lat, double *lon)
{
	if (ds.posSrc == 0)
	{
		return aprsGpsPosition(lat, lon);
	}
	if (nonVolatileSettings.locationLat != SETTINGS_UNITIALISED_LOCATION_LAT)
	{
		*lat = latLongFixed32ToDouble(nonVolatileSettings.locationLat);
		*lon = latLongFixed32ToDouble(nonVolatileSettings.locationLon);
		return true;
	}
	return false;
}

static const char *const DS_KEYS[10] __attribute__((section(".hiconst.rodata_ds"))) =
{
	" 0", ".,?!-1", "abc2", "def3", "ghi4", "jkl5", "mno6", "pqrs7", "tuv8", "wxyz9"
};

DMRDATA_COLD static void dsDraw(void)
{
	char buf[32];

	displayClearBuf();
	menuDisplayTitle(currentLanguage->sendData);

	if (ds.state != DS_IDLE)
	{
		displayThemeApply(THEME_ITEM_FG_CHANNEL_CONTACT_INFO, THEME_ITEM_BG);
		displayPrintCentered(50, "Sending...", FONT_SIZE_3);
		displayThemeApply(THEME_ITEM_FG_DECORATION, THEME_ITEM_BG);
		displayPrintCentered(80, "Red: stop", FONT_SIZE_1);
		displayThemeResetToDefault();
		displayRender();
		return;
	}

	for (int i = MENU_START_ITERATION_VALUE; i <= MENU_END_ITERATION_VALUE; i++)
	{
		int mNum = menuGetMenuOffset(DS_ITEMS, i);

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
				snprintf(buf, sizeof(buf), "Type:%s", ((ds.kind == DMRDATATX_TMS) ? "TMS text" : ((ds.kind == DMRDATATX_LRRP) ? "LRRP pos." : "LRRP req.")));
				break;
			case 1:
				if (ds.dst == 0U)
				{
					snprintf(buf, sizeof(buf), "To:All radios");
				}
				else
				{
					snprintf(buf, sizeof(buf), "To:%lu", (unsigned long)ds.dst);
				}
				break;
			case 2:
				if (ds.kind == DMRDATATX_LRRP)
				{
					double lat;
					double lon;
					const char *src = ((ds.posSrc == 0) ? "GPS" : "Own");

					if (dsPosition(&lat, &lon))
					{
						long a = (long)(lat * 1000.0);
						long b = (long)(lon * 1000.0);

						snprintf(buf, sizeof(buf), "Pos %s:%s%ld.%03ld %s%ld.%03ld", src, ((a < 0) ? "-" : ""), labs(a) / 1000L, labs(a) % 1000L,
								((b < 0) ? "-" : ""), labs(b) / 1000L, labs(b) % 1000L);
					}
					else
					{
						snprintf(buf, sizeof(buf), "Pos %s:none", src);
					}
				}
				else if (ds.kind == DMRDATATX_LRRP_REQ)
				{
					snprintf(buf, sizeof(buf), "Info:asks for pos");
				}
				else
				{
					// the end of the text, with a cursor
					int from = ((ds.textLen > 13) ? (ds.textLen - 13) : 0);

					snprintf(buf, sizeof(buf), "Text:%s%s_", ((from > 0) ? "<" : ""), &ds.text[from]);
				}
				break;
			default:
				snprintf(buf, sizeof(buf), "Send:Green");
				break;
		}

		menuDisplayEntry(i, mNum, buf, (int32_t)((strchr(buf, ':') - buf) + 1), THEME_ITEM_FG_MENU_ITEM, THEME_ITEM_FG_OPTIONS_VALUE, THEME_ITEM_BG);
	}

	displayRender();
}

DMRDATA_COLD static void dsFinish(const char *message)
{
	trxTransmissionEnabled = false;
	HRC6000DataTxCancel();
	trxDisableTransmission();
	ds.state = DS_IDLE;
	uiNotificationShow(NOTIFICATION_TYPE_MESSAGE, NOTIFICATION_ID_MESSAGE, 2000, message, true);
}

DMRDATA_COLD static void dsSend(uint32_t now)
{
	double lat = 0.0;
	double lon = 0.0;
	int n;
	const char *err = NULL;

	if (trxGetMode() != RADIO_MODE_DIGITAL)
	{
		err = "DMR channel only";
	}
	else if ((codeplugChannelGetFlag(currentChannelData, CHANNEL_FLAG_RX_ONLY) != 0) ||
			((nonVolatileSettings.txFreqLimited != BAND_LIMITS_NONE) && (trxCheckFrequencyInAmateurBand(currentChannelData->txFreq) == false)))
	{
		err = "TX not allowed";
	}
	else if ((ds.kind == DMRDATATX_LRRP) && (dsPosition(&lat, &lon) == false))
	{
		err = ((ds.posSrc == 0) ? "No GPS fix" : "No saved pos");
	}
	else if ((ds.kind == DMRDATATX_TMS) && (ds.textLen == 0))
	{
		err = "No text";
	}
	else if (trxTransmissionEnabled || trxIsTransmitting)
	{
		err = "Busy";
	}

	if (err == NULL)
	{
		ds.text[ds.textLen] = 0;
		ds.seq = (uint8_t)((ds.seq + 1U) & 0x1FU);
		n = dmrDataTxBuild(ds.kind, trxDMRID, ((ds.dst == 0U) ? DMRDATATX_ALL_CALL : ds.dst), (ds.dst == 0U), ds.text, lat, lon, ds.seq, ds.bursts);
		if (n == 0)
		{
			err = "Too long";
		}
		else
		{
			voicePromptsTerminateNoTail();
			rxPowerSavingSetState(ECOPHASE_POWERSAVE_INACTIVE);
			trxSetFrequency(currentChannelData->rxFreq, currentChannelData->txFreq,
					((codeplugChannelGetFlag(currentChannelData, CHANNEL_FLAG_FORCE_DMO) != 0) ? DMR_MODE_DMO : DMR_MODE_AUTO));
			HRC6000ClearIsWakingState();
			HRC6000DataTxLoad(ds.bursts, (uint8_t)n);
			trxEnableTransmission();
			ds.state = DS_SENDING;
			ds.stateMs = now;
		}
	}

	if (err != NULL)
	{
		soundSetMelody(MELODY_NACK_BEEP);
		uiNotificationShow(NOTIFICATION_TYPE_MESSAGE, NOTIFICATION_ID_MESSAGE, 2000, err, true);
	}
}

// One step of the sending, from the menu tick
DMRDATA_COLD static void dsRun(uint32_t now)
{
	if (ds.state == DS_SENDING)
	{
		if (HRC6000DataTxDone())
		{
			// the last burst has gone: no voice call may follow, stop at once, then let the radio get back to receive
			trxTransmissionEnabled = false;
			ds.state = DS_STOPPING;
			ds.stateMs = now;
		}
		else if (HRC6000GetIsWakingState() == WAKING_MODE_FAILED)
		{
			dsFinish("No repeater");
			soundSetMelody(MELODY_NACK_BEEP);
		}
		else if ((now - ds.stateMs) >= DS_TIMEOUT_MS)
		{
			dsFinish("Send failed");
			soundSetMelody(MELODY_NACK_BEEP);
		}
	}
	else if (ds.state == DS_STOPPING)
	{
		if (((trxIsTransmitting == false) && (slotState == DMR_STATE_IDLE)) || ((now - ds.stateMs) >= 300U))
		{
			dsFinish("Sent");
			soundSetMelody(MELODY_ACK_BEEP);
		}
	}
}

DMRDATA_COLD static void dsTypeKey(char key, uint32_t now)
{
	const char *set = DS_KEYS[key - '0'];
	int setLen = (int)strlen(set);
	char c;

	if ((key == ds.lastKey) && ((now - ds.lastKeyMs) < DS_TAP_MS) && (ds.textLen > 0))
	{
		ds.tap = (uint8_t)((ds.tap + 1) % setLen);
		ds.textLen--;// the letter is replaced by the next one on the key
	}
	else
	{
		ds.tap = 0;
	}

	if (ds.textLen >= DS_TEXT_MAX)
	{
		return;
	}

	c = set[ds.tap];
	if (ds.upper && (c >= 'a') && (c <= 'z'))
	{
		c = (char)(c - 'a' + 'A');
	}
	ds.text[ds.textLen++] = c;
	ds.text[ds.textLen] = 0;
	ds.lastKey = key;
	ds.lastKeyMs = now;
}

DMRDATA_COLD menuStatus_t menuDataSend(uiEvent_t *ev, bool isFirstRun)
{
	if (isFirstRun)
	{
		if (ds.magic != DS_MAGIC)
		{
			memset(&ds, 0, sizeof(ds));
			ds.magic = DS_MAGIC;
		}
		ds.state = DS_IDLE;
		ds.lastKey = 0;
		menuDataGlobal.menuOptionsTimeout = 0;
		menuDataGlobal.newOptionSelected = true;
		menuDataGlobal.numItems = DS_ITEMS;
		dsDraw();
		ds.lastDraw = ticksGetMillis();
		return (MENU_STATUS_LIST_TYPE | MENU_STATUS_SUCCESS);
	}

	if (ds.state != DS_IDLE)
	{
		if (ev->hasEvent && (ev->events & KEY_EVENT) && KEYCHECK_SHORTUP(ev->keys, KEY_RED))
		{
			dsFinish("Stopped");
			dsDraw();
			return MENU_STATUS_SUCCESS;
		}

		dsRun(ev->time);
		if (ds.state == DS_IDLE)
		{
			dsDraw();
		}
		return MENU_STATUS_SUCCESS;
	}

	if (ev->hasEvent && (ev->events & KEY_EVENT))
	{
		int item = menuDataGlobal.currentItemIndex;

		if (KEYCHECK_SHORTUP(ev->keys, KEY_RED))
		{
			menuSystemPopPreviousMenu();
			return MENU_STATUS_SUCCESS;
		}
		else if (KEYCHECK_SHORTUP(ev->keys, KEY_GREEN))
		{
			dsSend(ev->time);
		}
		else if (KEYCHECK_PRESS(ev->keys, KEY_DOWN))
		{
			menuSystemMenuIncrement(&menuDataGlobal.currentItemIndex, DS_ITEMS);
			ds.lastKey = 0;
		}
		else if (KEYCHECK_PRESS(ev->keys, KEY_UP))
		{
			menuSystemMenuDecrement(&menuDataGlobal.currentItemIndex, DS_ITEMS);
			ds.lastKey = 0;
		}
		else if ((item == 0) && KEYCHECK_PRESS(ev->keys, KEY_RIGHT))
		{
			ds.kind = (uint8_t)((ds.kind + 1U) % 3U);// TMS -> LRRP pos -> LRRP req
		}
		else if ((item == 0) && KEYCHECK_PRESS(ev->keys, KEY_LEFT))
		{
			ds.kind = (uint8_t)((ds.kind + 2U) % 3U);
		}
		else if (item == 1)
		{
			if (KEYCHECK_SHORTUP_NUMBER(ev->keys))
			{
				uint32_t v = ((ds.dst * 10U) + (uint32_t)(ev->keys.key - '0'));

				if (v <= 16776415U)// the highest radio ID
				{
					ds.dst = v;
				}
			}
			else if (KEYCHECK_SHORTUP(ev->keys, KEY_HASH))
			{
				ds.dst /= 10U;
			}
			else if (KEYCHECK_SHORTUP(ev->keys, KEY_STAR))
			{
				ds.dst = 0;
			}
		}
		else if ((item == 2) && (ds.kind == DMRDATATX_LRRP) && (KEYCHECK_PRESS(ev->keys, KEY_RIGHT) || KEYCHECK_PRESS(ev->keys, KEY_LEFT)))
		{
			ds.posSrc = (ds.posSrc ? 0 : 1);
		}
		else if ((item == 2) && (ds.kind == DMRDATATX_TMS))
		{
			if (KEYCHECK_SHORTUP_NUMBER(ev->keys))
			{
				dsTypeKey(ev->keys.key, ev->time);
			}
			else if (KEYCHECK_SHORTUP(ev->keys, KEY_HASH))
			{
				if (ds.textLen > 0)
				{
					ds.textLen--;
					ds.text[ds.textLen] = 0;
				}
				ds.lastKey = 0;
			}
			else if (KEYCHECK_SHORTUP(ev->keys, KEY_STAR))
			{
				ds.upper = !ds.upper;
				ds.lastKey = 0;
				uiNotificationShow(NOTIFICATION_TYPE_MESSAGE, NOTIFICATION_ID_MESSAGE, 800, (ds.upper ? "ABC" : "abc"), true);
			}
		}
		dsDraw();
		ds.lastDraw = ev->time;
	}

	return MENU_STATUS_SUCCESS;
}

#endif
