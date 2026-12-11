/*
 * Copyright (C) 2024 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "DisplayColorCalibration"

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/strings.h>

#include <fstream>

#include "DisplayColorCalibration.h"

using android::base::ReadFileToString;
using android::base::Split;
using android::base::Trim;
using android::base::WriteStringToFile;

namespace aidl {
namespace vendor {
namespace lineage {
namespace livedisplay {

static constexpr const char* kColorPath = "/sys/devices/virtual/graphics/fb0/lcd_color_temperature";

bool DisplayColorCalibration::isSupported() {
    std::fstream rgb(kColorPath, rgb.in | rgb.out);
    return rgb.good();
}

ndk::ScopedAStatus DisplayColorCalibration::getMaxValue(int32_t* _aidl_return) {
    *_aidl_return = 32768;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DisplayColorCalibration::getMinValue(int32_t* _aidl_return) {
    *_aidl_return = 1;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DisplayColorCalibration::getCalibration(std::vector<int32_t>* _aidl_return) {
    std::string tmp;

    std::lock_guard<std::mutex> lock(mCachedColorsMutex);
    if (ReadFileToString(kColorPath, &tmp)) {
        std::vector<std::string> values = Split(Trim(tmp), ",");
        if (values.size() == 9) {
            mCachedColors[0] = std::stoi(values[0]);  // R
            mCachedColors[1] = std::stoi(values[4]);  // G
            mCachedColors[2] = std::stoi(values[8]);  // B
        }
    } else {
        LOG(ERROR) << "Failed to read color calibration file.";
    }

    *_aidl_return = mCachedColors;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DisplayColorCalibration::setCalibration(const std::vector<int32_t>& rgb) {
    if (rgb.size() != 3) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }

    std::string contents;

    std::lock_guard<std::mutex> lock(mCachedColorsMutex);
    for (size_t i = 0; i < rgb.size(); ++i) {
        contents += std::to_string(rgb[i]);

        if (i < rgb.size() - 1) {
            contents += ",0,0,0,";
        }
    }

    mCachedColors[0] = rgb[0];  // R
    mCachedColors[1] = rgb[1];  // G
    mCachedColors[2] = rgb[2];  // B

    if (!WriteStringToFile(Trim(contents), kColorPath, true)) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    }
    return ndk::ScopedAStatus::ok();
}

}  // namespace livedisplay
}  // namespace lineage
}  // namespace vendor
}  // namespace aidl
