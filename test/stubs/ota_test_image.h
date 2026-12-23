// ota_test_image.h — OTA test images in the MCUboot layout imgtool writes
// (header, payload, protected board-id TLV, SHA-256 TLV), for the native OTA
// tests. Needs ota_hash.h, ota_image.h and ota_layout.h included first.
#ifndef OTA_TEST_IMAGE_H
#define OTA_TEST_IMAGE_H

#include <string.h>

struct Img {
    uint8_t  data[300 * 1024];
    uint32_t total;
    uint8_t  sha[32];
};


static void put16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t* p, uint32_t v) { put16(p, (uint16_t)v); put16(p + 2, (uint16_t)(v >> 16)); }

static void build_image(Img* im, uint32_t payload, uint32_t seed, uint8_t board) {
    uint8_t* d = im->data;
    memset(d, 0, sizeof im->data);
    put32(d, OTA_IMAGE_MAGIC);
    put16(d + 8, OTA_HDR_SIZE);
    put16(d + 10, 9);                    // protected TLVs: info 4 + board 5
    put32(d + 12, payload);
    d[20] = 0; d[21] = 18; put32(d + 24, seed);
    uint8_t* p = d + OTA_HDR_SIZE;
    put32(p, 0x20020000u);               // initial SP
    put32(p + 4, OTA_APP_VECTOR_ADDR + 0x101u);
    uint32_t r = seed;
    for (uint32_t i = 8; i < payload; ++i) { r = r * 1664525u + 1013904223u; p[i] = (uint8_t)(r >> 24); }
    uint8_t* t = p + payload;
    put16(t, OTA_TLV_PROT_MAGIC); put16(t + 2, 9);
    put16(t + 4, OTA_TLV_BOARD_ID); put16(t + 6, 1); t[8] = board;
    uint32_t hashed = OTA_HDR_SIZE + payload + 9;
    ota_sha256_t c;
    ota_sha256_init(&c);
    ota_sha256_update(&c, d, hashed);
    ota_sha256_final(&c, im->sha);
    t = d + hashed;
    put16(t, OTA_TLV_INFO_MAGIC); put16(t + 2, 40);
    put16(t + 4, OTA_TLV_SHA256); put16(t + 6, 32);
    memcpy(t + 8, im->sha, 32);
    im->total = hashed + 40;
}

#endif  // OTA_TEST_IMAGE_H
