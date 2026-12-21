// Smoke test for the TelephonyDSP static library.
//
// Part 1 sweeps every EraMode reachable in the current build configuration
// over a synthetic 440 Hz tone and checks that the processor emits finite,
// non-silent audio.
//
// Part 2 (non-distribution builds only) round-trips the raw EVS C API with
// DTX enabled, covering active speech frames, the SID / NO_DATA zero-length
// frame path, and the packet-loss concealment entry point. This directly
// exercises the in-memory G.192 serialisation in evs_api.c.
//
// Exit code 0 = all checks passed; non-zero = at least one failure.

#define NOMINMAX
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <vector>

#include "dsp/SignalProcessor.h"
#include "dsp/ChannelProcessor.h"
#ifndef TELEPHONY_DISTRIBUTION_BUILD
#include "evs_api.h"
#endif

static int g_failures = 0;

static void check(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}

// ---------------------------------------------------------------------------
// Part 1: SignalProcessor mode sweep
// ---------------------------------------------------------------------------
static void runModeSweep() {
    using namespace TelephonyDSP;

    struct ModeCase { EraMode mode; const char* name; };
    const ModeCase modes[] = {
        { EraMode::PSTN_G711,    "PSTN_G711" },
        { EraMode::GSM_FR,       "GSM_FR" },
        { EraMode::AMR_NB_3G,    "AMR_NB_3G" },
        { EraMode::AMR_WB_VOLTE, "AMR_WB_VOLTE" },
        { EraMode::EVS_LIKE,     "EVS_LIKE" },
#ifndef TELEPHONY_DISTRIBUTION_BUILD
        { EraMode::EVS_NATIVE,   "EVS_NATIVE" },
#endif
        { EraMode::Bypass,       "Bypass" },
#if TELEPHONY_EXPERIMENTAL_NETWORK
        { EraMode::OPUS_VOIP,    "OPUS_VOIP" },
#endif
    };

    const int sampleRate = 48000;
    const int blockSize  = 512;
    const int totalSamples = sampleRate * 2; // 2 seconds

    for (const ModeCase& mc : modes) {
        SignalProcessor dsp;
        dsp.setSampleRate(sampleRate);
        dsp.setMode(mc.mode);
        dsp.setSimulateLatency(false);
        // Full wet, unity gain, no artifacts, no loss/degradation.
        dsp.setParameters(1.0f, 0.0f, false, 0.0f, 0.0f, 0.0f);

        std::vector<float> inBlock(blockSize), outBlock(blockSize);
        double tailEnergy = 0.0;
        bool allFinite = true;
        int processed = 0;

        // Speech-like stimulus: harmonic tone with 5 Hz vibrato, gated into
        // 150 ms on / 100 ms off bursts. A steady sine is classified as
        // stationary background by the EVS VAD and the SpeexDSP energy VAD,
        // which sends DTX modes into comfort-noise (near-silent) output and
        // would fail the energy check below for reasons unrelated to a bug.
        double phase = 0.0;
        const double twoPi = 2.0 * 3.14159265358979;

        while (processed < totalSamples) {
            for (int i = 0; i < blockSize; ++i) {
                double t = (double)(processed + i) / sampleRate;
                double freq = 220.0 * (1.0 + 0.1 * std::sin(twoPi * 5.0 * t));
                phase += twoPi * freq / sampleRate;
                double env = (std::fmod(t, 0.25) < 0.15) ? 1.0 : 0.0;
                double s = std::sin(phase) + 0.5 * std::sin(2.0 * phase) + 0.25 * std::sin(3.0 * phase);
                inBlock[i] = (float)(0.4 * env * s);
            }
            float* inPtr = inBlock.data();
            float* outPtr = outBlock.data();
            dsp.process(&inPtr, 1, &outPtr, 1, blockSize);

            for (int i = 0; i < blockSize; ++i) {
                if (!std::isfinite(outBlock[i])) allFinite = false;
                // Only measure the second half so codec/resampler latency
                // and slow onsets cannot fake a silence failure.
                if (processed + i >= totalSamples / 2) {
                    tailEnergy += (double)outBlock[i] * outBlock[i];
                }
            }
            processed += blockSize;
        }

        char label[96];
        std::snprintf(label, sizeof(label), "%s output is finite", mc.name);
        check(allFinite, label);
        std::snprintf(label, sizeof(label), "%s output is not silent (tail energy %.3g)", mc.name, tailEnergy);
        check(tailEnergy > 1e-6, label);
    }
}

// ---------------------------------------------------------------------------
// Part 2: raw EVS C API round-trip with DTX
// ---------------------------------------------------------------------------
#ifndef TELEPHONY_DISTRIBUTION_BUILD
static void runEvsApiRoundTrip(int sampleRate, EVS_Bandwidth bw, const char* bwName) {
    const int bitrate = 13200;
    const int frameSize = evs_frame_size(sampleRate);

    EVS_EncOptions opts;
    evs_enc_options_init(&opts);
    opts.dtx_enable = 1;
    opts.dtx_sid_interval = 0; // variable SID interval

    char label[128];
    EVS_Encoder* enc = evs_enc_create_ex(sampleRate, bitrate, bw, &opts);
    EVS_Decoder* dec = evs_dec_create(sampleRate, bitrate);
    std::snprintf(label, sizeof(label), "EVS %s encoder created (13.2 kbps, DTX on)", bwName);
    check(enc != nullptr, label);
    std::snprintf(label, sizeof(label), "EVS %s decoder created", bwName);
    check(dec != nullptr, label);
    if (!enc || !dec) {
        if (enc) evs_enc_destroy(enc);
        if (dec) evs_dec_destroy(dec);
        return;
    }

    const int maxBytes = evs_max_bitstream_bytes(sampleRate);
    std::vector<unsigned char> payload(maxBytes);
    std::vector<short> pcmIn(frameSize), pcmOut(frameSize);

    // 40 frames tone, 60 frames digital silence (must push the encoder into
    // DTX and emit short SID / zero-length NO_DATA frames), 20 frames tone.
    const int toneA = 40, silence = 60, toneB = 20;
    const int totalFrames = toneA + silence + toneB;
    const int activeFrameBytes = (2 + bitrate / 50) * 2; // G.192 words for 13.2 kbps

    bool allEncodeOk = true, allDecodeOk = true, allLengthOk = true;
    bool sawShortFrame = false;
    double toneEnergy = 0.0;
    int sampleIndex = 0;

    for (int f = 0; f < totalFrames; ++f) {
        bool active = (f < toneA) || (f >= toneA + silence);
        for (int i = 0; i < frameSize; ++i, ++sampleIndex) {
            double t = (double)sampleIndex / sampleRate;
            pcmIn[i] = active ? (short)(10000.0 * std::sin(2.0 * 3.14159265358979 * 330.0 * t)) : 0;
        }

        int used = 0;
        if (evs_enc_process(enc, pcmIn.data(), frameSize, payload.data(), maxBytes, &used) != EVS_OK) {
            allEncodeOk = false;
            continue;
        }
        // In the second half of the silence block DTX must have engaged,
        // so frames there have to be shorter than an active 13.2 kbps frame.
        if (f >= toneA + silence / 2 && f < toneA + silence && used < activeFrameBytes) {
            sawShortFrame = true;
        }

        // Drop two frames mid-tone to exercise the concealment path.
        int n = 0;
        int rc;
        if (f == 20 || f == 21) {
            rc = evs_dec_process_lost(dec, pcmOut.data(), &n);
        } else {
            rc = evs_dec_process(dec, payload.data(), used, pcmOut.data(), &n);
        }
        if (rc != EVS_OK) { allDecodeOk = false; continue; }
        if (n != frameSize) allLengthOk = false;

        // Measure decoded energy over the later tone frames only (clear of
        // startup, concealment, and DTX hangover).
        if (f >= 25 && f < toneA) {
            for (int i = 0; i < frameSize; ++i) {
                toneEnergy += (double)pcmOut[i] * pcmOut[i];
            }
        }
    }

    std::snprintf(label, sizeof(label), "EVS %s encode succeeded for all frames", bwName);
    check(allEncodeOk, label);
    std::snprintf(label, sizeof(label), "EVS %s decode succeeded for all frames (incl. SID/NO_DATA)", bwName);
    check(allDecodeOk, label);
    std::snprintf(label, sizeof(label), "EVS %s decode always produced a full 20 ms frame", bwName);
    check(allLengthOk, label);
    std::snprintf(label, sizeof(label), "EVS %s DTX engaged during silence (short SID/NO_DATA frames seen)", bwName);
    check(sawShortFrame, label);
    std::snprintf(label, sizeof(label), "EVS %s decoded tone has energy (%.3g)", bwName, toneEnergy);
    check(toneEnergy > 1e6, label);

    evs_enc_destroy(enc);
    evs_dec_destroy(dec);
}

// Every advertised EVS primary bitrate must create, encode and decode with
// DTX enabled, both plain and with the SC-VBR option requested.  Several of
// these (9.6/16.4/24.4 kbps plain) used to crash the reference encoder
// because the wrapper always started it in MODE1, 5.9 kbps used to hang, and
// explicit SC-VBR at higher rates reached an invalid decision-matrix state.
static void runEvsBitrateMatrix() {
    const int bitrates[] = { 5900, 7200, 8000, 9600, 13200, 16400,
                             24400, 32000, 48000, 64000, 96000, 128000 };
    const int sampleRate = 32000; // SWB, the plugin default EVS_NATIVE rate.
    const int frameSize = evs_frame_size(sampleRate);
    const int maxBytes = evs_max_bitstream_bytes(sampleRate);
    const double twoPi = 2.0 * 3.14159265358979;

    for (int br : bitrates) {
        for (int scvbr = 0; scvbr <= 1; ++scvbr) {
            EVS_EncOptions opts;
            evs_enc_options_init(&opts);
            opts.dtx_enable = 1;
            opts.sc_vbr_enable = scvbr;
            EVS_Encoder* enc = evs_enc_create_ex(sampleRate, br, EVS_SWB, &opts);
            EVS_Decoder* dec = evs_dec_create(sampleRate, br);
            char label[160];
            std::snprintf(label, sizeof(label), "EVS 32k %5d bps sc-vbr=%d creates encoder+decoder", br, scvbr);
            check(enc != nullptr && dec != nullptr, label);
            if (enc && dec) {
                std::vector<unsigned char> payload(maxBytes);
                std::vector<short> pcmIn(frameSize), pcmOut(frameSize);
                bool allOk = true;
                bool sawPayload = false;
                for (int f = 0; f < 6 && allOk; ++f) {
                    for (int i = 0; i < frameSize; ++i) {
                        const double t = (double)(f * frameSize + i) / sampleRate;
                        pcmIn[i] = (short)(9000.0 * std::sin(twoPi * 330.0 * t)
                                          + 4000.0 * std::sin(twoPi * 660.0 * t));
                    }
                    int used = 0;
                    if (evs_enc_process(enc, pcmIn.data(), frameSize, payload.data(), maxBytes, &used) != EVS_OK) {
                        allOk = false; break;
                    }
                    if (used <= 0) { allOk = false; break; }
                    sawPayload = true;
                    int n = 0;
                    if (evs_dec_process(dec, payload.data(), used, pcmOut.data(), &n) != EVS_OK || n != frameSize) {
                        allOk = false; break;
                    }
                }
                std::snprintf(label, sizeof(label), "EVS 32k %5d bps sc-vbr=%d encodes/decodes 6 frames", br, scvbr);
                check(allOk && sawPayload, label);
            }
            if (enc) evs_enc_destroy(enc);
            if (dec) evs_dec_destroy(dec);
        }
    }
}

// A too-small output buffer must fail cleanly without corrupting the encoder's
// indice bookkeeping: after repeated rejected frames a normal frame still has
// to encode to a valid, decodable G.192 frame.
static void runEvsShortBufferRecovery() {
    EVS_EncOptions opts;
    evs_enc_options_init(&opts);
    opts.dtx_enable = 1;
    const int sampleRate = 16000;
    const int frameSize = evs_frame_size(sampleRate);
    EVS_Encoder* enc = evs_enc_create_ex(sampleRate, 13200, EVS_WB, &opts);
    EVS_Decoder* dec = evs_dec_create(sampleRate, 13200);
    check(enc != nullptr && dec != nullptr, "EVS short-buffer recovery setup");
    if (enc && dec) {
        std::vector<short> pcmIn(frameSize), pcmOut(frameSize);
        for (int i = 0; i < frameSize; ++i) {
            const double t = (double)i / sampleRate;
            pcmIn[i] = (short)(7000.0 * std::sin(2.0 * 3.14159265358979 * 300.0 * t));
        }
        unsigned char tiny[8];
        int used = 0;
        bool rejected = true;
        for (int f = 0; f < 20; ++f) {
            used = -1;
            if (evs_enc_process(enc, pcmIn.data(), frameSize, tiny, (int)sizeof(tiny), &used) != EVS_ERROR) {
                rejected = false;
            }
        }
        check(rejected, "EVS short-buffer frames are rejected with EVS_ERROR");
        const int maxBytes = evs_max_bitstream_bytes(sampleRate);
        std::vector<unsigned char> payload(maxBytes);
        bool recovered = false;
        for (int f = 0; f < 3 && !recovered; ++f) {
            used = 0;
            if (evs_enc_process(enc, pcmIn.data(), frameSize, payload.data(), maxBytes, &used) == EVS_OK && used > 0) {
                int n = 0;
                recovered = evs_dec_process(dec, payload.data(), used, pcmOut.data(), &n) == EVS_OK && n == frameSize;
            }
        }
        check(recovered, "EVS encoder recovers after rejected short-buffer frames");
    }
    if (enc) evs_enc_destroy(enc);
    if (dec) evs_dec_destroy(dec);

    // Creation-time validation: unsupported rates and SC-VBR without DTX fail cleanly.
    check(evs_enc_create(32000, 10000, EVS_SWB) == nullptr, "EVS rejects unsupported bitrate 10000");
    EVS_EncOptions noDtx; evs_enc_options_init(&noDtx); noDtx.sc_vbr_enable = 1;
    check(evs_enc_create_ex(32000, 7200, EVS_SWB, &noDtx) == nullptr, "EVS rejects SC-VBR without DTX");
}
#endif // !TELEPHONY_DISTRIBUTION_BUILD

// ---------------------------------------------------------------------------
// Part 3: runtime parameter updates must take effect without resetting codecs
// ---------------------------------------------------------------------------
#ifndef TELEPHONY_DISTRIBUTION_BUILD
static std::vector<float> renderEvs(bool reapplyEachBlock) {
    using namespace TelephonyDSP;
    const int sampleRate = 48000, blockSize = 512, totalSamples = sampleRate;
    SignalProcessor dsp;
    dsp.setSampleRate(sampleRate);
    dsp.setMode(EraMode::EVS_NATIVE);
    dsp.setSimulateLatency(false);
    dsp.setParameters(1.0f, 0.0f, false, 0.0f, 0.0f, 0.0f);
    std::vector<float> outAll; outAll.reserve(totalSamples + blockSize);
    std::vector<float> inBlock(blockSize), outBlock(blockSize);
    const double twoPi = 2.0 * 3.14159265358979;
    for (int processed = 0; processed < totalSamples; processed += blockSize) {
        for (int i = 0; i < blockSize; ++i) {
            const double t = (double)(processed + i) / sampleRate;
            const double env = (std::fmod(t, 0.20) < 0.14) ? 1.0 : 0.0;
            inBlock[i] = (float)(0.35 * env * (std::sin(twoPi * 240.0 * t) + 0.4 * std::sin(twoPi * 720.0 * t)));
        }
        if (reapplyEachBlock) {
            // Mirrors a host sending an unrelated knob update (same values) every block.
            dsp.setEvsScVbrEnabled(false);
            dsp.setParameters(1.0f, 0.0f, false, 0.0f, 0.0f, 0.0f);
        }
        float* inPtr = inBlock.data(); float* outPtr = outBlock.data();
        dsp.process(&inPtr, 1, &outPtr, 1, blockSize);
        outAll.insert(outAll.end(), outBlock.begin(), outBlock.end());
    }
    return outAll;
}
#endif

#if TELEPHONY_EXPERIMENTAL_NETWORK && !defined(TELEPHONY_DISTRIBUTION_BUILD)
static std::vector<float> renderOpus(int bitrate, bool reapplyEachBlock) {
    using namespace TelephonyDSP;
    const int sampleRate = 48000, blockSize = 512, totalSamples = sampleRate * 2;
    SignalProcessor dsp;
    dsp.setSampleRate(sampleRate);
    dsp.setMode(EraMode::OPUS_VOIP);
    dsp.setSimulateLatency(false);
    dsp.setOpusBitrate(bitrate);
    dsp.setParameters(1.0f, 0.0f, false, 0.0f, 0.0f, 0.0f);
    std::vector<float> outAll; outAll.reserve(totalSamples + blockSize);
    std::vector<float> inBlock(blockSize), outBlock(blockSize);
    uint32_t lcg = 0x13579BDFu;
    const double twoPi = 2.0 * 3.14159265358979;
    for (int processed = 0; processed < totalSamples; processed += blockSize) {
        for (int i = 0; i < blockSize; ++i) {
            const double t = (double)(processed + i) / sampleRate;
            lcg = lcg * 1664525u + 1013904223u;
            const double noise = ((double)((lcg >> 8) & 0xFFFFu) / 32767.5 - 1.0);
            const double env = (t > 0.10 && t < 1.90) ? 1.0 : 0.15;
            inBlock[i] = (float)(0.25 * env * (std::sin(twoPi * (170.0 + 60.0 * t) * t) + 0.4 * noise));
        }
        if (reapplyEachBlock) {
            dsp.setOpusBitrate(bitrate);
            dsp.setParameters(1.0f, 0.0f, false, 0.0f, 0.0f, 0.0f);
        }
        float* inPtr = inBlock.data(); float* outPtr = outBlock.data();
        dsp.process(&inPtr, 1, &outPtr, 1, blockSize);
        outAll.insert(outAll.end(), outBlock.begin(), outBlock.end());
    }
    return outAll;
}
#endif

static void runReconfigurationStability() {
#ifndef TELEPHONY_DISTRIBUTION_BUILD
    const std::vector<float> evsBase = renderEvs(false);
    const std::vector<float> evsAgain = renderEvs(true);
    bool evsSame = evsBase.size() == evsAgain.size();
    for (size_t i = 0; evsSame && i < evsBase.size(); ++i) {
        if (evsBase[i] != evsAgain[i]) evsSame = false;
    }
    check(evsSame, "EVS_NATIVE: re-applying unchanged parameters does not reset codec state");
#endif
#if TELEPHONY_EXPERIMENTAL_NETWORK && !defined(TELEPHONY_DISTRIBUTION_BUILD)
    const std::vector<float> opus24Base = renderOpus(24000, false);
    const std::vector<float> opus24Again = renderOpus(24000, true);
    bool reapplyStable = opus24Base.size() == opus24Again.size();
    for (size_t i = 0; reapplyStable && i < opus24Base.size(); ++i) {
        if (opus24Base[i] != opus24Again[i]) reapplyStable = false;
    }
    check(reapplyStable, "OPUS_VOIP: re-applying unchanged parameters does not reset codec/transport state");
    const std::vector<float> opus64 = renderOpus(64000, false);
    double diffEnergy = 0.0;
    for (size_t i = 0; i < opus24Base.size() && i < opus64.size(); ++i) {
        const double d = (double)opus24Base[i] - (double)opus64[i];
        diffEnergy += d * d;
    }
    check(opus24Base.size() == opus64.size() && diffEnergy > 1e-6,
          "OPUS_VOIP: 24 kbps and 64 kbps renders differ (bitrate takes effect)");
#endif
}

// Energy-VAD regression: the RMS threshold must not grow with frame length,
// and a freshly selected EVS_LIKE channel must configure its VAD (it used to
// report "unknown" forever because the helper was only created with a
// codec, and "unknown" was then treated as definite silence).
static void runEnergyVadRegression() {
#if TELEPHONY_EXPERIMENTAL_NETWORK
    using namespace TelephonyDSP;
    const double twoPi = 2.0 * 3.14159265358979;
    // Speech-like harmonic tone with vibrato (a stationary pure sine is treated
    // as background noise by the SpeexDSP denoiser).  Feed enough frames for
    // the denoiser to adapt, then read the probability of the last frame.
    // With the old sqrt(frameSize/160) threshold scaling the 960-sample case
    // used a 2.45x higher RMS threshold than the 160-sample case.
    auto measureAux = [&](int sr, int fs) -> float {
        SpeexDSPAux aux;
        aux.configure(sr, fs);
        std::vector<int16_t> frame(fs);
        double phase = 0.0;
        float best = -1.0f;
        for (int f = 0; f < 60; ++f) {
            for (int i = 0; i < fs; ++i) {
                const double t = (double)(f * fs + i) / (double)sr;
                const double freq = 220.0 * (1.0 + 0.1 * std::sin(twoPi * 5.0 * t));
                phase += twoPi * freq / (double)sr;
                const double env = (std::fmod(t, 0.25) < 0.15) ? 1.0 : 0.0;
                const double s = std::sin(phase) + 0.5 * std::sin(2.0 * phase) + 0.25 * std::sin(3.0 * phase);
                frame[i] = (int16_t)(7000.0 * env * s);
            }
            aux.runPreprocess(frame.data());
            const float prob = aux.getSpeechProbability();
            if (prob > best) best = prob;
        }
        return best;
    };
    const float shortProb = measureAux(8000, 160);
    const float longProb = measureAux(48000, 960);
    char vadLabel[160];
    std::snprintf(vadLabel, sizeof(vadLabel),
                  "energy VAD classifies voiced tone as speech at both frame sizes (p160=%.3f p960=%.3f)",
                  shortProb, longProb);
    check(shortProb > 0.5f && longProb > 0.5f, vadLabel);
    SpeexDSPAux unconfigured;
    check(unconfigured.getSpeechProbability() < 0.0f,
          "unconfigured energy VAD reports -1 unknown sentinel");

    ChannelProcessor ch(48000.0);
    ch.setMode(EraMode::EVS_LIKE);
    ch.configure(false, 0.0f, 0.0f, 0.0f);
    std::vector<float> in(1024), out(1024);
    const int blockSamples = 48000 / 5; // 200 ms of host-rate audio
    for (int done = 0; done < blockSamples; done += 1024) {
        const int n = (blockSamples - done < 1024) ? (blockSamples - done) : 1024;
        for (int i = 0; i < n; ++i) {
            const double t = (double)(done + i) / 48000.0;
            in[i] = (float)(0.5 * std::sin(twoPi * 300.0 * t));
        }
        ch.pushInput(in.data(), n);
        ch.pullOutput(out.data(), n);
    }
    const float speechProb = ch.getLastVadProb();
    check(speechProb > 0.5f, "fresh EVS_LIKE channel configures VAD (loud tone is speech)");
    for (int done = 0; done < blockSamples; done += 1024) {
        const int n = (blockSamples - done < 1024) ? (blockSamples - done) : 1024;
        std::fill(in.begin(), in.begin() + n, 0.0f);
        ch.pushInput(in.data(), n);
        ch.pullOutput(out.data(), n);
    }
    const float silenceProb = ch.getLastVadProb();
    check(silenceProb >= 0.0f && silenceProb <= 0.5f,
          "fresh EVS_LIKE VAD reports silence probability (not unknown) for digital silence");
#endif
}

int main() {
    runModeSweep();
#ifndef TELEPHONY_DISTRIBUTION_BUILD
    runEvsApiRoundTrip(16000, EVS_WB, "WB 16k");
    // 32 kHz SWB at 13.2 kbps is the plugin's default EVS_NATIVE config.
    runEvsApiRoundTrip(32000, EVS_SWB, "SWB 32k");
    runEvsBitrateMatrix();
    runEvsShortBufferRecovery();
#endif
    runReconfigurationStability();
    runEnergyVadRegression();
    if (g_failures) {
        std::fprintf(stderr, "\n%d check(s) FAILED\n", g_failures);
        return 1;
    }
    std::printf("\nall checks passed\n");
    return 0;
}
