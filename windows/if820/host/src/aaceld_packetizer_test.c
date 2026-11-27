// SPDX-License-Identifier: GPL-3.0-only
#include <stdio.h>
#include <stdint.h>
#include <math.h>
#include "aacenc_lib.h"
#include "aacdecoder_lib.h"
#include "aaceld_packetizer.h"

int aaceld_production_fill_self_test(void);

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "AAC-ELD packet regression failed at line %d: %s\n", __LINE__, #condition); \
    result = 1; goto done; } } while (0)

static uint32_t hash_bytes(uint32_t hash, const uint8_t *bytes, unsigned size) {
    for (unsigned i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * 16777619u;
    return hash;
}

static uint32_t next_random(uint32_t *state) {
    *state ^= *state << 13; *state ^= *state >> 17; *state ^= *state << 5;
    return *state;
}

void aaceld_test_make_pcm(unsigned n, uint32_t *random, int16_t pcm[960]) {
    unsigned mode = (n / 113) % 6;
    for (unsigned i = 0; i < 480; ++i) {
        double t = (n * 480.0 + i) / 48000.0;
        int sample;
        switch (mode) {
            case 0: sample = 0; break;
            case 1: sample = (int)(sin(t * 6.283185307179586 * 997) * 24000); break;
            case 2: sample = (int)(next_random(random) & 65535) - 32768; break;
            case 3: sample = i < 100 ? (int)(next_random(random) & 65535) - 32768 : 0; break;
            case 4: sample = (int)(sin(t * 6.283185307179586 * (40 + (n % 113) * 180)) * 15000); break;
            default: sample = n % 5 == 0 ? (int)(next_random(random) & 65535) - 32768 :
                (int)(sin(t * 6.283185307179586 * 160) * 7000); break;
        }
        pcm[i * 2] = (int16_t)sample;
        pcm[i * 2 + 1] = mode == 2 ? (int16_t)(next_random(random) & 65535) : (int16_t)sample;
    }
}

typedef struct {
    uint32_t random;
    unsigned duration, mode, amplitude, frequency, offset;
} transient_fixture_t;

// The earlier periodic fixture exceeds the local 986-byte packing policy, but
// not this AirPods connection's measured 1011-byte negotiated payload limit.
// Randomized deterministic block transitions also cross that real wire limit.
static void make_transient_pcm(unsigned n, transient_fixture_t *state, int16_t pcm[960]) {
    if (--state->duration == 0) {
        state->duration = 1 + next_random(&state->random) % 170;
        state->mode = next_random(&state->random) % 10;
        state->amplitude = next_random(&state->random) % 32768;
        state->frequency = 20 + next_random(&state->random) % 18000;
        state->offset = next_random(&state->random) % 400;
    }
    for (unsigned i = 0; i < 480; ++i) {
        double t = (n * 480.0 + i) / 48000.0;
        int sample;
        switch (state->mode) {
            case 0: sample = 0; break;
            case 1: sample = (int)(sin(t * 6.283185307179586 * state->frequency) * state->amplitude); break;
            case 2: sample = (int)(next_random(&state->random) & 65535) - 32768; break;
            case 3: sample = i < state->offset ? (int)(next_random(&state->random) & 65535) - 32768 : 0; break;
            case 4: sample = (int)(sin(t * 6.283185307179586 * (40 + (n % 113) * 180)) * state->amplitude); break;
            case 5: sample = n % 5 == 0 ? (int)(next_random(&state->random) & 65535) - 32768 :
                (int)(sin(t * 6.283185307179586 * 160) * state->amplitude); break;
            case 6: sample = i % 3 == 0 ? (int)state->amplitude : -(int)state->amplitude; break;
            case 7: sample = (int)((sin(t * 6.283185307179586 * state->frequency) +
                sin(t * 6.283185307179586 * state->frequency * 1.23) +
                sin(t * 6.283185307179586 * state->frequency * .72)) * state->amplitude / 3); break;
            case 8: sample = (int)(((next_random(&state->random) & 65535) / 65535.0 - .5) * state->amplitude); break;
            default: sample = i % 50 == state->offset % 50 ? 32767 : 0; break;
        }
        pcm[i * 2] = (int16_t)sample;
        pcm[i * 2 + 1] = state->mode == 2 ? (int16_t)((int)(next_random(&state->random) & 65535) - 32768) :
            (int16_t)(state->mode == 8 ? -sample : sample);
    }
}

typedef struct {
    HANDLE_AACDECODER decoder;
    uint16_t next_sequence;
    unsigned frames, packets;
    uint32_t byte_hash, timestamp;
} receiver_t;

// Decode the bytes that actually fit in each transmitted packet, rather than
// decoding the encoder output directly. This detects missing/duplicated/cut AUs.
static int receive_packet(receiver_t *receiver, const uint8_t *packet, uint16_t size, uint16_t frames) {
    unsigned offset = 0, parsed = 0;
    if (size > 986 || !size) return 1;
    while (offset < size) {
        if (size - offset < 4 || (packet[offset] & 0xf0) != 0xb0 || (packet[offset + 2] & 0xf0) != 0x10) return 2;
        uint16_t sequence = (uint16_t)(((packet[offset] & 0x0f) << 8) | packet[offset + 1]);
        unsigned bytes = ((packet[offset + 2] & 0x0f) << 8) | packet[offset + 3];
        offset += 4;
        if (sequence != receiver->next_sequence || !bytes || bytes > size - offset) return 3;
        receiver->next_sequence = (uint16_t)((sequence + 1) & 0x0fff);
        receiver->byte_hash = hash_bytes(receiver->byte_hash, packet + offset, bytes);
        UCHAR *data[] = {(UCHAR *)packet + offset};
        UINT sizes[] = {bytes}, remaining = bytes;
        int16_t pcm[960];
        if (aacDecoder_Fill(receiver->decoder, data, sizes, &remaining) != AAC_DEC_OK || remaining ||
            aacDecoder_DecodeFrame(receiver->decoder, pcm, 960, 0) != AAC_DEC_OK) return 4;
        CStreamInfo *info = aacDecoder_GetStreamInfo(receiver->decoder);
        if (!info || info->numChannels != 2 || info->sampleRate != 48000 || info->frameSize != 480) return 5;
        offset += bytes; parsed++;
    }
    if (parsed != frames) return 6;
    receiver->frames += parsed;
    receiver->timestamp += parsed * 480;
    receiver->packets++;
    return 0;
}

int aaceld_packetizer_self_test(void) {
    int result = 0;
    HANDLE_AACENCODER encoder = NULL;
    receiver_t receiver = {0};
    uint8_t packet[1500], encoded[1536];
    uint16_t used = 0, frames = 0, sequence = 0x0fff;
    memset(packet, 0xa5, sizeof(packet));
    memset(encoded, 0x5a, sizeof(encoded));
    // Exact fit, 12-bit wrap, an intact deferred unit, and a negotiated cap
    // smaller than the local storage. A rejected append must not mutate state.
    CHECK(aaceld_append_access_unit(packet, sizeof(packet), &used, &frames, &sequence, encoded, 500, 986) == AACELD_APPEND_OK);
    CHECK(aaceld_append_access_unit(packet, sizeof(packet), &used, &frames, &sequence, encoded, 478, 986) == AACELD_APPEND_OK);
    CHECK(used == 986 && frames == 2 && sequence == 1 && packet[986] == 0xa5);
    uint32_t before = hash_bytes(0, packet, sizeof(packet));
    CHECK(aaceld_append_access_unit(packet, sizeof(packet), &used, &frames, &sequence, encoded, 444, 986) == AACELD_APPEND_FULL);
    CHECK(used == 986 && frames == 2 && sequence == 1 && before == hash_bytes(0, packet, sizeof(packet)));
    used = 0; frames = 0;
    CHECK(aaceld_append_access_unit(packet, sizeof(packet), &used, &frames, &sequence, encoded, 444, 448) == AACELD_APPEND_OK);
    CHECK(used == 448 && frames == 1 && sequence == 2);
    used = 0; frames = 0;
    CHECK(aaceld_append_access_unit(packet, sizeof(packet), &used, &frames, &sequence, encoded, 445, 448) == AACELD_APPEND_INVALID);
    CHECK(aaceld_append_access_unit(packet, sizeof(packet), &used, &frames, &sequence, encoded, 0, 986) == AACELD_APPEND_INVALID);
    CHECK(aaceld_append_access_unit(packet, 100, &used, &frames, &sequence, encoded, 50, 986) == AACELD_APPEND_INVALID);
    CHECK(used == 0 && frames == 0 && sequence == 2);

    for (unsigned fixture = 0; fixture < 2; ++fixture) {
    CHECK(aacEncOpen(&encoder, 0x01, 2) == AACENC_OK);
    struct { AACENC_PARAM key; UINT value; } params[] = {
        {AACENC_AOT,39}, {AACENC_BITRATE,265000}, {AACENC_SAMPLERATE,48000},
        {AACENC_CHANNELMODE,MODE_2}, {AACENC_GRANULE_LENGTH,480},
        {AACENC_SBR_MODE,0}, {AACENC_BITRATEMODE,0}, {AACENC_AFTERBURNER,0}, {AACENC_TRANSMUX,TT_MP4_RAW}
    };
    for (unsigned i = 0; i < sizeof(params)/sizeof(params[0]); ++i)
        CHECK(aacEncoder_SetParam(encoder, params[i].key, params[i].value) == AACENC_OK);
    CHECK(aacEncEncode(encoder, NULL, NULL, NULL, NULL) == AACENC_OK);
    AACENC_InfoStruct info;
    CHECK(aacEncInfo(encoder, &info) == AACENC_OK);
    CHECK(info.frameLength == 480 && info.maxOutBufBytes <= sizeof(encoded));
    receiver.decoder = aacDecoder_Open(TT_MP4_RAW, 1);
    CHECK(receiver.decoder != NULL);
    UCHAR *asc[] = {info.confBuf}; UINT asc_size[] = {info.confSize};
    CHECK(aacDecoder_ConfigRaw(receiver.decoder, asc, asc_size) == AAC_DEC_OK);
    receiver.next_sequence = 1; receiver.byte_hash = 2166136261u;
    sequence = 1; used = frames = 0;
    uint32_t random = 0x12345678, source_hash = 2166136261u;
    transient_fixture_t transient = {0x12345678, 1, 0, 0, 0, 0};
    unsigned old_bytes = 0, old_frames = 0, old_oversized = 0, old_over_peer = 0, old_max = 0, carried = 0, encoded_frames = 0;
    unsigned frame_count = fixture == 0 ? 120000 : 10000;
    // Twenty minutes of deterministic silence, tones, independent noise and
    // abrupt transients. The old 400-byte size guess must fail on this fixture.
    for (unsigned n = 0; n < frame_count; ++n) {
        int16_t pcm[960];
        if (fixture == 0) aaceld_test_make_pcm(n, &random, pcm);
        else make_transient_pcm(n, &transient, pcm);
        void *input = pcm, *output = encoded;
        int in_id = IN_AUDIO_DATA, out_id = OUT_BITSTREAM_DATA, in_size = sizeof(pcm), out_size = sizeof(encoded), in_element = 2, out_element = 1;
        AACENC_BufDesc in = {1, &input, &in_id, &in_size, &in_element}, out = {1, &output, &out_id, &out_size, &out_element};
        AACENC_InArgs in_args = {960, 0}; AACENC_OutArgs out_args = {0};
        CHECK(aacEncEncode(encoder, &in, &out, &in_args, &out_args) == AACENC_OK);
        if (!out_args.numOutBytes) continue;
        CHECK(out_args.numOutBytes > 0 && out_args.numOutBytes <= sizeof(encoded));
        uint16_t bytes = (uint16_t)out_args.numOutBytes;
        source_hash = hash_bytes(source_hash, encoded, bytes); encoded_frames++;
        old_bytes += bytes + 4; old_frames++;
        if (old_frames >= 3 || old_bytes >= 986 - 400) {
            if (old_bytes > 986) old_oversized++;
            if (old_bytes > 1011) old_over_peer++;
            if (old_bytes > old_max) old_max = old_bytes;
            old_bytes = old_frames = 0;
        }
        int appended = aaceld_append_access_unit(packet, sizeof(packet), &used, &frames, &sequence, encoded, bytes, 986);
        if (appended == AACELD_APPEND_FULL) {
            CHECK(receive_packet(&receiver, packet, used, frames) == 0);
            used = frames = 0; carried++;
            appended = aaceld_append_access_unit(packet, sizeof(packet), &used, &frames, &sequence, encoded, bytes, 986);
        }
        CHECK(appended == AACELD_APPEND_OK);
        if (frames >= 3 || used >= 986 - 400) {
            CHECK(receive_packet(&receiver, packet, used, frames) == 0);
            used = frames = 0;
        }
    }
    if (used) CHECK(receive_packet(&receiver, packet, used, frames) == 0);
    CHECK(old_oversized > 0 && carried > 0);
    if (fixture == 1) CHECK(old_over_peer > 0);
    CHECK(receiver.frames == encoded_frames && receiver.byte_hash == source_hash);
    CHECK(receiver.timestamp == encoded_frames * 480);
    printf("AAC-ELD %s regression: %u access units decoded, %u deferred, old_over986=%u old_over1011=%u old_max=%u; bounds/order/sequence/RTP: PASS\n",
        fixture == 0 ? "periodic" : "transient", encoded_frames, carried, old_oversized, old_over_peer, old_max);
    aacDecoder_Close(receiver.decoder);
    memset(&receiver, 0, sizeof(receiver));
    aacEncClose(&encoder);
    }
done:
    if (receiver.decoder) aacDecoder_Close(receiver.decoder);
    if (encoder) aacEncClose(&encoder);
    if (!result) result = aaceld_production_fill_self_test();
    return result;
}
