/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

// Returns true if the response belongs to a network scan we emulate; the
// caller must then not hand it to the framework. e is a RIL_Errno, which
// can't be used here as telephony/ril.h clashes with the HIDL headers.
bool onNetworkScanQueryComplete(int32_t token, int e, void* response, size_t responselen);
