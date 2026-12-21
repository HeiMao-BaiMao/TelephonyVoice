#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>

// ---------------------------------------------------------------------------
// 3GPP EVS C API
//
// Wraps the 3GPP EVS reference encoder/decoder (TS 26.443 v12.7.0/v13.3.0
// for the floating-point variant, TS 26.442 v16.4.0 for the fixed-point
// variant) behind a clean in-memory interface that does not require
// FILE* round-trips for the bitstream.
// ---------------------------------------------------------------------------

typedef enum {
    EVS_NB  = 0,   // Narrowband       (8 kHz)
    EVS_WB  = 1,   // Wideband         (16 kHz)
    EVS_SWB = 2,   // Super-wideband   (32 kHz)
    EVS_FB  = 3,   // Fullband         (48 kHz)
} EVS_Bandwidth;

typedef enum {
    EVS_OK    =  0,
    EVS_ERROR = -1,
} EVS_Status;

typedef struct EVS_Encoder EVS_Encoder;
typedef struct EVS_Decoder EVS_Decoder;

// ---------------------------------------------------------------------------
// Supported EVS native bitrates (bps) for the chosen bandwidth.
// The encoder's total_brate field accepts any of these. The decoder mirrors
// whatever bitrate the encoder is configured with.
// ---------------------------------------------------------------------------
typedef enum {
    EVS_BR_5900   = 5900,
    EVS_BR_7200   = 7200,
    EVS_BR_8000   = 8000,
    EVS_BR_9600   = 9600,
    EVS_BR_13200  = 13200,
    EVS_BR_16400  = 16400,
    EVS_BR_24400  = 24400,
    EVS_BR_32000  = 32000,
    EVS_BR_48000  = 48000,
    EVS_BR_64000  = 64000,
    EVS_BR_96000  = 96000,
    EVS_BR_128000 = 128000,
} EVS_Bitrate;

// ---------------------------------------------------------------------------
// Frame size helper.
// Returns the number of 16-bit PCM samples for one 20 ms frame at the given
// sample rate. EVS is always a 20 ms codec (50 frames per second).
// ---------------------------------------------------------------------------
static inline int evs_frame_size(int sample_rate_hz) {
    return sample_rate_hz / 50;
}

// ---------------------------------------------------------------------------
// Optional encoder configuration (DTX/CNG, RF channel-aware, SC-VBR).
//
// All fields are ignored when passed via evs_enc_create_ex with opts==NULL,
// or when using the legacy evs_enc_create entry point. Defaults match the
// reference CLI's no-extra-flag path: DTX off, RF off, SC-VBR off.
// ---------------------------------------------------------------------------
typedef struct EVS_EncOptions {
    // ---- DTX / CNG (3GPP TS 26.443 VAD/DTX/SID/CNG) ----
    //   0 = DTX disabled (default), 1 = DTX enabled
    int  dtx_enable;
    //   0          -> variable SID update interval (var_SID_rate_flag=1,
    //                 interval_SID=0). This is a pre-init contract consumed
    //                 by init_encoder(), which promotes 0 to an internal
    //                 default (~12 frames) before evs_enc() ever sees it.
    //   3..100     -> fixed SID update interval in 20 ms frames
    //                 (var_SID_rate_flag=0, interval_SID=N)
    //   other      -> evs_enc_create_ex returns NULL (caller-visible error)
    int  dtx_sid_interval;

    // ---- Channel-aware mode (RF, TS 26.443 Annex C) ----
    //   0 = RF disabled (default), 1 = RF requested
    //   Ignored safely when bitrate != 13200 bps or sample rate < 16000 Hz,
    //   matching the reference CLI's validation in io_enc.c.
    int  rf_enable;
    //   0 -> use the reference default (FEC_OFFSET, currently 3)
    //   2, 3, 5, 7 -> use the requested FEC offset
    //   other -> evs_enc_create_ex returns NULL
    int  rf_fec_offset;
    //   0 = LO, 1 (non-zero) = HI. 1 is the reference default.
    int  rf_fec_hi;

    // ---- Source-controlled VBR (SC-VBR, 5.90 kbps mode) ----
    //   Normalized like the reference CLI (io_enc.c): requesting the
    //   5900 bps bitrate auto-enables SC-VBR, and an explicit enable is
    //   normalized the same way -- the encoder core runs at 7.20 kbps
    //   (5900 is the average) and the bandwidth ceiling is capped to WB
    //   unless NB was requested. SC-VBR requires DTX (dtx_enable != 0);
    //   evs_enc_create_ex returns NULL otherwise, so the legacy
    //   evs_enc_create(5900) with default options also returns NULL.
    int  sc_vbr_enable;
} EVS_EncOptions;

// Convenience initializer. Equivalent to a zero-initialised struct, but
// keeps the "all disabled" defaults explicit and version-portable.
static inline void evs_enc_options_init(EVS_EncOptions* opts) {
    if (!opts) return;
    opts->dtx_enable       = 0;
    opts->dtx_sid_interval = 0;
    opts->rf_enable        = 0;
    opts->rf_fec_offset    = 0;
    opts->rf_fec_hi        = 1;
    opts->sc_vbr_enable    = 0;
}

// ---------------------------------------------------------------------------
// Encoder lifecycle.
// sample_rate_hz : 8000, 16000, 32000, 48000
// bitrate_bps    : exactly one of EVS_BR_* (any other value returns NULL)
// max_bw         : bandwidth ceiling (encoder is allowed to drop below
//                  this); must be a valid EVS_Bandwidth value. NB mode
//                  (NB ceiling or 8 kHz input) supports at most
//                  24400 bps; higher requests return NULL.
// opts           : optional encoder configuration; pass NULL to use the
//                  legacy defaults (DTX/RF/SC-VBR all off, matching the
//                  historical evs_enc_create behaviour).
// ---------------------------------------------------------------------------
EVS_Encoder* evs_enc_create_ex(int sample_rate_hz, int bitrate_bps, EVS_Bandwidth max_bw,
                               const EVS_EncOptions* opts);
EVS_Encoder* evs_enc_create(int sample_rate_hz, int bitrate_bps, EVS_Bandwidth max_bw);
void         evs_enc_destroy(EVS_Encoder* enc);

// ---------------------------------------------------------------------------
// Encode one 20 ms frame.
// pcm_in         : 16-bit linear PCM, exactly sample_rate_hz/50 samples
// bitstream_out  : caller-allocated buffer for the encoded payload
// bitstream_max  : capacity of bitstream_out in bytes
// bitstream_used : on return, number of bytes actually written
//
// Returns EVS_OK or EVS_ERROR. If bitstream_max is too small for the
// encoded frame, the frame is discarded (EVS_ERROR) but the encoder
// state is left clean and usable for the next frame.
// ---------------------------------------------------------------------------
int evs_enc_process(EVS_Encoder* enc,
                    const short* pcm_in, int n_samples,
                    unsigned char* bitstream_out, int bitstream_max,
                    int* bitstream_used);

// ---------------------------------------------------------------------------
// Channel-aware (RF) runtime control.
//
// Updates the channel-aware FEC parameters on an already-created encoder
// so a JBM/VoIP control loop can push its current FEC-offset / LO-HI
// estimate into the encoder between frames. The reference CLI only sets
// these at startup via -RF, so this setter is the public mirror for
// real-time feedback.
//
// rf_on :0 = RF off, non-zero = RF on.
// rf_fec_offset :0 -> use the reference default (FEC_OFFSET,3);
//2,3,5,7 -> use the requested FEC offset;
// any other value is silently ignored (no change).
// rf_fec_indicator :0 = LO, non-zero = HI.
//
// Same bitrate/sample-rate guard as the constructor: if rf_on is
// requested but the encoder is not at ACELP_13k20, the input rate is
// below 16 kHz, or the bandwidth ceiling is NB, rf_on is silently
// turned off and the encoder is reset
// to the no-RF defaults (rf_fec_offset =0, rf_fec_indicator =1).
// ---------------------------------------------------------------------------
void evs_enc_set_rf(EVS_Encoder* enc, int rf_on, int rf_fec_offset, int rf_fec_indicator);

// ---------------------------------------------------------------------------
// Decoder lifecycle.
// sample_rate_hz : 8000, 16000, 32000, 48000 (output rate)
// bitrate_bps    : bitrate that the encoder was configured with;
//                  exactly one of EVS_BR_* (other values return NULL)
// ---------------------------------------------------------------------------
EVS_Decoder* evs_dec_create(int sample_rate_hz, int bitrate_bps);
void         evs_dec_destroy(EVS_Decoder* dec);

// ---------------------------------------------------------------------------
// Decode one 20 ms frame.
// bitstream_in   : bytes returned by evs_enc_process
// bitstream_len  : number of bytes in bitstream_in
// pcm_out        : caller-allocated buffer, sample_rate_hz/50 samples
// n_samples      : on return, number of samples produced (sample_rate_hz/50)
//
// Returns EVS_OK or EVS_ERROR.
// ---------------------------------------------------------------------------
int evs_dec_process(EVS_Decoder* dec,
                    const unsigned char* bitstream_in, int bitstream_len,
                    short* pcm_out, int* n_samples);

// Decode one missing 20 ms frame using the reference decoder's packet-loss
// concealment path (FRAMEMODE_MISSING). No encoded payload is supplied.
int evs_dec_process_lost(EVS_Decoder* dec,
                         short* pcm_out, int* n_samples);

// ---------------------------------------------------------------------------
// Bitstream size hints.
// ---------------------------------------------------------------------------
int evs_max_bitstream_bytes(int sample_rate_hz);

#ifdef __cplusplus
}
#endif
