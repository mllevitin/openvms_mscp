/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_STORAGE_RANGE_H
#define MSCPD_STORAGE_RANGE_H

#include <stdbool.h>
#include <stdint.h>

bool mscpd_storage_range_valid(uint64_t image_size, uint64_t offset, uint64_t length);
unsigned int mscpd_storage_off_t_bits(void);

#endif
