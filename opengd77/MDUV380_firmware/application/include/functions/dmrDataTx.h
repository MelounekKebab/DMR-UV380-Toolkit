/*
 * DMR data sending (TA8BMO): Motorola TMS text messages and LRRP position reports, as unconfirmed IP data.
 *
 * dmrDataTxBuild() makes the bursts the HR-C6000 sends (see HRC6000DataTxLoad()): a data header (DPF 2, unconfirmed,
 * SAP 4 = IP), then rate 1/2 blocks, the last one ending with the CRC-32 of the message. The message is IPv4 / UDP:
 * the radio IDs become Motorola style addresses (12.x.x.x for a radio, 225.x.x.x for a group), port 4007 for TMS and
 * 4001 for LRRP. The TMS layout is the one received from the stations here (see menuLRRP.c, lrrpTextPreview()):
 * 2 byte length, A0 00 8n 04, CR LF, the text as UTF-16LE. LRRP is an immediate location response (0x07) with a
 * request ID and a 2D position, the format functions/dmrData.c reads.
 *
 * Plain C with no firmware dependencies, so it can be tested on a PC.
 */
#ifndef _OPENGD77_DMRDATATX_H_
#define _OPENGD77_DMRDATATX_H_

#include <stdint.h>
#include <stdbool.h>

#define DMRDATATX_BURST_BYTES   12
#define DMRDATATX_MAX_BURSTS    32// the header + 31 blocks: up to ~160 characters of text
#define DMRDATATX_ALL_CALL      0xFFFFFFU

enum { DMRDATATX_TMS = 0, DMRDATATX_LRRP, DMRDATATX_LRRP_REQ };// TMS text, LRRP position report, LRRP location request

// Returns the number of bursts written to out (DMRDATATX_MAX_BURSTS * 12 bytes), 0 if the message does not fit.
// group: the destination is a talkgroup (or all call), not a radio. text: TMS only (ASCII). lat / lon: LRRP only.
int dmrDataTxBuild(uint8_t kind, uint32_t srcId, uint32_t dstId, bool group, const char *text, double lat, double lon,
		uint8_t sequence, uint8_t *out);

#ifdef DMRDATATX_IMPLEMENTATION

#ifndef DMRDATATX_COLD
#define DMRDATATX_COLD
#endif

DMRDATATX_COLD static uint16_t ddtxCrc16(const uint8_t *p, int n)
{
	uint16_t crc = 0;

	for (int i = 0; i < n; i++)
	{
		crc ^= (uint16_t)(p[i] << 8);
		for (int b = 0; b < 8; b++)
		{
			crc = (uint16_t)((crc & 0x8000U) ? ((crc << 1) ^ 0x1021U) : (crc << 1));
		}
	}
	return (uint16_t)(~crc ^ 0xCCCCU);// inverted, and the data header CRC mask
}

// CRC-32 of a data message (ETSI TS 102 361-1 B.3.9): the octets taken in pairs, the second of each pair first
DMRDATATX_COLD static uint32_t ddtxCrc32(const uint8_t *p, int n)
{
	uint32_t crc = 0;

	for (int i = 0; i < n; i += 2)
	{
		for (int k = 1; k >= 0; k--)
		{
			uint8_t v = (((i + k) < n) ? p[i + k] : 0U);

			crc ^= ((uint32_t)v << 24);
			for (int b = 0; b < 8; b++)
			{
				crc = ((crc & 0x80000000U) ? ((crc << 1) ^ 0x04C11DB7U) : (crc << 1));
			}
		}
	}
	return crc;
}

DMRDATATX_COLD static void ddtxPut32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

DMRDATATX_COLD int dmrDataTxBuild(uint8_t kind, uint32_t srcId, uint32_t dstId, bool group, const char *text, double lat, double lon,
		uint8_t sequence, uint8_t *out)
{
	uint8_t msg[DMRDATATX_MAX_BURSTS * DMRDATATX_BURST_BYTES];
	uint8_t *app = &msg[28];// after the IPv4 and UDP headers
	int appLen = 0;
	int msgLen;
	int blocks;
	int pad;
	uint16_t port = ((kind == DMRDATATX_TMS) ? 4007U : 4001U);// LRRP and LRRP request share 4001
	uint32_t sum = 0;
	const int maxApp = (int)(sizeof(msg) - DMRDATATX_BURST_BYTES - 28 - 4);// header burst, IP + UDP, CRC-32

	srcId &= 0xFFFFFFU;
	dstId &= 0xFFFFFFU;
	memset(msg, 0, sizeof(msg));

	if (kind == DMRDATATX_TMS)
	{
		static const uint8_t TMS_HEAD[] = { 0xA0, 0x00, 0x80, 0x04, 0x0D, 0x00, 0x0A, 0x00 };
		int n = 0;

		memcpy(&app[2], TMS_HEAD, sizeof(TMS_HEAD));
		app[4] = (uint8_t)(0x80U | (sequence & 0x1FU));
		appLen = (2 + (int)sizeof(TMS_HEAD));
		while ((text != NULL) && (text[n] != 0) && ((appLen + 2) <= maxApp))
		{
			app[appLen++] = (uint8_t)text[n++];// UTF-16LE: the ASCII code, then 0
			app[appLen++] = 0;
		}
		if ((text != NULL) && (text[n] != 0))
		{
			return 0;// too long
		}
		app[0] = (uint8_t)((appLen - 2) >> 8);// the length of what follows it
		app[1] = (uint8_t)(appLen - 2);
	}
	else if (kind == DMRDATATX_LRRP_REQ)
	{
		// LRRP Immediate Location Request: ask the destination radio for its position. It replies with a 0x07
		// immediate location report (the same packet this radio sends above), which dmrData.c receives and logs.
		app[0] = 0x05;// immediate location request
		app[2] = 0x22;// request ID: 4 bytes (the reply echoes it)
		app[3] = 0x04;
		app[4] = 0x00;
		app[5] = 0x00;
		app[6] = 0x00;
		app[7] = sequence;
		appLen = 8;
		app[1] = (uint8_t)(appLen - 2);
	}
	else
	{
		int64_t la = (int64_t)((lat / 180.0) * 4294967296.0);
		int64_t lo = (int64_t)((lon / 360.0) * 4294967296.0);

		if (la > 0x7FFFFFFFLL)
		{
			la = 0x7FFFFFFFLL;
		}
		if (lo > 0x7FFFFFFFLL)
		{
			lo = 0x7FFFFFFFLL;
		}
		app[0] = 0x07;// immediate location response
		app[2] = 0x22;// request ID: 4 bytes
		app[3] = 0x04;
		app[4] = 0x00;
		app[5] = 0x00;
		app[6] = 0x00;
		app[7] = sequence;
		app[8] = 0x66;// point 2D: latitude, longitude
		ddtxPut32(&app[9], (uint32_t)(int32_t)la);
		ddtxPut32(&app[13], (uint32_t)(int32_t)lo);
		appLen = 17;
		app[1] = (uint8_t)(appLen - 2);
	}

	// UDP
	msg[20] = (uint8_t)(port >> 8);
	msg[21] = (uint8_t)port;
	msg[22] = (uint8_t)(port >> 8);
	msg[23] = (uint8_t)port;
	msg[24] = (uint8_t)((8 + appLen) >> 8);
	msg[25] = (uint8_t)(8 + appLen);
	// UDP checksum 0: not used (allowed on IPv4)

	// IPv4
	msgLen = (28 + appLen);
	msg[0] = 0x45;
	msg[2] = (uint8_t)(msgLen >> 8);
	msg[3] = (uint8_t)msgLen;
	msg[5] = sequence;// identification
	msg[8] = 64;// TTL
	msg[9] = 17;// UDP
	ddtxPut32(&msg[12], (0x0C000000U | srcId));
	ddtxPut32(&msg[16], ((group ? 0xE1000000U : 0x0C000000U) | dstId));
	for (int i = 0; i < 20; i += 2)
	{
		sum += (((uint32_t)msg[i] << 8) | msg[i + 1]);
	}
	while (sum >> 16)
	{
		sum = ((sum & 0xFFFFU) + (sum >> 16));
	}
	sum = (~sum & 0xFFFFU);
	msg[10] = (uint8_t)(sum >> 8);
	msg[11] = (uint8_t)sum;

	// blocks: the message, pad octets, the CRC-32 in the last 4 bytes
	blocks = ((msgLen + 4 + (DMRDATATX_BURST_BYTES - 1)) / DMRDATATX_BURST_BYTES);
	if ((blocks + 1) > DMRDATATX_MAX_BURSTS)
	{
		return 0;
	}
	pad = ((blocks * DMRDATATX_BURST_BYTES) - 4 - msgLen);
	{
		int n = ((blocks * DMRDATATX_BURST_BYTES) - 4);
		uint32_t crc = ddtxCrc32(msg, n);

		msg[n] = (uint8_t)crc;
		msg[n + 1] = (uint8_t)(crc >> 8);
		msg[n + 2] = (uint8_t)(crc >> 16);
		msg[n + 3] = (uint8_t)(crc >> 24);
	}

	// the data header
	memset(out, 0, DMRDATATX_BURST_BYTES);
	out[0] = (uint8_t)((group ? 0x80U : 0x00U) | (((pad >> 4) & 1) << 4) | 0x02U);// G/I, no response, POC bit 4, DPF 2 (unconfirmed)
	out[1] = (uint8_t)((4U << 4) | (pad & 0x0F));// SAP 4: IP, POC
	out[2] = (uint8_t)(dstId >> 16);
	out[3] = (uint8_t)(dstId >> 8);
	out[4] = (uint8_t)dstId;
	out[5] = (uint8_t)(srcId >> 16);
	out[6] = (uint8_t)(srcId >> 8);
	out[7] = (uint8_t)srcId;
	out[8] = (uint8_t)(0x80U | (uint32_t)blocks);// full message, blocks to follow
	out[9] = 0x08;// fragment sequence number: the last (only) one
	{
		uint16_t crc = ddtxCrc16(out, 10);

		out[10] = (uint8_t)(crc >> 8);
		out[11] = (uint8_t)crc;
	}
	memcpy(&out[DMRDATATX_BURST_BYTES], msg, ((size_t)blocks * DMRDATATX_BURST_BYTES));

	return (blocks + 1);
}

#endif // DMRDATATX_IMPLEMENTATION

#endif
