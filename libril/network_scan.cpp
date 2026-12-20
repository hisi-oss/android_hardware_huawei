/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "network_scan.h"

#include <android/hardware/radio/1.0/IRadio.h>
#include <android/hardware/radio/1.4/IRadio.h>
#include <android/hardware/radio/1.4/IRadioIndication.h>
#include <cutils/properties.h>
#include <dlfcn.h>
#include <log/log.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include <chrono>
#include <climits>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

using ::android::sp;
using ::android::hardware::hidl_string;
using ::android::hardware::hidl_vec;
using ::android::hardware::Return;
using ::android::hardware::Void;

namespace V1_0 = ::android::hardware::radio::V1_0;
namespace V1_1 = ::android::hardware::radio::V1_1;
namespace V1_2 = ::android::hardware::radio::V1_2;
namespace V1_4 = ::android::hardware::radio::V1_4;

// Huawei's IRadio implementation in libril, declared only to replace some of
// its methods
class RadioImpl {
  public:
    Return<void> startNetworkScan_1_4(int32_t serial, const V1_2::NetworkScanRequest& request);
    Return<void> stopNetworkScan(int32_t serial);
    Return<void> setupDataCall_1_4(int32_t serial, V1_4::AccessNetwork accessNetwork,
                                   const V1_4::DataProfileInfo& dataProfileInfo,
                                   bool roamingAllowed, V1_2::DataRequestReason reason,
                                   const hidl_vec<hidl_string>& addresses,
                                   const hidl_vec<hidl_string>& dnses);
    Return<void> deactivateDataCall_1_2(int32_t serial, int32_t cid,
                                        V1_2::DataRequestReason reason);
    Return<void> setRadioPower(int32_t serial, bool on);
};

namespace {

// RadioImpl layout in Huawei's libril
constexpr size_t kSlotIdOffset = 0x8;
constexpr size_t kRadioIndicationOffset = 0x58;

constexpr int kMaxSlots = 4;
// Serials of our own requests, one per slot
constexpr int32_t kQuerySerialBase = 0x7fff0000;
constexpr int32_t kDeactivateSerialBase = 0x7fff0010;
constexpr int32_t kDataCallListSerialBase = 0x7fff0020;
constexpr int32_t kRadioPowerSerialBase = 0x7fff0030;

// RIL_RadioFunctions layout, onStateRequest takes the slot with multi SIM.
// Huawei's libril only exports a pointer to the vendor RIL's functions.
constexpr size_t kOnStateRequestOffset = 0x10;
constexpr int RADIO_STATE_OFF = 0;

// Hand a held back data call setup to the vendor RIL after this time even if
// the search is still running, well before the framework gives up on it
// (DataConfigManager's 5 min connecting timeout)
constexpr auto kMaxSetupHold = std::chrono::seconds(200);

// From telephony/ril.h
constexpr int RESPONSE_SOLICITED = 0;
constexpr int RESPONSE_UNSOLICITED = 1;
constexpr int RIL_E_SUCCESS = 0;
constexpr int RIL_E_REQUEST_NOT_SUPPORTED = 6;

constexpr size_t kStringsPerNetwork = 4;

struct ScanState {
    bool active;
    bool stopped;
};

struct HeldSetup {
    RadioImpl* radio;
    int32_t serial;
    V1_4::AccessNetwork accessNetwork;
    V1_4::DataProfileInfo dataProfileInfo;
    bool roamingAllowed;
    V1_2::DataRequestReason reason;
    hidl_vec<hidl_string> addresses;
    hidl_vec<hidl_string> dnses;
};

struct DataState {
    RadioImpl* radio;
    // Internet data call, -1 if none
    int32_t cid;
    // Serial of the internet data call setup in flight
    int32_t setupSerial;
    // Hold back internet data call setups while a search runs
    bool holding;
    unsigned holdGeneration;
    std::optional<HeldSetup> held;
};

struct PowerState {
    RadioImpl* radio;
    // Last radio power the framework asked for
    bool on;
};

std::mutex gLock;
PowerState gPower[kMaxSlots];
std::condition_variable gHoldCond;
ScanState gScans[kMaxSlots];
DataState gData[kMaxSlots] = {
        {nullptr, -1, -1, false, 0, {}},
        {nullptr, -1, -1, false, 0, {}},
        {nullptr, -1, -1, false, 0, {}},
        {nullptr, -1, -1, false, 0, {}},
};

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

using SetupDataCallFn = Return<void> (*)(RadioImpl*, int32_t, V1_4::AccessNetwork,
                                         const V1_4::DataProfileInfo&, bool,
                                         V1_2::DataRequestReason, const hidl_vec<hidl_string>&,
                                         const hidl_vec<hidl_string>&);
using DeactivateDataCallFn = Return<void> (*)(RadioImpl*, int32_t, int32_t,
                                              V1_2::DataRequestReason);
using DataCallListIndFn = int (*)(int slotId, int indicationType, int token, int e,
                                  void* response, size_t responselen);

template <typename T>
T lookupNext(const char* name) {
    void* sym = dlsym(RTLD_NEXT, name);
    if (!sym) {
        ALOGE("%s: %s not found", __func__, name);
    }
    return reinterpret_cast<T>(sym);
}

SetupDataCallFn origSetupDataCall() {
    static auto fn = lookupNext<SetupDataCallFn>(
            "_ZN9RadioImpl17setupDataCall_1_4EiN7android8hardware5radio4V1_413AccessNetworkERKNS3_"
            "15DataProfileInfoEbNS2_4V1_217DataRequestReasonERKNS1_8hidl_vecINS1_11hidl_stringEEESE_");
    return fn;
}

DeactivateDataCallFn origDeactivateDataCall() {
    static auto fn = lookupNext<DeactivateDataCallFn>(
            "_ZN9RadioImpl22deactivateDataCall_1_2EiiN7android8hardware5radio4V1_217DataRequestReasonE");
    return fn;
}

using SetRadioPowerFn = Return<void> (*)(RadioImpl*, int32_t, bool);
using StateRequestFn = int (*)(int slotId);

SetRadioPowerFn origSetRadioPower() {
    static auto fn = lookupNext<SetRadioPowerFn>("_ZN9RadioImpl13setRadioPowerEib");
    return fn;
}

int ownSlot(int32_t token, int32_t base) {
    return token >= base && token < base + kMaxSlots ? token - base : -1;
}

bool isInternet(const V1_4::DataProfileInfo& profile) {
    auto types = profile.supportedApnTypesBitmap;
    return (types & static_cast<uint32_t>(V1_4::ApnTypes::DEFAULT)) &&
           !(types & static_cast<uint32_t>(V1_4::ApnTypes::IMS | V1_4::ApnTypes::EMERGENCY));
}

void forwardSetup(int slotId, HeldSetup& setup) {
    {
        std::lock_guard<std::mutex> lock(gLock);
        gData[slotId].setupSerial = setup.serial;
    }
    ALOGD("%s: slot %d: serial %d", __func__, slotId, setup.serial);
    origSetupDataCall()(setup.radio, setup.serial, setup.accessNetwork, setup.dataProfileInfo,
                        setup.roamingAllowed, setup.reason, setup.addresses, setup.dnses);
}

// Ends the hold once the search is done, or after kMaxSetupHold
void holdTimeout(int slotId, unsigned generation) {
    std::optional<HeldSetup> held;
    {
        std::unique_lock<std::mutex> lock(gLock);
        DataState& data = gData[slotId];
        bool done = gHoldCond.wait_for(lock, kMaxSetupHold, [&] {
            return !data.holding || data.holdGeneration != generation;
        });
        if (data.holdGeneration != generation) {
            return;
        }
        if (!done) {
            ALOGW("%s: slot %d: search still running, stop holding back data", __func__, slotId);
        }
        data.holding = false;
        held.swap(data.held);
    }

    if (held) {
        forwardSetup(slotId, *held);
    }
}

// The modem searches 2G/3G only slowly or not at all while a data call is
// active, so take the internet data call down for the search like stock
// EMUI does. Its setup is held back until the search is done.
void pauseData(RadioImpl* radio, int slotId) {
    if (!property_get_bool("ro.vendor.radio.network_scan_pauses_data", false) ||
        !origSetupDataCall() || !origDeactivateDataCall()) {
        return;
    }

    int32_t cid;
    unsigned generation;
    {
        std::lock_guard<std::mutex> lock(gLock);
        DataState& data = gData[slotId];
        cid = data.cid;
        if (cid < 0) {
            return;
        }
        data.cid = -1;
        data.holding = true;
        generation = ++data.holdGeneration;
    }

    ALOGD("%s: slot %d: deactivating data call %d", __func__, slotId, cid);
    origDeactivateDataCall()(radio, kDeactivateSerialBase + slotId, cid,
                           V1_2::DataRequestReason::NORMAL);
    std::thread(holdTimeout, slotId, generation).detach();
}

void resumeData(int slotId) {
    {
        std::lock_guard<std::mutex> lock(gLock);
        gData[slotId].holding = false;
    }
    gHoldCond.notify_all();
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

    // A search that got stopped may still be running, take data down again
    // for it as well
    pauseData(this, slotId);

    // RadioImpl derives from IRadio only, so this is the same object
    if (dispatch) {
        reinterpret_cast<V1_0::IRadio*>(this)->getAvailableNetworks(kQuerySerialBase + slotId);
    }

    return Void();
}

// The vendor RIL doesn't know RIL_REQUEST_STOP_NETWORK_SCAN either; the
// running search can't be aborted, so just drop its result. Data works
// alongside the search, so bring it back right away like stock EMUI does.
Return<void> RadioImpl::stopNetworkScan(int32_t serial) {
    int slotId = slotIdOf(this);

    if (slotId >= 0 && slotId < kMaxSlots) {
        {
            std::lock_guard<std::mutex> lock(gLock);
            gScans[slotId].stopped = true;
        }
        resumeData(slotId);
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

    resumeData(slotId);

    if (!state.stopped) {
        sendScanResult(slotId, e, response, responselen);
    }

    return true;
}

Return<void> RadioImpl::setupDataCall_1_4(int32_t serial, V1_4::AccessNetwork accessNetwork,
                                          const V1_4::DataProfileInfo& dataProfileInfo,
                                          bool roamingAllowed, V1_2::DataRequestReason reason,
                                          const hidl_vec<hidl_string>& addresses,
                                          const hidl_vec<hidl_string>& dnses) {
    int slotId = slotIdOf(this);

    if (slotId >= 0 && slotId < kMaxSlots && isInternet(dataProfileInfo)) {
        std::lock_guard<std::mutex> lock(gLock);
        DataState& data = gData[slotId];
        data.radio = this;
        if (data.holding && !data.held) {
            ALOGD("%s: slot %d: holding back serial %d during the search", __func__, slotId,
                  serial);
            data.held = HeldSetup{this,           serial, accessNetwork, dataProfileInfo,
                                  roamingAllowed, reason, addresses,     dnses};
            return Void();
        }
        data.setupSerial = serial;
    }

    return origSetupDataCall()(this, serial, accessNetwork, dataProfileInfo, roamingAllowed, reason,
                             addresses, dnses);
}

Return<void> RadioImpl::deactivateDataCall_1_2(int32_t serial, int32_t cid,
                                               V1_2::DataRequestReason reason) {
    int slotId = slotIdOf(this);

    if (slotId >= 0 && slotId < kMaxSlots) {
        std::lock_guard<std::mutex> lock(gLock);
        if (gData[slotId].cid == cid) {
            gData[slotId].cid = -1;
        }
    }

    return origDeactivateDataCall()(this, serial, cid, reason);
}

Return<void> RadioImpl::setRadioPower(int32_t serial, bool on) {
    int slotId = slotIdOf(this);

    if (slotId >= 0 && slotId < kMaxSlots) {
        std::lock_guard<std::mutex> lock(gLock);
        gPower[slotId] = {this, on};
    }

    return origSetRadioPower()(this, serial, on);
}

// The vendor RIL accepts powering up the modem of an empty slot without
// doing so, and doesn't report its radio state once a SIM gets inserted.
// The framework thus never asks again, so repeat its last request.
void onSimStatusChanged(int slotId) {
    if (slotId < 0 || slotId >= kMaxSlots) {
        return;
    }

    RadioImpl* radio;
    {
        std::lock_guard<std::mutex> lock(gLock);
        if (!gPower[slotId].on) {
            return;
        }
        radio = gPower[slotId].radio;
    }

    static auto vendorFunctions = lookup<uint8_t**>("s_vendorFunctions");
    if (!vendorFunctions || !*vendorFunctions) {
        return;
    }
    auto onStateRequest =
            *reinterpret_cast<StateRequestFn*>(*vendorFunctions + kOnStateRequestOffset);
    if (!onStateRequest || onStateRequest(slotId) != RADIO_STATE_OFF) {
        return;
    }

    ALOGI("%s: slot %d: radio is off, powering it up again", __func__, slotId);
    std::thread([radio, slotId] {
        origSetRadioPower()(radio, kRadioPowerSerialBase + slotId, true);
    }).detach();
}

bool onRadioPowerComplete(int32_t token) {
    return ownSlot(token, kRadioPowerSerialBase) >= 0;
}

void onSetupDataCallComplete(int32_t token, bool success, int32_t cid) {
    std::lock_guard<std::mutex> lock(gLock);
    for (auto& data : gData) {
        if (data.setupSerial == token) {
            data.setupSerial = -1;
            if (success) {
                data.cid = cid;
            }
            return;
        }
    }
}

bool onDeactivateDataCallComplete(int32_t token, int e) {
    int slotId = ownSlot(token, kDeactivateSerialBase);
    if (slotId < 0) {
        return false;
    }

    ALOGD("%s: slot %d: error %d", __func__, slotId, e);

    // The vendor RIL doesn't report data calls it deactivated on request,
    // so fetch the list and hand it to the framework as indication
    RadioImpl* radio;
    {
        std::lock_guard<std::mutex> lock(gLock);
        radio = gData[slotId].radio;
    }
    if (radio) {
        std::thread([radio, slotId] {
            reinterpret_cast<V1_0::IRadio*>(radio)->getDataCallList(kDataCallListSerialBase +
                                                                    slotId);
        }).detach();
    }

    return true;
}

bool onDataCallListComplete(int32_t token, int e, void* response, size_t responselen) {
    int slotId = ownSlot(token, kDataCallListSerialBase);
    if (slotId < 0) {
        return false;
    }

    auto indicate = lookup<DataCallListIndFn>("_ZN5radio22dataCallListChangedIndEiii9RIL_ErrnoPvm");
    auto rwlock = lookup<RwlockFn>("_ZN5radio21getRadioServiceRwlockEi");
    if (e == RIL_E_SUCCESS && indicate && rwlock) {
        pthread_rwlock_t* lock = rwlock(slotId);
        pthread_rwlock_rdlock(lock);
        indicate(slotId, RESPONSE_UNSOLICITED, 0, e, response, responselen);
        pthread_rwlock_unlock(lock);
    }

    return true;
}
