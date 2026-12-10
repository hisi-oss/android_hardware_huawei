/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "displayengine-hdr"

#include <android-base/logging.h>
#include <android/hidl/manager/1.0/IServiceManager.h>
#include <hidl/HidlBinderSupport.h>
#include <hidl/HidlTransportSupport.h>
#include <hidl/ServiceManagement.h>
#include <hidl/Status.h>
#include <hwbinder/Binder.h>
#include <hwbinder/Parcel.h>
#include <hwbinder/ProcessState.h>

#include <unistd.h>

#include <cstring>
#include <mutex>

using android::OK;
using android::sp;
using android::status_t;
using android::wp;
using android::hardware::BHwBinder;
using android::hardware::configureRpcThreadpool;
using android::hardware::hidl_vec;
using android::hardware::IBinder;
using android::hardware::joinRpcThreadpool;
using android::hardware::Parcel;
using android::hardware::Status;
using android::hidl::base::V1_0::IBase;

/*
 * Huawei's DisplayEngine HAL only reports HDR10 playback. Switching the display
 * pipeline to its HDR10 tables is the job of the stock system daemon
 * (displayengineserver), which isn't available here. Do the same thing for the
 * stages its featureprocessor/hdr10.xml enables: CONTRAST, GMP, GAMMA, IGAMMA.
 *
 * The HIDL interfaces are only shipped as prebuilt libraries without headers,
 * so talk to the service with raw hwbinder transactions.
 */

namespace {

constexpr char kWrapper10[] = "vendor.huawei.hardware.hwdisplay.displayengine@1.0::IDisplayEngineWrapper";
constexpr char kWrapper11[] = "vendor.huawei.hardware.hwdisplay.displayengine@1.1::IDisplayEngineWrapper";
constexpr char kCallback[] = "vendor.huawei.hardware.hwdisplay.displayengine@1.1::IDisplayEngineCallback";

// IDisplayEngineWrapper@1.0::setHardwareEffect, @1.1::registerCallback
constexpr uint32_t kTxnSetHardwareEffect = 2;
constexpr uint32_t kTxnRegisterCallback = 5;
// IDisplayEngineCallback@1.1::onEventWithData
constexpr uint32_t kTxnOnEventWithData = 2;

constexpr int32_t kEventDisplayStatus = 5;
constexpr int32_t kActionStart = 0;
constexpr int32_t kActionStop = 1;
constexpr int32_t kActionResume = 3;
constexpr int32_t kActionMetadataChange = 4;
constexpr int32_t kDataTypeHdr10 = 1;

constexpr int32_t kModeDisable = 0;
constexpr int32_t kModeHdr10 = 6;
constexpr int32_t kModeHdr10Disable = 7;

struct Feature {
    int32_t id;
    int32_t offMode;
};

// IGAMMA, GMP, GAMMA, CONTRAST in the order the pipeline applies them. The
// table based stages don't support MODE_HDR10_DISABLE. Stock returns them to
// MODE_UI, but nothing enables that mode here, so switch them off again.
constexpr Feature kFeatures[] = {
        {8, kModeDisable}, {3, kModeDisable}, {7, kModeDisable}, {2, kModeHdr10Disable}};

sp<IBinder> gService;
std::mutex gLock;
bool gHdrActive = false;

status_t setHardwareEffect(int32_t feature, int32_t mode) {
    Parcel request, reply;
    hidl_vec<uint8_t> data;
    size_t handle = 0, child = 0;
    request.writeInterfaceToken(kWrapper10);
    request.writeInt32(feature);
    request.writeInt32(mode);
    status_t error = request.writeBuffer(&data, sizeof(data), &handle);
    if (error == OK)
        error = android::hardware::writeEmbeddedToParcel(data, &request, handle, 0, &child);
    if (error == OK) error = gService->transact(kTxnSetHardwareEffect, request, &reply);
    if (error != OK) return error;
    Status status;
    error = android::hardware::readFromParcel(&status, reply);
    if (error != OK) return error;
    if (!status.isOk()) return android::UNKNOWN_ERROR;
    int32_t result = -1;
    error = reply.readInt32(&result);
    return error != OK ? error : (result ? android::UNKNOWN_ERROR : OK);
}

void setHdr(bool enable) {
    std::lock_guard<std::mutex> lock(gLock);
    if (enable == gHdrActive) return;
    // Enable in pipeline order, disable in reverse.
    for (size_t i = 0; i < std::size(kFeatures); ++i) {
        const Feature& feature = kFeatures[enable ? i : std::size(kFeatures) - 1 - i];
        status_t error = setHardwareEffect(feature.id, enable ? kModeHdr10 : feature.offMode);
        if (error != OK) LOG(ERROR) << "Failed to switch feature " << feature.id << ": " << error;
    }
    gHdrActive = enable;
    LOG(INFO) << "HDR10 display modes " << (enable ? "enabled" : "disabled");
}

class Callback : public BHwBinder {
  protected:
    status_t onTransact(uint32_t code, const Parcel& data, Parcel* reply, uint32_t flags,
                        TransactCallback callback) override {
        if (code == kTxnOnEventWithData && data.enforceInterface(kCallback)) {
            int32_t event = -1;
            size_t handle = 0, child = 0;
            const void* vec = nullptr;
            const void* bytes = nullptr;
            if (data.readInt32(&event) == OK && event == kEventDisplayStatus &&
                data.readBuffer(sizeof(hidl_vec<uint8_t>), &handle, &vec) == OK) {
                size_t size = static_cast<const hidl_vec<uint8_t>*>(vec)->size();
                int32_t status[3];
                if (size >= sizeof(status) &&
                    data.readEmbeddedBuffer(size, &child, handle,
                                            hidl_vec<uint8_t>::kOffsetOfBuffer, &bytes) == OK) {
                    std::memcpy(status, bytes, sizeof(status));
                    handleStatus(status[0], status[2]);
                }
            }
        }
        // The callback methods are oneway, but answer two-way calls like HIDL would.
        if (!(flags & IBinder::FLAG_ONEWAY)) {
            android::hardware::writeToParcel(Status::ok(), reply);
            if (callback) callback(*reply);
        }
        return OK;
    }

  private:
    void handleStatus(int32_t action, int32_t type) {
        LOG(DEBUG) << "Display status action " << action << " type " << type;
        if (action == kActionStop) {
            setHdr(false);
        } else if (type == kDataTypeHdr10 && (action == kActionStart || action == kActionResume ||
                                               action == kActionMetadataChange)) {
            setHdr(true);
        }
    }
};

class DeathRecipient : public IBinder::DeathRecipient {
    void binderDied(const wp<IBinder>&) override {
        // Let init restart us to register with the new service instance.
        LOG(ERROR) << "DisplayEngine service died";
        _exit(1);
    }
};

}  // namespace

int main() {
    // The registration notification of waitForHwService() comes in on a
    // binder thread, and with a single thread that the caller only joins
    // below there is none yet. Start one up front.
    configureRpcThreadpool(2, true /* callerWillJoin */);
    android::hardware::ProcessState::self()->startThreadPool();

    // Exiting here makes init restart us later, and the reset below can then
    // race with the HAL's own initialisation and leave its stages without
    // tables. Wait for the service to be registered instead.
    android::hardware::details::waitForHwService(kWrapper11, "default");
    sp<IBase> service = android::hardware::defaultServiceManager()->get(kWrapper11, "default");
    if (service == nullptr) {
        LOG(ERROR) << "DisplayEngine service is not available";
        return 1;
    }
    gService = android::hardware::toBinder<IBase>(service);

    // Start from a known state in case a previous instance died with HDR active.
    gHdrActive = true;
    setHdr(false);

    sp<DeathRecipient> deathRecipient = new DeathRecipient();
    gService->linkToDeath(deathRecipient);

    sp<Callback> callback = new Callback();
    Parcel request, reply;
    request.writeInterfaceToken(kWrapper11);
    request.writeStrongBinder(callback);
    status_t error = gService->transact(kTxnRegisterCallback, request, &reply);
    Status status;
    if (error == OK) error = android::hardware::readFromParcel(&status, reply);
    if (error != OK || !status.isOk()) {
        LOG(ERROR) << "Failed to register callback: " << error;
        return 1;
    }

    joinRpcThreadpool();
    return 1;
}
