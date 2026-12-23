/*
 * ota_layout.h - fixed flash layout for STM32F405 OTA (OTA_PLAN.md §3).
 *
 * These addresses are part of the image format and of every unit in the
 * field: never move them.
 */
#ifndef OTA_LAYOUT_H
#define OTA_LAYOUT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Internal flash (F405, single bank, 1 MB) ---- */
#define OTA_INT_FLASH_BASE      0x08000000u
#define OTA_INT_FLASH_SIZE      0x00100000u
#define OTA_INT_SECTOR_COUNT    12

#define OTA_BOOT_FIRST_SECTOR   0        /* bootloader: sectors 0-1, 32 KB  */
#define OTA_CFG_FIRST_SECTOR    2        /* config store: sectors 2-3       */
#define OTA_CFG_ADDR            0x08008000u
#define OTA_CFG_SIZE            0x00008000u
#define OTA_APP_FIRST_SECTOR    4        /* app slot: sector 4 onwards      */

#define OTA_APP_SLOT_ADDR       0x08010000u  /* image header               */
#define OTA_HDR_SIZE            0x200u       /* imgtool --header-size      */
#define OTA_APP_VECTOR_ADDR     (OTA_APP_SLOT_ADDR + OTA_HDR_SIZE)
#define OTA_SLOT_SIZE           0x000E0000u  /* 896 KB, = each NOR slot     */

/* ---- SPI NOR (2 MB) ---- */
#define OTA_NOR_SECTOR          0x1000u      /* 4 KB erase unit             */
#define OTA_NOR_JOURNAL_A       0x000000u
#define OTA_NOR_JOURNAL_B       0x001000u
#define OTA_NOR_MANIFEST        0x002000u    /* manifest of the image being received (resume) */
#define OTA_NOR_STAGING         0x010000u
#define OTA_NOR_BACKUP          0x0F0000u
#define OTA_NOR_CFG_BACKUP      0x1D0000u

/* ---- RAM, for vector-table sanity checks ---- */
#define OTA_SRAM_START          0x20000000u
#define OTA_SRAM_END            0x20020000u  /* 128 KB                      */
#define OTA_CCM_START           0x10000000u
#define OTA_CCM_END             0x10010000u  /* 64 KB                       */

/* ---- Board ids (custom TLV 0xA0) ---- */
#define OTA_BOARD_FEATHER_F405  0x01u
#define OTA_BOARD_PREOBD_V1     0x02u

/* Start address and size of internal flash sector s (0..11). */
uint32_t ota_int_sector_addr(int s);
uint32_t ota_int_sector_size(int s);

#ifdef __cplusplus
}
#endif

#endif /* OTA_LAYOUT_H */
