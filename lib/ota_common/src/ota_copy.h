/*
 * ota_copy.h - verified copies between internal flash and NOR, shared by the
 * bootloader (install, rollback) and the app (backup pre-copy, config backup).
 */
#ifndef OTA_COPY_H
#define OTA_COPY_H

#include <stdbool.h>
#include <stdint.h>

#include "ota_flash.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Number of app-slot sectors (from OTA_APP_FIRST_SECTOR) that `size` bytes
 * from OTA_APP_SLOT_ADDR occupy. */
int ota_app_sector_count(uint32_t size);

/*
 * Erase internal sector `sector` and program `len` bytes into its start from
 * NOR `src`, reading every chunk back. False on any failure.
 */
bool ota_copy_nor_to_int(const ota_flash_t *f, int sector, uint32_t src, uint32_t len);

/*
 * Copy `len` bytes from internal `src` to NOR `dst`, erasing the 4 KB NOR
 * sectors it covers first (dst is 4 KB aligned), reading every chunk back.
 */
bool ota_copy_int_to_nor(const ota_flash_t *f, uint32_t src, uint32_t dst, uint32_t len);

/* The same into NOR already erased (page-aligned dst): no erase, no wait. */
bool ota_copy_int_to_nor_noerase(const ota_flash_t *f, uint32_t src, uint32_t dst, uint32_t len);

#ifdef __cplusplus
}
#endif

#endif /* OTA_COPY_H */
