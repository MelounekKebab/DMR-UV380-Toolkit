/*
 * DMR voice decryption (receive only): Motorola Enhanced Privacy, 40-bit ARC4 ("DMRA", air interface ALG 0x21).
 *
 * This is a from-scratch implementation of what dsd-fme (src/dsd_mbe.c processMbeFrame() DMR RC4 block,
 * src/crypt-rc4.c rc4_voice_decrypt(), src/dmr_pi.c, src/dmr_le.c dmr_alg_refresh()/LFSR()) does, verified
 * offline against the user's real dsd-fme logs (see arc4-notes/01_dsdfme_dmr_arc4.md). The facts it is built on:
 *
 *  1. A DMR voice burst (60 ms) carries THREE 72 bit AMBE+2 frames (A, B, C). The HR-C6000 hands the MCU those
 *     27 bytes. A voice superframe is 6 bursts (VOICE A..F, rxDataType & 7 = 1..6) = 18 AMBE frames = 360 ms.
 *  2. A call starts with Voice LC Header x3, then ONE Privacy Indicator (PI) header
 *     [ALG][FID 0x10][KID][MI x4][DST x3][CRC16], then the first voice burst (VOICE A). ALG low 3 bits == 1
 *     means RC4. The 32 bit Message Indicator (MI) of the PI header belongs to the FIRST superframe.
 *  3. RC4 key = 5 key bytes || 4 MI bytes (MI big endian, PI bytes 3..6). Standard KSA, then the first 256
 *     PRGA output bytes are discarded; the next 126 bytes are the keystream of that superframe. AMBE frame k
 *     (0..17) of the superframe is XORed with keystream bytes [7k, 7k+7). The 49 info bits (after FEC, before
 *     the vocoder) are packed MSB first into 7 bytes; bit 48 is the MSB of byte 6 (the other 7 bits of that
 *     keystream byte are wasted).
 *  4. After every superframe the transmitter advances the MI with a 32 bit LFSR (x^32 + x^4 + x^2 + 1, 32
 *     steps) and the keystream restarts at offset 0 of a NEW RC4 stream keyed with the new MI.
 *  5. dsd-fme leaves frames untouched (but still lets them use up their keystream slot) when the received
 *     frame is the standard AMBE silence frame or bits 24..43 are all zero.
 *
 * Because the keystream position of every burst follows from (MI of its superframe, burst position 1..6), this
 * file computes the keystream of each burst when the burst is RECEIVED (interrupt, producer) and the decoder
 * (task, consumer) just XORs it in. A burst the decoder skips, delays or loses therefore never shifts the
 * keystream of the other bursts. The superframe number is tracked from the burst positions AND the arrival
 * time (bursts of one slot are exactly 60 ms apart), so even a loss of several superframes keeps the MI chain
 * aligned as long as the signal comes back within DMR_PRIVACY_CALL_GAP_MS.
 *
 * RAM and flash are both nearly full on this radio: there is a single 256 byte RC4 scratch array (rc4S) that the
 * interrupt uses for every burst and the debug helpers borrow inside a critical section, and the helpers that
 * only the debug screen needs live in the .hiconst section after the codec (DMR_PRIVACY_COLD).
 */
#include <string.h>
#include <FreeRTOS.h>
#include <task.h>
#include "functions/dmrPrivacy.h"
#include "functions/settings.h"
#include "functions/ticks.h"

#define DMR_PRIVACY_CALL_GAP_MS      1000U// no voice burst for this long: the call is over, a new PI header is needed
#define DMR_PRIVACY_BURST_MS         60U// one slot repeats every 60 ms
#define DMR_PRIVACY_MAX_ROLLS        32// most MI rolls done for one burst (a gap this long can't happen inside a call)
#define DMR_PRIVACY_RC4_DROP         256U
#define DMR_PRIVACY_KEY_BYTES        5U
#define DMR_PRIVACY_RC4_KEY_BYTES    9U// 5 key bytes + 4 MI bytes
#define DMR_PRIVACY_ALIGN_MAX_SHIFT  12// +- AMBE frames tried by dmrPrivacyDiagAlign()

// ---- state shared by the interrupt (producer) and the HR-C6000 task (consumer) ----
static dmrPrivacyDiag_t diag;
static dmrBurstCrypto_t burst;
static bool burstValid = false;

static uint8_t rc4S[256];// RC4 state scratch: the interrupt's, borrowed by the debug helpers inside a critical section

static const uint8_t *cryptoKeyForKid(uint8_t kid);
static const uint8_t *rxTableKey = NULL;// key from the table for the call being received (KID match), NULL = the menu key

static int32_t refIdx = -1;// absolute voice burst index (since the PI header) of the last burst accepted; -1 = the PI header
static uint32_t refMs = 0;// when that was
static int32_t sfAbs = 0;// absolute superframe number of the last accepted burst

// first superframe captured after the PI header, kept for dmrPrivacyDiagAlign()
static uint8_t capCipher[DMR_PRIVACY_FRAMES_PER_SUPERFRAME][7];
static uint32_t capMask = 0;
static bool capOpen = false;// true from the PI header until the first frame of superframe 1 is decoded

// plausibility aggregation per superframe (consumer side)
static int16_t aggSf = -1;
static int32_t aggSum = 0;
static uint16_t aggN = 0;

// ---- AMBE+2 plausibility ----
// Weights (1/16 bit units) of "bit i is 1" / "bit i is 0" for a REAL decrypted AMBE+2 49 bit frame, measured on
// 6482 plaintext frames decoded by dsd-fme from the user's own calls with the correct key. Random (wrongly
// decrypted) frames score about -33 per frame, real frames about +30; summed over a superframe (18 frames)
// the two are separated by more than 3.5 standard deviations.
static const int8_t W1[49] =
{
	  10,   0,   5,   5,  -6, -15, -14, -16, -15,  -9,   2,  -2,   4,   3,  -3,  -2,  -2,  -7,   0,   4,
	  -4,  -7,  -3,  -2,  -5,  -5,  -5,   1,   0,   2,   2,   1,  -1,  -2,  -3, -23,   1,   4,  -5,  -5,
	   2,   3,   3,  -1,   0,  -1,   0,   0,   0
};
static const int8_t W0[49] =
{
	 -19,   0,  -6,  -6,   5,   9,   9,   9,   9,   6,  -2,   2,  -5,  -4,   3,   2,   2,   5,   0,  -5,
	   3,   5,   3,   2,   4,   4,   4,  -1,   0,  -2,  -2,  -1,   1,   2,   3,  11,  -1,  -5,   4,   4,
	  -2,  -3,  -4,   1,   0,   1,   0,   0,   0
};

// The standard AMBE+2 silence frame 0xF801A99F8CE080 (49 bits MSB first), as dsd-fme's ambe_silence[].
static const uint8_t AMBE_SILENCE[7] = { 0xF8, 0x01, 0xA9, 0x9F, 0x8C, 0xE0, 0x80 };

static int32_t frameScore(const uint8_t packed[7])
{
	int32_t score = 0;
	int i;

	for (i = 0; i < 49; i++)
	{
		score += (((packed[i >> 3] >> (7 - (i & 7))) & 1) ? W1[i] : W0[i]);
	}

	return score;
}

// 49 bits (0/1 each) -> 7 bytes, MSB first; bit 48 ends up as the MSB of byte 6 (same as dsd-fme pack_ambe()).
static void packAmbe(const uint16_t bits[49], uint8_t packed[7])
{
	int i;

	memset(packed, 0, 7);
	for (i = 0; i < 49; i++)
	{
		if (bits[i] & 1)
		{
			packed[i >> 3] |= (uint8_t)(0x80 >> (i & 7));
		}
	}
}

// 7 bytes -> 49 bits (same as dsd-fme unpack_ambe(): only the MSB of byte 6 is used).
static void unpackAmbe(const uint8_t packed[7], uint16_t bits[49])
{
	int i;

	for (i = 0; i < 49; i++)
	{
		bits[i] = (uint16_t)((packed[i >> 3] >> (7 - (i & 7))) & 1);
	}
}

// ---- RC4 / MI ----

// RC4 KSA with key[i % keyLen]; leaves the permutation in S.
static void rc4Init(uint8_t *S, const uint8_t *key, unsigned keyLen)
{
	unsigned i, j = 0;
	uint8_t t;

	for (i = 0; i < 256; i++)
	{
		S[i] = (uint8_t)i;
	}

	for (i = 0; i < 256; i++)
	{
		j = (j + S[i] + key[i % keyLen]) & 0xFF;
		t = S[i];
		S[i] = S[j];
		S[j] = t;
	}
}

// RC4 PRGA state
typedef struct
{
	unsigned a;
	unsigned b;
} rc4Pos_t;

static uint8_t rc4Next(uint8_t *S, rc4Pos_t *p)
{
	uint8_t t;

	p->a = (p->a + 1) & 0xFF;
	p->b = (p->b + S[p->a]) & 0xFF;
	t = S[p->a];
	S[p->a] = S[p->b];
	S[p->b] = t;

	return S[(S[p->a] + S[p->b]) & 0xFF];
}

// RC4 keystream: KSA, then the first 'drop' PRGA bytes are discarded and the next outLen returned.
static void rc4Keystream(uint8_t *S, const uint8_t *key, unsigned keyLen, unsigned drop, uint8_t *out, unsigned outLen)
{
	rc4Pos_t pos = { 0, 0 };
	unsigned c;

	rc4Init(S, key, keyLen);

	for (c = 0; c < drop; c++)
	{
		(void)rc4Next(S, &pos);
	}

	for (c = 0; c < outLen; c++)
	{
		out[c] = rc4Next(S, &pos);
	}
}

// MI of the next superframe: 32 steps of x^32 + x^4 + x^2 + 1 (dsd-fme LFSR()), MI as a big endian 32 bit number.
static void rollMI(uint8_t mi[4])
{
	uint32_t lfsr = ((uint32_t)mi[0] << 24) | ((uint32_t)mi[1] << 16) | ((uint32_t)mi[2] << 8) | (uint32_t)mi[3];
	int i;

	for (i = 0; i < 32; i++)
	{
		uint32_t bit = ((lfsr >> 31) ^ (lfsr >> 3) ^ (lfsr >> 1)) & 1U;

		lfsr = (lfsr << 1) | bit;
	}

	mi[0] = (uint8_t)(lfsr >> 24);
	mi[1] = (uint8_t)(lfsr >> 16);
	mi[2] = (uint8_t)(lfsr >> 8);
	mi[3] = (uint8_t)lfsr;
}

const uint8_t *dmrPrivacyRxKey(void)
{
	return rxTableKey;
}

bool dmrPrivacyIsEnabled(void)
{
	return (nonVolatileSettings.dmrPrivacyAlgo != DMR_PRIVACY_ALGO_RX_OFF);// TA8BMO: on unless switched off
}

// ---- producer side ----

void dmrPrivacyNotePIHeader(const uint8_t pi[12], uint8_t reg0x51)
{
	diag.piBursts++;
	memcpy(diag.piRaw, pi, 12);
	diag.piReg51 = reg0x51;

	// ALG low 3 bits == 1 (RC4) with the Motorola/DMRA feature ID 0x10, exactly what dsd-fme's dmr_pi() accepts
	if (((pi[0] & 0x07) != 0x01) || (pi[1] != 0x10))
	{
		return;
	}

	diag.piArc4++;

	// The same header seen again while its call is still running (e.g. repeated) must not restart the call. Once the
	// call has been quiet for longer than the gap it is over, so an identical MI after that belongs to a NEW call.
	if (diag.callValid && (memcmp(&pi[3], diag.mi0, 4) == 0) && ((ticksGetMillis() - refMs) <= DMR_PRIVACY_CALL_GAP_MS))
	{
		return;
	}

	diag.piAccepted++;
	rxTableKey = cryptoKeyForKid(pi[2]);
	if (rxTableKey == NULL)
	{
		// no key with this KID: the channel's key
		int s = dmrCryptoSlotForCurrentChannel();

		rxTableKey = ((s != 0) ? dmrCryptoGet()->keys[s - 1].key : NULL);
	}
	memcpy(diag.mi0, &pi[3], 4);
	memcpy(diag.mi, &pi[3], 4);
	diag.callValid = true;
	diag.sf = 0;
	diag.lastSeq = 0;
	burstValid = false;
	refIdx = -1;// the PI header sits right before the first voice burst
	refMs = ticksGetMillis();
	sfAbs = 0;
	capMask = 0;
	capOpen = true;
	aggSf = -1;
	aggSum = 0;
	aggN = 0;
}

void dmrPrivacyNoteEvent(dmrPrivacyEvent_t event)
{
	if ((unsigned)event < NUM_DMR_PRIVACY_EVENTS)
	{
		diag.events[event]++;
	}
}

void dmrPrivacyNoteVoiceBurst(uint8_t sequenceNumber, bool previousStillPending)
{
	uint32_t now = ticksGetMillis();
	uint32_t dt = (now - refMs);

	diag.voiceBursts++;
	if (previousStillPending)
	{
		diag.events[DMR_PRIVACY_EVENT_AUDIO_OVERRUN]++;
	}

	burstValid = false;

	if ((sequenceNumber < 1) || (sequenceNumber > DMR_PRIVACY_BURSTS_PER_SUPERFRAME))
	{
		return;
	}

	if (diag.callValid && (dt > DMR_PRIVACY_CALL_GAP_MS))
	{
		// no voice for a while: the call (and its MI chain) is over, the next one brings its own PI header
		diag.callValid = false;
		diag.callTimeouts++;
	}

	if (diag.callValid)
	{
		// Absolute burst number since the PI header. Time says how many 60 ms slots went by; the burst position
		// must agree with that, otherwise (jitter, a stream that isn't continuous) fall back on the position alone.
		int32_t d = (int32_t)((dt + (DMR_PRIVACY_BURST_MS / 2U)) / DMR_PRIVACY_BURST_MS);
		int32_t cand = refIdx + d;
		int32_t idx;
		int32_t newSf;
		int32_t rolls;

		if ((d >= 1) && (cand >= 0) && ((cand % DMR_PRIVACY_BURSTS_PER_SUPERFRAME) == ((int32_t)sequenceNumber - 1)))
		{
			idx = cand;
		}
		else
		{
			int32_t p0 = ((refIdx >= 0) ? (refIdx % DMR_PRIVACY_BURSTS_PER_SUPERFRAME) : (DMR_PRIVACY_BURSTS_PER_SUPERFRAME - 1));
			int32_t dist = ((int32_t)sequenceNumber - 1) - p0;

			if (dist <= 0)
			{
				dist += DMR_PRIVACY_BURSTS_PER_SUPERFRAME;
			}
			idx = refIdx + dist;
		}

		if (idx != (refIdx + 1))
		{
			diag.seqJumps++;// a burst went missing (or arrived out of step)
		}

		newSf = idx / DMR_PRIVACY_BURSTS_PER_SUPERFRAME;
		rolls = newSf - sfAbs;
		if (rolls > DMR_PRIVACY_MAX_ROLLS)
		{
			rolls = DMR_PRIVACY_MAX_ROLLS;
		}

		while (rolls > 0)
		{
			rollMI(diag.mi);
			diag.superframes++;
			rolls--;
		}

		refIdx = idx;
		sfAbs = newSf;
		diag.sf = (uint8_t)newSf;
		diag.lastSeq = sequenceNumber;
	}

	refMs = now;

	if (!diag.callValid)
	{
		if (dmrPrivacyIsEnabled())
		{
			diag.noPiBursts++;
		}
		return;
	}

	if ((!dmrPrivacyIsEnabled()) || (rxTableKey == NULL))
	{
		return;
	}

	// Keystream of this burst: RC4(key || MI of its superframe), 256 bytes dropped, then burst position (seq - 1) x 21
	// bytes further on. Computed from scratch every burst (about 640 RC4 steps, well under 0.1 ms) so no keystream
	// table has to be kept in RAM and a key edited in the menu takes effect immediately.
	{
		uint8_t key[DMR_PRIVACY_RC4_KEY_BYTES];

		memcpy(&key[0], rxTableKey, DMR_PRIVACY_KEY_BYTES);
		memcpy(&key[DMR_PRIVACY_KEY_BYTES], diag.mi, 4);
		rc4Keystream(rc4S, key, DMR_PRIVACY_RC4_KEY_BYTES, DMR_PRIVACY_RC4_DROP + ((unsigned)(sequenceNumber - 1) * DMR_PRIVACY_BURST_KS_BYTES),
				burst.ks, DMR_PRIVACY_BURST_KS_BYTES);
	}

	burst.seq = sequenceNumber;
	burst.sf = diag.sf;
	burstValid = true;
	diag.cryptoBursts++;
}

// ---- consumer side ----

const dmrBurstCrypto_t *dmrPrivacyGetBurstCrypto(void)
{
	return (burstValid ? &burst : NULL);
}

static void finishSuperframe(void)
{
	if (aggN >= 6)
	{
		bool ok = (aggSum > 0);

		memmove(&diag.sfHistory[0], &diag.sfHistory[1], 7);
		diag.sfHistory[7] = (ok ? 1U : 2U);
		diag.lastSfScore = (aggSum / (int32_t)aggN);

		if (ok)
		{
			diag.sfOk++;
		}
		else
		{
			diag.sfBad++;
		}
	}

	aggSum = 0;
	aggN = 0;
}

void dmrPrivacyDecryptFrame(uint16_t ambeBits[49], const dmrBurstCrypto_t *crypto, int frameInBurst)
{
	uint8_t packed[7];
	const uint8_t *ks;
	int i;

	if ((crypto == NULL) || (frameInBurst < 0) || (frameInBurst >= DMR_PRIVACY_FRAMES_PER_BURST))
	{
		return;
	}

	if (frameInBurst == 0)
	{
		diag.burstsConsumed++;
	}

	packAmbe(ambeBits, packed);

	// keep the first superframe of the call for dmrPrivacyDiagAlign()
	if (crypto->sf != 0)
	{
		capOpen = false;
	}
	else if (capOpen)
	{
		int idx = (((int)crypto->seq - 1) * DMR_PRIVACY_FRAMES_PER_BURST) + frameInBurst;

		if ((idx >= 0) && (idx < DMR_PRIVACY_FRAMES_PER_SUPERFRAME))
		{
			memcpy(capCipher[idx], packed, 7);
			capMask |= (1UL << idx);
		}
	}

	// dsd-fme: the standard silence frame, or 20 zero bits at 24..43, are left as received
	{
		bool gated = (memcmp(packed, AMBE_SILENCE, 7) == 0);

		if (gated == false)
		{
			gated = true;
			for (i = 24; i < 44; i++)
			{
				if (ambeBits[i] & 1)
				{
					gated = false;
					break;
				}
			}
		}

		if (gated)
		{
			diag.framesGated++;
			return;
		}
	}

	ks = &crypto->ks[frameInBurst * DMR_PRIVACY_FRAME_KS_BYTES];
	for (i = 0; i < 7; i++)
	{
		packed[i] ^= ks[i];
	}
	packed[6] &= 0x80;// only bit 48 is part of the frame
	unpackAmbe(packed, ambeBits);
	diag.framesDecrypted++;

	// plausibility of the result, per superframe
	if (aggSf != (int16_t)crypto->sf)
	{
		finishSuperframe();
		aggSf = (int16_t)crypto->sf;
	}
	aggSum += frameScore(packed);
	aggN++;
}

// ---- debug screen ----

const dmrPrivacyDiag_t *dmrPrivacyGetDiag(void)
{
	return &diag;
}

DMR_PRIVACY_COLD void dmrPrivacyResetDiag(void)
{
	diag.piBursts = 0;
	diag.piArc4 = 0;
	diag.piAccepted = 0;
	diag.voiceBursts = 0;
	diag.cryptoBursts = 0;
	diag.noPiBursts = 0;
	diag.superframes = 0;
	diag.seqJumps = 0;
	diag.callTimeouts = 0;
	memset(diag.events, 0, sizeof(diag.events));
	diag.framesDecrypted = 0;
	diag.framesGated = 0;
	diag.burstsConsumed = 0;
	diag.lastSfScore = 0;
	diag.sfOk = 0;
	diag.sfBad = 0;
	memset(diag.sfHistory, 0, sizeof(diag.sfHistory));
	aggSum = 0;
	aggN = 0;
}

DMR_PRIVACY_COLD bool dmrPrivacySelfTest(void)
{
	// Reference values from an independent implementation (Python, validated against 371 of 373 PI C- lines
	// in real dsd-fme logs): key 88DE63B729, MI 5E00D751, superframe 1 keystream bytes 0..20; the MI one LFSR
	// step later (0DB63A6C) and its first 7 keystream bytes.
	static const uint8_t key[5] = { 0x88, 0xDE, 0x63, 0xB7, 0x29 };
	static const uint8_t mi0[4] = { 0x5E, 0x00, 0xD7, 0x51 };
	static const uint8_t mi1Expected[4] = { 0x0D, 0xB6, 0x3A, 0x6C };
	static const uint8_t ks0Expected[21] =
	{
		0x80, 0xAF, 0xFF, 0xF1, 0xCE, 0xC6, 0xA2, 0x18, 0x39, 0xA0, 0x37, 0x17, 0xD7, 0xF2, 0x20, 0xE6, 0xE7, 0x3D, 0x31, 0x14, 0x61
	};
	static const uint8_t ks1Expected[7] = { 0x37, 0xBE, 0x46, 0xCE, 0x76, 0xE1, 0x28 };
	uint8_t rc4Key[DMR_PRIVACY_RC4_KEY_BYTES];
	uint8_t ks[21];
	uint8_t mi[4];
	uint16_t bits[49];
	uint8_t packed[7];
	uint8_t packed2[7];
	int i;
	bool ok = true;

	memcpy(&rc4Key[0], key, 5);
	memcpy(&rc4Key[5], mi0, 4);

	taskENTER_CRITICAL();// rc4S is also used by the interrupt
	rc4Keystream(rc4S, rc4Key, DMR_PRIVACY_RC4_KEY_BYTES, DMR_PRIVACY_RC4_DROP, ks, 21);
	ok = ok && (memcmp(ks, ks0Expected, 21) == 0);

	memcpy(mi, mi0, 4);
	rollMI(mi);
	ok = ok && (memcmp(mi, mi1Expected, 4) == 0);

	memcpy(&rc4Key[5], mi, 4);
	rc4Keystream(rc4S, rc4Key, DMR_PRIVACY_RC4_KEY_BYTES, DMR_PRIVACY_RC4_DROP, ks, 7);
	ok = ok && (memcmp(ks, ks1Expected, 7) == 0);
	taskEXIT_CRITICAL();

	// 49 bit pack/unpack round trip, and the packed layout dsd-fme uses
	for (i = 0; i < 49; i++)
	{
		bits[i] = (uint16_t)(((i * 7) + (i >> 2)) & 1);
	}
	bits[0] = 1;
	bits[48] = 1;
	packAmbe(bits, packed);
	ok = ok && ((packed[0] & 0x80) != 0) && ((packed[6] & 0x80) != 0) && ((packed[6] & 0x7F) == 0);
	unpackAmbe(packed, bits);
	packAmbe(bits, packed2);
	ok = ok && (memcmp(packed, packed2, 7) == 0);

	return ok;
}

// Tries the MI of the PI header rolled 0..2 times, and the keystream of every frame shifted by -12..+12 AMBE frames,
// on the first superframe captured after the last PI header, and scores how much the result looks like speech.
DMR_PRIVACY_COLD void dmrPrivacyDiagAlign(dmrPrivacyAlign_t *result)
{
	enum { NUM_SHIFTS = (2 * DMR_PRIVACY_ALIGN_MAX_SHIFT) + 1 };
	int miIdx, f, n = 0;
	int32_t stdSum = 0, bestSum = 0;
	int stdN = 0, bestN = 0;
	bool haveBest = false;
	uint8_t mi[4];
	uint8_t key[DMR_PRIVACY_RC4_KEY_BYTES];

	memset(result, 0, sizeof(*result));

	for (f = 0; f < DMR_PRIVACY_FRAMES_PER_SUPERFRAME; f++)
	{
		if (capMask & (1UL << f))
		{
			n++;
		}
	}

	if (n < 6)
	{
		return;
	}

	if (rxTableKey == NULL)
	{
		return;
	}
	memcpy(&key[0], rxTableKey, DMR_PRIVACY_KEY_BYTES);
	memcpy(mi, diag.mi0, 4);

	for (miIdx = 0; miIdx < 3; miIdx++)
	{
		int32_t sums[NUM_SHIFTS];
		uint8_t cnts[NUM_SHIFTS];
		rc4Pos_t pos = { 0, 0 };
		uint8_t blk[7];
		int j, r, shift;

		memset(sums, 0, sizeof(sums));
		memset(cnts, 0, sizeof(cnts));
		memcpy(&key[DMR_PRIVACY_KEY_BYTES], mi, 4);

		taskENTER_CRITICAL();// rc4S is also used by the interrupt
		rc4Init(rc4S, key, DMR_PRIVACY_RC4_KEY_BYTES);

		// keystream block j (7 bytes at stream offset 256 + 7j) is the one frame (j - shift) would use
		for (j = -DMR_PRIVACY_ALIGN_MAX_SHIFT; j < (DMR_PRIVACY_FRAMES_PER_SUPERFRAME + DMR_PRIVACY_ALIGN_MAX_SHIFT); j++)
		{
			// advance the stream to the start of block j (the first block starts after the 256 dropped bytes
			// minus 12 blocks, which is simply earlier in the same stream)
			if (j == -DMR_PRIVACY_ALIGN_MAX_SHIFT)
			{
				int skip = ((int)DMR_PRIVACY_RC4_DROP - (DMR_PRIVACY_ALIGN_MAX_SHIFT * DMR_PRIVACY_FRAME_KS_BYTES));

				while (skip-- > 0)
				{
					(void)rc4Next(rc4S, &pos);
				}
			}

			for (r = 0; r < 7; r++)
			{
				blk[r] = rc4Next(rc4S, &pos);
			}

			for (f = 0; f < DMR_PRIVACY_FRAMES_PER_SUPERFRAME; f++)
			{
				if (capMask & (1UL << f))
				{
					shift = (j - f);

					if ((shift >= -DMR_PRIVACY_ALIGN_MAX_SHIFT) && (shift <= DMR_PRIVACY_ALIGN_MAX_SHIFT))
					{
						uint8_t plain[7];

						for (r = 0; r < 7; r++)
						{
							plain[r] = (uint8_t)(capCipher[f][r] ^ blk[r]);
						}
						plain[6] &= 0x80;

						sums[shift + DMR_PRIVACY_ALIGN_MAX_SHIFT] += frameScore(plain);
						cnts[shift + DMR_PRIVACY_ALIGN_MAX_SHIFT]++;
					}
				}
			}
		}
		taskEXIT_CRITICAL();

		for (shift = 0; shift < NUM_SHIFTS; shift++)
		{
			int cnt = cnts[shift];
			int32_t sum = sums[shift];

			if (cnt < 6)
			{
				continue;
			}

			if ((miIdx == 0) && (shift == DMR_PRIVACY_ALIGN_MAX_SHIFT))
			{
				stdSum = sum;
				stdN = cnt;
			}

			// compare means without dividing: sum/cnt > bestSum/bestN
			if ((haveBest == false) || ((sum * bestN) > (bestSum * cnt)))
			{
				bestSum = sum;
				bestN = cnt;
				haveBest = true;
				result->bestMiIdx = (int8_t)miIdx;
				result->bestShift = (int8_t)(shift - DMR_PRIVACY_ALIGN_MAX_SHIFT);
			}
		}

		rollMI(mi);
	}

	if (haveBest)
	{
		result->valid = true;
		result->frames = (uint8_t)n;
		result->bestScore = (int16_t)(bestSum / bestN);
		result->stdScore = (int16_t)((stdN > 0) ? (stdSum / stdN) : 0);
	}
}

// =====================================================================================================================
// TA8BMO: encrypted transmission (Motorola Enhanced Privacy, ARC4 40 bit) and the key / channel table.
//
// The table (dmrCryptoConfig_t) keeps 5 keys (key, KID, name) and which key each channel (and VFO A / B) sends with;
// 0 = not encrypted. It lives in its own 4KB sector of the external flash, the PC app (tools/heardlog) reads and writes
// it over USB (usb_com.c, areas DMR_CRYPTO_CPS_*). The receive side also uses it: a PI header whose KID matches one
// of the 5 keys is decrypted with that key, even when "Force ARC4" is off.
//
// Sending: at the start of a voice transmission (HR-C6000 TX_START_1) dmrPrivacyTxPrepare() looks up the channel's
// key and picks a new MI. The voice LC gets the privacy service option, the third LC header is replaced by the PI
// header (ALG 0x21, FID 0x10, KID, MI), and every AMBE+2 frame is XORed with the same keystream the receive side
// uses: RC4(key || MI of the superframe), 256 bytes dropped, 21 bytes per burst position. The 72 bit frame the
// vocoder hands over is taken apart (initFrame(), as for receiving), the 49 data bits encrypted, and it is put back
// together with its Golay codes, PN scrambling and interleaving (ambeEncodeFrame(), the inverse of initFrame()).
// Silence frames are sent as they are (the receive side leaves them alone).
// =====================================================================================================================
#include "hardware/SPI_Flash.h"
#include "user_interface/uiGlobals.h"
#include "user_interface/menuSystem.h"

void initFrame(uint8_t *indata, uint16_t bitbufferDecode[49]);// codec.c

static dmrCryptoConfig_t cryptoCfg __attribute__((section(".ccmbss")));
static bool cryptoLoaded = false;

static struct
{
	bool    active;
	bool    firstBurst;
	uint8_t key[DMR_PRIVACY_KEY_BYTES];
	uint8_t kid;
	uint8_t mi[4];// MI of the superframe being sent
	uint8_t mi0[4];// MI of the PI header
} txc;

static uint32_t cryptoSum(const dmrCryptoConfig_t *c)
{
	const uint8_t *p = (const uint8_t *)c;
	uint32_t s = 0x444D524BU;

	for (uint32_t i = 0; i < offsetof(dmrCryptoConfig_t, sum); i++)
	{
		s = ((s << 5) | (s >> 27)) ^ p[i];
	}
	return s;
}

static bool cryptoFlashOk(void)
{
	return ((flashChipPartNumber == 0x4018U) || (flashChipPartNumber == 0x7018U));
}

void dmrCryptoEnsureLoaded(void)
{
	if (cryptoLoaded)
	{
		return;
	}

	if ((cryptoFlashOk() == false) || (SPI_Flash_read(DMR_CRYPTO_FLASH_ADDR, (uint8_t *)&cryptoCfg, sizeof(cryptoCfg)) == false) ||
			(cryptoCfg.magic != DMR_CRYPTO_MAGIC) || (cryptoCfg.version != DMR_CRYPTO_VERSION) || (cryptoCfg.sum != cryptoSum(&cryptoCfg)))
	{
		memset(&cryptoCfg, 0, sizeof(cryptoCfg));
		cryptoCfg.magic = DMR_CRYPTO_MAGIC;
		cryptoCfg.version = DMR_CRYPTO_VERSION;
		cryptoCfg.numChannels = DMR_CRYPTO_CHANNELS;
		cryptoCfg.keySize = sizeof(dmrCryptoKey_t);
		for (int i = 0; i < DMR_CRYPTO_KEYS; i++)
		{
			cryptoCfg.keys[i].kid = (uint8_t)(i + 1);
		}
		cryptoCfg.sum = cryptoSum(&cryptoCfg);
	}
	cryptoLoaded = true;
}

const dmrCryptoConfig_t *dmrCryptoGet(void)
{
	dmrCryptoEnsureLoaded();
	return &cryptoCfg;
}

// Over USB: read / write the RAM copy byte by byte, save it to the flash
bool dmrCryptoCpsRead(uint32_t offset, uint8_t *out, uint32_t *length)
{
	dmrCryptoEnsureLoaded();
	if (offset >= sizeof(cryptoCfg))
	{
		return false;
	}
	if ((offset + *length) > sizeof(cryptoCfg))
	{
		*length = (sizeof(cryptoCfg) - offset);
	}
	memcpy(out, ((const uint8_t *)&cryptoCfg) + offset, *length);
	return true;
}

bool dmrCryptoCpsWrite(uint32_t offset, const uint8_t *data, uint32_t length)
{
	dmrCryptoEnsureLoaded();
	if ((offset < offsetof(dmrCryptoConfig_t, keys)) || ((offset + length) > offsetof(dmrCryptoConfig_t, sum)))
	{
		return false;// the header and the sum are the radio's
	}
	memcpy(((uint8_t *)&cryptoCfg) + offset, data, length);
	return true;
}

bool dmrCryptoCpsSave(void)
{
	dmrCryptoEnsureLoaded();
	if (cryptoFlashOk() == false)
	{
		return false;
	}
	cryptoCfg.sum = cryptoSum(&cryptoCfg);
	return SPI_Flash_write(DMR_CRYPTO_FLASH_ADDR, (uint8_t *)&cryptoCfg, sizeof(cryptoCfg));
}

dmrCryptoConfig_t *dmrCryptoEdit(void)
{
	dmrCryptoEnsureLoaded();
	return &cryptoCfg;
}

void dmrCryptoReload(void)
{
	cryptoLoaded = false;
	dmrCryptoEnsureLoaded();
}

uint8_t *dmrCryptoCurrentChannelEntry(void)
{
	dmrCryptoEnsureLoaded();
	if (menuSystemGetRootMenuNumber() == UI_VFO_MODE)
	{
		return &cryptoCfg.vfoKey[(nonVolatileSettings.currentVFONumber != 0) ? 1 : 0];
	}
	else
	{
		int ch = uiDataGlobal.currentSelectedChannelNumber;

		return (((ch >= 1) && (ch <= DMR_CRYPTO_CHANNELS)) ? &cryptoCfg.chanKey[ch - 1] : NULL);
	}
}

// Key slot (1..5) of what the radio sends on now, 0 = not encrypted
int dmrCryptoSlotForCurrentChannel(void)
{
	int slot;

	if (cryptoLoaded == false)
	{
		return 0;
	}

	if (menuSystemGetRootMenuNumber() == UI_VFO_MODE)
	{
		slot = cryptoCfg.vfoKey[(nonVolatileSettings.currentVFONumber != 0) ? 1 : 0];
	}
	else
	{
		int ch = uiDataGlobal.currentSelectedChannelNumber;

		slot = (((ch >= 1) && (ch <= DMR_CRYPTO_CHANNELS)) ? cryptoCfg.chanKey[ch - 1] : 0);
	}

	if ((slot < 1) || (slot > DMR_CRYPTO_KEYS) || (cryptoCfg.keys[slot - 1].used == 0))
	{
		return 0;
	}
	return slot;
}

// Key of one of the 5 slots whose KID is kid, NULL if none
static const uint8_t *cryptoKeyForKid(uint8_t kid)
{
	if (cryptoLoaded == false)
	{
		return NULL;
	}
	for (int i = 0; i < DMR_CRYPTO_KEYS; i++)
	{
		if (cryptoCfg.keys[i].used && (cryptoCfg.keys[i].kid == kid))
		{
			return cryptoCfg.keys[i].key;
		}
	}
	return NULL;
}

// DMR data CRC-32 (ETSI TS 102 361-1 B.3.9): the octets taken in pairs, the second of each pair first. Same routine
// the data sender (dmrDataTx.h) uses, so a correctly decrypted message's own trailing CRC checks out.
static uint32_t dmrDataCrc32(const uint8_t *p, unsigned n)
{
	uint32_t crc = 0;

	for (unsigned i = 0; i < n; i += 2)
	{
		for (int k = 1; k >= 0; k--)
		{
			uint8_t v = (((i + (unsigned)k) < n) ? p[i + (unsigned)k] : 0U);

			crc ^= ((uint32_t)v << 24);
			for (int b = 0; b < 8; b++)
			{
				crc = ((crc & 0x80000000U) ? ((crc << 1) ^ 0x04C11DB7U) : (crc << 1));
			}
		}
	}
	return crc;
}

// TA8BMO: self-validating decryption of a received encrypted DMR DATA message (Motorola Enhanced Privacy / ARC4).
// Voice decryption is verified against real dsd-fme logs; encrypted DATA has no reference capture here, so instead of
// trusting one byte layout this tries every stored key, a few MI positions in the proprietary header, and both the
// voice drop and no drop, and accepts a candidate only when the decrypted bytes check out. Two independent checks are
// used so it works for EVERY data type, IP and not: (1) the message's own CRC-32 over the whole decrypted body (covers
// any data type), and (2) a valid IPv4 header (covers LRRP / TMS / ARS even when the CRC was not captured whole). A
// wrong key / layout never passes either check, so a message that is displayed is never corrupted. See dmrPrivacy.h.
// len = the message body (no pad / CRC); total = body + pad + CRC-32 held in buf (for the CRC check), <= buffer size.
bool dmrPrivacyTryDecryptData(const uint8_t *extHdr, uint8_t *buf, unsigned len, unsigned total)
{
	static const unsigned DROPS[2] = { DMR_PRIVACY_RC4_DROP, 0U };
	unsigned declen = ((total > len) ? total : len);// decrypt the CRC region too, so the CRC check can run
	uint8_t key9[DMR_PRIVACY_RC4_KEY_BYTES];

	if ((dmrPrivacyIsEnabled() == false) || (cryptoLoaded == false) || (extHdr == NULL) || (len < 4U) || (declen > 256U))
	{
		return false;
	}

	for (int ki = 0; ki < DMR_CRYPTO_KEYS; ki++)
	{
		if (cryptoCfg.keys[ki].used == 0U)
		{
			continue;
		}
		memcpy(&key9[0], cryptoCfg.keys[ki].key, DMR_PRIVACY_KEY_BYTES);

		for (int off = 2; (off + 4) <= 12; off++)// the MI sits somewhere in the 12 byte proprietary header
		{
			memcpy(&key9[DMR_PRIVACY_KEY_BYTES], &extHdr[off], 4);

			for (int di = 0; di < 2; di++)
			{
				rc4Pos_t pos = { 0, 0 };
				uint8_t plain[256];
				bool ok = false;

				rc4Init(rc4S, key9, DMR_PRIVACY_RC4_KEY_BYTES);
				for (unsigned d = 0; d < DROPS[di]; d++)
				{
					(void)rc4Next(rc4S, &pos);
				}
				for (unsigned i = 0; i < declen; i++)
				{
					plain[i] = (uint8_t)(buf[i] ^ rc4Next(rc4S, &pos));
				}

				// (1) CRC-32 of the whole body (any data type)
				if ((total >= (len + 4U)) && (total <= declen) && (total >= 4U))
				{
					unsigned c = (total - 4U);
					uint32_t want = (((uint32_t)plain[c]) | ((uint32_t)plain[c + 1] << 8) |
							((uint32_t)plain[c + 2] << 16) | ((uint32_t)plain[c + 3] << 24));

					if (dmrDataCrc32(plain, c) == want)
					{
						ok = true;
					}
				}
				// (2) a valid IPv4 header (LRRP / TMS / ARS ...)
				if ((ok == false) && (len >= 20U))
				{
					unsigned iplen = (((unsigned)plain[2] << 8) | plain[3]);

					if ((plain[0] == 0x45U) && ((plain[9] == 0x11U) || (plain[9] == 0x01U) || (plain[9] == 0x06U)) &&
							(iplen >= 20U) && (iplen <= len))
					{
						ok = true;
					}
				}

				if (ok)
				{
					memcpy(buf, plain, declen);// this key / MI / drop is right: keep the decrypted message
					return true;
				}
			}
		}
	}
	return false;
}

// ---- the AMBE+2 frame encoder: the inverse of initFrame() in codec.c ----

static const uint16_t GOLAY_ROWS[12] = { 0x063A, 0x031D, 0x07B4, 0x03DA, 0x01ED, 0x06CC, 0x0366, 0x01B3, 0x06E3, 0x054B, 0x049F, 0x0475 };
// where each of the 72 bits of the frame goes (codec.c arr1 / arr2; arr2[12] is 46, codec.c has 45 there twice)
static const uint8_t ILV1[36] = { 23, 34, 22, 33, 21, 32, 20, 31, 19, 30, 18, 29, 17, 28, 16, 27, 15, 26, 14, 25, 13, 24, 12, 58, 11, 57, 10, 56, 9, 55, 8, 54, 7, 53, 6, 52 };
static const uint8_t ILV2[36] = { 5, 51, 4, 50, 3, 49, 2, 48, 1, 85, 0, 84, 46, 83, 45, 82, 44, 81, 43, 80, 42, 79, 41, 78, 40, 77, 39, 76, 38, 75, 37, 74, 36, 73, 35, 72 };

// Golay (23,12) parity of the 12 data bits at w[11..22], written to w[0..10] (as g2312() checks it)
static void golay23Encode(uint8_t *w)
{
	uint32_t e = 0;

	for (int i = 0; i < 12; i++)
	{
		if (w[22 - i])
		{
			e ^= GOLAY_ROWS[i];
		}
	}
	for (int k = 0; k < 11; k++)
	{
		w[k] = (uint8_t)((e >> k) & 1U);
	}
}

void ambeEncodeFrame(const uint16_t bits[49], uint8_t out[9])
{
	uint8_t f[96];// the 4 rows of 24 (codec.c tmpFrame), as one array
	uint32_t product[24];
	uint32_t tmp = 0;
	uint8_t parity = 0;
	int pos = 0;

	memset(f, 0, sizeof(f));

	// c0: data bits 11..0 at row 0, 12..23; Golay (24,12): 23 bit code at 1..23, overall parity at 0
	for (int i = 12; i < 24; i++)
	{
		f[i] = (uint8_t)(bits[23 - i] & 1U);
	}
	golay23Encode(&f[1]);
	for (int i = 1; i < 24; i++)
	{
		parity ^= f[i];
	}
	f[0] = parity;

	// c1: data bits 23..12 at row 1, 11..22, Golay (23,12), then the PN sequence seeded from c0
	for (int k = 0; k < 12; k++)
	{
		f[24 + 11 + k] = (uint8_t)(bits[23 - k] & 1U);
	}
	golay23Encode(&f[24]);
	for (int i = 23; i >= 12; i--)
	{
		tmp = ((tmp << 1) | f[i]);
	}
	product[0] = (tmp << 4);
	for (int i = 0; i < 23; i++)
	{
		product[i + 1] = (((0xADU * product[i]) + 0x3619U) & 0xFFFFU);
	}
	for (int i = 0; i < 23; i++)
	{
		f[24 + i] ^= (uint8_t)(product[23 - i] >> 15);
	}

	// c2, c3: plain
	for (int i = 0; i < 11; i++)
	{
		f[48 + i] = (uint8_t)(bits[34 - i] & 1U);
	}
	for (int i = 0; i < 14; i++)
	{
		f[72 + i] = (uint8_t)(bits[48 - i] & 1U);
	}

	// interleave into 9 bytes
	for (int i = 0; i < 9; i++)
	{
		uint8_t b = 0;

		for (int j = 7; j > 0; j -= 2)
		{
			b |= (uint8_t)(f[ILV1[pos]] << j);
			b |= (uint8_t)(f[ILV2[pos]] << (j - 1));
			pos++;
		}
		out[i] = b;
	}
}

// ---- sending ----

void dmrPrivacyTxPrepare(bool voice)
{
	int slot = (voice ? dmrCryptoSlotForCurrentChannel() : 0);

	txc.active = false;
	if (slot == 0)
	{
		return;
	}

	memcpy(txc.key, cryptoCfg.keys[slot - 1].key, DMR_PRIVACY_KEY_BYTES);
	txc.kid = cryptoCfg.keys[slot - 1].kid;

	// a new MI for every call: anything that changes from call to call, mixed by the MI LFSR
	{
		static uint32_t calls = 0;
		uint32_t v = (ticksGetMillis() * 2654435761U) ^ (++calls * 0x9E3779B9U) ^ ((uint32_t)uiDataGlobal.dateTimeSecs * 0x85EBCA6BU);

		txc.mi0[0] = (uint8_t)(v >> 24);
		txc.mi0[1] = (uint8_t)(v >> 16);
		txc.mi0[2] = (uint8_t)(v >> 8);
		txc.mi0[3] = (uint8_t)v;
		rollMI(txc.mi0);
		if ((txc.mi0[0] | txc.mi0[1] | txc.mi0[2] | txc.mi0[3]) == 0)
		{
			txc.mi0[3] = 1;// an all zero LFSR never moves
		}
	}
	memcpy(txc.mi, txc.mi0, 4);
	txc.firstBurst = true;
	txc.active = true;
}

bool dmrPrivacyTxActive(void)
{
	return txc.active;
}

void dmrPrivacyTxEnd(void)
{
	txc.active = false;
}

void dmrPrivacyTxBuildPIHeader(uint8_t out[12], uint32_t dstId)
{
	uint16_t crc = 0;

	out[0] = 0x21;// ALG: ARC4 (Motorola DMRA)
	out[1] = 0x10;// FID: Motorola
	out[2] = txc.kid;
	memcpy(&out[3], txc.mi0, 4);
	out[7] = (uint8_t)(dstId >> 16);
	out[8] = (uint8_t)(dstId >> 8);
	out[9] = (uint8_t)dstId;

	// CRC-CCITT, inverted, PI header mask 0x6969
	for (int i = 0; i < 10; i++)
	{
		crc ^= (uint16_t)(out[i] << 8);
		for (int b = 0; b < 8; b++)
		{
			crc = (uint16_t)((crc & 0x8000U) ? ((crc << 1) ^ 0x1021U) : (crc << 1));
		}
	}
	crc = (uint16_t)(~crc ^ 0x6969U);
	out[10] = (uint8_t)(crc >> 8);
	out[11] = (uint8_t)crc;
}

// One voice burst about to be sent: txSequence 0..5 = burst A..F. audio = its 27 bytes (3 frames of 9), or NULL when
// silence goes out instead (the burst still counts, so the MI moves on at the right superframe).
void dmrPrivacyTxBurst(uint8_t *audio, int txSequence)
{
	uint8_t key9[DMR_PRIVACY_RC4_KEY_BYTES];
	uint8_t ks[DMR_PRIVACY_BURST_KS_BYTES];

	if (txc.active == false)
	{
		return;
	}

	if (txSequence == 0)
	{
		if (txc.firstBurst == false)
		{
			rollMI(txc.mi);// the next superframe
		}
	}
	txc.firstBurst = false;

	if (audio == NULL)
	{
		return;
	}

	memcpy(&key9[0], txc.key, DMR_PRIVACY_KEY_BYTES);
	memcpy(&key9[DMR_PRIVACY_KEY_BYTES], txc.mi, 4);
	rc4Keystream(rc4S, key9, DMR_PRIVACY_RC4_KEY_BYTES, DMR_PRIVACY_RC4_DROP + ((unsigned)txSequence * DMR_PRIVACY_BURST_KS_BYTES), ks, DMR_PRIVACY_BURST_KS_BYTES);

	for (int f = 0; f < DMR_PRIVACY_FRAMES_PER_BURST; f++)
	{
		uint16_t bits[49];
		uint8_t packed[7];

		initFrame(&audio[f * 9], bits);
		packAmbe(bits, packed);
		if (memcmp(packed, AMBE_SILENCE, 7) == 0)
		{
			continue;// silence stays plain
		}
		for (int i = 0; i < 7; i++)
		{
			packed[i] ^= ks[(f * DMR_PRIVACY_FRAME_KS_BYTES) + i];
		}
		packed[6] &= 0x80;
		unpackAmbe(packed, bits);
		ambeEncodeFrame(bits, &audio[f * 9]);
	}
}
