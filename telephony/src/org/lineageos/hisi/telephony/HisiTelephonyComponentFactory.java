/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.hisi.telephony;

import android.content.Context;
import android.os.Looper;

import com.android.internal.telephony.CommandsInterface;
import com.android.internal.telephony.Phone;
import com.android.internal.telephony.PhoneNotifier;
import com.android.internal.telephony.TelephonyComponentFactory;
import com.android.internal.telephony.data.PhoneSwitcher;
import com.android.internal.telephony.flags.FeatureFlags;

public class HisiTelephonyComponentFactory extends TelephonyComponentFactory {
    @Override
    public Phone makePhone(Context context, CommandsInterface ci, PhoneNotifier notifier,
            int phoneId, int precisePhoneType,
            TelephonyComponentFactory telephonyComponentFactory, FeatureFlags featureFlags) {
        return new HisiPhone(context, ci, notifier, phoneId, precisePhoneType,
                telephonyComponentFactory, featureFlags);
    }

    @Override
    public PhoneSwitcher makePhoneSwitcher(int maxDataAttachModemCount, Context context,
            Looper looper, FeatureFlags featureFlags) {
        return HisiPhoneSwitcher.make(maxDataAttachModemCount, context, looper, featureFlags);
    }
}
