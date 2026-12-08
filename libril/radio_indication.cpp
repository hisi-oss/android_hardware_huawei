/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <android/hardware/radio/1.0/BpHwRadioIndication.h>
#include <android/hardware/radio/1.4/BpHwRadioIndication.h>

#include <string.h>

using ::android::hardware::hidl_string;
using ::android::hardware::hidl_vec;
using ::android::hardware::IInterface;
using ::android::hardware::Return;
using ::android::hardware::details::HidlInstrumentor;

namespace V1_0 = ::android::hardware::radio::V1_0;
namespace V1_4 = ::android::hardware::radio::V1_4;

namespace {

V1_4::PdpProtocolType convertPdpType(const hidl_string& type) {
    static const struct {
        const char* name;
        V1_4::PdpProtocolType type;
    } kTypes[] = {
            {"IP", V1_4::PdpProtocolType::IP},
            {"IPV6", V1_4::PdpProtocolType::IPV6},
            {"IPV4V6", V1_4::PdpProtocolType::IPV4V6},
            {"PPP", V1_4::PdpProtocolType::PPP},
            {"NON-IP", V1_4::PdpProtocolType::NON_IP},
            {"UNSTRUCTURED", V1_4::PdpProtocolType::UNSTRUCTURED},
    };

    for (const auto& entry : kTypes) {
        if (!strcmp(type.c_str(), entry.name)) {
            return entry.type;
        }
    }
    return V1_4::PdpProtocolType::UNKNOWN;
}

// The 1.0 result carries space-delimited lists
hidl_vec<hidl_string> splitList(const hidl_string& list) {
    std::vector<hidl_string> items;
    const char* p = list.c_str();

    while (*p) {
        size_t len = strcspn(p, " ");
        if (len) {
            items.emplace_back(p, len);
        }
        p += len;
        p += strspn(p, " ");
    }
    return items;
}

}  // namespace

// Huawei's libril reports data call list changes with the 1.0 indication only,
// which the framework ignores since radio HAL 1.4. It then never learns about
// data calls the network or the modem dropped.
Return<void> V1_0::BpHwRadioIndication::_hidl_dataCallListChanged(
        IInterface* _hidl_this, HidlInstrumentor* _hidl_this_instrumentor,
        V1_0::RadioIndicationType type, const hidl_vec<V1_0::SetupDataCallResult>& dcList) {
    hidl_vec<V1_4::SetupDataCallResult> result;
    result.resize(dcList.size());

    for (size_t i = 0; i < dcList.size(); i++) {
        const auto& from = dcList[i];
        auto& to = result[i];

        to.cause = static_cast<V1_4::DataCallFailCause>(from.status);
        to.suggestedRetryTime = from.suggestedRetryTime;
        to.cid = from.cid;
        to.active = static_cast<V1_4::DataConnActiveStatus>(from.active);
        to.type = convertPdpType(from.type);
        to.ifname = from.ifname;
        to.addresses = splitList(from.addresses);
        to.dnses = splitList(from.dnses);
        to.gateways = splitList(from.gateways);
        to.pcscf = splitList(from.pcscf);
        to.mtu = from.mtu;
    }

    return V1_4::BpHwRadioIndication::_hidl_dataCallListChanged_1_4(
            _hidl_this, _hidl_this_instrumentor, type, result);
}
