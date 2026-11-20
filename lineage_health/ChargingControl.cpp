/*
 * Copyright (C) 2026 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "vendor.lineage.health-service.huawei"

#include "ChargingControl.h"

#include <aidl/vendor/lineage/health/ChargingControlSupportedMode.h>
#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/strings.h>

namespace aidl {
namespace vendor {
namespace lineage {
namespace health {

// Reports one state per charging protocol and takes "<user> <protocol> <value>"
static constexpr const char* kEnableChargerNode = "/sys/class/hw_power/interface/enable_charger";

ndk::ScopedAStatus ChargingControl::getChargingEnabled(bool* _aidl_return) {
    std::string content;
    if (!android::base::ReadFileToString(kEnableChargerNode, &content, true)) {
        PLOG(ERROR) << "Failed to read " << kEnableChargerNode;
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    }

    bool enabled = false;
    for (const auto& line : android::base::Split(android::base::Trim(content), "\n")) {
        if (android::base::EndsWith(line, " 1")) {
            enabled = true;
        }
    }
    *_aidl_return = enabled;

    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus ChargingControl::setChargingEnabled(bool enabled) {
    if (!android::base::WriteStringToFile(enabled ? "shell all 1" : "shell all 0",
                                          kEnableChargerNode, true)) {
        PLOG(ERROR) << "Failed to write " << kEnableChargerNode;
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    }

    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus ChargingControl::setChargingDeadline(int64_t /* deadline */) {
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ndk::ScopedAStatus ChargingControl::getSupportedMode(int* _aidl_return) {
    *_aidl_return = static_cast<int>(ChargingControlSupportedMode::TOGGLE) |
                    static_cast<int>(ChargingControlSupportedMode::BYPASS);

    return ndk::ScopedAStatus::ok();
}

}  // namespace health
}  // namespace lineage
}  // namespace vendor
}  // namespace aidl
