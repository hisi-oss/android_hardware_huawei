#include <dlfcn.h>
#include <stdlib.h>

#define RIL_SHLIB

#include <log/log.h>
#include <telephony/ril.h>

#include "ims.h"
#include "network_scan.h"

typedef struct {
    int requestNumber;
    void (*dispatchFunction)(void* p, void* pRI);
    int (*responseFunction)(void* p, void* response, size_t responselen);
} CommandInfo;

typedef struct RequestInfo {
    int32_t token;
    CommandInfo* pCI;
    struct RequestInfo* p_next;
    char cancelled;
    char local;
} RequestInfo;

static size_t fixSignalStrength(const void* response) {
    RIL_SignalStrength_v10* rilResponse = (RIL_SignalStrength_v10*)response;

    // LTE
    if (rilResponse->LTE_SignalStrength.rsrp >= -97) {
        rilResponse->LTE_SignalStrength.signalStrength = 63;
        rilResponse->LTE_SignalStrength.rssnr = 130;
        rilResponse->LTE_SignalStrength.rsrp = -98;
    } else if (rilResponse->LTE_SignalStrength.rsrp >= -105) {
        rilResponse->LTE_SignalStrength.signalStrength = 10;
        rilResponse->LTE_SignalStrength.rssnr = 45;
        rilResponse->LTE_SignalStrength.rsrp = -108;
    } else if (rilResponse->LTE_SignalStrength.rsrp >= -113) {
        rilResponse->LTE_SignalStrength.signalStrength = 5;
        rilResponse->LTE_SignalStrength.rssnr = 10;
        rilResponse->LTE_SignalStrength.rsrp = -118;
    } else if (rilResponse->LTE_SignalStrength.rsrp >= -125) {
        rilResponse->LTE_SignalStrength.signalStrength = 3;
        rilResponse->LTE_SignalStrength.rssnr = -30;
        rilResponse->LTE_SignalStrength.rsrp = -128;
    } else if (rilResponse->LTE_SignalStrength.rsrp >= -44) {
        rilResponse->LTE_SignalStrength.signalStrength = 64;
        rilResponse->LTE_SignalStrength.rssnr = -200;
        rilResponse->LTE_SignalStrength.rsrp = -140;
    }

    // EvDO
    if (rilResponse->EVDO_SignalStrength.dbm >= -89) {
        rilResponse->EVDO_SignalStrength.dbm = -65;
        rilResponse->EVDO_SignalStrength.signalNoiseRatio = 7;
    } else if (rilResponse->EVDO_SignalStrength.dbm >= -99) {
        rilResponse->EVDO_SignalStrength.dbm = -75;
        rilResponse->EVDO_SignalStrength.signalNoiseRatio = 5;
    } else if (rilResponse->EVDO_SignalStrength.dbm >= -106) {
        rilResponse->EVDO_SignalStrength.dbm = -90;
        rilResponse->EVDO_SignalStrength.signalNoiseRatio = 3;
    } else if (rilResponse->EVDO_SignalStrength.dbm >= -112) {
        rilResponse->EVDO_SignalStrength.dbm = -105;
        rilResponse->EVDO_SignalStrength.signalNoiseRatio = 1;
    } else {
        rilResponse->EVDO_SignalStrength.dbm = -999;
        rilResponse->EVDO_SignalStrength.signalNoiseRatio = -999;
    }

    // CDMA
    if (rilResponse->CDMA_SignalStrength.dbm >= -89) {
        rilResponse->CDMA_SignalStrength.dbm = -75;
        rilResponse->CDMA_SignalStrength.ecio = -90;
    } else if (rilResponse->CDMA_SignalStrength.dbm >= -99) {
        rilResponse->CDMA_SignalStrength.dbm = -85;
        rilResponse->CDMA_SignalStrength.ecio = -110;
    } else if (rilResponse->CDMA_SignalStrength.dbm >= -106) {
        rilResponse->CDMA_SignalStrength.dbm = -95;
        rilResponse->CDMA_SignalStrength.ecio = -130;
    } else if (rilResponse->CDMA_SignalStrength.dbm >= -112) {
        rilResponse->CDMA_SignalStrength.dbm = -100;
        rilResponse->CDMA_SignalStrength.ecio = -130;
    } else {
        rilResponse->CDMA_SignalStrength.dbm = -100;
        rilResponse->CDMA_SignalStrength.ecio = -150;
    }

    // GSM
    if (rilResponse->GW_SignalStrength.signalStrength >= -89) {
        rilResponse->GW_SignalStrength.signalStrength = 12;
    } else if (rilResponse->GW_SignalStrength.signalStrength >= -97) {
        rilResponse->GW_SignalStrength.signalStrength = 8;
    } else if (rilResponse->GW_SignalStrength.signalStrength >= -103) {
        rilResponse->GW_SignalStrength.signalStrength = 5;
    } else {
        rilResponse->GW_SignalStrength.signalStrength = 0;
    }

    if (rilResponse->GW_SignalStrength.signalStrength != -1) {
        rilResponse->GW_SignalStrength.signalStrength =
                -(rilResponse->GW_SignalStrength.signalStrength - 113) / 2;
    }

    return sizeof(RIL_SignalStrength_v10);
}

// This is required by libreference-ril
// Huawei's extended payload carries the GSM RSSI in dBm instead of ASU
static void fixGsmSignalStrength(const void* response, size_t responselen) {
    RIL_GW_SignalStrength* gw = (RIL_GW_SignalStrength*)response;

    if (responselen > sizeof(RIL_SignalStrength_v10) && gw->signalStrength >= -113 &&
        gw->signalStrength <= -51) {
        gw->signalStrength = (gw->signalStrength + 113) / 2;
    }
}

// Huawei's extended payload carries WCDMA as signalStrength, bitErrorRate,
// RSCP and Ec/Io right after GSM, the latter two in dBm and dB and without
// the RSSI. The HAL expects ASU, so the framework drops them as invalid.
static void fixWcdmaSignalStrength(const void* response, size_t responselen) {
    struct HwWcdmaSignalStrength {
        int signalStrength;
        int bitErrorRate;
        int rscp;
        int ecio;
    };
    // GSM signalStrength, bitErrorRate and timingAdvance come first
    constexpr size_t kOffset = 3 * sizeof(int);
    constexpr size_t kHwSignalStrengthSize = 104;

    if (responselen != kHwSignalStrengthSize) return;
    auto wcdma = (HwWcdmaSignalStrength*)((char*)response + kOffset);

    bool validRscp = wcdma->rscp >= -120 && wcdma->rscp <= -24;
    bool validEcio = wcdma->ecio >= -24 && wcdma->ecio <= 0;

    // There is no RSSI, which the framework uses by default, but it can be
    // derived as Ec/Io is RSCP over RSSI
    if ((wcdma->signalStrength == -1 || wcdma->signalStrength == 99) && validRscp && validEcio) {
        int asu = (wcdma->rscp - wcdma->ecio + 113) / 2;
        wcdma->signalStrength = asu < 0 ? 0 : asu > 31 ? 31 : asu;
    }
    if (validRscp) wcdma->rscp += 120;
    if (validEcio) wcdma->ecio = wcdma->ecio * 2 + 49;
    if (wcdma->signalStrength == -1) wcdma->signalStrength = 99;
    if (wcdma->bitErrorRate == -1) wcdma->bitErrorRate = 99;
}

extern "C" char* requestToString(int request) {
    auto orig_RIL_requestToString = reinterpret_cast<char* (*)(int)>(dlsym(RTLD_NEXT, __func__));
    return orig_RIL_requestToString(request);
}

extern "C" void RIL_onRequestComplete(RIL_Token t, RIL_Errno e, void* response,
                                      size_t responselen) {
    auto orig_RIL_onRequestComplete =
            reinterpret_cast<void (*)(RIL_Token, RIL_Errno, void*, size_t)>(
                    dlsym(RTLD_NEXT, __func__));

    RequestInfo* requestInfo = (RequestInfo*)t;
    int request = (requestInfo && requestInfo->pCI) ? requestInfo->pCI->requestNumber : -1;
    void* pcscfBufs = nullptr;
    void* withPcscf = nullptr;

    if ((request == RIL_REQUEST_SETUP_DATA_CALL || request == RIL_REQUEST_DATA_CALL_LIST) &&
        e == RIL_E_SUCCESS) {
        withPcscf = imsAddPcscf(__builtin_return_address(0), response, responselen, &pcscfBufs);
        if (withPcscf) response = withPcscf;
    }

    if (!requestInfo) {
        ALOGV("%s: request info is NULL", __func__);
        goto do_not_handle;
    }

    if (request != -1) {
        switch (request) {
            case RIL_REQUEST_SIGNAL_STRENGTH:
                if (e == RIL_E_SUCCESS && response) {
                    if (responselen == sizeof(RIL_SignalStrength_v10)) {
                        fixSignalStrength(response);
                    }
                    fixGsmSignalStrength(response, responselen);
                    fixWcdmaSignalStrength(response, responselen);
                }
                break;
            case RIL_REQUEST_QUERY_AVAILABLE_NETWORKS:
                if (onNetworkScanQueryComplete(requestInfo->token, e, response, responselen)) {
                    requestInfo->cancelled = 1;
                }
                break;
            case RIL_REQUEST_SETUP_DATA_CALL: {
                auto call = static_cast<RIL_Data_Call_Response_v11*>(response);
                bool success = e == RIL_E_SUCCESS && call &&
                               responselen >= sizeof(RIL_Data_Call_Response_v11) &&
                               call->status == PDP_FAIL_NONE;
                onSetupDataCallComplete(requestInfo->token, success, success ? call->cid : -1);
                break;
            }
            case RIL_REQUEST_DEACTIVATE_DATA_CALL:
                if (onDeactivateDataCallComplete(requestInfo->token, e)) {
                    requestInfo->cancelled = 1;
                }
                break;
            case RIL_REQUEST_DATA_CALL_LIST:
                if (onDataCallListComplete(requestInfo->token, e, response, responselen)) {
                    requestInfo->cancelled = 1;
                }
                break;
            case RIL_REQUEST_RADIO_POWER:
                if (onRadioPowerComplete(requestInfo->token)) {
                    requestInfo->cancelled = 1;
                }
                break;
        }
    }

do_not_handle:
    orig_RIL_onRequestComplete(t, e, response, responselen);
    free(withPcscf);
    free(pcscfBufs);
}

extern "C" void RIL_onUnsolicitedResponse(int unsolResponse, const void* data, size_t datalen,
                                          RIL_SOCKET_ID modemid) {
    auto orig_RIL_onUnsolicitedResponse =
            reinterpret_cast<void (*)(int, const void*, size_t, RIL_SOCKET_ID)>(
                    dlsym(RTLD_NEXT, __func__));

    void* pcscfBufs = nullptr;
    void* withPcscf = nullptr;

    if (!data) {
        ALOGV("%s: data is NULL", __func__);
        goto do_not_handle;
    }

    switch (unsolResponse) {
        case RIL_UNSOL_DATA_CALL_LIST_CHANGED:
            withPcscf = imsAddPcscf(__builtin_return_address(0), data, datalen, &pcscfBufs);
            if (withPcscf) data = withPcscf;
            break;
        case RIL_UNSOL_SIGNAL_STRENGTH:
            if (datalen == sizeof(RIL_SignalStrength_v10)) {
                fixSignalStrength(data);
            }
            fixGsmSignalStrength(data, datalen);
            fixWcdmaSignalStrength(data, datalen);
            break;
    }

do_not_handle:
    orig_RIL_onUnsolicitedResponse(unsolResponse, data, datalen, modemid);
    free(withPcscf);
    free(pcscfBufs);

    if (unsolResponse == RIL_UNSOL_RESPONSE_SIM_STATUS_CHANGED) {
        onSimStatusChanged(modemid);
    }
}
