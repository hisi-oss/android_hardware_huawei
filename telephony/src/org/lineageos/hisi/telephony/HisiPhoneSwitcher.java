/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.hisi.telephony;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.Looper;
import android.os.SystemProperties;
import android.telephony.SubscriptionManager;
import android.telephony.TelephonyManager;

import com.android.internal.telephony.PhoneFactory;
import com.android.internal.telephony.data.PhoneSwitcher;
import com.android.internal.telephony.flags.FeatureFlags;

public class HisiPhoneSwitcher extends PhoneSwitcher {
    private final BroadcastReceiver mSimStateReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            int state = intent.getIntExtra(TelephonyManager.EXTRA_SIM_STATE,
                    TelephonyManager.SIM_STATE_UNKNOWN);
            int slotIndex = intent.getIntExtra(SubscriptionManager.EXTRA_SLOT_INDEX,
                    SubscriptionManager.INVALID_SIM_SLOT_INDEX);
            // Attach the standby SIM once it is unlocked
            if (state == TelephonyManager.SIM_STATE_LOADED
                    && SubscriptionManager.isValidPhoneId(slotIndex)
                    && slotIndex < mActiveModemCount && !isPhoneActive(slotIndex)) {
                sendRilCommands(slotIndex);
            }
        }
    };

    private HisiPhoneSwitcher(int maxActivePhones, Context context, Looper looper,
            FeatureFlags featureFlags) {
        super(maxActivePhones, context, looper, featureFlags);
        mHalCommandToUse = HAL_COMMAND_ALLOW_DATA;
        context.registerReceiver(mSimStateReceiver,
                new IntentFilter(TelephonyManager.ACTION_SIM_APPLICATION_STATE_CHANGED),
                null, this);
    }

    public static PhoneSwitcher make(int maxActivePhones, Context context, Looper looper,
            FeatureFlags featureFlags) {
        if (sPhoneSwitcher == null) {
            sPhoneSwitcher = new HisiPhoneSwitcher(maxActivePhones, context, looper, featureFlags);
        }
        return sPhoneSwitcher;
    }

    static boolean isDualLte() {
        return SystemProperties.getBoolean("persist.radio.dualltecap", false);
    }

    @Override
    protected boolean onEvaluate(boolean requestsChanged, String reason) {
        // setPreferredDataModem of Huawei's RadioConfig 1.1 is only a stub
        mHalCommandToUse = HAL_COMMAND_ALLOW_DATA;
        return super.onEvaluate(requestsChanged, reason);
    }

    @Override
    protected void sendRilCommands(int phoneId) {
        mHalCommandToUse = HAL_COMMAND_ALLOW_DATA;
        // Huawei's RIL drops a SIM without data to CS only service
        if (isDualLte() && mActiveModemCount == 2 && SubscriptionManager.isValidPhoneId(phoneId)
                && !isPhoneActive(phoneId)) {
            PhoneFactory.getPhone(phoneId).mCi.setDataAllowed(true, null);
            return;
        }
        super.sendRilCommands(phoneId);
    }
}
