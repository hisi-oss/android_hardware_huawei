/*
 * Copyright (C) 2024 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "vendor.lineage.livedisplay-service.hisi"

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include "DisplayColorCalibration.h"

using aidl::vendor::lineage::livedisplay::DisplayColorCalibration;

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(0);

    auto dcc = ndk::SharedRefBase::make<DisplayColorCalibration>();
    const std::string instance = std::string(DisplayColorCalibration::descriptor) + "/default";
    if (AServiceManager_addService(dcc->asBinder().get(), instance.c_str()) != STATUS_OK) {
        LOG(ERROR) << "Cannot register display color calibration HAL service.";
        return 1;
    }

    LOG(INFO) << "LiveDisplay HAL service is ready.";

    ABinderProcess_joinThreadPool();

    LOG(ERROR) << "LiveDisplay HAL service failed to join thread pool.";
    return 1;
}
