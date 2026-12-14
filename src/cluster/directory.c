/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/cluster/directory.h"

bool mscpd_directory_build(const struct mscpd_join *view,
    const uint16_t weights[MSCPD_CLUSTER_SLOTS], struct mscpd_dlm_directory *directory)
{
    return mscpd_directory_project(view, NULL, weights, directory);
}

bool mscpd_directory_project(const struct mscpd_join *view, const uint8_t members[MSCPD_CLUSTER_VECTOR_BYTES],
    const uint16_t weights[MSCPD_CLUSTER_SLOTS], struct mscpd_dlm_directory *directory)
{
    if (view == NULL || weights == NULL || directory == NULL
        || (view->phase != MSCPD_JOIN_PREPARED && view->phase != MSCPD_JOIN_REBUILD)) {
        return false;
    }
    bool weighted = false;
    size_t count = 0U;
    for (size_t i = 0U; i < MSCPD_CLUSTER_SLOTS; ++i) {
        uint32_t csid = view->members[i].csid;
        if (members && !(members[i / 8U] & (1U << (i % 8U)))) continue;
        if (csid != 0U) {
            if ((csid & UINT16_MAX) != i) {
                return false;
            }
            weighted |= weights[i] != 0U;
            ++count;
        }
    }
    if (count == 0U) {
        return false;
    }

    /* At most 256 unsigned 16-bit weights contribute to this sum. */
    uint32_t end = 0U;
    directory->count = 0U;
    for (size_t i = 0U; i < MSCPD_CLUSTER_SLOTS; ++i) {
        uint32_t csid = view->members[i].csid;
        if (members && !(members[i / 8U] & (1U << (i % 8U)))) continue;
        uint16_t weight = weighted ? weights[i] : 1U;
        if (csid != 0U && weight != 0U) {
            end += weight;
            directory->ranges[directory->count++] = (struct mscpd_directory_range){csid, end};
        }
    }
    return true;
}

uint32_t mscpd_directory_lookup(const struct mscpd_dlm_directory *directory, uint16_t hash)
{
    if (directory == NULL || directory->count == 0U || directory->count > MSCPD_CLUSTER_SLOTS) {
        return 0U;
    }
    const size_t last = directory->count - 1U;
    uint32_t size = directory->ranges[last].end;
    if (size == 0U) {
        return 0U;
    }
    uint32_t slot = (uint32_t)hash % size;
    size_t first = 0U, high = last;
    while (first < high) {
        size_t mid = first + (high - first) / 2U;
        if (slot < directory->ranges[mid].end) {
            high = mid;
        } else {
            first = mid + 1U;
        }
    }
    return directory->ranges[first].csid;
}
