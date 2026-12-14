/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/storage/ra81_image.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expression) do { \
    if (!(expression)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expression); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

static const uint64_t serial = UINT64_C(0xfedcba9876543210);
static uint8_t buffer[139U * 512U + 2U];
static const struct mscpd_mut_span out = {buffer + 1, 139U * 512U};
static const struct mscpd_span in = {buffer + 1, 139U * 512U};
static const struct mscpd_mut_span sector_out = {buffer + 1, 512U};
static const struct mscpd_span sector_in = {buffer + 1, 512U};
static struct mscpd_ra81_scratch scratch;

static void addresses(void)
{
    const uint32_t start[] = {891072U, 891837U, 892602U, 893367U};
    for (uint32_t lbn = 0; lbn < 891072U; ++lbn) {
        uint32_t rest = (891072U - lbn) * 512U;
        CHECK(mscpd_ra81_classify(lbn, rest).region == MSCPD_RA81_USER);
        CHECK(mscpd_ra81_classify(lbn, rest + 1U).region == MSCPD_RA81_INVALID_COUNT);
    }
    for (uint32_t i = 0; i < 4U; ++i) {
        uint32_t limit = i == 3U ? 893928U : start[i + 1U];
        for (uint32_t lbn = start[i]; lbn < limit; ++lbn) {
            struct mscpd_ra81_address a = mscpd_ra81_classify(lbn, 512U);
            if (lbn < start[i] + 139U) {
                CHECK(a.region == MSCPD_RA81_RCT && a.copy == i && a.sector == lbn - start[i]);
                CHECK(mscpd_ra81_classify(lbn, 511U).region == MSCPD_RA81_INVALID_COUNT);
                CHECK(mscpd_ra81_classify(lbn, 513U).region == MSCPD_RA81_INVALID_COUNT);
            } else {
                CHECK(a.region == MSCPD_RA81_INVALID_LBN);
            }
        }
    }
    CHECK(mscpd_ra81_classify(0U, 0U).region == MSCPD_RA81_INVALID_COUNT);
    CHECK(mscpd_ra81_classify(0U, UINT32_MAX).region == MSCPD_RA81_INVALID_COUNT);
    CHECK(mscpd_ra81_classify(891071U, 1U).region == MSCPD_RA81_USER);
    CHECK(mscpd_ra81_classify(891072U, 0U).region == MSCPD_RA81_INVALID_COUNT);
    CHECK(mscpd_ra81_classify(893928U, 512U).region == MSCPD_RA81_INVALID_LBN);
    CHECK(mscpd_ra81_classify(UINT32_MAX, UINT32_MAX).region == MSCPD_RA81_INVALID_LBN);
}

static void control(void)
{
    static const uint8_t expected[512] = {
        0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe,
        0x80, 0x60, 0x00, 0x00, 0x45, 0x23, 0x01, 0x00,
        0x34, 0x12, 0x00, 0x00, 0x78, 0x06, 0x00, 0x00
    };
    struct mscpd_rct_control c = {
        .volume_serial = serial, .flags = MSCPD_RCT_RP2 | MSCPD_RCT_BR | MSCPD_RCT_FE,
        .lbn = 0x12345U, .rbn = 0x1234U, .failed_rbn = 0x678U
    };
    struct mscpd_rct_control decoded;
    CHECK(mscpd_ra81_format_copy(out, serial));
    memset(out.data, 0xab, 513U);
    CHECK(mscpd_ra81_control_encode(sector_out, &c));
    CHECK(memcmp(in.data, expected, 512U) == 0 && in.data[512] == 0xab);
    CHECK(mscpd_ra81_control_decode(sector_in, &decoded));
    CHECK(decoded.volume_serial == serial && decoded.flags == 0x6080U);
    CHECK(decoded.lbn == c.lbn && decoded.rbn == c.rbn && decoded.failed_rbn == c.failed_rbn);
    CHECK(mscpd_ra81_validate_copy(in, serial, &scratch) == MSCPD_RCT_RECOVERY_REQUIRED);

    const struct mscpd_rct_control invalid[] = {
        {.flags = MSCPD_RCT_FE}, {.flags = MSCPD_RCT_BR}, {.flags = 1U},
        {.flags = MSCPD_RCT_RP1 | MSCPD_RCT_RP2},
        {.flags = MSCPD_RCT_RP1 | MSCPD_RCT_BR}, {.flags = MSCPD_RCT_RP1, .rbn = 1U},
        {.flags = MSCPD_RCT_RP2, .failed_rbn = 1U},
        {.flags = MSCPD_RCT_RP2, .rbn = 17472U},
        {.flags = MSCPD_RCT_RP2 | MSCPD_RCT_BR, .rbn = 2U, .failed_rbn = 2U},
        {.flags = MSCPD_RCT_RP2 | MSCPD_RCT_BR, .failed_rbn = 17472U},
        {.flags = MSCPD_RCT_RP1, .lbn = 891072U},
        {.lbn = 1U}, {.rbn = 1U}, {.failed_rbn = 1U}
    };
    for (size_t i = 0U; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        CHECK(!mscpd_ra81_control_encode(sector_out, &invalid[i]));
        CHECK(memcmp(in.data, expected, 512U) == 0);
    }
    for (size_t n = 0U; n <= 513U; ++n) {
        if (n == 512U) {
            continue;
        }
        CHECK(!mscpd_ra81_control_decode((struct mscpd_span){in.data, n}, &decoded));
        CHECK(!mscpd_ra81_control_encode((struct mscpd_mut_span){out.data, n}, &c));
    }
    CHECK(memcmp(in.data, expected, 512U) == 0);
    c = (struct mscpd_rct_control){.volume_serial = serial, .flags = MSCPD_RCT_RP1 | MSCPD_RCT_FE};
    CHECK(mscpd_ra81_control_encode(sector_out, &c));
    CHECK(mscpd_ra81_validate_copy(in, serial, &scratch) == MSCPD_RCT_RECOVERY_REQUIRED);
    CHECK(mscpd_ra81_validate_copy(in, serial ^ 1U, &scratch) == MSCPD_RCT_WRONG_VOLUME);
    c.flags = MSCPD_RCT_RP2;
    CHECK(mscpd_ra81_control_encode(sector_out, &c));
    CHECK(mscpd_ra81_control_decode(sector_in, &decoded) && decoded.rbn == 0U);
    const size_t offsets[] = {8U, 9U, 10U, 11U, 15U, 19U, 23U, 24U, 511U};
    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        out.data[offsets[i]] ^= (uint8_t)(offsets[i] == 8U ? 1U : 0x80U);
        CHECK(!mscpd_ra81_control_decode(sector_in, &decoded));
        CHECK(decoded.flags == MSCPD_RCT_RP2 && decoded.rbn == 0U);
        CHECK(mscpd_ra81_validate_copy(in, serial, &scratch) == MSCPD_RCT_BAD_CONTROL);
        CHECK(mscpd_ra81_control_encode(sector_out, &c));
    }
}

static void all_control_flags(void)
{
    const uint16_t accepted[] = {0U, 0x4000U, 0x4080U, 0x6000U, 0x6080U, 0x8000U, 0x8080U};
    for (uint32_t flags = 0U; flags <= UINT16_MAX; ++flags) {
        struct mscpd_rct_control c = {.volume_serial = serial, .flags = (uint16_t)flags};
        struct mscpd_rct_control decoded;
        bool valid = false;

        if ((flags & 0x2000U) != 0U) {
            c.failed_rbn = 1U;
        }
        for (size_t i = 0; i < sizeof(accepted) / sizeof(accepted[0]); ++i) {
            valid = valid || flags == accepted[i];
        }
        CHECK(mscpd_ra81_control_encode(sector_out, &c) == valid);
        memset(out.data, 0, 512U);
        out.data[8] = (uint8_t)flags;
        out.data[9] = (uint8_t)(flags >> 8U);
        out.data[20] = (uint8_t)c.failed_rbn;
        CHECK(mscpd_ra81_control_decode(sector_in, &decoded) == valid);
    }
}

static void descriptors(void)
{
    struct mscpd_rct_descriptor d;
    CHECK(mscpd_ra81_format_copy(out, serial));
    CHECK(mscpd_ra81_validate_copy(in, serial, &scratch) == MSCPD_RCT_OK);
    CHECK(in.data[138U * 512U + 259U] == 0x80U);
    for (uint32_t r = 0U; r < 17472U; ++r) {
        CHECK(mscpd_ra81_descriptor_decode(in, r, &d) && d.code == MSCPD_RCT_FREE);
        d = (struct mscpd_rct_descriptor){MSCPD_RCT_PRIMARY, r * 51U + 50U};
        CHECK(mscpd_ra81_descriptor_encode(out, r, d));
        CHECK(mscpd_ra81_descriptor_decode(in, r, &d));
        CHECK(d.lbn == r * 51U + 50U && d.code == MSCPD_RCT_PRIMARY);
    }
    CHECK(mscpd_ra81_validate_copy(in, serial, &scratch) == MSCPD_RCT_OK);
    static const uint8_t last[] = {0xbf, 0x98, 0x0d, 0x20, 0x00, 0x00, 0x00, 0x80};
    CHECK(memcmp(in.data + 138U * 512U + 252U, last, sizeof(last)) == 0);
    CHECK(mscpd_ra81_descriptor_decode(in, 17472U, &d) && d.code == MSCPD_RCT_END);
    CHECK(!mscpd_ra81_descriptor_encode(out, 17471U, d));
    CHECK(!mscpd_ra81_descriptor_decode(in, UINT32_MAX, &d));
    CHECK(!mscpd_ra81_descriptor_encode(out, UINT32_MAX, d));

    d = (struct mscpd_rct_descriptor){MSCPD_RCT_ALTERNATE, 0U};
    CHECK(!mscpd_ra81_descriptor_encode(out, 0U, d));
    CHECK(!mscpd_ra81_descriptor_encode(out, 17472U, d));
    CHECK(mscpd_ra81_descriptor_encode(out, 127U, d));
    CHECK(mscpd_ra81_descriptor_encode(out, 128U, d));
    CHECK(in.data[1535] == 0x30U && in.data[1539] == 0x30U);
    CHECK(mscpd_ra81_validate_copy(in, serial, &scratch) == MSCPD_RCT_DUPLICATE_LBN);
    d.code = MSCPD_RCT_UNUSABLE;
    CHECK(mscpd_ra81_descriptor_encode(out, 128U, d));
    d.code = MSCPD_RCT_UNUSABLE_ALT;
    CHECK(mscpd_ra81_descriptor_encode(out, 129U, d));
    CHECK(mscpd_ra81_validate_copy(in, serial, &scratch) == MSCPD_RCT_OK);
    d.lbn = 1U;
    CHECK(!mscpd_ra81_descriptor_encode(out, 129U, d));
    d.code = MSCPD_RCT_PRIMARY;
    CHECK(!mscpd_ra81_descriptor_encode(out, 1U, d));
    d.code = MSCPD_RCT_ALTERNATE;
    d.lbn = 891072U;
    CHECK(!mscpd_ra81_descriptor_encode(out, 1U, d));

    /* Directly corrupt a valid copy, bypassing the encoder. */
    const uint32_t invalid[] = {
        1U, 0x10000000U, 0x20000033U, 0x30000032U, 0x300d98c0U,
        0x40000001U, 0x50000001U, 0x60000000U, 0x70000000U, 0x80000000U, UINT32_MAX
    };
    for (size_t i = 0U; i < sizeof(invalid)/sizeof(invalid[0]); ++i) {
        CHECK(mscpd_wire_write_le32(out, 1024U, invalid[i]) == MSCPD_WIRE_OK);
        CHECK(mscpd_ra81_validate_copy(in, serial, &scratch) == MSCPD_RCT_BAD_DESCRIPTOR);
    }
    CHECK(mscpd_ra81_format_copy(out, serial));
    out.data[138U * 512U + 259U] = 0U;
    CHECK(mscpd_ra81_validate_copy(in, serial, &scratch) == MSCPD_RCT_BAD_DESCRIPTOR);
    CHECK(mscpd_ra81_format_copy(out, serial));
    memset(out.data + 512U, 0xff, 512U);
    CHECK(mscpd_ra81_validate_copy(in, serial, &scratch) == MSCPD_RCT_OK);
    for (size_t n = in.size - 1U; n <= in.size + 1U; n += 2U) {
        struct mscpd_span bad = {in.data, n};
        CHECK(mscpd_ra81_validate_copy(bad, serial, &scratch) == MSCPD_RCT_BAD_SIZE);
        CHECK(!mscpd_ra81_descriptor_decode(bad, 0U, &d));
        CHECK(!mscpd_ra81_format_copy((struct mscpd_mut_span){out.data, n}, serial));
    }
    CHECK(!mscpd_ra81_control_decode(sector_in, NULL));
    CHECK(!mscpd_ra81_control_encode(sector_out, NULL));
    CHECK(mscpd_ra81_validate_copy(in, serial, NULL) == MSCPD_RCT_BAD_SIZE);
}

int main(void)
{
    memset(buffer, 0x5a, sizeof(buffer));
    CHECK(mscpd_ra81_crc32c((struct mscpd_span){(const uint8_t *)"123456789", 9U})
        == UINT32_C(0xe3069283));
    CHECK(mscpd_ra81_crc32c((struct mscpd_span){NULL, 0U}) == 0U);
    addresses();
    control();
    all_control_flags();
    descriptors();
    CHECK(buffer[0] == 0x5aU && buffer[sizeof(buffer) - 1U] == 0x5aU);
    puts("RA81 geometry, RCT control, descriptors and corruption checks passed");
    return EXIT_SUCCESS;
}
