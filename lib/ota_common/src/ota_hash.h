/*
 * ota_hash.h - SHA-256 (image identity, MCUboot TLV 0x10) and CRC32 (zlib
 * polynomial; journal records). Small software versions: the F405 has no
 * hash unit, and its CRC unit isn't zlib-compatible.
 */
#ifndef OTA_HASH_H
#define OTA_HASH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t h[8];
    uint64_t len;       /* bytes hashed so far */
    uint8_t  buf[64];
    uint32_t used;      /* bytes in buf */
} ota_sha256_t;

void ota_sha256_init(ota_sha256_t *c);
void ota_sha256_update(ota_sha256_t *c, const void *data, uint32_t len);
void ota_sha256_final(ota_sha256_t *c, uint8_t out[32]);

/* zlib CRC32 (reflected 0xEDB88320, init and final xor 0xFFFFFFFF). */
uint32_t ota_crc32(const void *data, uint32_t len);

#ifdef __cplusplus
}
#endif

#endif /* OTA_HASH_H */
