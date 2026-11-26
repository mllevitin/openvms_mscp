/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/storage/range.h"

#include <sys/types.h>

_Static_assert(sizeof(off_t) >= 8, "mscpd requires 64-bit off_t");

bool mscpd_storage_range_valid(uint64_t image_size, uint64_t offset, uint64_t length)
{
    return offset <= image_size && length <= image_size - offset;
}

unsigned int mscpd_storage_off_t_bits(void)
{
    return (unsigned int)(sizeof(off_t) * 8U);
}
