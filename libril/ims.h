/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Returns a copy of the RIL_Data_Call_Response_v11 list with the P-CSCF of
// the IMS PDN added, or NULL if nothing changed. caller is the return address
// of the RIL callback and selects the RIL instance. Free the result and *bufs.
void* imsAddPcscf(const void* caller, const void* data, size_t len, void** bufs);

#ifdef __cplusplus
}
#endif
