/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.hisi.telephony;

import android.content.Context;
import android.telephony.RadioAccessFamily;

import com.android.internal.telephony.CommandsInterface;
import com.android.internal.telephony.GsmCdmaPhone;
import com.android.internal.telephony.PhoneNotifier;
import com.android.internal.telephony.TelephonyComponentFactory;
import com.android.internal.telephony.flags.FeatureFlags;

public class HisiPhone extends GsmCdmaPhone {
    private static final int RAF_3GPP = RadioAccessFamily.RAF_GSM | RadioAccessFamily.RAF_GPRS
            | RadioAccessFamily.RAF_EDGE | RadioAccessFamily.RAF_UMTS
            | RadioAccessFamily.RAF_HSDPA | RadioAccessFamily.RAF_HSUPA
            | RadioAccessFamily.RAF_HSPA | RadioAccessFamily.RAF_HSPAP
            | RadioAccessFamily.RAF_LTE | RadioAccessFamily.RAF_LTE_CA;

    public HisiPhone(Context context, CommandsInterface ci, PhoneNotifier notifier, int phoneId,
            int precisePhoneType, TelephonyComponentFactory telephonyComponentFactory,
            FeatureFlags featureFlags) {
        super(context, ci, notifier, phoneId, precisePhoneType, telephonyComponentFactory,
                featureFlags);
    }

    @Override
    public int getRadioAccessFamily() {
        int raf = super.getRadioAccessFamily();
        // Both modems are LTE capable. Hide what else differs between them, a data
        // SIM change would otherwise swap their capabilities and restart the RIL
        if (HisiPhoneSwitcher.isDualLte() && (raf & RadioAccessFamily.RAF_LTE) != 0) {
            raf &= RAF_3GPP;
        }
        return raf;
    }
}
