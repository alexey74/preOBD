/*
 * sd_log_name.h - The number in a LOG####.CSV name (#755)
 *
 * Pure and header-only, so the native tests can run it (test/test_sd_log_name).
 */

#ifndef SD_LOG_NAME_H
#define SD_LOG_NAME_H

#include <stdint.h>

// 1-9999 for exactly LOG0001.CSV to LOG9999.CSV, 0 for anything else. Either
// case: a computer can rewrite a FAT name in lower case, and it is still taken.
static inline uint16_t sdLogNumber(const char* name) {
    static const char pattern[] = "LOG####.CSV";
    uint16_t n = 0;
    for (uint8_t i = 0; i < sizeof(pattern) - 1; i++) {
        char c = name[i];
        if (pattern[i] == '#') {
            if (c < '0' || c > '9') return 0;
            n = n * 10 + (c - '0');
        } else {
            if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
            if (c != pattern[i]) return 0;
        }
    }
    return name[sizeof(pattern) - 1] == '\0' ? n : 0;
}

#endif // SD_LOG_NAME_H
