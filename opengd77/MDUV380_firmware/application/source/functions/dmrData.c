/*
 * DMR data messages: puts the data bursts of the HR-C6000 together, takes IPv4 / UDP apart and finds positions.
 * The message formats and the evidence for them are described in functions/dmrData.h.
 *
 * Runs in the HR-C6000 interrupt (dmrDataNoteBurst) and in the UI task (everything else). Integer maths only, no
 * floating point. The data is in CCM RAM (section .ccmbss, NOLOAD: no flash, no startup init).
 */
#include <string.h>
#include "functions/dmrData.h"
#include "functions/dmrPrivacy.h"
#include "functions/ticks.h"
#include "functions/trx.h"
#include "hardware/SPI_Flash.h"
#include "user_interface/uiGlobals.h"

#define DMRDATA_MAGIC       0x444D5244U// "DMRD"
#define DT_DATA_HEADER      6
#define DT_RATE_HALF        7// 12 byte blocks; rate 3/4 (type 8) has 18, rate 1 (type 10) 24
#define DT_RATE_THREE_Q     8
#define DPF_RESPONSE        1
#define DPF_UNCONFIRMED     2
#define DPF_CONFIRMED       3
#define DPF_SD_DEFINED      13
#define DPF_SD_RAW          14
#define DPF_EXTENDED        15
#define SAP_IP              4
#define SAP_SHORT_DATA      10
#define SD_RECORD_BYTES     14// time + date + lat + lon (speed and course follow in the radios seen so far)
#define LRRP_MIN_BYTES      12

static dmrData_t dd __attribute__((section(".ccmbss")));
static uint16_t ddSavedMessages = 0;
static bool ddSavedClear = false;// cleared since the last save
_Static_assert(sizeof(dmrData_t) <= 4096U, "the data log does not fit a flash sector");
dmrDataDebug_t dmrDataDebug __attribute__((section(".ccmbss")));

DMRDATA_COLD static void ddEnsure(void)
{
	if (dd.magic != DMRDATA_MAGIC)
	{
		memset(&dd, 0, sizeof(dd));
		memset(&dmrDataDebug, 0, sizeof(dmrDataDebug));
		dd.magic = DMRDATA_MAGIC;
	}
}

// Packed coordinate of the short data position record (little endian u32: ddmm.mmmm x 10^4, bit 31 = flag) ->
// degrees x 10^5 without the sign. 1 degree = 60 minutes, so the minutes part (units of 0.0001 min) / 6 is the
// fraction in units of 0.00001 degree.
DMRDATA_COLD static bool ddSdCoord(const uint8_t *p, uint32_t maxDeg, int32_t *out, bool *flag)
{
	uint32_t v = ((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
	uint32_t deg;
	uint32_t rem;

	*flag = ((v & 0x80000000U) != 0U);
	v &= 0x7FFFFFFFU;
	deg = (v / 1000000U);
	rem = (v % 1000000U);

	if ((deg > maxDeg) || (rem >= 600000U) || ((deg == maxDeg) && (rem != 0U)))
	{
		return false;
	}

	*out = (int32_t)((deg * 100000U) + (rem / 6U));
	return true;
}

// Looks for the short data position record (see dmrData.h) in n bytes.
DMRDATA_COLD static bool ddSdPosition(const uint8_t *b, uint32_t n, int32_t *lat5, int32_t *lon5)
{
	uint32_t o;

	for (o = 0; (o + SD_RECORD_BYTES) <= n; o++)
	{
		const uint8_t *r = &b[o];
		int32_t lat;
		int32_t lon;
		bool latFlag;
		bool lonFlag;

		// hh mm ss dd mm yy as plain bytes
		if ((r[0] > 23) || (r[1] > 59) || (r[2] > 59) || (r[3] < 1) || (r[3] > 31) || (r[4] < 1) || (r[4] > 12) || (r[5] > 99))
		{
			continue;
		}

		if ((ddSdCoord(&r[6], 90U, &lat, &latFlag) == false) || (ddSdCoord(&r[10], 180U, &lon, &lonFlag) == false) || ((lat == 0) && (lon == 0)))
		{
			continue;
		}

		*lat5 = (latFlag ? lat : -lat);// bit 31 set = north
		*lon5 = (lonFlag ? -lon : lon);// bit 31 set = west
		return true;
	}

	return false;
}

// LRRP angle: signed 32 bit big endian, span / 2^32 of a turn (span = 180 or 360 degrees x 10^5 here) -> degrees x 10^5
DMRDATA_COLD static int32_t ddLrrpAngle(const uint8_t *p, int64_t span)
{
	int32_t v = (int32_t)(((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3]);

	return (int32_t)(((int64_t)v * span) / 4294967296LL);
}

// A Motorola LRRP 2D position element token: circle 0x51 / 0x54 / 0x55 / 0x56, point 0x66 / 0x69 / 0x6A. Each is
// followed by lat (4 bytes) and lon (4 bytes). 0x56 was seen on the proprietary (non-IP) LRRP of a real system.
DMRDATA_COLD static bool ddLrrpToken(uint8_t t)
{
	return (t == 0x51U) || (t == 0x54U) || (t == 0x55U) || (t == 0x56U) ||
	       (t == 0x66U) || (t == 0x69U) || (t == 0x6AU);
}

// Scan for a position element from offset 'start': a token, then lat (signed 32 bit big endian x 180 / 2^32) and
// lon (x 360 / 2^32). Returns the first non-zero position found.
DMRDATA_COLD static bool ddLrrpScan(const uint8_t *d, uint32_t n, uint32_t start, int32_t *lat5, int32_t *lon5)
{
	uint32_t i;

	for (i = start; (i + 9U) <= n; i++)
	{
		if (ddLrrpToken(d[i]))
		{
			int32_t lat = ddLrrpAngle(&d[i + 1U], 18000000LL);
			int32_t lon = ddLrrpAngle(&d[i + 5U], 36000000LL);

			if ((lat != 0) || (lon != 0))
			{
				*lat5 = lat;
				*lon5 = lon;
				return true;
			}
		}
	}

	return false;
}

// Motorola LRRP response (0x07 immediate, 0x0B / 0x0D triggered location) carried in UDP: cmd, len, then the tokens.
DMRDATA_COLD static bool ddLrrpPosition(const uint8_t *d, uint32_t n, int32_t *lat5, int32_t *lon5)
{
	if ((n < LRRP_MIN_BYTES) || ((d[0] != 0x07U) && (d[0] != 0x0BU) && (d[0] != 0x0DU)))
	{
		return false;
	}

	return ddLrrpScan(d, n, 2U, lat5, lon5);
}

// File one message in the ring. head = the first bytes to keep (headLen of them).
DMRDATA_COLD static void ddPush(dmrDataMsg_t *m, const uint8_t *head, uint32_t headLen)
{
	m->secs = (uint32_t)uiDataGlobal.dateTimeSecs;
	memset(m->head, 0, DMRDATA_HEAD_BYTES);
	memcpy(m->head, head, ((headLen < DMRDATA_HEAD_BYTES) ? headLen : DMRDATA_HEAD_BYTES));
	memcpy(&dd.log[dd.head], m, sizeof(dmrDataMsg_t));
	dd.head = (uint16_t)((dd.head + 1U) % DMRDATA_LOG_SIZE);
	if (dd.count < DMRDATA_LOG_SIZE)
	{
		dd.count++;
	}
	dd.messages++;
	if (m->flags & DMRDATA_F_POS)
	{
		dd.positions++;
	}
}

// All blocks of the message in dd.buf have arrived (len bytes, without CRC-32 and pad octets): work out what it is.
DMRDATA_COLD static void ddFinish(uint32_t len, uint32_t total)
{
	dmrDataMsg_t m;
	uint32_t n = ((len < DMRDATA_BUF_SIZE) ? len : DMRDATA_BUF_SIZE);// bytes held
	uint32_t totBuf = ((total < DMRDATA_BUF_SIZE) ? total : DMRDATA_BUF_SIZE);// body + pad + CRC held, for the CRC check
	const uint8_t *payload = dd.buf;
	uint32_t pn = n;
	uint32_t plen = len;
	int32_t lat = 0;
	int32_t lon = 0;
	bool pos = false;

	memset(&m, 0, sizeof(m));
	m.kind = DMRDATA_KIND_RAW;

	// TA8BMO: an encrypted message is deciphered in place with a stored key before it is parsed (self-validating, so
	// it only changes the buffer when the result is clearly a valid IPv4 header). The ENC flag stays; DEC is added.
	if ((dd.flags & DMRDATA_F_ENC) && (n >= 4U) && dmrPrivacyTryDecryptData(dd.extHdr, dd.buf, n, totBuf))
	{
		dd.flags |= DMRDATA_F_DEC;
	}

	if (((dd.sap == SAP_IP) || ((dd.flags & DMRDATA_F_DEC) != 0U)) && (n >= 20U) && ((dd.buf[0] >> 4) == 4U))
	{
		uint32_t hl = ((uint32_t)(dd.buf[0] & 0x0FU) * 4U);// IPv4 header length

		m.kind = DMRDATA_KIND_IP;
		m.ipSrc = (((uint32_t)dd.buf[12] << 24) | ((uint32_t)dd.buf[13] << 16) | ((uint32_t)dd.buf[14] << 8) | (uint32_t)dd.buf[15]);
		m.ipDst = (((uint32_t)dd.buf[16] << 24) | ((uint32_t)dd.buf[17] << 16) | ((uint32_t)dd.buf[18] << 8) | (uint32_t)dd.buf[19]);
		if (dd.buf[9] == 0x01U)
		{
			m.kind = DMRDATA_KIND_ICMP;
		}
		else if ((dd.buf[9] == 0x11U) && (hl >= 20U) && (n >= (hl + 8U)))
		{
			m.kind = DMRDATA_KIND_UDP;
			m.port = (uint16_t)(((uint16_t)dd.buf[hl + 2U] << 8) | dd.buf[hl + 3U]);// destination port
			payload = &dd.buf[hl + 8U];
			pn = (n - hl - 8U);
			plen = ((len > (hl + 8U)) ? (len - hl - 8U) : 0U);

			if (m.port == 4001U)
			{
				pos = ddLrrpPosition(payload, pn, &lat, &lon);
			}
		}
	}
	else if ((dd.dpf == DPF_SD_DEFINED) || (dd.dpf == DPF_SD_RAW) || (dd.sap == SAP_SHORT_DATA))
	{
		m.kind = DMRDATA_KIND_SHORT;
	}

	// TA8BMO: LRRP position reports also arrive as proprietary (SAP 9) data, not wrapped in IP/UDP. The real systems
	// seen put the position element at a fixed offset (4) right after a 4 byte header: token 0x51 / 0x56, then lat
	// (x180/2^32) and lon (x360/2^32). The IP path above only catches LRRP on UDP port 4001. Checking just that one
	// spot (rather than scanning the whole message, which would let random proprietary bytes decode to a bogus
	// position) keeps it reliable; widen the offset / token set here if another system places the element elsewhere.
	if ((pos == false) && (m.kind == DMRDATA_KIND_RAW) && (pn >= 13U) &&
			((payload[4] == 0x51U) || (payload[4] == 0x56U)))
	{
		int32_t la = ddLrrpAngle(&payload[5], 18000000LL);
		int32_t lo = ddLrrpAngle(&payload[9], 36000000LL);

		if ((la != 0) || (lo != 0))
		{
			lat = la;
			lon = lo;
			pos = true;
		}
	}

	if ((pos == false) && ((m.kind == DMRDATA_KIND_SHORT) || (m.kind == DMRDATA_KIND_RAW)))
	{
		pos = ddSdPosition(payload, pn, &lat, &lon);
		if (pos)
		{
			m.kind = DMRDATA_KIND_GPS;
		}
	}

	m.src = dd.src;
	m.dst = dd.dst;
	m.len = (uint16_t)((plen > 0xFFFFU) ? 0xFFFFU : plen);
	m.flags = (uint8_t)(dd.flags | (pos ? DMRDATA_F_POS : 0U));
	m.slot = dd.slot;
	m.sap = dd.sap;
	m.dpf = dd.dpf;
	m.cc = dd.cc;
	m.lat5 = lat;
	m.lon5 = lon;
	ddPush(&m, payload, pn);
}

// TA8BMO: system-type detection from the CSBK control bursts and PI headers.
static uint8_t sysType = DMR_SYS_UNKNOWN;
static uint8_t sysLastCsbko = 0;
static uint8_t sysLastFid = 0;

DMRDATA_COLD void dmrDataSystemReset(void)
{
	sysType = DMR_SYS_UNKNOWN;
}

DMRDATA_COLD uint8_t dmrDataSystemType(void)
{
	return sysType;
}

DMRDATA_COLD const char *dmrDataSystemName(uint8_t type)
{
	switch (type)
	{
		case DMR_SYS_TIER2:        return "Tier2";
		case DMR_SYS_TIER3:        return "Tier3";
		case DMR_SYS_CAP_PLUS:     return "Cap+";
		case DMR_SYS_CONNECT_PLUS: return "ConP";
		case DMR_SYS_HYTERA:       return "Hyt";
		case DMR_SYS_ENCRYPTED:    return "ENC";
		default:                   return "DMR";
	}
}

// How sure / specific a system type is: a stronger, more specific result wins over a weaker one, so a single
// conventional preamble never overrides a branded trunking announcement, and the guess only ever moves "up".
DMRDATA_COLD static uint8_t sysStrength(uint8_t t)
{
	switch (t)
	{
		case DMR_SYS_ENCRYPTED:    return 5;// a PI header was seen: most specific
		case DMR_SYS_CONNECT_PLUS:
		case DMR_SYS_CAP_PLUS:
		case DMR_SYS_HYTERA:       return 4;// a vendor feature-set ID: branded trunking
		case DMR_SYS_TIER3:        return 3;// ETSI trunking control
		case DMR_SYS_TIER2:        return 1;// conventional
		default:                   return 0;
	}
}

// Classify from one CSBK (control burst). The feature-set (manufacturer) ID in p[1] names a branded trunking system;
// with the standard ID the opcode tells ETSI Tier III trunking control from a conventional (Tier II) CSBK.
DMRDATA_COLD void dmrDataNoteCSBK(const uint8_t *p)
{
	uint8_t lb = (uint8_t)((p[0] >> 7) & 1U);// last-block bit
	uint8_t csbko = (uint8_t)(p[0] & 0x3FU);
	uint8_t fid = p[1];
	uint8_t guess = DMR_SYS_UNKNOWN;

	ddEnsure();
	sysLastCsbko = csbko;
	sysLastFid = fid;
	(void)lb;

	switch (fid)
	{
		case 0x06U:// Motorola Connect Plus feature set
			guess = DMR_SYS_CONNECT_PLUS;
			break;
		case 0x10U:// Motorola / DMR Association standard feature set: Capacity Plus (single / multi site) and Cap Max
			guess = DMR_SYS_CAP_PLUS;
			break;
		case 0x68U:// Hytera feature set (XPT single / multi site and others)
		case 0x08U:// Hytera also uses this manufacturer ID on some CSBKs
			guess = DMR_SYS_HYTERA;
			break;
		case 0x00U:
			// ETSI DMR Tier III trunking control opcodes: aloha, announcements (Tv/Txct), acks, clear/protect,
			// move, and the voice / data channel grants. Anything else with the standard ID is conventional.
			if ((csbko == 0x19U) ||                           // C_UNVCH (move)
					(csbko == 0x1CU) || (csbko == 0x1DU) ||       // C_BCAST / P_PROTECT family
					(csbko == 0x1EU) || (csbko == 0x1FU) ||       // announcement variants
					((csbko >= 0x24U) && (csbko <= 0x2CU)) ||     // C_ALOHA, C_ACKU/D, C_AHOY, C_RAND, C_MAINT ...
					((csbko >= 0x30U) && (csbko <= 0x3FU)))       // P_GRANT / grants / vendor-trunking opcodes
			{
				guess = DMR_SYS_TIER3;
			}
			else
			{
				guess = DMR_SYS_TIER2;// preamble and the other conventional CSBKs
			}
			break;
		default:
			// an unknown manufacturer ID still means a CSBK is on the air, i.e. at least a conventional DMR system
			guess = DMR_SYS_TIER2;
			break;
	}

	// move the guess up to the strongest seen; an encrypted call (PI header) is only relaxed by branded trunking,
	// never by a plain conventional CSBK, so an encrypted trunked system still shows as encrypted.
	if (sysStrength(guess) > sysStrength(sysType))
	{
		sysType = guess;
	}
}

DMRDATA_COLD void dmrDataNoteInterrupt(uint8_t reg51, uint8_t reg5F, uint8_t rxCc, int timeCode)
{
	uint8_t syncClass = (reg51 & 0x03U);// 0 = header, 1 = voice, 2 = data, 3 = RC
	bool crcOk = (((reg51 >> 2) & 0x01U) == 0U);

	ddEnsure();
	dmrDataDebug.rxInts++;
	dmrDataDebug.lastReg51 = reg51;
	dmrDataDebug.lastReg5F = reg5F;
	dmrDataDebug.lastRxCc = rxCc;
	dmrDataDebug.lastTimeCode = (int8_t)timeCode;

	if (crcOk)
	{
		dmrDataDebug.crcOk++;
		if (rxCc == trxGetDMRColourCode())
		{
			dmrDataDebug.ccSame++;
		}
		else
		{
			dmrDataDebug.ccOther++;
		}
	}
	else
	{
		dmrDataDebug.crcBad++;
	}

	if ((reg51 >> 4) == 0U && (syncClass == 2U) && crcOk)
	{
		sysType = DMR_SYS_ENCRYPTED;// a PI header: this call is encrypted
	}

	if (syncClass == 1U)
	{
		dmrDataDebug.voice++;
	}
	else if (syncClass == 2U)
	{
		dmrDataDebug.data++;
		dmrDataDebug.lastDataMs = ticksGetMillis();
		if (crcOk)
		{
			dmrDataDebug.dataType[reg51 >> 4]++;
		}
	}
}

DMRDATA_COLD void dmrDataNoteBurst(uint8_t dataType, uint8_t slot, uint8_t cc, const uint8_t *p)
{
	uint8_t size;
	uint8_t dataLen;
	uint8_t skip = 0;
	uint32_t off;

	ddEnsure();

	if (dataType == DT_DATA_HEADER)
	{
		uint8_t dpf = (p[0] & 0x0FU);
		uint8_t blocks;
		uint8_t pad;

		dd.headers++;
		dd.foundCc = cc;
		dd.foundSlot = slot;
		dd.lastDpf = dpf;
		dmrDataDebug.lastHeaderMs = ticksGetMillis();
		memcpy(dmrDataDebug.lastHeader, p, sizeof(dmrDataDebug.lastHeader));

		if (dpf == DPF_EXTENDED)
		{
			dd.extHeaders++;
			dd.extPending = 1;// proprietary header (MFID in p[1]); the message after it is probably encrypted
			memcpy(dd.extHdr, p, sizeof(dd.extHdr));// TA8BMO: keep it, it carries the key id / MI for decryption
			return;
		}

		if (dpf == DPF_RESPONSE)
		{
			// acknowledgement of confirmed data: logged on its own, a message being collected is left alone
			dmrDataMsg_t m;

			memset(&m, 0, sizeof(m));
			m.kind = DMRDATA_KIND_RESP;
			m.dst = (((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 8) | (uint32_t)p[4]);
			m.src = (((uint32_t)p[5] << 16) | ((uint32_t)p[6] << 8) | (uint32_t)p[7]);
			m.slot = slot;
			m.sap = (uint8_t)(p[1] >> 4);
			m.dpf = DPF_RESPONSE;
			m.cc = cc;
			m.len = 12;
			ddPush(&m, p, 12);
			return;
		}

		if ((dpf == DPF_UNCONFIRMED) || (dpf == DPF_CONFIRMED))
		{
			blocks = (uint8_t)(p[8] & 0x7FU);// blocks to follow
			pad = (uint8_t)((((p[0] >> 4) & 1U) << 4) | (p[1] & 0x0FU));// pad octets
		}
		else if ((dpf == DPF_SD_DEFINED) || (dpf == DPF_SD_RAW))
		{
			blocks = (uint8_t)((((p[0] >> 4) & 0x03U) << 4) | (p[1] & 0x0FU));// appended blocks, 6 bits split over the header
			pad = (uint8_t)(p[9] >> 3);// pad is given in bits
		}
		else
		{
			dd.otherDpf++;
			return;// UDT and the rest are not collected
		}

		dd.blocksLeft = blocks;
		dd.blockIdx = 0;
		dd.blockBytes = 0;
		dd.padBytes = pad;
		dd.dpf = dpf;
		dd.sap = (uint8_t)(p[1] >> 4);
		dd.dst = (((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 8) | (uint32_t)p[4]);
		dd.src = (((uint32_t)p[5] << 16) | ((uint32_t)p[6] << 8) | (uint32_t)p[7]);
		dd.slot = slot;
		dd.cc = cc;
		dd.flags = (uint8_t)((((p[0] >> 6) & 1U) ? DMRDATA_F_CONF : 0U) | ((p[0] & 0x80U) ? DMRDATA_F_GROUP : 0U) | (dd.extPending ? DMRDATA_F_ENC : 0U));
		dd.extPending = 0;
		return;
	}

	if (dd.blocksLeft == 0U)
	{
		dd.orphanBlocks++;
		return;
	}

	size = ((dataType == DT_RATE_HALF) ? 12U : ((dataType == DT_RATE_THREE_Q) ? 18U : 24U));
	dataLen = size;

	if (dd.flags & DMRDATA_F_CONF)
	{
		dataLen = (uint8_t)(size - 2U);
		// serial number = block number: if it is there the 2 bytes are skipped, else the chip already took them off
		skip = (((p[0] >> 1) == dd.blockIdx) ? 2U : 0U);
	}

	if (dd.blockIdx == 0U)
	{
		dd.blockBytes = dataLen;
	}
	else if (dataLen != dd.blockBytes)
	{
		dd.sizeChanged++;
		dd.blocksLeft = 0;// the block size changed: not this message's block
		return;
	}

	off = ((uint32_t)dd.blockIdx * dataLen);
	if (off < DMRDATA_BUF_SIZE)
	{
		memcpy(&dd.buf[off], &p[skip], (((off + dataLen) <= DMRDATA_BUF_SIZE) ? dataLen : (DMRDATA_BUF_SIZE - off)));
	}

	dd.blockIdx++;
	dd.blocksLeft--;
	dd.blocks++;

	if (dd.blocksLeft == 0U)
	{
		uint32_t total = ((uint32_t)dd.blockIdx * dataLen);
		uint32_t tail = (4U + dd.padBytes);// CRC-32 and the pad octets at the end

		ddFinish((total > tail) ? (total - tail) : 0U, total);
	}
}

DMRDATA_COLD const char *dmrDataTypeName(const dmrDataMsg_t *m)
{
	switch (m->kind)
	{
		case DMRDATA_KIND_SHORT:
			return "SD";
		case DMRDATA_KIND_GPS:
			return "SD-GPS";
		case DMRDATA_KIND_ICMP:
			return "ICMP";
		case DMRDATA_KIND_IP:
			return "IP";
		case DMRDATA_KIND_RAW:
			return "DATA";
		case DMRDATA_KIND_RESP:
			return "RESP";
		default:
			break;
	}

	switch (m->port)
	{
		case 4001:
			return "LRRP";
		case 4004:
			return "XCMP";
		case 4005:
		case 4024:
			return "ARS";
		case 4007:
			return "TMS";
		case 4008:
			return "TELE";
		case 4013:
			return "BM";// battery management / over-the-air
		case 5016:
			return "ETSI";
		default:
			return "UDP";
	}
}

DMRDATA_COLD static uint32_t ddSum(void)
{
	const uint8_t *p = (const uint8_t *)dd.log;
	uint32_t s = 0x444D5244U;

	for (uint32_t i = 0; i < sizeof(dd.log); i++)
	{
		s = ((s << 3) | (s >> 29)) ^ p[i];
	}
	return (s ^ dd.count ^ ((uint32_t)dd.head << 16));
}

DMRDATA_COLD void dmrDataSaveToFlash(uint32_t address)
{
	ddEnsure();
	dd.blocksLeft = 0;// a message half collected is not worth keeping
	dd.sum = ddSum();
	if (SPI_Flash_write(address, (uint8_t *)&dd, sizeof(dd)))
	{
		ddSavedMessages = dd.messages;
		ddSavedClear = false;
	}
}

DMRDATA_COLD void dmrDataLoadFromFlash(uint32_t address)
{
	if ((dd.magic == DMRDATA_MAGIC) && (dd.count != 0))
	{
		return;// something has come in already since the power on
	}

	if (SPI_Flash_read(address, (uint8_t *)&dd, sizeof(dd)) && (dd.magic == DMRDATA_MAGIC) && (dd.count <= DMRDATA_LOG_SIZE) &&
			(dd.head < DMRDATA_LOG_SIZE) && (dd.sum == ddSum()))
	{
		dd.blocksLeft = 0;
		dd.extPending = 0;
		ddSavedMessages = dd.messages;
	}
	else
	{
		dd.magic = 0;
		ddEnsure();
	}
}

DMRDATA_COLD bool dmrDataChangedSinceSave(void)
{
	return ((dd.magic == DMRDATA_MAGIC) && ((dd.messages != ddSavedMessages) || ddSavedClear));
}

DMRDATA_COLD const dmrData_t *dmrDataGet(void)
{
	ddEnsure();
	return &dd;
}

DMRDATA_COLD const dmrDataMsg_t *dmrDataNewest(int i)
{
	ddEnsure();

	if ((i < 0) || (i >= dd.count))
	{
		return NULL;
	}

	return &dd.log[(dd.head + DMRDATA_LOG_SIZE - 1 - i) % DMRDATA_LOG_SIZE];
}

DMRDATA_COLD bool dmrDataCpsRead(uint32_t address, uint8_t *out, uint32_t *length)
{
	ddEnsure();

	if (address == 0xFFFFFFFFU)
	{
		dmrDataCpsHeader_t h;

		memset(&h, 0, sizeof(h));
		h.version = 2;// 2: dmrDataMsg_t carries the data packet format (dpf) in its last byte
		h.count = dd.count;
		h.nowSecs = (uint32_t)uiDataGlobal.dateTimeSecs;
		h.msgSize = (uint16_t)sizeof(dmrDataMsg_t);
		memcpy(out, &h, sizeof(h));
		*length = sizeof(h);
		return true;
	}

	{
		const dmrDataMsg_t *m = dmrDataNewest((int)address);

		if (m == NULL)
		{
			return false;
		}
		memcpy(out, m, sizeof(*m));
		*length = sizeof(*m);
		return true;
	}
}

DMRDATA_COLD void dmrDataClear(void)
{
	ddEnsure();
	dd.count = 0;
	dd.head = 0;
	dd.headers = 0;
	dd.blocks = 0;
	dd.messages = 0;
	dd.positions = 0;
	dd.blocksLeft = 0;
	dd.extPending = 0;
	dd.orphanBlocks = 0;
	dd.sizeChanged = 0;
	dd.otherDpf = 0;
	dd.extHeaders = 0;
	memset(&dmrDataDebug, 0, sizeof(dmrDataDebug));
	ddSavedClear = true;
}
