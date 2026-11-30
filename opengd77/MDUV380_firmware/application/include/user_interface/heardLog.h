/*
 * Heard log and DMR scanner (TA8BMO build additions).
 *
 * The heard log keeps, in RAM only, every DMR station the radio has heard: frequency, talkgroup or private call
 * destination, source ID, colour code, timeslot, how often and when. heardLogTick() is called from the main loop and
 * collects voice calls (from the LC data of the HR-C6000) and data messages (from functions/dmrData.c) on its own, on
 * any screen. Entries with the same frequency, destination, timeslot and kind are merged.
 *
 * The DMR scanner (UI_DMR_SCANNER) steps through a frequency range, stops where it hears DMR, waits a few seconds so
 * the colour code, timeslot and talkgroup can be found, files that in the heard log and goes on.
 *
 * The PC reads the log over the CPS USB link: read command 'R', area HEARD_LOG_CPS_AREA. Address 0xFFFFFFFF returns
 * the header (heardLogHeader_t), address n the n-th newest entry (heardLogEntry_t). Area HEARD_LOG_CPS_CLEAR clears it.
 * See tools/heardlog/HeardLogApp.py.
 *
 * Implementation: user_interface/heardLogImpl.h, included by menuLRRP.c (so the makefiles need no new file).
 */
#ifndef _OPENGD77_HEARDLOG_H_
#define _OPENGD77_HEARDLOG_H_

#include <stdint.h>
#include <stdbool.h>

#define HEARD_LOG_SIZE        100
#define HEARD_LOG_VERSION     1
#define HEARD_LOG_CPS_AREA    0x50
#define HEARD_LOG_CPS_CLEAR   0x51

// Kept over a power-off in the top 8KB of the 16MB external flash (above the receive recorder): one sector each.
#define HEARD_LOG_FLASH_ADDR  ((16U * 1024U * 1024U) - (2U * 4096U))
#define DMR_DATA_FLASH_ADDR   (HEARD_LOG_FLASH_ADDR + 4096U)
#define HEARD_LOG_SAVE_MS     (10U * 60U * 1000U)// saved this often while something changed, and at power off

enum { HEARD_KIND_VOICE = 0, HEARD_KIND_DATA, HEARD_KIND_SCAN };

// Sent over USB as it is (little endian, packed): keep the layout.
typedef struct __attribute__((__packed__))
{
	uint32_t freq;// receive frequency, 10 Hz units (43815000 = 438.150 MHz)
	uint32_t dst;// talkgroup or private call ID (24 bits), top byte: 0 = group, 3 = private (PC_CALL_FLAG)
	uint32_t src;// source ID of the newest call
	uint32_t firstSecs;// the radio's clock (uiDataGlobal.dateTimeSecs), so it means something after a power-off
	uint32_t lastSecs;
	uint16_t count;// calls / messages
	uint8_t  cc;
	uint8_t  ts;// 0 / 1 = TS1 / TS2, 2 = not known (simplex)
	uint8_t  kind;// HEARD_KIND_*
	int8_t   rssi;// strongest, dBm
	uint8_t  used;
	uint8_t  sysType;// DMR_SYS_* (dmrData.h): Tier2/Tier3/Cap+/ConnectPlus/Enc, best effort
} heardLogEntry_t;

typedef struct __attribute__((__packed__))
{
	uint16_t version;
	uint16_t count;
	uint32_t nowSecs;// the radio's clock now, the PC works the time of each entry out from it
	uint16_t entrySize;
	uint16_t spare;
} heardLogHeader_t;

void heardLogTick(void);
int heardLogCount(void);
const heardLogEntry_t *heardLogNewest(int i);// i-th most recently heard, NULL past the end
void heardLogDelete(int i);
void heardLogClear(void);
bool heardLogCpsRead(uint8_t area, uint32_t address, uint8_t *out, uint32_t *length);// for usb_com.c
void heardLogPowerOffSave(void);// both logs to the flash, from powerOffFinalStage()

#endif
