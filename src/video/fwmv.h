// src/video/fwmv.h
#ifndef FWMV_H
#define FWMV_H
#include <stdint.h>

#define FWMV_MAGIC        "FWMV"
#define FWMV_HEADER_SIZE  64

#define FWMV_CODEC_MJPEG  1
#define FWMV_CODEC_RAW565 2
#define FWMV_CODEC_RLE565 3
#define FWMV_FLAG_AUDIO   (1u << 0)
#define FWMV_AUDIO_IMA_ADPCM 1

#define FWMV_VERSION_2    2

// v2 record stream (after data_offset): {type,reserved,size} + payload + pad-to-4.
#define FWMV_REC_VIDEO    1
#define FWMV_REC_AUDIO    2
#define FWMV_REC_END      0xFFFF
#define FWMV_MAX_RECORD   65536u
#define FWMV_REC_ALIGN    4u

// v2 seek index (appended after the END record; header index_offset points at
// it): "FWIX" + u32 count + count 16-byte entries. An entry pins a VIDEO
// record boundary with the audio-stream position and ADPCM decoder state at
// that boundary (the headerless ADPCM stream is stateful from file start).
#define FWMV_INDEX_MAGIC  "FWIX"
#define FWMV_INDEX_MAX    600

#pragma pack(push, 1)
typedef struct {
    char     magic[4];      // "FWMV"
    uint16_t version;
    uint16_t flags;
    uint16_t codec;
    uint16_t width;
    uint16_t height;
    uint16_t fps_num;
    uint16_t fps_den;
    uint32_t frame_count;
    uint32_t index_offset;  // byte offset to index table
    uint32_t data_offset;   // byte offset to frame data
    uint32_t audio_offset;  // 0 if none
    uint16_t audio_codec;   // FWMV_AUDIO_* (valid when FWMV_FLAG_AUDIO set)
    uint16_t audio_rate;    // sample rate, Hz
    uint32_t audio_size;    // audio blob bytes at audio_offset
    uint32_t audio_samples; // total PCM sample count
    uint8_t  reserved[FWMV_HEADER_SIZE - 4 - 2*7 - 4*4 - 12];
} fwmv_header_t;

typedef struct { uint16_t type; uint16_t reserved; uint32_t size; } fwmv_record_hdr_t;

typedef struct {
    uint32_t frame_no;            // first VIDEO record at/after this offset
    uint32_t file_offset;         // absolute byte offset of that record header
    uint32_t audio_bytes_before;  // ADPCM bytes in records before this offset
    int16_t  adpcm_predictor;     // decoder state after those bytes
    uint8_t  adpcm_step_index;
    uint8_t  pad;
} fwmv_index_entry_t;
#pragma pack(pop)

_Static_assert(sizeof(fwmv_header_t) == FWMV_HEADER_SIZE, "FWMV header must be 64 bytes");
_Static_assert(sizeof(fwmv_record_hdr_t) == 8, "FWMV record header must be 8 bytes");
_Static_assert(sizeof(fwmv_index_entry_t) == 16, "FWMV index entry must be 16 bytes");

// Validate a v2 stream header (magic, version, MJPEG codec, sane fps/offsets).
// Dimension limits are the player's business. Returns 0 on success.
int fwmv_header_check(const fwmv_header_t *h);

// Byte length of a v2 stream (header through END record incl.), walking the
// records in a memory-mapped blob. 0 if invalid/unterminated within max_size.
uint32_t fwmv_v2_stream_length(const uint8_t *blob, uint32_t max_size);

#endif
