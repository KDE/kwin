/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2021 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once

#include "kwin_export.h"

#include "backendoutput.h"

#include <QPoint>
#include <QSize>

namespace KWin
{

class IccProfile;
class BrightnessDevice;

class KWIN_EXPORT OutputChangeSet
{
public:
    std::optional<OutputModeline> currentMode;
    std::optional<OutputModeline> desiredMode;
    std::optional<QList<OutputModeline>> customModes;
    std::optional<bool> enabled;
    std::optional<bool> enabledSetting;
    std::optional<QPoint> pos;
    std::optional<double> scale;
    std::optional<double> scaleSetting;
    std::optional<OutputTransform> transform;
    std::optional<OutputTransform> manualTransform;
    std::optional<uint32_t> overscan;
    std::optional<BackendOutput::RgbRange> rgbRange;
    std::optional<VrrPolicy> vrrPolicy;
    std::optional<bool> highDynamicRange;
    std::optional<uint32_t> referenceLuminance;
    std::optional<bool> wideColorGamut;
    std::optional<BackendOutput::AutoRotationPolicy> autoRotationPolicy;
    std::optional<QString> iccProfilePath;
    std::optional<std::shared_ptr<IccProfile>> iccProfile;
    std::optional<QString> hdrIccProfilePath;
    std::optional<std::shared_ptr<IccProfile>> hdrIccProfile;
    std::optional<std::optional<double>> maxPeakBrightnessOverride;
    std::optional<std::optional<double>> maxAverageBrightnessOverride;
    std::optional<std::optional<double>> minBrightnessOverride;
    std::optional<double> sdrGamutWideness;
    std::optional<BackendOutput::ColorProfileSource> colorProfileSource;
    std::optional<BackendOutput::ColorProfileSource> hdrColorProfileSource;
    std::optional<double> brightness;
    // setting "brightness" may trigger animations;
    // setting the current brightness doesn't
    std::optional<double> currentHardwareBrightness;
    std::optional<bool> allowSdrSoftwareBrightness;
    std::optional<BackendOutput::ColorPowerTradeoff> colorPowerTradeoff;
    std::optional<double> dimming;
    std::optional<BrightnessDevice *> brightnessDevice;
    std::optional<QString> uuid;
    std::optional<QString> replicationSource;
    std::optional<bool> detectedDdcCi;
    std::optional<bool> allowDdcCi;
    std::optional<uint32_t> maxBitsPerColor;
    std::optional<BackendOutput::EdrPolicy> edrPolicy;
    std::optional<double> sharpness;
    std::optional<BackendOutput::DpmsMode> dpmsMode;
    std::optional<uint32_t> priority;
    std::optional<QPoint> deviceOffset;
    std::optional<bool> automaticBrightness;
    std::optional<AutoBrightnessCurve> autoBrightnessCurve;
    std::optional<BackendOutput::BrightnessReason> brightnessReason;
    std::optional<uint32_t> abmLevel;
};

class KWIN_EXPORT OutputConfiguration
{
public:
    std::shared_ptr<OutputChangeSet> changeSet(BackendOutput *output);
    std::shared_ptr<OutputChangeSet> constChangeSet(BackendOutput *output) const;

    enum class Source {
        /**
         * The output configuration is provided by the user, for example after changing
         * display settings in system settings.
         */
        User,
        /**
         * The output configuration is provided by the system/compositor, for example
         * when automatically adjusting the brightness of a monitor, etc.
         */
        System,
    };
    Source source = Source::System;

    /**
     * Whether or not the configuration should be applied even
     * if testing it failed, as a fallback when everything else fails.
     */
    bool forceApply = false;

    std::unordered_map<BackendOutput *, std::shared_ptr<OutputChangeSet>> m_properties;
};

}
