/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "network_scan.h"

#include <android/hardware/radio/1.0/IRadio.h>
#include <android/hardware/radio/1.4/IRadioIndication.h>
#include <dlfcn.h>
#include <log/log.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include <climits>
#include <mutex>

using ::android::sp;
using ::android::hardware::hidl_string;
using ::android::hardware::Return;
using ::android::hardware::Void;

namespace V1_0 = ::android::hardware::radio::V1_0;
namespace V1_1 = ::android::hardware::radio::V1_1;
namespace V1_2 = ::android::hardware::radio::V1_2;
namespace V1_4 = ::android::hardware::radio::V1_4;

// Huawei's IRadio implementation in libril, declared only to replace two of
// its methods
class RadioImpl {
  public:
    Return<void> startNetworkScan_1_4(int32_t serial, const V1_2::NetworkScanRequest& request);
    Return<void> stopNetworkScan(int32_t serial);
};

namespace {

// RadioImpl layout in Huawei's libril
constexpr size_t kSlotIdOffset = 0x8;
constexpr size_t kRadioIndicationOffset = 0x58;

constexpr int kMaxSlots = 4;
// Serials of our own QUERY_AVAILABLE_NETWORKS requests, one per slot
constexpr int32_t kQuerySerialBase = 0x7fff0000;

// From telephony/ril.h
constexpr int RESPONSE_SOLICITED = 0;
constexpr int RIL_E_SUCCESS = 0;
constexpr int RIL_E_REQUEST_NOT_SUPPORTED = 6;

constexpr size_t kStringsPerNetwork = 4;

struct ScanState {
    bool active;
    bool stopped;
};

std::mutex gLock;
ScanState gScans[kMaxSlots];

using ScanResponseFn = int (*)(int slotId, int responseType, int serial, int e, void* response,
                               size_t responselen);
using RwlockFn = pthread_rwlock_t* (*)(int slotId);

template <typename T>
T lookup(const char* name) {
    void* sym = dlsym(RTLD_DEFAULT, name);
    if (!sym) {
        ALOGE("%s: %s not found", __func__, name);
    }
    return reinterpret_cast<T>(sym);
}

int slotIdOf(const RadioImpl* radio) {
    return *reinterpret_cast<const int32_t*>(reinterpret_cast<const uint8_t*>(radio) +
                                             kSlotIdOffset);
}

void respond(const char* name, int slotId, int serial, int e) {
    auto fn = lookup<ScanResponseFn>(name);
    if (fn) {
        fn(slotId, RESPONSE_SOLICITED, serial, e, nullptr, 0);
    }
}

// Huawei appends the access technology of AT+COPS=? to the operator name
// ("I TIM 4G"), Settings shows it as icon already
hidl_string operatorName(const char* name, const char* suffix) {
    if (!name) {
        return "";
    }

    size_t len = strlen(name);
    size_t suffixLen = strlen(suffix);
    if (len > suffixLen && !strcmp(name + len - suffixLen, suffix)) {
        len -= suffixLen;
    }
    return hidl_string(name, len);
}

template <typename T>
void fillOperator(T& identity, const char* numeric, size_t numericLen, char** network,
                  const char* suffix) {
    identity.base.mcc = hidl_string(numeric, 3);
    identity.base.mnc = hidl_string(numeric + 3, numericLen - 3);
    identity.operatorNames.alphaLong = operatorName(network[0], suffix);
    identity.operatorNames.alphaShort = operatorName(network[1], suffix);
}

// network is { long name, short name, "<PLMN>,<AcT of 27.007 +COPS>", status }
bool fillCellInfo(V1_4::CellInfo& info, char** network) {
    const char* numeric = network[2];
    const char* status = network[3];

    if (!numeric) {
        return false;
    }

    const char* comma = strchr(numeric, ',');
    size_t len = comma ? comma - numeric : strlen(numeric);
    int act = comma ? atoi(comma + 1) : 0;
    if (len != 5 && len != 6) {
        return false;
    }

    info.isRegistered = status && !strcmp(status, "current");
    info.connectionStatus = info.isRegistered ? V1_2::CellConnectionStatus::PRIMARY_SERVING
                                              : V1_2::CellConnectionStatus::NONE;

    switch (act) {
        case 2:  // UTRAN
        case 4:  // UTRAN w/HSDPA
        case 5:  // UTRAN w/HSUPA
        case 6: {  // UTRAN w/HSDPA and HSUPA
            V1_2::CellInfoWcdma wcdma = {};
            fillOperator(wcdma.cellIdentityWcdma, numeric, len, network, " 3G");
            wcdma.cellIdentityWcdma.base.lac = INT_MAX;
            wcdma.cellIdentityWcdma.base.cid = INT_MAX;
            wcdma.cellIdentityWcdma.base.psc = INT_MAX;
            wcdma.cellIdentityWcdma.base.uarfcn = INT_MAX;
            wcdma.signalStrengthWcdma.base.signalStrength = 99;
            wcdma.signalStrengthWcdma.base.bitErrorRate = 99;
            wcdma.signalStrengthWcdma.rscp = 255;
            wcdma.signalStrengthWcdma.ecno = 255;
            info.info.wcdma(wcdma);
            break;
        }
        case 7: {  // E-UTRAN
            V1_4::CellInfoLte lte = {};
            fillOperator(lte.base.cellIdentityLte, numeric, len, network, " 4G");
            lte.base.cellIdentityLte.base.ci = INT_MAX;
            lte.base.cellIdentityLte.base.pci = INT_MAX;
            lte.base.cellIdentityLte.base.tac = INT_MAX;
            lte.base.cellIdentityLte.base.earfcn = INT_MAX;
            lte.base.cellIdentityLte.bandwidth = INT_MAX;
            lte.base.signalStrengthLte.signalStrength = 99;
            lte.base.signalStrengthLte.rsrp = INT_MAX;
            lte.base.signalStrengthLte.rsrq = INT_MAX;
            lte.base.signalStrengthLte.rssnr = INT_MAX;
            lte.base.signalStrengthLte.cqi = INT_MAX;
            lte.base.signalStrengthLte.timingAdvance = INT_MAX;
            info.info.lte(lte);
            break;
        }
        default: {  // GSM and its variants
            V1_2::CellInfoGsm gsm = {};
            fillOperator(gsm.cellIdentityGsm, numeric, len, network, " 2G");
            gsm.cellIdentityGsm.base.lac = INT_MAX;
            gsm.cellIdentityGsm.base.cid = INT_MAX;
            gsm.cellIdentityGsm.base.arfcn = INT_MAX;
            gsm.cellIdentityGsm.base.bsic = 0xFF;
            gsm.signalStrengthGsm.signalStrength = 99;
            gsm.signalStrengthGsm.bitErrorRate = 99;
            gsm.signalStrengthGsm.timingAdvance = INT_MAX;
            info.info.gsm(gsm);
            break;
        }
    }
    return true;
}

void sendScanResult(int slotId, int e, void* response, size_t responselen) {
    V1_4::NetworkScanResult result = {};
    result.status = V1_1::ScanStatus::COMPLETE;
    result.error = static_cast<V1_0::RadioError>(e);

    if (e == RIL_E_SUCCESS && response && responselen % (kStringsPerNetwork * sizeof(char*)) == 0) {
        char** strings = static_cast<char**>(response);
        size_t count = responselen / (kStringsPerNetwork * sizeof(char*));
        size_t valid = 0;

        result.networkInfos.resize(count);
        for (size_t i = 0; i < count; i++) {
            char** network = strings + i * kStringsPerNetwork;
            ALOGD("%s: slot %d: %s / %s / %s / %s", __func__, slotId, network[0], network[1],
                  network[2], network[3]);
            if (fillCellInfo(result.networkInfos[valid], network)) {
                valid++;
            }
        }
        result.networkInfos.resize(valid);
    } else if (e == RIL_E_SUCCESS) {
        ALOGE("%s: unexpected response length %zu", __func__, responselen);
        result.error = V1_0::RadioError::INTERNAL_ERR;
    }

    auto rwlock = lookup<RwlockFn>("_ZN5radio21getRadioServiceRwlockEi");
    auto radioService = lookup<RadioImpl**>("radioService");
    if (!rwlock || !radioService) {
        return;
    }

    pthread_rwlock_t* lock = rwlock(slotId);
    pthread_rwlock_rdlock(lock);

    sp<V1_4::IRadioIndication> indication;
    if (RadioImpl* radio = radioService[slotId]) {
        auto raw = *reinterpret_cast<V1_1::IRadioIndication**>(
                reinterpret_cast<uint8_t*>(radio) + kRadioIndicationOffset);
        if (raw) {
            indication = V1_4::IRadioIndication::castFrom(sp<V1_1::IRadioIndication>(raw));
        }
    }

    if (indication) {
        Return<void> ret = indication->networkScanResult_1_4(
                V1_0::RadioIndicationType::UNSOLICITED, result);
        if (!ret.isOk()) {
            ALOGE("%s: %s", __func__, ret.description().c_str());
        }
    } else {
        ALOGE("%s: no 1.4 radio indication for slot %d", __func__, slotId);
    }

    pthread_rwlock_unlock(lock);
}

}  // namespace

// Huawei's libril rejects every network scan without asking the vendor RIL,
// which only supports the plain operator search (AT+COPS=?). Run that one
// instead and report its operators as the scan result.
Return<void> RadioImpl::startNetworkScan_1_4(int32_t serial, const V1_2::NetworkScanRequest&) {
    int slotId = slotIdOf(this);

    if (slotId < 0 || slotId >= kMaxSlots) {
        respond("_ZN5radio24startNetworkScanResponseEiii9RIL_ErrnoPvm", slotId, serial,
                RIL_E_REQUEST_NOT_SUPPORTED);
        return Void();
    }

    bool dispatch;
    {
        std::lock_guard<std::mutex> lock(gLock);
        dispatch = !gScans[slotId].active;
        gScans[slotId] = {true, false};
    }

    respond("_ZN5radio24startNetworkScanResponseEiii9RIL_ErrnoPvm", slotId, serial,
            RIL_E_SUCCESS);

    // RadioImpl derives from IRadio only, so this is the same object
    if (dispatch) {
        reinterpret_cast<V1_0::IRadio*>(this)->getAvailableNetworks(kQuerySerialBase + slotId);
    }

    return Void();
}

// The vendor RIL doesn't know RIL_REQUEST_STOP_NETWORK_SCAN either; the
// running search can't be aborted, so just drop its result.
Return<void> RadioImpl::stopNetworkScan(int32_t serial) {
    int slotId = slotIdOf(this);

    if (slotId >= 0 && slotId < kMaxSlots) {
        std::lock_guard<std::mutex> lock(gLock);
        gScans[slotId].stopped = true;
    }

    respond("_ZN5radio23stopNetworkScanResponseEiii9RIL_ErrnoPvm", slotId, serial, RIL_E_SUCCESS);
    return Void();
}

bool onNetworkScanQueryComplete(int32_t token, int e, void* response, size_t responselen) {
    if (token < kQuerySerialBase || token >= kQuerySerialBase + kMaxSlots) {
        return false;
    }

    int slotId = token - kQuerySerialBase;
    ScanState state;
    {
        std::lock_guard<std::mutex> lock(gLock);
        state = gScans[slotId];
        gScans[slotId] = {false, false};
    }

    if (!state.stopped) {
        sendScanResult(slotId, e, response, responselen);
    }

    return true;
}
