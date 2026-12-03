/*
 * DMR data messages (receive only, kept in RAM only): everything the HR-C6000 hands over as data bursts.
 *
 * The chip delivers each data burst separately (reg 0x51 data type 6 = header, 7 / 8 / 10 = rate 1/2, 3/4, 1 data
 * blocks; see hrc6000HandleDataBurst()). dmrDataNoteBurst() puts a header and its blocks together into one message
 * and files it in a ring of the last DMRDATA_LOG_SIZE messages:
 *
 *   - SAP 4 (IP): IPv4 header and UDP header are taken apart. Radio ID = low 24 bits of the IP address, the UDP
 *     destination port tells the service (4001 LRRP, 4005 / 4024 ARS, 4004 XCMP, 4007 TMS, 4008 telemetry, 5016 ETSI
 *     text). LRRP (port 4001) is searched for a position (token 0x51 / 0x54 / 0x55 circle, 0x66 / 0x69 / 0x6A point:
 *     signed 32 bit lat x 180 / 2^32 and lon x 360 / 2^32).
 *   - Short Data (DPF 13 / 14, SAP 10): searched for the position record the stations of the test system send
 *     (hh mm ss dd mm yy [lat u32 LE] [lon u32 LE] ..., lat / lon = ddmm.mmmm x 10^4 in the low 31 bits, bit 31 =
 *     hemisphere flag: set = north in the latitude, set = west in the longitude; only north / east was seen).
 *   - Response headers (DPF 1, the acknowledgement of confirmed data) are logged on their own.
 *   - Anything else is kept as it is. A proprietary extended header (DPF 15, MFID 0x10) in front of a message is
 *     remembered: the message is flagged "ENC" (data encryption); nothing is decrypted yet.
 *
 * Nothing is verified against the CRC-32 at the end of the message; the chip's CRC of every burst is required.
 * Everything lives in CCM RAM and is gone at power off.
 */
#ifndef FUNCTIONS_DMRDATA_H_
#define FUNCTIONS_DMRDATA_H_

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

// Flash below the AMBE codec is full: this whole feature lives in the .hiconst section after it.
#define DMRDATA_COLD   __attribute__((section(".hiconst")))

#define DMRDATA_LOG_SIZE    24
#define DMRDATA_HEAD_BYTES  64// first bytes of the message kept for the detail view (the UDP payload for UDP)
#define DMRDATA_BUF_SIZE    192// longest message collected; more is counted but not kept

typedef enum
{
	DMRDATA_KIND_SHORT = 0,// short data, no position found
	DMRDATA_KIND_GPS,// short data with a position record
	DMRDATA_KIND_UDP,
	DMRDATA_KIND_ICMP,
	DMRDATA_KIND_IP,// IPv4, neither UDP nor ICMP
	DMRDATA_KIND_RAW,// any other SAP
	DMRDATA_KIND_RESP// response header (acknowledgement)
} dmrDataKind_t;

#define DMRDATA_F_POS    0x01// lat5 / lon5 are valid
#define DMRDATA_F_CONF   0x02// confirmed data
#define DMRDATA_F_ENC    0x04// an extended (proprietary) header came first: probably encrypted
#define DMRDATA_F_GROUP  0x08// group data (header G/I bit)
#define DMRDATA_F_DEC    0x10// TA8BMO: it was encrypted (F_ENC) and a stored key decrypted it here

typedef struct
{
	uint32_t src;// 24 bit radio IDs from the data header
	uint32_t dst;
	uint32_t secs;// the radio's clock (uiDataGlobal.dateTimeSecs) when the message was complete
	int32_t  lat5;// degrees x 100000, south negative
	int32_t  lon5;// degrees x 100000, west negative
	uint32_t ipSrc;// IPv4 addresses of an IP message (0 = not IP)
	uint32_t ipDst;
	uint16_t port;// UDP destination port, 0 otherwise
	uint16_t len;// message length in bytes (UDP: the payload)
	uint8_t  kind;// dmrDataKind_t
	uint8_t  flags;// DMRDATA_F_*
	uint8_t  slot;// 0 / 1 = timeslot 1 / 2 as the interrupt saw it, 2 = not known
	uint8_t  sap;// service access point from the header
	uint8_t  cc;// colour code it was received with
	uint8_t  head[DMRDATA_HEAD_BYTES];
	uint8_t  dpf;// TA8BMO: data packet format (low nibble of the data header): 2 unconfirmed, 3 confirmed, 13/14 short data,
	             // 1 response, 15 proprietary. Sits in what was trailing padding, so sizeof() and all earlier offsets are
	             // unchanged; the CPS header version (now 2) tells an older PC app whether this byte is present.
} dmrDataMsg_t;

typedef struct
{
	uint32_t magic;// set once the block has been cleared (CCM RAM is not initialised at power on)
	uint32_t sum;// of the log, for the copy in the flash
	uint16_t count;// messages held, up to DMRDATA_LOG_SIZE
	uint16_t head;// where the next one goes
	uint16_t headers;// data headers taken in
	uint16_t blocks;// data blocks taken in
	uint16_t messages;// messages completed
	uint16_t positions;// ...of which held a position
	// the message being collected
	uint8_t  blocksLeft;
	uint8_t  blockIdx;
	uint8_t  blockBytes;
	uint8_t  dpf;
	uint8_t  sap;
	uint8_t  flags;
	uint8_t  slot;
	uint8_t  padBytes;
	uint8_t  extPending;// a DPF 15 header was seen: the next message is flagged ENC
	uint8_t  extHdr[12];// TA8BMO: the proprietary (DPF 15) header seen before an encrypted message (KID / MI for decryption)
	uint8_t  cc;// colour code of the message being collected
	uint8_t  foundCc;// colour code and slot of the newest data header (valid when headers != 0)
	uint8_t  foundSlot;
	uint8_t  lastDpf;// of the newest data header
	uint16_t orphanBlocks;// data blocks with no header before them
	uint16_t sizeChanged;// blocks of a different size than the message they would belong to
	uint16_t otherDpf;// headers of a kind that is not collected (UDT, ...)
	uint16_t extHeaders;// proprietary (DPF 15) headers
	uint32_t src;
	uint32_t dst;
	uint8_t  buf[DMRDATA_BUF_SIZE];
	dmrDataMsg_t log[DMRDATA_LOG_SIZE];
} dmrData_t;

// Receiver statistics for the LRRP debug screen, counted in the HR-C6000 interrupt (CCM RAM, cleared by dmrDataClear).
typedef struct
{
	uint32_t sysInts;// HR-C6000 system interrupts
	uint32_t rxInts;// "received data" interrupts (one per burst the chip decoded)
	uint32_t crcOk;
	uint32_t crcBad;
	uint32_t voice;// bursts with voice sync
	uint32_t data;// bursts with data sync
	uint32_t ccSame;// CRC-valid bursts with the colour code set in the chip
	uint32_t ccOther;// ...with another one
	uint16_t dataType[16];// CRC-valid data sync bursts by data type
	uint32_t lastDataMs;// when the newest data sync burst came
	uint32_t lastHeaderMs;
	uint8_t  lastReg51;
	uint8_t  lastReg5F;
	uint8_t  lastRxCc;
	int8_t   lastTimeCode;
	uint8_t  lastHeader[12];
} dmrDataDebug_t;

// TA8BMO: what kind of DMR system a frequency carries, worked out from the CSBK control bursts and PI headers.
// Best effort from the feature-set ID and opcode; not every system can be told apart with one receiver.
enum { DMR_SYS_UNKNOWN = 0, DMR_SYS_TIER2, DMR_SYS_TIER3, DMR_SYS_CAP_PLUS, DMR_SYS_CONNECT_PLUS, DMR_SYS_HYTERA, DMR_SYS_ENCRYPTED };

extern dmrDataDebug_t dmrDataDebug;

// A CSBK (control) burst, 12 bytes read from the chip (reg 0x51 data type 3). Updates the system-type guess.
void dmrDataNoteCSBK(const uint8_t *p);
// The current best guess of the system type (DMR_SYS_*), and its short name ("Tier2", "Tier3", "Cap+", ...)
uint8_t dmrDataSystemType(void);
const char *dmrDataSystemName(uint8_t type);
void dmrDataSystemReset(void);// forget the guess (the scanner calls it when it moves to a new frequency)

// TA8BMO: the data message log over the CPS USB link (read command 'R', area DMR_DATA_CPS_AREA).
// address 0xFFFFFFFF -> header (dmrDataCpsHeader_t), address n -> the n-th newest message (dmrDataMsg_t).
#define DMR_DATA_CPS_AREA   0x55

typedef struct __attribute__((__packed__))
{
	uint16_t version;
	uint16_t count;// messages held
	uint32_t nowSecs;// the radio's clock now
	uint16_t msgSize;// sizeof(dmrDataMsg_t)
	uint16_t spare;
} dmrDataCpsHeader_t;

bool dmrDataCpsRead(uint32_t address, uint8_t *out, uint32_t *length);

// Called from the HR-C6000 interrupt for every received burst: reg 0x51 / 0x5F as read, the colour code received and
// the interrupt's timeslot guess.
void dmrDataNoteInterrupt(uint8_t reg51, uint8_t reg5F, uint8_t rxCc, int timeCode);

// Called from the HR-C6000 interrupt for a CRC-valid data burst. dataType = reg 0x51 high nibble (6, 7, 8 or 10),
// slot = the interrupt's timeslot guess (0 / 1, 2 = unknown), p = the payload read from SPI0 page 2 reg 0
// cc = the colour code received. (12 bytes for the header, rate 1/2; 18 for rate 3/4; 24 for rate 1).
void dmrDataNoteBurst(uint8_t dataType, uint8_t slot, uint8_t cc, const uint8_t *p);

const dmrData_t *dmrDataGet(void);
// i-th newest message, 0 = newest; NULL past the end
const dmrDataMsg_t *dmrDataNewest(int i);
void dmrDataClear(void);
// Short name of what the message is: "LRRP", "TMS", "SD-GPS", "RESP", ... (max 6 characters)
const char *dmrDataTypeName(const dmrDataMsg_t *m);

// The log kept over a power-off (one 4KB flash sector, see user_interface/heardLog.h)
void dmrDataSaveToFlash(uint32_t address);
void dmrDataLoadFromFlash(uint32_t address);
bool dmrDataChangedSinceSave(void);

// Both from uiTxScreen.c (the APRS log): this radio's own position in degrees (GPS fix, else the saved location),
// false if it has none; and "2.4km" / "123km" ("2.4 km" when compact is false).
bool aprsLogOwnPosition(double *lat, double *lon);
bool aprsGpsPosition(double *lat, double *lon);// TA8BMO: GPS fix only
void aprsLogDistanceText(char *out, size_t len, double km, bool compact);

#endif /* FUNCTIONS_DMRDATA_H_ */
