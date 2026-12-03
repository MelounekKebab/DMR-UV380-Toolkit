/*
 * DMR voice decryption (receive only): Motorola Enhanced Privacy, 40-bit ARC4 ("DMRA", ALG 0x21).
 *
 * How it fits together (details and the evidence behind every number are in dmrPrivacy.c):
 *
 *   HR-C6000 interrupt (producer)                        codecDecode() in the HR-C6000 task (consumer)
 *   -----------------------------                        -----------------------------------------------
 *   PI header   -> dmrPrivacyNotePIHeader()               for each of the 3 AMBE frames of a burst:
 *   voice burst -> dmrPrivacyNoteVoiceBurst()  ------->     dmrPrivacyDecryptFrame(frame, burstCrypto, k)
 *                  (keystream for THIS burst, bound to
 *                   its position in the superframe)
 *
 * The keystream of a burst is fixed by (key, MI of its superframe, burst position 1..6), so it does not
 * matter if the consumer decodes a burst late, skips it, or an earlier burst is lost: the next burst still
 * decrypts correctly.
 */
#ifndef FUNCTIONS_DMRPRIVACY_H_
#define FUNCTIONS_DMRPRIVACY_H_

#include <stdint.h>
#include <stdbool.h>

// Flash below the AMBE codec (fixed at 0x0807537C, see STM32F405VGTX_FLASH.ld) is full. Code that is only
// used by the debug screen goes into the .hiconst output section instead, which sits after the codec.
#define DMR_PRIVACY_COLD   __attribute__((section(".hiconst")))

#define DMR_PRIVACY_BURSTS_PER_SUPERFRAME   6
#define DMR_PRIVACY_FRAMES_PER_BURST        3
#define DMR_PRIVACY_FRAMES_PER_SUPERFRAME   (DMR_PRIVACY_BURSTS_PER_SUPERFRAME * DMR_PRIVACY_FRAMES_PER_BURST)// 18
#define DMR_PRIVACY_FRAME_KS_BYTES          7// one 49 bit AMBE frame = 7 keystream bytes
#define DMR_PRIVACY_BURST_KS_BYTES          (DMR_PRIVACY_FRAMES_PER_BURST * DMR_PRIVACY_FRAME_KS_BYTES)// 21
#define DMR_PRIVACY_SUPERFRAME_KS_BYTES     (DMR_PRIVACY_FRAMES_PER_SUPERFRAME * DMR_PRIVACY_FRAME_KS_BYTES)// 126

// Everything the consumer needs to decrypt the 3 AMBE frames of one received voice burst.
typedef struct
{
	uint8_t seq;// burst position in the superframe: 1..6 (VOICE A..F)
	uint8_t sf;// superframe number since the PI header (0 = first superframe of the call), wraps at 256
	uint8_t ks[DMR_PRIVACY_BURST_KS_BYTES];// keystream for frame 0,1,2 of the burst (7 bytes each)
} dmrBurstCrypto_t;

// Events counted for the debug screen (things that can lose or delay a burst between interrupt and decoder).
typedef enum
{
	DMR_PRIVACY_EVENT_AUDIO_OVERRUN = 0,// a new burst arrived while the previous one was still waiting to be decoded
	DMR_PRIVACY_EVENT_ABNORMAL_EXIT,// the chip reported a voice abnormal exit: the burst is replaced by silence
	DMR_PRIVACY_EVENT_SILENCE_INSERT,// a silence frame was inserted (burst count between sequence #1 was wrong)
	DMR_PRIVACY_EVENT_DECODE_DROP,// decode skipped (output buffer nearly full, or voice prompt/melody playing)
	NUM_DMR_PRIVACY_EVENTS
} dmrPrivacyEvent_t;

// Live state and counters for the DMR decrypt / RX debug screen. Read-only for everybody except dmrPrivacy.c.
typedef struct
{
	// PI header
	uint32_t piBursts;// CRC-valid bursts the chip flagged as "Received PI" (reg 0x51 bit 3)
	uint32_t piArc4;// ...of which Motorola ARC4 (ALG low 3 bits == 1, FID 0x10)
	uint32_t piAccepted;// ...of which started a call (new MI)
	uint8_t  piRaw[12];// payload of the last flagged burst: [ALG][FID][KID][MI x4][DST x3][CRC16]
	uint8_t  piReg51;// reg 0x51 as read when it was flagged
	// call / superframe tracking
	bool     callValid;// a PI header was seen and the call has not timed out
	uint8_t  mi0[4];// MI from the PI header (superframe 0)
	uint8_t  mi[4];// MI of the superframe now being received
	uint8_t  sf;// superframe number
	uint8_t  lastSeq;// last burst position seen
	// producer counters
	uint32_t voiceBursts;// voice bursts the interrupt accepted (any mode)
	uint32_t cryptoBursts;// ...of which got a keystream attached
	uint32_t noPiBursts;// ...passed through because no PI header (no MI) is known
	uint32_t superframes;// superframe rollovers (MI advanced)
	uint32_t seqJumps;// bursts missing inside a superframe, or a superframe wrapped early
	uint32_t callTimeouts;// calls ended by a gap with no voice burst
	uint32_t events[NUM_DMR_PRIVACY_EVENTS];
	// consumer counters
	uint32_t framesDecrypted;
	uint32_t framesGated;// silence / zero frames, left as received like dsd-fme does
	uint32_t burstsConsumed;
	// plausibility of the decrypted AMBE frames (see dmrPrivacyDecryptFrame)
	int32_t  lastSfScore;// mean score x16 of the last finished superframe
	uint32_t sfOk;
	uint32_t sfBad;
	uint8_t  sfHistory[8];// finished superframes, newest last: 0 unused, 1 plausible speech, 2 noise
} dmrPrivacyDiag_t;

// Result of dmrPrivacyDiagAlign(): which keystream alignment makes the captured first superframe of the call
// look most like real speech. Purely diagnostic; the decryptor itself always uses the standard alignment.
typedef struct
{
	bool    valid;// enough captured frames to judge
	uint8_t frames;// captured frames used
	int16_t stdScore;// mean score x16 with the standard alignment (MI index 0, shift 0)
	int16_t bestScore;// mean score x16 with the best alignment found
	int8_t  bestMiIdx;// MI rolled this many times (0..2)
	int8_t  bestShift;// keystream shifted by this many AMBE frames (-12..+12)
} dmrPrivacyAlign_t;

// True when the user selected "Force ARC4" (the only decrypting mode).
bool dmrPrivacyIsEnabled(void);
// The key the call being received is decrypted with (its KID among the 5 keys, else the channel's key), NULL if none
const uint8_t *dmrPrivacyRxKey(void);

// TA8BMO: try to decrypt a received encrypted DMR DATA message in place (Motorola Enhanced Privacy / ARC4). extHdr =
// the 12 byte proprietary (DPF 15) header that preceded it, which carries the key id and MI. Every stored key and a
// few MI positions / drops are tried and a candidate is accepted only when the result begins with a valid IPv4
// header, so a wrong key or format never corrupts a message that is shown. Returns true if it decrypted buf.
bool dmrPrivacyTryDecryptData(const uint8_t *extHdr, uint8_t *buf, unsigned len, unsigned total);

// ---- producer side: called from the HR-C6000 interrupt ----

// A burst the chip flagged as "Received PI" with a good CRC; pi = the 12 bytes read from SPI0 page 2 reg 0.
void dmrPrivacyNotePIHeader(const uint8_t pi[12], uint8_t reg0x51);

// A voice burst was accepted by the interrupt handler. sequenceNumber = rxDataType & 7 (1..6 = A..F).
// previousStillPending = the previous burst's audio had not been decoded yet.
void dmrPrivacyNoteVoiceBurst(uint8_t sequenceNumber, bool previousStillPending);

void dmrPrivacyNoteEvent(dmrPrivacyEvent_t event);

// ---- consumer side: called from the HR-C6000 task, inside codecDecode() ----

// Keystream bound to the burst whose audio is now in DMR_frame_buffer; NULL = pass the audio through undecrypted.
const dmrBurstCrypto_t *dmrPrivacyGetBurstCrypto(void);

// Decrypts one 49 bit AMBE+2 frame in place (each element 0 or 1). frameInBurst = 0..2.
void dmrPrivacyDecryptFrame(uint16_t ambeBits[49], const dmrBurstCrypto_t *crypto, int frameInBurst);

// ---- debug screen ----
const dmrPrivacyDiag_t *dmrPrivacyGetDiag(void);
void dmrPrivacyResetDiag(void);
// Known-answer test of the RC4 keystream, the MI LFSR and the bit packing against values produced by an independent
// implementation (checked on real dsd-fme logs). Returns true if everything matches.
bool dmrPrivacySelfTest(void);
// Tries other keystream alignments on the first superframe captured after the last PI header.
void dmrPrivacyDiagAlign(dmrPrivacyAlign_t *result);

// ---- TA8BMO: encrypted sending and the key / channel table (see the end of dmrPrivacy.c) ----
#include <stddef.h>

#define DMR_CRYPTO_KEYS          5
#define DMR_CRYPTO_CHANNELS      1024
#define DMR_CRYPTO_MAGIC         0x4B524D44U// "DMRK"
#define DMR_CRYPTO_VERSION       1
#define DMR_CRYPTO_FLASH_ADDR    ((16U * 1024U * 1024U) - (3U * 4096U))// own sector below the heard log ones
#define DMR_CRYPTO_CPS_AREA      0x52// USB read / write: address = byte offset in dmrCryptoConfig_t
#define DMR_CRYPTO_CPS_SAVE      0x53// USB write: save the table to the flash
#define DMR_CRYPTO_CPS_CHANNEL   0x54// USB read: address = channel number 1..1024 -> dmrCryptoChannelInfo_t

typedef struct __attribute__((__packed__))
{
	uint8_t key[5];// ARC4 40 bit key, MSB first
	uint8_t kid;// key ID sent in the PI header
	uint8_t used;
	uint8_t spare;
	char    name[12];
} dmrCryptoKey_t;// 20 bytes

typedef struct __attribute__((__packed__))
{
	uint32_t magic;
	uint16_t version;
	uint16_t numChannels;
	uint16_t keySize;
	uint16_t spare;
	dmrCryptoKey_t keys[DMR_CRYPTO_KEYS];
	uint8_t  chanKey[DMR_CRYPTO_CHANNELS];// per channel (number - 1): 0 = plain, 1..5 = key slot
	uint8_t  vfoKey[2];// VFO A, B
	uint8_t  spare2[2];
	uint32_t sum;
} dmrCryptoConfig_t;

typedef struct __attribute__((__packed__))
{
	uint8_t  inUse;
	uint8_t  mode;// RADIO_MODE_ANALOG / RADIO_MODE_DIGITAL
	uint8_t  spare[2];
	uint32_t rxFreq;// 10 Hz units
	uint32_t txFreq;
	char     name[16];
} dmrCryptoChannelInfo_t;

void dmrCryptoEnsureLoaded(void);
const dmrCryptoConfig_t *dmrCryptoGet(void);
bool dmrCryptoCpsRead(uint32_t offset, uint8_t *out, uint32_t *length);
bool dmrCryptoCpsWrite(uint32_t offset, const uint8_t *data, uint32_t length);
bool dmrCryptoCpsSave(void);
int dmrCryptoSlotForCurrentChannel(void);
dmrCryptoConfig_t *dmrCryptoEdit(void);// the RAM copy, for the DMR Privacy menu (dmrCryptoCpsSave() keeps it)
void dmrCryptoReload(void);// throw away what was changed, back to what the flash holds
uint8_t *dmrCryptoCurrentChannelEntry(void);// the key slot byte of the channel / VFO in use, NULL if there is none
void ambeEncodeFrame(const uint16_t bits[49], uint8_t out[9]);
void dmrPrivacyTxPrepare(bool voice);
bool dmrPrivacyTxActive(void);
void dmrPrivacyTxEnd(void);
void dmrPrivacyTxBuildPIHeader(uint8_t out[12], uint32_t dstId);
void dmrPrivacyTxBurst(uint8_t *audio, int txSequence);

#endif
