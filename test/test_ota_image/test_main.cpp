// Native unit test: lib/ota_common hashing and image parsing (OTA_PLAN.md §4).
//
// The image fixture is a real `imgtool sign` output (gen_imgtool_fixture.py),
// so the parser is checked against the tool that will build release images,
// not only against this repo's idea of the format.
#include <unity.h>

#include <stdio.h>
#include <string.h>

#include "ota_hash.h"
#include "ota_image.h"
#include "ota_sim.h"

#include "imgtool_fixture.h"

void setUp() { sim_reset(); }
void tearDown() {}

static void hex32(const char* hex, uint8_t out[32]) {
    for (int i = 0; i < 32; ++i) {
        unsigned v;
        sscanf(hex + 2 * i, "%2x", &v);
        out[i] = (uint8_t)v;
    }
}

static void sha(const void* d, uint32_t n, uint8_t out[32]) {
    ota_sha256_t c;
    ota_sha256_init(&c);
    ota_sha256_update(&c, d, n);
    ota_sha256_final(&c, out);
}

static void test_sha256_vectors() {
    uint8_t got[32], want[32];
    sha("", 0, got);
    hex32("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", want);
    TEST_ASSERT_EQUAL_MEMORY(want, got, 32);

    sha("abc", 3, got);
    hex32("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", want);
    TEST_ASSERT_EQUAL_MEMORY(want, got, 32);

    const char* two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";   // 56 B: padding spills a block
    sha(two, (uint32_t)strlen(two), got);
    hex32("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1", want);
    TEST_ASSERT_EQUAL_MEMORY(want, got, 32);

    // Streaming in odd pieces must match one call.
    static uint8_t big[1000];
    for (int i = 0; i < 1000; ++i) big[i] = (uint8_t)(i * 31);
    uint8_t one[32];
    sha(big, sizeof big, one);
    ota_sha256_t c;
    ota_sha256_init(&c);
    for (uint32_t o = 0; o < sizeof big; o += 37) {
        ota_sha256_update(&c, big + o, sizeof big - o < 37 ? (uint32_t)(sizeof big - o) : 37);
    }
    ota_sha256_final(&c, got);
    TEST_ASSERT_EQUAL_MEMORY(one, got, 32);
}

static void test_crc32_vector() {
    TEST_ASSERT_EQUAL_HEX32(0xCBF43926u, ota_crc32("123456789", 9));
}

static void put_fixture_nor(uint32_t base) {
    memcpy(g_sim.nor + base, kImgtoolImage, sizeof kImgtoolImage);
}

static void test_parse_imgtool_image() {
    put_fixture_nor(OTA_NOR_STAGING);
    ota_image_info_t info;
    TEST_ASSERT_EQUAL(OTA_IMG_OK, ota_image_check(&kSimFlash, OTA_MEM_NOR, OTA_NOR_STAGING, &info));
    TEST_ASSERT_EQUAL_UINT32(1000, info.img_size);
    TEST_ASSERT_EQUAL_UINT32(sizeof kImgtoolImage, info.total_size);
    TEST_ASSERT_EQUAL_UINT32(0x200 + 1000 + 17, info.hashed_size);
    TEST_ASSERT_EQUAL_UINT8(1, info.ver_major);
    TEST_ASSERT_EQUAL_UINT8(2, info.ver_minor);
    TEST_ASSERT_EQUAL_UINT16(3, info.ver_revision);
    TEST_ASSERT_EQUAL_UINT32(45, info.ver_build);
    TEST_ASSERT_TRUE(info.has_board_id);
    TEST_ASSERT_EQUAL_HEX8(OTA_BOARD_FEATHER_F405, info.board_id);
    const uint8_t git[8] = {0x6f, 0xb1, 0xa6, 0x61, 0, 0, 0, 0};
    TEST_ASSERT_EQUAL_MEMORY(git, info.git_hash, 8);
    uint8_t want[32];
    hex32("1da1b58f5b1bbca2ee3d97f31b9002cc74dbf044523e1a0cb1269d6a4061b423", want);   // hashlib
    TEST_ASSERT_EQUAL_MEMORY(want, info.sha256, 32);

    // The same bytes in internal flash parse the same.
    memcpy(g_sim.intf + (OTA_APP_SLOT_ADDR - OTA_INT_FLASH_BASE), kImgtoolImage, sizeof kImgtoolImage);
    TEST_ASSERT_EQUAL(OTA_IMG_OK, ota_image_check(&kSimFlash, OTA_MEM_INT, OTA_APP_SLOT_ADDR, &info));
}

static void test_payload_flip_is_a_hash_mismatch() {
    put_fixture_nor(OTA_NOR_STAGING);
    g_sim.nor[OTA_NOR_STAGING + 0x200 + 500] ^= 0x01;
    ota_image_info_t info;
    TEST_ASSERT_EQUAL(OTA_IMG_OK, ota_image_parse(&kSimFlash, OTA_MEM_NOR, OTA_NOR_STAGING, &info));
    TEST_ASSERT_EQUAL(OTA_IMG_HASH_MISMATCH, ota_image_verify(&kSimFlash, OTA_MEM_NOR, OTA_NOR_STAGING, &info));
}

static void test_protected_tlv_flip_is_a_hash_mismatch() {
    put_fixture_nor(OTA_NOR_STAGING);
    // The board id byte: header 0x200 + payload 1000 + prot info 4 + tlv hdr 4.
    g_sim.nor[OTA_NOR_STAGING + 0x200 + 1000 + 8] = 0x02;
    ota_image_info_t info;
    TEST_ASSERT_EQUAL(OTA_IMG_HASH_MISMATCH, ota_image_check(&kSimFlash, OTA_MEM_NOR, OTA_NOR_STAGING, &info));
}

static void test_erased_slot_has_no_image() {
    ota_image_info_t info;
    TEST_ASSERT_EQUAL(OTA_IMG_NO_MAGIC, ota_image_parse(&kSimFlash, OTA_MEM_NOR, OTA_NOR_STAGING, &info));
}

static void test_truncated_trailer_is_bad_tlv() {
    // An image whose trailer never got written (a cut during a USB upload,
    // which writes the header first) must not look bootable.
    put_fixture_nor(OTA_NOR_STAGING);
    memset(g_sim.nor + OTA_NOR_STAGING + 0x200 + 1000, 0xFF, sizeof kImgtoolImage - 0x200 - 1000);
    ota_image_info_t info;
    TEST_ASSERT_EQUAL(OTA_IMG_BAD_TLV, ota_image_parse(&kSimFlash, OTA_MEM_NOR, OTA_NOR_STAGING, &info));
}

static void test_wrong_header_size_refused() {
    put_fixture_nor(OTA_NOR_STAGING);
    g_sim.nor[OTA_NOR_STAGING + 8] = 0x00;
    g_sim.nor[OTA_NOR_STAGING + 9] = 0x04;   // 0x400
    ota_image_info_t info;
    TEST_ASSERT_EQUAL(OTA_IMG_BAD_HEADER, ota_image_parse(&kSimFlash, OTA_MEM_NOR, OTA_NOR_STAGING, &info));
}

static void test_image_linked_elsewhere_refused() {
    // Reset vector pointing at 0x08000000-linked code: an old-layout build.
    put_fixture_nor(OTA_NOR_STAGING);
    uint32_t rv = 0x08000201u;
    memcpy(g_sim.nor + OTA_NOR_STAGING + 0x200 + 4, &rv, 4);
    ota_image_info_t info;
    TEST_ASSERT_EQUAL(OTA_IMG_BAD_VECTORS, ota_image_parse(&kSimFlash, OTA_MEM_NOR, OTA_NOR_STAGING, &info));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_sha256_vectors);
    RUN_TEST(test_crc32_vector);
    RUN_TEST(test_parse_imgtool_image);
    RUN_TEST(test_payload_flip_is_a_hash_mismatch);
    RUN_TEST(test_protected_tlv_flip_is_a_hash_mismatch);
    RUN_TEST(test_erased_slot_has_no_image);
    RUN_TEST(test_truncated_trailer_is_bad_tlv);
    RUN_TEST(test_wrong_header_size_refused);
    RUN_TEST(test_image_linked_elsewhere_refused);
    return UNITY_END();
}
