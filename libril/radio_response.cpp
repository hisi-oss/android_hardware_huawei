/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <android/hardware/radio/1.0/BpHwRadioResponse.h>
#include <android/hardware/radio/1.2/BpHwRadioResponse.h>

#include <climits>

using ::android::hardware::hidl_vec;
using ::android::hardware::IInterface;
using ::android::hardware::Return;
using ::android::hardware::details::HidlInstrumentor;

namespace V1_0 = ::android::hardware::radio::V1_0;
namespace V1_2 = ::android::hardware::radio::V1_2;

namespace {

template <typename To, typename From>
hidl_vec<To> convertCellIdentities(const hidl_vec<From>& from) {
    hidl_vec<To> to;
    to.resize(from.size());
    for (size_t i = 0; i < from.size(); i++) {
        to[i].base = from[i];
    }
    return to;
}

V1_2::CellIdentity convertCellIdentity(const V1_0::CellIdentity& from) {
    V1_2::CellIdentity to = {};
    to.cellInfoType = from.cellInfoType;
    to.cellIdentityGsm = convertCellIdentities<V1_2::CellIdentityGsm>(from.cellIdentityGsm);
    to.cellIdentityWcdma = convertCellIdentities<V1_2::CellIdentityWcdma>(from.cellIdentityWcdma);
    to.cellIdentityCdma = convertCellIdentities<V1_2::CellIdentityCdma>(from.cellIdentityCdma);
    to.cellIdentityLte = convertCellIdentities<V1_2::CellIdentityLte>(from.cellIdentityLte);
    for (auto& lte : to.cellIdentityLte) {
        lte.bandwidth = INT_MAX;
    }
    to.cellIdentityTdscdma =
            convertCellIdentities<V1_2::CellIdentityTdscdma>(from.cellIdentityTdscdma);
    for (auto& tdscdma : to.cellIdentityTdscdma) {
        tdscdma.uarfcn = INT_MAX;
    }
    return to;
}

}  // namespace

// Huawei's libril answers voice registration state requests with the 1.0
// response only, which the framework rejects since radio HAL 1.4.
Return<void> V1_0::BpHwRadioResponse::_hidl_getVoiceRegistrationStateResponse(
        IInterface* _hidl_this, HidlInstrumentor* _hidl_this_instrumentor,
        const V1_0::RadioResponseInfo& info, const V1_0::VoiceRegStateResult& voiceRegResponse) {
    V1_2::VoiceRegStateResult result = {};
    result.regState = voiceRegResponse.regState;
    result.rat = voiceRegResponse.rat;
    result.cssSupported = voiceRegResponse.cssSupported;
    result.roamingIndicator = voiceRegResponse.roamingIndicator;
    result.systemIsInPrl = voiceRegResponse.systemIsInPrl;
    result.defaultRoamingIndicator = voiceRegResponse.defaultRoamingIndicator;
    result.reasonForDenial = voiceRegResponse.reasonForDenial;
    result.cellIdentity = convertCellIdentity(voiceRegResponse.cellIdentity);

    return V1_2::BpHwRadioResponse::_hidl_getVoiceRegistrationStateResponse_1_2(
            _hidl_this, _hidl_this_instrumentor, info, result);
}
