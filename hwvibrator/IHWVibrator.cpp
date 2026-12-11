/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string>

#include <utils/RefBase.h>
#include <utils/StrongPointer.h>

namespace vendor::huawei::hardware::hwvibrator::V1_0 {

struct IHWVibrator : public android::RefBase {
    static android::sp<IHWVibrator> getService(const std::string& serviceName,
                                               bool getStub);
};

android::sp<IHWVibrator> IHWVibrator::getService(const std::string&, bool) {
    return nullptr;
}

}  // namespace vendor::huawei::hardware::hwvibrator::V1_0
