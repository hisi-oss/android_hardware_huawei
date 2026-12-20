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

// Track the internet data call and our own requests around a search. The
// on*Complete functions returning bool own the response if they return true.
void onSetupDataCallComplete(int32_t token, bool success, int32_t cid);
bool onDeactivateDataCallComplete(int32_t token, int e);
bool onDataCallListComplete(int32_t token, int e, void* response, size_t responselen);

// Power a slot's modem back up after a SIM got inserted, if the framework
// wants it on. onRadioPowerComplete returns true for our own request.
void onSimStatusChanged(int slotId);
bool onRadioPowerComplete(int32_t token);
