// The number in a LOG####.CSV name (#755)
#include <unity.h>
#include "../../src/transports/sd_log_name.h"

void setUp() {}
void tearDown() {}

void test_log_names_give_their_number() {
    TEST_ASSERT_EQUAL_UINT16(1, sdLogNumber("LOG0001.CSV"));
    TEST_ASSERT_EQUAL_UINT16(251, sdLogNumber("LOG0251.CSV"));
    TEST_ASSERT_EQUAL_UINT16(9999, sdLogNumber("LOG9999.CSV"));
}

void test_lower_case_counts_as_taken() {
    TEST_ASSERT_EQUAL_UINT16(42, sdLogNumber("log0042.csv"));
}

void test_other_names_are_ignored() {
    const char* other[] = {"", "LOG", "LOG001.CSV", "LOG00001.CSV", "LOG0001.CSV.bak", "LOG0001.TXT",
                           "._LOG0001.CSV", "LOG00A1.CSV", "XLOG0001.CSV", "LOG0000.CSV", "config",
                           "LOG0001 copy.CSV"};
    for (const char* n : other) TEST_ASSERT_EQUAL_UINT16_MESSAGE(0, sdLogNumber(n), n);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_log_names_give_their_number);
    RUN_TEST(test_lower_case_counts_as_taken);
    RUN_TEST(test_other_names_are_ignored);
    return UNITY_END();
}
