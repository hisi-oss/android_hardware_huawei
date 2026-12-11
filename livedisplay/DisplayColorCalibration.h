/*
 * Copyright (C) 2024 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <aidl/vendor/lineage/livedisplay/BnDisplayColorCalibration.h>

#include <mutex>
#include <vector>

namespace aidl {
namespace vendor {
namespace lineage {
namespace livedisplay {

class DisplayColorCalibration : public BnDisplayColorCalibration {
  public:
    bool isSupported();

    ndk::ScopedAStatus getMaxValue(int32_t* _aidl_return) override;
    ndk::ScopedAStatus getMinValue(int32_t* _aidl_return) override;
    ndk::ScopedAStatus getCalibration(std::vector<int32_t>* _aidl_return) override;
    ndk::ScopedAStatus setCalibration(const std::vector<int32_t>& rgb) override;

  private:
    std::vector<int32_t> mCachedColors = {32768, 32768, 32768};
    std::mutex mCachedColorsMutex;
};

}  // namespace livedisplay
}  // namespace lineage
}  // namespace vendor
}  // namespace aidl
