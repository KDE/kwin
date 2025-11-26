/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2023 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "outputconfigurationstore.h"
#include "core/iccprofile.h"
#include "core/inputdevice.h"
#include "core/outputbackend.h"
#include "core/outputconfiguration.h"
#include "input.h"
#include "input_event.h"
#include "kscreenintegration.h"
#include "outputconfiglogging.h"
#include "utils/orientationsensor.h"
#include "workspace.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVariant>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <drm_mode.h>
#include <ranges>

namespace KWin
{

std::shared_ptr<OutputMode> LegacyOutputModeline::match(const QList<std::shared_ptr<OutputMode>> &modes) const
{
    for (const auto &mode : modes) {
        if (mode->isRemoved()) {
            continue;
        }
        if (mode->size() == size && mode->refreshRate() == refreshRate && mode->flags() == flags) {
            return mode;
        }
    }
    return nullptr;
}

std::optional<OutputModeline> LegacyOutputModeline::match(const QList<OutputModeline> &modes) const
{
    for (const auto &mode : modes) {
        if (mode.size() == size && mode.refreshRate() == refreshRate && mode.flags() == flags) {
            return mode;
        }
    }
    return std::nullopt;
}

OutputConfigurationStore::OutputConfigurationStore()
{
    load();
}

OutputConfigurationStore::~OutputConfigurationStore()
{
    save();
}

void OutputConfigurationStore::clear()
{
    m_setups.clear();
    m_outputs.clear();
}

std::optional<std::pair<OutputConfiguration, OutputConfigurationStore::ConfigType>> OutputConfigurationStore::queryConfig(const QList<BackendOutput *> &outputs,
                                                                                                                          const Parameters &params)
{
    QList<BackendOutput *> relevantOutputs;
    std::copy_if(outputs.begin(), outputs.end(), std::back_inserter(relevantOutputs), [](BackendOutput *output) {
        return !output->isNonDesktop() && !output->isPlaceholder();
    });
    if (relevantOutputs.isEmpty()) {
        return std::nullopt;
    }
    // assigns uuids, if the outputs don't have one yet
    registerOutputs(outputs);
    if (const auto opt = findSetup(relevantOutputs, params.isLidClosed)) {
        const auto &[setup, outputStates] = *opt;
        auto config = setupToConfig(setup, outputStates);
        applyOrientationReading(config, relevantOutputs, params.orientation, params.isTabletMode);
        applyAdjustments(config, relevantOutputs);
        return std::make_tuple(config, ConfigType::Preexisting);
    }
    auto config = generateConfig(relevantOutputs, params);
    applyOrientationReading(config, relevantOutputs, params.orientation, params.isTabletMode);
    applyAdjustments(config, relevantOutputs);
    return std::make_tuple(config, ConfigType::Generated);
}

void OutputConfigurationStore::applyOrientationReading(OutputConfiguration &config, const QList<BackendOutput *> &outputs, AccelerometerOrientation orientation, bool isTabletMode)
{
    const auto output = std::find_if(outputs.begin(), outputs.end(), [&config](BackendOutput *output) {
        return output->isInternal() && config.changeSet(output)->enabled.value_or(output->isEnabled());
    });
    if (output == outputs.end()) {
        return;
    }
    // TODO move other outputs to matching positions
    const auto changeset = config.changeSet(*output);
    if (!isAutoRotateActive(outputs, isTabletMode)) {
        changeset->transform = changeset->manualTransform;
        return;
    }
    // NOTE that udev "corrects" orientation sensors to match the panel orientation,
    // the sensor values we get are already relative to the display, not the device.
    switch (orientation) {
    case AccelerometerOrientation::TopUp:
        changeset->transform = OutputTransform::Kind::Normal;
        return;
    case AccelerometerOrientation::TopDown:
        changeset->transform = OutputTransform::Kind::Rotate180;
        return;
    case AccelerometerOrientation::LeftUp:
        changeset->transform = OutputTransform::Kind::Rotate90;
        return;
    case AccelerometerOrientation::RightUp:
        changeset->transform = OutputTransform::Kind::Rotate270;
        return;
    case AccelerometerOrientation::FaceUp:
    case AccelerometerOrientation::FaceDown:
        return;
    case AccelerometerOrientation::Undefined:
        changeset->transform = changeset->manualTransform;
        return;
    }
}

static QSize calculatePixelSize(OutputChangeSet *change, BackendOutput *output)
{
    const auto transform = change->transform.value_or(output->transform());
    if (BackendOutput *primary = workspace()->primaryTileGroupOutput(output)) {
        return transform.map(primary->tileInfo()->completeSizeInPixels);
    } else {
        const QSize modeSize = change->currentMode.transform([](const auto &modeline) {
            return modeline.size();
        }).value_or(output->modeSize());
        return transform.map(modeSize);
    }
}

static double mirrorScale(QSize srcPixelSize, double srcScale, QSize dstPixelSize)
{
    const double wScale = dstPixelSize.width() / double(srcPixelSize.width());
    const double hScale = dstPixelSize.height() / double(srcPixelSize.height());
    return std::min(wScale, hScale) * srcScale;
}

static QPoint calculateRenderOffset(QSize srcPixelSize, double srcScale, QSize dstResolution, double dstScale)
{
    // the output is mirroring another screen -> center and scale the viewport
    const QSize usedArea = (QSizeF(srcPixelSize) / srcScale * dstScale).toSize();
    const QSize offset = (dstResolution - usedArea) / 2;
    return QPoint(offset.width(), offset.height());
}

void OutputConfigurationStore::applyAdjustments(OutputConfiguration &config, const QList<BackendOutput *> &outputs)
{
    // force all tiles of a tiled output to have matching settings
    for (BackendOutput *output : outputs) {
        BackendOutput *primary = workspace()->primaryTileGroupOutput(output);
        if (!primary || primary == output) {
            continue;
        }
        *config.changeSet(output) = *config.changeSet(primary);
    }

    const auto enabledOutputs = outputs | std::views::filter([&config](BackendOutput *output) {
        const auto &tileInfo = output->tileInfo();
        if (tileInfo) {
            // for tiled displays, the "primary" output overrides enablement of the other parts
            BackendOutput *primary = workspace()->primaryTileGroupOutput(tileInfo->groupId);
            if (primary) {
                return config.changeSet(primary)->enabled.value_or(primary->isEnabled());
            }
        }
        return config.changeSet(output)->enabled.value_or(output->isEnabled());
    }) | std::ranges::to<QList>();

    for (BackendOutput *output : enabledOutputs) {
        auto cfg = config.changeSet(output);
        BackendOutput *primary = workspace()->primaryTileGroupOutput(output);
        if (!primary) {
            primary = output;
        }
        auto primaryCfg = config.changeSet(primary);

        const auto srcIt = std::ranges::find_if(enabledOutputs, [&primaryCfg, &config, primary](BackendOutput *other) {
            if (primary == other) {
                return false;
            }
            const QString source = primaryCfg->replicationSource.value_or(primary->replicationSource());
            if (source.isEmpty()) {
                return false;
            }
            const QString uuid = config.changeSet(other)->uuid.value_or(other->uuid());
            return source == uuid;
        });
        if (srcIt == enabledOutputs.end()) {
            // not mirroring anything
            cfg->scale = primaryCfg->scaleSetting.value_or(output->scaleSetting());
            cfg->deviceOffset = QPoint();
            continue;
        }
        // mirroring -> adjust scale and offset
        BackendOutput *source = *srcIt;
        const auto srcConfig = config.changeSet(source);
        const QSize srcPixelSize = calculatePixelSize(srcConfig.get(), source);
        const double srcScale = config.changeSet(source)->scaleSetting.value_or(source->scaleSetting());
        const QSize dstPixelSize = calculatePixelSize(cfg.get(), output);
        cfg->scale = mirrorScale(srcPixelSize, srcScale, dstPixelSize);
        const QPoint offset = calculateRenderOffset(srcPixelSize, srcScale, dstPixelSize, *cfg->scale);
        if (primary != output) {
            // this is a non-top-left tiled part
            const auto tileInfo = output->tileInfo();
            const int32_t tileX = std::round(srcPixelSize.width() * tileInfo->tileLocation.x() / double(tileInfo->completeSizeInTiles.width()));
            const int32_t tileY = std::round(srcPixelSize.height() * tileInfo->tileLocation.y() / double(tileInfo->completeSizeInTiles.height()));
            cfg->deviceOffset = QPoint(std::max(offset.x() - tileX, 0), std::max(offset.y() - tileY, 0));
            cfg->transform = primaryCfg->transform;
        } else {
            cfg->deviceOffset = offset;
        }
    }
}

std::optional<OutputConfigurationStore::SetupWithOutputs> OutputConfigurationStore::findSetup(const QList<BackendOutput *> &outputs, bool lidClosed)
{
    std::unordered_map<BackendOutput *, size_t> outputStates;
    for (BackendOutput *output : outputs) {
        if (auto opt = findOutputIndex(output, outputs)) {
            outputStates[output] = *opt;
        } else {
            return std::nullopt;
        }
    }
    const auto setup = std::find_if(m_setups.begin(), m_setups.end(), [lidClosed, &outputStates](const auto &setup) {
        if (setup.lidClosed != lidClosed || size_t(setup.outputs.size()) != outputStates.size()) {
            return false;
        }
        return std::all_of(outputStates.begin(), outputStates.end(), [&setup](const auto &outputIt) {
            return std::any_of(setup.outputs.begin(), setup.outputs.end(), [&outputIt](const auto &outputInfo) {
                return outputInfo.outputIndex == outputIt.second;
            });
        });
    });

    if (setup == m_setups.end()) {
        return std::nullopt;
    } else {
        // if the output is disabled in the config, but the output is not disable-able, abort
        for (auto outputIt : std::as_const(outputStates)) {
            if (outputIt.first->capabilities().testFlag(BackendOutput::Capability::Disable)) {
                continue;
            }

            const auto isDisabled = [&outputIt](const auto &outputInfo) {
                return outputInfo.outputIndex == outputIt.second && !outputInfo.enabled;
            };

            if (std::any_of(setup->outputs.begin(), setup->outputs.end(), isDisabled)) {
                return std::nullopt;
            }
        }

        return SetupWithOutputs{
            .setup = &*setup,
            .globalOutputIndices = outputStates,
        };
    }
}

std::optional<size_t> OutputConfigurationStore::findOutputIndex(BackendOutput *output, const QList<BackendOutput *> &allOutputs) const
{
    struct Properties
    {
        std::optional<QString> edidIdentifier;
        std::optional<QString> edidHash;
        std::optional<QString> mstPath;
        std::optional<QString> connectorName;
    };
    const auto filterBy = [this](const Properties &props) {
        std::vector<size_t> ret;
        for (ssize_t i = 0; i < m_outputs.size(); i++) {
            const auto &state = m_outputs[i];
            if (props.edidIdentifier.has_value() && state.edidIdentifier != *props.edidIdentifier) {
                continue;
            }
            if (props.edidHash.has_value() && state.edidHash != *props.edidHash) {
                continue;
            }
            if (props.mstPath.has_value() && state.mstPath != *props.mstPath) {
                continue;
            }
            if (props.connectorName.has_value() && state.connectorName != *props.connectorName) {
                continue;
            }
            ret.push_back(i);
        }
        return ret;
    };

    const bool edidIdUniqueAmongOutputs = !output->edid().identifier().isEmpty() && std::ranges::count_if(allOutputs, [output](BackendOutput *otherOutput) {
        return output->edid().identifier() == otherOutput->edid().identifier();
    }) == 1;
    const bool edidHashUniqueAmongOutputs = std::ranges::count_if(allOutputs, [output](BackendOutput *otherOutput) {
        return output->edid().hash() == otherOutput->edid().hash();
    }) == 1;
    const bool mstPathUniqueAmongOutputs = !output->mstPath().isEmpty() && std::ranges::count_if(allOutputs, [output](BackendOutput *other) {
        return output->edid().hash() == other->edid().hash()
            && output->mstPath() == other->mstPath();
    }) == 1;

    QString edidId = output->edid().identifier();
    auto matches = filterBy(Properties{
        .edidIdentifier = edidId,
        .edidHash = std::nullopt,
        .mstPath = std::nullopt,
        .connectorName = std::nullopt,
    });
    if (matches.size() == 1 && edidIdUniqueAmongOutputs) {
        // if have an EDID ID that's unique in both outputs and config,
        // that's enough information to match the output on its own
        return matches.front();
    } else if (matches.empty()) {
        // special case: if we failed to parse the EDID in the past,
        // we would have no EDID ID but a matching hash
        edidId = QString();
    }
    // either the EDID ID is not unique, or it's missing entirely
    if (edidHashUniqueAmongOutputs) {
        // -> narrow down the search with the EDID ID
        matches = filterBy(Properties{
            .edidIdentifier = edidId,
            .edidHash = output->edid().hash(),
            .mstPath = std::nullopt,
            .connectorName = std::nullopt,
        });
        if (matches.size() == 1) {
            return matches.front();
        } else if (matches.empty()) {
            return std::nullopt;
        }
    }
    if (mstPathUniqueAmongOutputs) {
        // -> narrow down the search with the MST PATH
        matches = filterBy(Properties{
            .edidIdentifier = edidId,
            .edidHash = output->edid().hash(),
            .mstPath = output->mstPath(),
            .connectorName = std::nullopt,
        });
        if (matches.size() == 1) {
            return matches.front();
        }
    }
    // narrow down the search with the connector name as well
    matches = filterBy(Properties{
        .edidIdentifier = edidId,
        .edidHash = output->edid().hash(),
        .mstPath = output->mstPath(),
        .connectorName = output->name(),
    });
    if (!matches.empty()) {
        // there should never multiple entries where all properties are the same
        // so it's safe to just return the first one
        return matches.front();
    } else {
        return std::nullopt;
    }
}

void OutputConfigurationStore::storeConfig(const QList<BackendOutput *> &allOutputs, bool isLidClosed)
{
    QList<BackendOutput *> relevantOutputs;
    std::copy_if(allOutputs.begin(), allOutputs.end(), std::back_inserter(relevantOutputs), [](BackendOutput *output) {
        return !output->isNonDesktop() && !output->isPlaceholder();
    });
    if (relevantOutputs.isEmpty()) {
        return;
    }
    registerOutputs(allOutputs);
    const auto opt = findSetup(relevantOutputs, isLidClosed);
    Setup *setup = nullptr;
    if (opt) {
        setup = opt->setup;
    } else {
        m_setups.push_back(Setup{});
        setup = &m_setups.back();
        setup->lidClosed = isLidClosed;
    }
    for (BackendOutput *output : relevantOutputs) {
        auto outputIndex = findOutputIndex(output, allOutputs);
        Q_ASSERT(outputIndex.has_value());
        auto outputIt = std::find_if(setup->outputs.begin(), setup->outputs.end(), [outputIndex](const auto &output) {
            return output.outputIndex == outputIndex;
        });
        if (outputIt == setup->outputs.end()) {
            setup->outputs.push_back(SetupState{});
            outputIt = setup->outputs.end() - 1;
        }
        const std::optional<QString> existingUuid = m_outputs[*outputIndex].uuid;

        OutputModeline modeline = output->desiredMode();
        if (modeline.isEmpty()) {
            modeline = output->currentMode()->modeline();
        }

        m_outputs[*outputIndex] = OutputState{
            .edidIdentifier = output->edid().identifier(),
            .connectorName = output->name(),
            .edidHash = output->edid().hash(),
            .mstPath = output->mstPath(),
            .mode = modeline,
            .scaleSetting = output->scaleSetting(),
            .transform = output->transform(),
            .manualTransform = output->manualTransform(),
            .overscan = output->overscan(),
            .rgbRange = output->rgbRange(),
            .vrrPolicy = output->vrrPolicy(),
            .highDynamicRange = output->highDynamicRange(),
            .referenceLuminance = output->referenceLuminance(),
            .wideColorGamut = output->wideColorGamut(),
            .autoRotation = output->autoRotationPolicy(),
            .iccProfilePath = output->iccProfilePath(),
            .hdrIccProfilePath = output->hdrIccProfilePath(),
            .colorProfileSource = output->colorProfileSource(),
            .hdrColorProfileSource = output->hdrColorProfileSource(),
            .maxPeakBrightnessOverride = output->maxPeakBrightnessOverride(),
            .maxAverageBrightnessOverride = output->maxAverageBrightnessOverride(),
            .minBrightnessOverride = output->minBrightnessOverride(),
            .sdrGamutWideness = output->sdrGamutWideness(),
            .brightness = output->brightnessSetting(),
            .allowSdrSoftwareBrightness = output->allowSdrSoftwareBrightness(),
            .colorPowerTradeoff = output->colorPowerTradeoff(),
            .uuid = existingUuid,
            .detectedDdcCi = output->detectedDdcCi(),
            .allowDdcCi = output->allowDdcCi(),
            .maxBitsPerColor = output->maxBitsPerColor(),
            .edrPolicy = output->edrPolicy(),
            .sharpness = output->sharpnessSetting(),
            .customModes = output->customModes(),
            .automaticBrightness = output->automaticBrightness(),
            .autoBrightnessCurve = output->autoBrightnessCurve(),
            .abmLevel = output->abmLevel(),
        };
        *outputIt = SetupState{
            .outputIndex = *outputIndex,
            .position = output->position(),
            .enabled = output->isEnabled(),
            .priority = int(output->priority()),
            .replicationSource = output->replicationSource(),
        };
    }
    save();
}

OutputConfiguration OutputConfigurationStore::setupToConfig(Setup *setup, const std::unordered_map<BackendOutput *, size_t> &outputMap) const
{
    OutputConfiguration ret;
    QList<std::pair<BackendOutput *, size_t>> priorities;
    for (const auto &[output, outputIndex] : outputMap) {
        const OutputState &state = m_outputs[outputIndex];
        const auto &setupState = *std::find_if(setup->outputs.begin(), setup->outputs.end(), [outputIndex = outputIndex](const auto &state) {
            return state.outputIndex == outputIndex;
        });

        std::optional<OutputModeline> effectiveMode;
        if (state.mode) {
            // Note that a custom mode can potentially have a matching object in the output->modes()
            // list but no matching entry in the state.customModes list.
            if (state.mode->flags() & OutputModeline::Flag::Custom) {
                if (state.customModes) {
                    if (state.customModes->contains(state.mode)) {
                        effectiveMode = state.mode;
                    }
                }
            } else {
                const auto availableModes = output->modes();
                if (state.mode->match(availableModes)) {
                    effectiveMode = state.mode;
                }
            }
        } else if (state.legacyMode) {
            // Note that a custom mode can potentially have a matching object in the output->modes()
            // list but no matching entry in the state.customModes list.
            if (state.legacyMode->flags & OutputModeline::Flag::Custom) {
                if (state.customModes) {
                    if (const auto modeline = state.legacyMode->match(*state.customModes)) {
                        effectiveMode = modeline;
                    }
                }
            } else {
                const auto availableModes = output->modes();
                if (const auto mode = state.legacyMode->match(availableModes)) {
                    effectiveMode = mode->modeline();
                }

                // This is fallback for output configs prior to 6.6.5, which didn't have flags.
                if (!effectiveMode) {
                    for (const auto &mode : availableModes) {
                        if (mode->isRemoved()) {
                            continue;
                        }
                        if (state.legacyMode->size == mode->size() && state.legacyMode->refreshRate == mode->refreshRate()) {
                            effectiveMode = mode->modeline();
                            break;
                        }
                    }
                }
            }
        }
        if (!effectiveMode) {
            effectiveMode = chooseMode(output)->modeline();
            qCDebug(KWIN_OUTPUT_CONFIG, "Chose new mode for output %s: %dx%d@%u",
                    qPrintable(state.edidIdentifier), effectiveMode->size().width(), effectiveMode->size().height(), effectiveMode->refreshRate());
        }

        // whoever manages the scale of these outputs sets it, not the stored configuration
        const bool externalScale = output->capabilities() & BackendOutput::Capability::ExternallyManagedScale;
        const std::optional<double> scaleSetting = externalScale ? std::optional<double>(output->scaleSetting()) : state.scaleSetting;
        *ret.changeSet(output) = OutputChangeSet{
            .currentMode = effectiveMode,
            .desiredMode = state.mode,
            .customModes = state.customModes,
            .enabled = setupState.enabled,
            .pos = setupState.position,
            .scale = scaleSetting,
            .scaleSetting = scaleSetting,
            .transform = state.transform,
            .manualTransform = state.manualTransform,
            .overscan = state.overscan,
            .rgbRange = state.rgbRange,
            .vrrPolicy = state.vrrPolicy,
            .highDynamicRange = state.highDynamicRange,
            .referenceLuminance = state.referenceLuminance,
            .wideColorGamut = state.wideColorGamut,
            .autoRotationPolicy = state.autoRotation,
            .iccProfilePath = state.iccProfilePath,
            .iccProfile = state.iccProfilePath ? IccProfile::load(*state.iccProfilePath).value_or(nullptr) : nullptr,
            .hdrIccProfilePath = state.hdrIccProfilePath,
            .hdrIccProfile = state.hdrIccProfilePath ? IccProfile::load(*state.hdrIccProfilePath).value_or(nullptr) : nullptr,
            .maxPeakBrightnessOverride = state.maxPeakBrightnessOverride,
            .maxAverageBrightnessOverride = state.maxAverageBrightnessOverride,
            .minBrightnessOverride = state.minBrightnessOverride,
            .sdrGamutWideness = state.sdrGamutWideness,
            .colorProfileSource = state.colorProfileSource,
            .hdrColorProfileSource = state.hdrColorProfileSource,
            .brightness = state.brightness,
            .allowSdrSoftwareBrightness = state.allowSdrSoftwareBrightness,
            .colorPowerTradeoff = state.colorPowerTradeoff,
            .uuid = state.uuid,
            .replicationSource = setupState.replicationSource,
            .detectedDdcCi = state.detectedDdcCi,
            .allowDdcCi = state.allowDdcCi,
            .maxBitsPerColor = state.maxBitsPerColor,
            .edrPolicy = state.edrPolicy,
            .sharpness = state.sharpness,
            .priority = setupState.priority,
            .automaticBrightness = state.automaticBrightness.value_or(output->isInternal()),
            .autoBrightnessCurve = state.autoBrightnessCurve,
            .abmLevel = state.abmLevel,
        };
    }
    return ret;
}

std::optional<OutputConfiguration> OutputConfigurationStore::generateLidClosedConfig(const QList<BackendOutput *> &outputs)
{
    const auto internalIt = std::find_if(outputs.begin(), outputs.end(), [](BackendOutput *output) {
        return output->isInternal();
    });
    if (internalIt == outputs.end()) {
        return std::nullopt;
    }
    const auto setup = findSetup(outputs, false);
    if (!setup) {
        return std::nullopt;
    }
    BackendOutput *const internalOutput = *internalIt;
    auto config = setupToConfig(setup->setup, setup->globalOutputIndices);
    auto internalChangeset = config.changeSet(internalOutput);
    if (!internalChangeset->enabled.value_or(internalOutput->isEnabled())) {
        return config;
    }

    internalChangeset->enabled = false;

    const bool anyEnabled = std::any_of(outputs.begin(), outputs.end(), [&config = config](BackendOutput *output) {
        return config.changeSet(output)->enabled.value_or(output->isEnabled());
    });
    if (!anyEnabled) {
        return std::nullopt;
    }

    const auto getSize = [](OutputChangeSet *changeset, BackendOutput *output) {
        const QSize modeSize = changeset->currentMode.transform([](const auto &modeline) {
            return modeline.size();
        }).value_or(output->modeSize());

        const auto scale = changeset->scale.value_or(output->scale());
        return QSize(std::ceil(modeSize.width() / scale), std::ceil(modeSize.height() / scale));
    };
    const QPoint internalPos = internalChangeset->pos.value_or(internalOutput->position());
    const QSize internalSize = getSize(internalChangeset.get(), internalOutput);
    for (BackendOutput *otherOutput : outputs) {
        auto changeset = config.changeSet(otherOutput);
        QPoint otherPos = changeset->pos.value_or(otherOutput->position());
        if (otherPos.x() >= internalPos.x() + internalSize.width()) {
            otherPos.rx() -= std::floor(internalSize.width());
        }
        if (otherPos.y() >= internalPos.y() + internalSize.height()) {
            otherPos.ry() -= std::floor(internalSize.height());
        }
        // make sure this doesn't make outputs overlap, which is neither supported nor expected by users
        const QSize otherSize = getSize(changeset.get(), otherOutput);
        const bool overlap = std::any_of(outputs.begin(), outputs.end(), [&, &config = config](BackendOutput *output) {
            if (otherOutput == output) {
                return false;
            }
            const auto changeset = config.changeSet(output);
            const QPoint pos = changeset->pos.value_or(output->position());
            return Rect(pos, otherSize).intersects(Rect(otherPos, getSize(changeset.get(), output)));
        });
        if (!overlap) {
            changeset->pos = otherPos;
        }
    }
    return config;
}

std::optional<OutputConfigurationStore::SetupWithOutputs> OutputConfigurationStore::findPartialSetup(const QList<BackendOutput *> &outputs, bool lidClosed)
{
    std::unordered_map<BackendOutput *, size_t> outputStates;
    for (BackendOutput *output : outputs) {
        if (auto index = findOutputIndex(output, outputs)) {
            outputStates[output] = *index;
        }
    }
    const auto matchCount = [lidClosed, &outputStates](const Setup &setup) -> ssize_t {
        if (setup.lidClosed != lidClosed) {
            return 0;
        }
        // Skip the setup if it contains outputs that aren't currently connected
        const bool otherOutputs = std::ranges::any_of(setup.outputs, [&](const SetupState &state) {
            return std::ranges::none_of(outputStates, [&state](const auto &outputIt) {
                return outputIt.second == state.outputIndex;
            });
        });
        if (otherOutputs) {
            return 0;
        }
        // now just count how many outputs are relevant
        return std::ranges::count_if(outputStates, [&setup](const auto &outputIt) {
            return std::ranges::any_of(setup.outputs, [&outputIt](const auto &outputInfo) {
                return outputInfo.outputIndex == outputIt.second;
            });
        });
    };
    const auto bestSetup = std::ranges::max_element(m_setups, [&](const auto &left, const auto &right) {
        return matchCount(left) < matchCount(right);
    });
    if (bestSetup == m_setups.end()) {
        return std::nullopt;
    }
    const ssize_t count = matchCount(*bestSetup);
    if (count == 0 || count == outputs.size()) {
        return std::nullopt;
    } else {
        return SetupWithOutputs{
            .setup = &*bestSetup,
            .globalOutputIndices = outputStates,
        };
    }
}

OutputConfiguration OutputConfigurationStore::generateConfig(const QList<BackendOutput *> &outputs, const Parameters &params)
{
    qCDebug(KWIN_OUTPUT_CONFIG, "Generating new config for %lld outputs", outputs.size());
    if (params.isLidClosed) {
        if (const auto closedConfig = generateLidClosedConfig(outputs)) {
            return *closedConfig;
        }
    }
    const auto closestSetup = findPartialSetup(outputs, params.isLidClosed);
    const auto kscreenConfig = KScreenIntegration::readOutputConfig(outputs, params.isLidClosed);
    OutputConfiguration ret;
    QPoint rightMostPosition(0, 0);
    int priority = 0;

    QList<BackendOutput *> sortedOutputs = outputs;
    if (closestSetup.has_value()) {
        // place outputs we already have settings for first
        std::ranges::partition(sortedOutputs, [&closestSetup](BackendOutput *output) {
            return closestSetup->globalOutputIndices.contains(output);
        });
    }
    for (BackendOutput *output : sortedOutputs) {
        const auto kscreenChangeSetPtr = kscreenConfig ? kscreenConfig->constChangeSet(output) : nullptr;
        const auto kscreenChangeSet = kscreenChangeSetPtr ? *kscreenChangeSetPtr : OutputChangeSet{};

        std::optional<SetupState> setupState;
        if (closestSetup.has_value()) {
            const auto indexIt = closestSetup->globalOutputIndices.find(output);
            if (indexIt != closestSetup->globalOutputIndices.end()) {
                const auto &[output, index] = *indexIt;
                for (const SetupState &state : closestSetup->setup->outputs) {
                    if (state.outputIndex == index) {
                        setupState = state;
                        break;
                    }
                }
            }
        }

        const auto outputIndex = findOutputIndex(output, outputs);
        const bool enable = kscreenChangeSet.enabled.value_or(!params.isLidClosed || !output->isInternal() || outputs.size() == 1);
        const OutputState existingData = outputIndex ? m_outputs[*outputIndex] : OutputState{};

        std::optional<OutputModeline> modeline;
        if (existingData.mode) {
            // Note that a custom mode can potentially have a matching object in the output->modes()
            // list but no matching entry in the state.customModes list.
            if (existingData.mode->flags() & OutputModeline::Flag::Custom) {
                if (existingData.customModes) {
                    if (existingData.customModes->contains(existingData.mode)) {
                        modeline = existingData.mode;
                    }
                }
            } else {
                const auto availableModes = output->modes();
                if (existingData.mode->match(availableModes)) {
                    modeline = existingData.mode;
                }
            }
        } else if (existingData.legacyMode) {
            // Note that a custom mode can potentially have a matching object in the output->modes()
            // list but no matching entry in the existingData.customModes list.
            if (existingData.legacyMode->flags & OutputModeline::Flag::Custom) {
                if (existingData.customModes) {
                    if (const auto match = existingData.legacyMode->match(*existingData.customModes)) {
                        modeline = match;
                    }
                }
            } else {
                const auto availableModes = output->modes();
                if (const auto mode = existingData.legacyMode->match(availableModes)) {
                    modeline = mode->modeline();
                }

                // This is fallback for output configs prior to 6.6.5, which didn't have flags.
                if (!modeline) {
                    for (const auto &mode : availableModes) {
                        if (mode->isRemoved()) {
                            continue;
                        }
                        if (existingData.legacyMode->size == mode->size() && existingData.legacyMode->refreshRate == mode->refreshRate()) {
                            modeline = mode->modeline();
                            break;
                        }
                    }
                }
            }
        }
        if (!modeline) {
            if (kscreenChangeSet.currentMode) {
                if (kscreenChangeSet.currentMode->match(output->modes())) {
                    modeline = kscreenChangeSet.currentMode;
                }
            }
        }
        if (!modeline) {
            modeline = chooseMode(output)->modeline();
        }

        const bool externalScale = output->capabilities() & BackendOutput::Capability::ExternallyManagedScale;
        const auto changeset = ret.changeSet(output);
        *changeset = {
            .currentMode = modeline,
            .desiredMode = modeline,
            .customModes = existingData.customModes,
            .enabled = setupState ? setupState->enabled : enable,
            .pos = setupState ? setupState->position : rightMostPosition,
            // kscreen scale is unreliable because it gets overwritten with the value 1 on Xorg,
            // and we don't know if it's from Xorg or the 5.27 Wayland session... so just ignore it
            .scaleSetting = externalScale ? output->scaleSetting() : existingData.scaleSetting.value_or(chooseScale(output, modeline->size())),
            .transform = existingData.transform.value_or(kscreenChangeSet.transform.value_or(output->panelOrientation())),
            .manualTransform = existingData.manualTransform.value_or(kscreenChangeSet.transform.value_or(output->panelOrientation())),
            .overscan = existingData.overscan.value_or(kscreenChangeSet.overscan.value_or(0)),
            .rgbRange = existingData.rgbRange.value_or(kscreenChangeSet.rgbRange.value_or(BackendOutput::RgbRange::Automatic)),
            .vrrPolicy = existingData.vrrPolicy.value_or(kscreenChangeSet.vrrPolicy.value_or(VrrPolicy::Never)),
            .highDynamicRange = existingData.highDynamicRange.value_or(false),
            .referenceLuminance = existingData.referenceLuminance.value_or(std::clamp(output->maxAverageBrightnessOverride().value_or(output->advertisedMaxAverageBrightness().value_or(200)), 200.0, 500.0)),
            .wideColorGamut = existingData.wideColorGamut.value_or(false),
            .autoRotationPolicy = existingData.autoRotation.value_or(BackendOutput::AutoRotationPolicy::InTabletMode),
            .colorProfileSource = existingData.colorProfileSource.value_or(BackendOutput::ColorProfileSource::sRGB),
            .hdrColorProfileSource = existingData.hdrColorProfileSource.value_or(BackendOutput::ColorProfileSource::EDID),
            .brightness = existingData.brightness.value_or(1.0),
            .allowSdrSoftwareBrightness = existingData.allowSdrSoftwareBrightness.value_or(output->brightnessDevice() == nullptr),
            .colorPowerTradeoff = existingData.colorPowerTradeoff.value_or(BackendOutput::ColorPowerTradeoff::PreferEfficiency),
            .uuid = existingData.uuid,
            .detectedDdcCi = existingData.detectedDdcCi.value_or(false),
            .allowDdcCi = existingData.allowDdcCi.value_or(!output->isDdcCiKnownBroken()),
            .maxBitsPerColor = existingData.maxBitsPerColor,
            .edrPolicy = existingData.edrPolicy.value_or(BackendOutput::EdrPolicy::Always),
            .sharpness = existingData.sharpness.value_or(0),
            .priority = setupState ? setupState->priority : priority,
            .automaticBrightness = existingData.automaticBrightness.value_or(output->isInternal()),
            // TODO generate a more fitting brightness map per screen?
            .autoBrightnessCurve = existingData.autoBrightnessCurve,
            .abmLevel = existingData.abmLevel.value_or(0),
        };
        if ((output->capabilities() & BackendOutput::Capability::BuiltInColorProfile) && !params.isSoftwareRendered) {
            changeset->colorProfileSource = BackendOutput::ColorProfileSource::EDID;
        }

        if (setupState) {
            priority = std::max(setupState->priority + 1, priority);
        } else {
            priority++;
        }
        if (*changeset->enabled && !workspace()->isNonPrimaryTileOutput(output)) {
            const QSize modeSize = calculatePixelSize(changeset.get(), output);
            const QPoint topRight = QPoint(std::ceil(changeset->pos->x() + modeSize.width() / *changeset->scaleSetting), changeset->pos->y());
            if (topRight.x() > rightMostPosition.x() || (topRight.x() == rightMostPosition.x() && topRight.y() < rightMostPosition.y())) {
                rightMostPosition = topRight;
            }
        }
    }
    return ret;
}

std::shared_ptr<OutputMode> OutputConfigurationStore::chooseMode(BackendOutput *output) const
{
    const auto findBiggestFastest = [](const auto &left, const auto &right) {
        const uint64_t leftPixels = left->size().width() * left->size().height();
        const uint64_t rightPixels = right->size().width() * right->size().height();
        if (leftPixels == rightPixels) {
            return left->refreshRate() < right->refreshRate();
        } else {
            return leftPixels < rightPixels;
        }
    };

    const auto modes = output->modes();
    auto notPotentiallyBroken = modes | std::ranges::views::filter([](const auto &mode) {
        // generated modes aren't guaranteed to work, so don't choose one as the default
        return !mode->isRemoved() && !(mode->flags() & OutputModeline::Flag::Generated);
    }) | std::ranges::to<QList>();
    if (notPotentiallyBroken.empty()) {
        // there's nothing more we can do
        return *std::ranges::max_element(modes, findBiggestFastest);
    }

    // try to figure out the native resolution; the biggest preferred mode usually has that
    auto preferredOnly = notPotentiallyBroken | std::ranges::views::filter([](const auto &mode) {
        return (mode->flags() & OutputModeline::Flag::Preferred);
    });
    const auto nativeSizeIt = std::ranges::max_element(preferredOnly, findBiggestFastest);
    const std::shared_ptr<OutputMode> nativeSize = nativeSizeIt == preferredOnly.end() ? nullptr : *nativeSizeIt;

    // match progressive vs. interlaced with the preferred mode,
    // since interlaced might not actually work
    const bool interlace = nativeSize
        && nativeSize->modeline().cvt()
        && (nativeSize->modeline().cvt()->flags & DRM_MODE_FLAG_INTERLACE);
    erase_if(notPotentiallyBroken, [&](const auto &mode) {
        const auto modeCvt = mode->modeline().cvt();
        if (!modeCvt) {
            return false;
        }
        return interlace != bool(modeCvt->flags & DRM_MODE_FLAG_INTERLACE);
    });

    auto is32by9 = [](const auto &mode) {
        const double aspectRatio = mode->size().width() / double(mode->size().height());
        return aspectRatio > 31 / 9.0 && aspectRatio < 33 / 9.0;
    };

    if (!nativeSize || is32by9(nativeSize)) {
        // 32:9 displays often advertise a lower resolution mode as preferred, special case them
        auto only32by9 = notPotentiallyBroken | std::ranges::views::filter(is32by9);
        const auto best32By9 = std::ranges::max_element(only32by9, findBiggestFastest);
        if (best32By9 != only32by9.end()) {
            return *best32By9;
        }
    }

    // Non-default modes have a decent chance of not working on VGA,
    // so avoid doing anything out of the ordinary there
    const bool isVGA = output->name().contains("VGA");
    if (!isVGA && (nativeSize || output->edid().likelyNativeResolution())) {
        const auto size = nativeSize ? nativeSize->size() : *output->edid().likelyNativeResolution();
        auto correctSize = notPotentiallyBroken | std::ranges::views::filter([size](const auto &mode) {
            return mode->size() == size;
        });
        // some high refresh rate displays advertise a 60Hz mode as preferred for compatibility reasons
        // ignore that and choose the highest possible refresh rate by default instead
        const auto highestRefresh = std::ranges::max_element(correctSize, [](const auto &n, const auto &nPlus1) {
            return n->refreshRate() < nPlus1->refreshRate();
        });
        // if the preferred mode size has a refresh rate that's too low for PCs,
        // allow falling back to a mode with lower resolution and a more usable refresh rate
        if (highestRefresh != correctSize.end() && (*highestRefresh)->refreshRate() >= 50000) {
            return *highestRefresh;
        }
    }

    // even if a higher resolution mode is available, try to pick a more usable refresh rate
    auto usableRefreshRates = notPotentiallyBroken | std::ranges::views::filter([](const auto &mode) {
        return mode->refreshRate() >= 50000;
    });
    const auto usable = std::ranges::max_element(usableRefreshRates, findBiggestFastest);
    if (usable != usableRefreshRates.end()) {
        return *usable;
    } else {
        return *std::ranges::max_element(notPotentiallyBroken, findBiggestFastest);
    }
}

static QString queryChassis()
{
    if (QStandardPaths::isTestModeEnabled()) {
        return QString();
    }
    QDBusMessage message = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.hostname1"),
                                                          QStringLiteral("/org/freedesktop/hostname1"),
                                                          QStringLiteral("org.freedesktop.DBus.Properties"),
                                                          QStringLiteral("Get"));
    message << QStringLiteral("org.freedesktop.hostname1") << QStringLiteral("Chassis");
    QDBusMessage reply = QDBusConnection::systemBus().call(message, QDBus::Block, 1000);
    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty()) {
        qCDebug(KWIN_OUTPUT_CONFIG) << "Could not query the chassis type from hostnamed:" << reply.errorMessage();
        return QString();
    }
    return reply.arguments().constFirst().value<QDBusVariant>().variant().toString();
}

double OutputConfigurationStore::chooseScale(BackendOutput *output, const QSize &modeSize) const
{
    if (output->physicalSize().height() < 3 || output->physicalSize().width() < 3) {
        // A screen less than 3mm wide or tall doesn't make any sense; these are
        // all caused by the screen mis-reporting its size.
        return 1.0;
    }

    // The eye's ability to perceive detail diminishes with distance, so objects
    // that are closer can be smaller and their details remain equally
    // distinguishable. As a result, each device type has its own ideal physical
    // size of items on its screen based on how close the user's eyes are
    // expected to be from it on average, and its target DPI value needs to be
    // changed accordingly.
    //
    // The minSize specifies the minimum amount of logical pixels that must be available
    // after applying the chosen scale factor.
    double targetDpi;
    double minSize;
    if (output->isInternal()) {
        const bool hasLaptopLid = std::ranges::any_of(input()->devices(), [](const auto &device) {
            return device->isLidSwitch();
        });
        // NOTE that phones and tablets may expose their hall sensor as a lid switch,
        // so the chassis type reported by hostnamed (systemd only) takes precedence over the lid
        static const QString chassisType = queryChassis();
        bool isPhone = chassisType == QLatin1String("handset") || chassisType == QLatin1String("watch");
        bool isTablet = chassisType == QLatin1String("tablet");
        bool isLaptop = !isPhone && !isTablet && hasLaptopLid;
        if (isLaptop) {
            // laptop screens: usually closer to the face than desktop monitors
            targetDpi = 125;
            minSize = 800;
        } else if (isTablet || (!isPhone && std::min(output->physicalSize().width(), output->physicalSize().height()) > 90)) {
            // tablets and handhelds: closer than laptops, but need a larger minimum size than phones
            targetDpi = 130;
            minSize = 720;
        } else {
            // phone screens: even closer than laptops
            targetDpi = 135;
            minSize = 360;
        }
    } else {
        // NOTE that height is checked instead of diagonal size to avoid
        // applying the TV heuristic to ultrawide monitors
        if (output->physicalSize().height() > 500) {
            // This is a pretty big screen, most likely a TV.
            // As you generally sit much further away from TVs than desktop monitors,
            // user elements on it should also be much larger as well.
            // The specific value results in a scale of 200% for 77" 4k TVs.
            targetDpi = 30.5;
        } else {
            // "normal" 1x scale desktop monitor dpi
            targetDpi = 96;
        }
        minSize = 800;
    }

    const double dpiX = modeSize.width() / (output->physicalSize().width() / 25.4);
    const double maxScaleX = std::clamp(modeSize.width() / minSize, 1.0, 3.0);
    const double scaleX = std::clamp(dpiX / targetDpi, 1.0, maxScaleX);

    const double dpiY = modeSize.height() / (output->physicalSize().height() / 25.4);
    const double maxScaleY = std::clamp(modeSize.height() / minSize, 1.0, 3.0);
    const double scaleY = std::clamp(dpiY / targetDpi, 1.0, maxScaleY);

    double scale = std::min(scaleX, scaleY);
    const double steps = 5;
    scale = std::round(100.0 * scale / steps) * steps / 100.0;

    // Low-but-not-1 scale factors look like a blurry mess; 1x is better here
    if (scale < 1.20) {
        scale = 1.0;
    } else {
        // Integer scaling has several advantages,
        // prefer using 2x over ever so slightly fractional 1.95 or 2.05.
        const int integerScale = std::round(scale);
        if (std::abs(integerScale - scale) < 0.06) {
            scale = integerScale;
        }
    }

    return scale;
}

void OutputConfigurationStore::registerOutputs(const QList<BackendOutput *> &outputs)
{
    for (BackendOutput *output : outputs) {
        if (output->isNonDesktop() || output->isPlaceholder()) {
            continue;
        }
        auto index = findOutputIndex(output, outputs);
        if (!index) {
            index = m_outputs.size();
            m_outputs.push_back(OutputState{});
        }
        auto &state = m_outputs[*index];
        state.edidIdentifier = output->edid().identifier();
        state.connectorName = output->name();
        state.edidHash = output->edid().hash();
        state.mstPath = output->mstPath();
        if (!state.uuid.has_value()) {
            state.uuid = QUuid::createUuid().toString(QUuid::StringFormat::WithoutBraces);
        }
    }
}

static std::optional<BackendOutput::ColorProfileSource> stringToProfileSource(const QString &str)
{
    if (str == "sRGB") {
        return BackendOutput::ColorProfileSource::sRGB;
    } else if (str == "ICC") {
        return BackendOutput::ColorProfileSource::ICC;
    } else if (str == "EDID") {
        return BackendOutput::ColorProfileSource::EDID;
    } else {
        return std::nullopt;
    }
}

static QString profileSourceToString(BackendOutput::ColorProfileSource source)
{
    switch (source) {
    case BackendOutput::ColorProfileSource::sRGB:
        return QStringLiteral("sRGB");
    case BackendOutput::ColorProfileSource::ICC:
        return QStringLiteral("ICC");
    case BackendOutput::ColorProfileSource::EDID:
        return QStringLiteral("EDID");
    }
    Q_UNREACHABLE();
}

static std::optional<LegacyOutputModeline> readLegacyMode(const QJsonObject &object)
{
    const int width = object["width"].toInt(0);
    if (width <= 0) {
        return std::nullopt;
    }

    const int height = object["height"].toInt(0);
    if (height <= 0) {
        return std::nullopt;
    }

    const int refreshRate = object["refreshRate"].toInt(0);
    if (refreshRate <= 0) {
        return std::nullopt;
    }

    const auto flags = OutputModeline::Flags(object["flags"].toInt(0));

    return LegacyOutputModeline{
        .size = QSize(width, height),
        .refreshRate = uint32_t(refreshRate),
        .flags = flags,
    };
}

static QJsonObject saveLegacyMode(const LegacyOutputModeline &modeline)
{
    QJsonObject mode;
    mode["width"] = modeline.size.width();
    mode["height"] = modeline.size.height();
    mode["refreshRate"] = int(modeline.refreshRate);
    mode["flags"] = int(modeline.flags);
    return mode;
}

static std::optional<OutputModeline> readLegacyCustomMode(const QJsonObject &object)
{
    const int width = object["width"].toInt(0);
    if (width <= 0) {
        return std::nullopt;
    }

    const int height = object["height"].toInt(0);
    if (height <= 0) {
        return std::nullopt;
    }

    const int refreshRate = object["refreshRate"].toInt(0);
    if (refreshRate <= 0) {
        return std::nullopt;
    }

    const auto flags = OutputModeline::Flags(object["flags"].toInt(0));
    return OutputModeline(CvtModeline::generate(QSize(width, height), refreshRate, flags & OutputModeline::Flag::ReducedBlanking), flags);
}

static std::optional<OutputModeline> readMode(const QJsonObject &object)
{
    const auto modeFlags = OutputModeline::Flags(object["flags"].toInt(0));

    if (const QJsonObject cvt = object["cvt"].toObject(); !cvt.isEmpty()) {
        const int clock = cvt["clock"].toInt();
        if (clock <= 0) {
            return std::nullopt;
        }

        const int hdisplay = cvt["hdisplay"].toInt();
        const int hsyncStart = cvt["hsyncStart"].toInt();
        const int hsyncEnd = cvt["hsyncEnd"].toInt();
        const int htotal = cvt["htotal"].toInt();
        const int hskew = cvt["hskew"].toInt();
        const int vdisplay = cvt["vdisplay"].toInt();
        const int vsyncStart = cvt["vsyncStart"].toInt();
        const int vsyncEnd = cvt["vsyncEnd"].toInt();
        const int vtotal = cvt["vtotal"].toInt();
        const int vscan = cvt["vscan"].toInt();
        const int flags = cvt["flags"].toInt();

        return OutputModeline(CvtModeline{
                                  .clock = uint32_t(clock),
                                  .hdisplay = uint16_t(hdisplay),
                                  .hsyncStart = uint16_t(hsyncStart),
                                  .hsyncEnd = uint16_t(hsyncEnd),
                                  .htotal = uint16_t(htotal),
                                  .hskew = uint16_t(hskew),
                                  .vdisplay = uint16_t(vdisplay),
                                  .vsyncStart = uint16_t(vsyncStart),
                                  .vsyncEnd = uint16_t(vsyncEnd),
                                  .vtotal = uint16_t(vtotal),
                                  .vscan = uint16_t(vscan),
                                  .flags = uint32_t(flags),
                              },
                              modeFlags);
    } else if (const QJsonObject basic = object["basic"].toObject(); !basic.isEmpty()) {
        const int width = basic["width"].toInt();
        if (width <= 0) {
            return std::nullopt;
        }

        const int height = basic["height"].toInt();
        if (height <= 0) {
            return std::nullopt;
        }

        const int refreshRate = basic["refreshRate"].toInt();
        if (refreshRate <= 0) {
            return std::nullopt;
        }

        return OutputModeline(BasicModeline{
                                  .size = QSize(width, height),
                                  .refreshRate = uint32_t(refreshRate),
                              },
                              modeFlags);
    }

    return std::nullopt;
}

static QJsonObject saveMode(const OutputModeline &modeline)
{
    QJsonObject object;
    object["flags"] = QJsonValue(int(modeline.flags()));

    if (const auto cvt = modeline.cvt()) {
        object["cvt"] = QJsonObject({
            {QStringLiteral("clock"), QJsonValue(int(cvt->clock))},
            {QStringLiteral("hdisplay"), QJsonValue(int(cvt->hdisplay))},
            {QStringLiteral("hsyncStart"), QJsonValue(int(cvt->hsyncStart))},
            {QStringLiteral("hsyncEnd"), QJsonValue(int(cvt->hsyncEnd))},
            {QStringLiteral("htotal"), QJsonValue(int(cvt->htotal))},
            {QStringLiteral("hskew"), QJsonValue(int(cvt->hskew))},
            {QStringLiteral("vdisplay"), QJsonValue(int(cvt->vdisplay))},
            {QStringLiteral("vsyncStart"), QJsonValue(int(cvt->vsyncStart))},
            {QStringLiteral("vsyncEnd"), QJsonValue(int(cvt->vsyncEnd))},
            {QStringLiteral("vtotal"), QJsonValue(int(cvt->vtotal))},
            {QStringLiteral("vscan"), QJsonValue(int(cvt->vscan))},
            {QStringLiteral("flags"), QJsonValue(int(cvt->flags))},
        });
    } else if (const auto basic = modeline.basic()) {
        object["basic"] = QJsonObject({
            {QStringLiteral("width"), QJsonValue(int(basic->size.width()))},
            {QStringLiteral("height"), QJsonValue(int(basic->size.height()))},
            {QStringLiteral("refreshRate"), QJsonValue(int(basic->refreshRate))},
        });
    }

    return object;
}

void OutputConfigurationStore::load()
{
    const QString jsonPath = QStandardPaths::locate(QStandardPaths::ConfigLocation, QStringLiteral("kwinoutputconfig.json"));
    if (jsonPath.isEmpty()) {
        return;
    }

    QFile f(jsonPath);
    if (!f.open(QIODevice::ReadOnly)) {
        qCWarning(KWIN_OUTPUT_CONFIG) << "Could not open file" << jsonPath;
        return;
    }
    QJsonParseError error;
    const auto doc = QJsonDocument::fromJson(f.readAll(), &error);
    if (error.error != QJsonParseError::NoError) {
        qCWarning(KWIN_OUTPUT_CONFIG) << "Failed to parse" << jsonPath << error.errorString();
        return;
    }
    const auto array = doc.array();
    std::vector<QJsonObject> objects;
    std::transform(array.begin(), array.end(), std::back_inserter(objects), [](const auto &json) {
        return json.toObject();
    });
    const auto outputsIt = std::find_if(objects.begin(), objects.end(), [](const auto &obj) {
        return obj["name"].toString() == "outputs" && obj["data"].isArray();
    });
    const auto setupsIt = std::find_if(objects.begin(), objects.end(), [](const auto &obj) {
        return obj["name"].toString() == "setups" && obj["data"].isArray();
    });
    if (outputsIt == objects.end() || setupsIt == objects.end()) {
        return;
    }
    const auto outputs = (*outputsIt)["data"].toArray();

    std::vector<std::optional<OutputState>> outputDatas;
    for (const auto &output : outputs) {
        const auto data = output.toObject();
        OutputState state;
        bool hasIdentifier = false;
        if (const auto it = data.find("edidIdentifier"); it != data.end()) {
            if (const auto str = it->toString(); !str.isEmpty()) {
                state.edidIdentifier = str;
                hasIdentifier = true;
            }
        }
        if (const auto it = data.find("edidHash"); it != data.end()) {
            if (const auto str = it->toString(); !str.isEmpty()) {
                state.edidHash = str;
                hasIdentifier = true;
            }
        }
        if (const auto it = data.find("connectorName"); it != data.end()) {
            if (const auto str = it->toString(); !str.isEmpty()) {
                state.connectorName = str;
                hasIdentifier = true;
            }
        }
        if (const auto it = data.find("mstPath"); it != data.end()) {
            if (const auto str = it->toString(); !str.isEmpty()) {
                state.mstPath = str;
                hasIdentifier = true;
            }
        }
        if (!hasIdentifier) {
            // without an identifier the settings are useless
            // we still have to push something into the list so that the indices stay correct
            outputDatas.push_back(std::nullopt);
            qCWarning(KWIN_OUTPUT_CONFIG, "BackendOutput in config is missing identifiers");
            continue;
        }
        const bool hasDuplicate = std::any_of(outputDatas.begin(), outputDatas.end(), [&state](const auto &data) {
            return data
                && data->edidIdentifier == state.edidIdentifier
                && data->edidHash == state.edidHash
                && data->mstPath == state.mstPath
                && data->connectorName == state.connectorName;
        });
        if (hasDuplicate) {
            qCWarning(KWIN_OUTPUT_CONFIG) << "Duplicate output found in config for edidIdentifier:" << state.edidIdentifier << "; connectorName:" << state.connectorName << "; mstPath:" << state.mstPath;
            outputDatas.push_back(std::nullopt);
            continue;
        }
        if (const auto it = data.find("mode"); it != data.end()) {
            const auto obj = it->toObject();
            if (const auto mode = readMode(obj)) {
                state.mode = mode;
                qCDebug(KWIN_OUTPUT_CONFIG, "Read mode %dx%d@%u for output %s", state.mode->size().width(), state.mode->size().height(), state.mode->refreshRate(), qPrintable(state.edidIdentifier));
            } else if (const auto mode = readLegacyMode(obj)) {
                state.legacyMode = mode;
                qCDebug(KWIN_OUTPUT_CONFIG, "Read legacy mode %dx%d@%u for output %s", state.legacyMode->size.width(), state.legacyMode->size.height(), state.legacyMode->refreshRate, qPrintable(state.edidIdentifier));
            }
        }
        if (const auto it = data.find("scale"); it != data.end()) {
            const double scale = it->toDouble(0);
            if (scale > 0 && scale <= 5) {
                state.scaleSetting = scale;
            }
        }
        if (const auto it = data.find("transform"); it != data.end()) {
            const auto str = it->toString();
            if (str == "Normal") {
                state.transform = state.manualTransform = OutputTransform::Kind::Normal;
            } else if (str == "Rotated90") {
                state.transform = state.manualTransform = OutputTransform::Kind::Rotate90;
            } else if (str == "Rotated180") {
                state.transform = state.manualTransform = OutputTransform::Kind::Rotate180;
            } else if (str == "Rotated270") {
                state.transform = state.manualTransform = OutputTransform::Kind::Rotate270;
            } else if (str == "Flipped") {
                state.transform = state.manualTransform = OutputTransform::Kind::FlipX;
            } else if (str == "Flipped90") {
                state.transform = state.manualTransform = OutputTransform::Kind::FlipX90;
            } else if (str == "Flipped180") {
                state.transform = state.manualTransform = OutputTransform::Kind::FlipX180;
            } else if (str == "Flipped270") {
                state.transform = state.manualTransform = OutputTransform::Kind::FlipX270;
            }
        }
        if (const auto it = data.find("overscan"); it != data.end()) {
            const int overscan = it->toInt(-1);
            if (overscan >= 0 && overscan <= 100) {
                state.overscan = overscan;
            }
        }
        if (const auto it = data.find("rgbRange"); it != data.end()) {
            const auto str = it->toString();
            if (str == "Automatic") {
                state.rgbRange = BackendOutput::RgbRange::Automatic;
            } else if (str == "Limited") {
                state.rgbRange = BackendOutput::RgbRange::Limited;
            } else if (str == "Full") {
                state.rgbRange = BackendOutput::RgbRange::Full;
            }
        }
        if (const auto it = data.find("vrrPolicy"); it != data.end()) {
            const auto str = it->toString();
            if (str == "Never") {
                state.vrrPolicy = VrrPolicy::Never;
            } else if (str == "Automatic") {
                state.vrrPolicy = VrrPolicy::Automatic;
            } else if (str == "Always") {
                state.vrrPolicy = VrrPolicy::Always;
            }
        }
        if (const auto it = data.find("highDynamicRange"); it != data.end() && it->isBool()) {
            state.highDynamicRange = it->toBool();
        }
        if (const auto it = data.find("sdrBrightness"); it != data.end() && it->isDouble()) {
            state.referenceLuminance = it->toInt(200);
        }
        if (const auto it = data.find("wideColorGamut"); it != data.end() && it->isBool()) {
            state.wideColorGamut = it->toBool();
        }
        if (const auto it = data.find("autoRotation"); it != data.end()) {
            const auto str = it->toString();
            if (str == "Never") {
                state.autoRotation = BackendOutput::AutoRotationPolicy::Never;
            } else if (str == "InTabletMode") {
                state.autoRotation = BackendOutput::AutoRotationPolicy::InTabletMode;
            } else if (str == "Always") {
                state.autoRotation = BackendOutput::AutoRotationPolicy::Always;
            }
        }
        if (const auto it = data.find("iccProfilePath"); it != data.end()) {
            state.iccProfilePath = it->toString();
        }
        if (const auto it = data.find("hdrIccProfilePath"); it != data.end()) {
            state.hdrIccProfilePath = it->toString();
        }
        if (const auto it = data.find("maxPeakBrightnessOverride"); it != data.end() && it->isDouble()) {
            state.maxPeakBrightnessOverride = it->toDouble();
            if (*state.maxPeakBrightnessOverride < 50) {
                // clearly nonsense
                state.maxPeakBrightnessOverride.reset();
            }
        }
        if (const auto it = data.find("maxAverageBrightnessOverride"); it != data.end() && it->isDouble()) {
            state.maxAverageBrightnessOverride = it->toDouble();
            if (*state.maxAverageBrightnessOverride < 50) {
                // clearly nonsense
                state.maxAverageBrightnessOverride.reset();
            }
        }
        if (const auto it = data.find("minBrightnessOverride"); it != data.end() && it->isDouble()) {
            state.minBrightnessOverride = it->toDouble();
        }
        if (const auto it = data.find("sdrGamutWideness"); it != data.end() && it->isDouble()) {
            state.sdrGamutWideness = it->toDouble();
        }
        if (const auto it = data.find("colorProfileSource"); it != data.end()) {
            if (const auto source = stringToProfileSource(it->toString())) {
                state.colorProfileSource = *source;
            }
        } else {
            const bool icc = state.iccProfilePath && !state.iccProfilePath->isEmpty() && !state.highDynamicRange.value_or(false) && !state.wideColorGamut.value_or(false);
            if (icc) {
                state.colorProfileSource = BackendOutput::ColorProfileSource::ICC;
            } else {
                state.colorProfileSource = BackendOutput::ColorProfileSource::sRGB;
            }
        }
        if (const auto it = data.find("hdrColorProfileSource"); it != data.end()) {
            if (const auto source = stringToProfileSource(it->toString())) {
                state.hdrColorProfileSource = *source;
            }
        }
        if (const auto it = data.find("brightness"); it != data.end() && it->isDouble()) {
            state.brightness = std::clamp(it->toDouble(), 0.0, 1.0);
        }
        if (const auto it = data.find("allowSdrSoftwareBrightness"); it != data.end() && it->isBool()) {
            state.allowSdrSoftwareBrightness = it->toBool();
        }
        if (const auto it = data.find("colorPowerTradeoff"); it != data.end()) {
            const auto str = it->toString();
            if (str == "PreferEfficiency") {
                state.colorPowerTradeoff = BackendOutput::ColorPowerTradeoff::PreferEfficiency;
            } else if (str == "PreferAccuracy") {
                state.colorPowerTradeoff = BackendOutput::ColorPowerTradeoff::PreferAccuracy;
            }
        }
        if (const auto it = data.find("uuid"); it != data.end() && !it->toString().isEmpty()) {
            state.uuid = it->toString();
        }
        if (const auto it = data.find("detectedDdcCi"); it != data.end() && it->isBool()) {
            state.detectedDdcCi = it->toBool();
        }
        if (const auto it = data.find("allowDdcCi"); it != data.end() && it->isBool()) {
            state.allowDdcCi = it->toBool();
        }
        if (const auto it = data.find("maxBitsPerColor"); it != data.end()) {
            uint64_t bpc = it->toInteger(0);
            if (bpc >= 6 && bpc <= 16) {
                state.maxBitsPerColor = bpc;
            }
        }
        if (const auto it = data.find("edrPolicy"); it != data.end()) {
            const auto str = it->toString();
            if (str == "never") {
                state.edrPolicy = BackendOutput::EdrPolicy::Never;
            } else if (str == "always") {
                state.edrPolicy = BackendOutput::EdrPolicy::Always;
            }
        }
        if (const auto it = data.find("sharpness"); it != data.end() && it->isDouble()) {
            state.sharpness = std::clamp(it->toDouble(), 0.0, 1.0);
        }
        if (const auto it = data.find("customModes"); it != data.end() && it->isArray()) {
            const auto arr = it->toArray();
            QList<OutputModeline> modes;
            for (const auto &value : arr) {
                const QJsonObject object = value.toObject();
                if (const auto modeline = readMode(object)) {
                    modes.append(*modeline);
                } else if (const auto modeline = readLegacyCustomMode(object)) {
                    modes.append(*modeline);
                }
            }
            state.customModes = modes;
        }
        if (const auto it = data.find("automaticBrightness"); it != data.end() && it->isBool()) {
            state.automaticBrightness = it->toBool();
        }
        if (const auto it = data.find("autoBrightnessCurve"); it != data.end() && it->isArray()) {
            state.autoBrightnessCurve = AutoBrightnessCurve::fromArray(it->toArray());
        }
        if (const auto it = data.find("abmLevel"); it != data.end()) {
            const int level = it->toInt(-1);
            if (level >= 0 && level <= 4) {
                state.abmLevel = level;
            }
        }
        outputDatas.push_back(state);
    }

    const auto setups = (*setupsIt)["data"].toArray();
    for (const auto &s : setups) {
        const auto data = s.toObject();
        const auto outputs = data["outputs"].toArray();
        Setup setup;
        bool fail = false;
        for (const auto &output : outputs) {
            const auto outputData = output.toObject();
            SetupState state;
            if (const auto it = outputData.find("enabled"); it != outputData.end() && it->isBool()) {
                state.enabled = it->toBool();
            } else {
                fail = true;
                break;
            }

            if (const auto it = outputData.find("outputIndex"); it != outputData.end()) {
                const int index = it->toInt(-1);
                if (index <= -1 || size_t(index) >= outputDatas.size() || !outputDatas[index].has_value()) {
                    fail = true;
                    break;
                }
                // the outputs must be unique
                const bool unique = std::none_of(setup.outputs.begin(), setup.outputs.end(), [&index](const auto &output) {
                    return output.outputIndex == size_t(index);
                });
                if (!unique) {
                    fail = true;
                    break;
                }
                state.outputIndex = index;
            } else {
                fail = true;
                break;
            }
            if (const auto it = outputData.find("position"); it != outputData.end()) {
                const auto obj = it->toObject();
                const auto x = obj.find("x");
                const auto y = obj.find("y");
                if (x == obj.end() || !x->isDouble() || y == obj.end() || !y->isDouble()) {
                    fail = true;
                    break;
                }
                state.position = QPoint(x->toInt(0), y->toInt(0));
                if (state.position.x() > 1000000 || state.position.x() < -1000000
                    || state.position.y() > 1000000 || state.position.y() < -1000000) {
                    qCWarning(KWIN_CORE, "Found output with invalid position %d, %d", state.position.x(), state.position.y());
                    // it's best to generate this setup from scratch
                    fail = true;
                    break;
                }
            } else {
                fail = true;
                break;
            }
            if (const auto it = outputData.find("priority"); it != outputData.end()) {
                state.priority = it->toInt(-1);
                if (state.priority < 0 || state.priority > 1'000'000) {
                    fail = true;
                    break;
                }
            } else {
                fail = true;
                break;
            }
            if (const auto it = outputData.find("replicationSource"); it != outputData.end()) {
                const QString replicationSource = it->toString();
                const OutputState &sharedState = outputDatas[state.outputIndex].value();
                if (sharedState.uuid != replicationSource) {
                    state.replicationSource = replicationSource;
                }
            }
            setup.outputs.push_back(state);
        }
        if (fail || setup.outputs.empty()) {
            continue;
        }
        // one of the outputs must be enabled
        const bool noneEnabled = std::none_of(setup.outputs.begin(), setup.outputs.end(), [](const auto &output) {
            return output.enabled;
        });
        if (noneEnabled) {
            continue;
        }
        setup.lidClosed = data["lidClosed"].toBool(false);
        // there must be only one setup that refers to a given set of outputs
        const bool alreadyExists = std::any_of(m_setups.begin(), m_setups.end(), [&setup](const auto &other) {
            if (setup.lidClosed != other.lidClosed || setup.outputs.size() != other.outputs.size()) {
                return false;
            }
            return std::all_of(setup.outputs.begin(), setup.outputs.end(), [&other](const auto &output) {
                return std::any_of(other.outputs.begin(), other.outputs.end(), [&output](const auto &otherOutput) {
                    return output.outputIndex == otherOutput.outputIndex;
                });
            });
        });
        if (alreadyExists) {
            continue;
        }
        // ensure priority values are unique
        std::ranges::sort(setup.outputs, [](const SetupState &left, const SetupState &right) {
            return left.priority < right.priority;
        });
        int priority = 0;
        for (SetupState &state : setup.outputs) {
            state.priority = std::max(state.priority, priority);
            priority++;
        }
        m_setups.push_back(setup);
    }

    // repair the outputs list in case it's broken
    for (size_t i = 0; i < outputDatas.size();) {
        if (!outputDatas[i]) {
            outputDatas.erase(outputDatas.begin() + i);
            for (auto setupIt = m_setups.begin(); setupIt != m_setups.end();) {
                const bool broken = std::any_of(setupIt->outputs.begin(), setupIt->outputs.end(), [i](const auto &output) {
                    return output.outputIndex == i;
                });
                if (broken) {
                    setupIt = m_setups.erase(setupIt);
                    continue;
                }
                for (auto &output : setupIt->outputs) {
                    if (output.outputIndex > i) {
                        output.outputIndex--;
                    }
                }
                setupIt++;
            }
        } else {
            // ensure that uuids are actually unique in the config
            const int count = std::ranges::count_if(outputDatas, [i, &outputDatas](const auto &data) {
                return data.has_value() && data->uuid == outputDatas[i]->uuid;
            });
            if (count > 1) {
                // a new uuid will be generated when the data gets used
                outputDatas[i]->uuid.reset();
            }
            i++;
        }
    }

    for (const auto &o : outputDatas) {
        Q_ASSERT(o);
        m_outputs.push_back(*o);
    }
}

void OutputConfigurationStore::save()
{
    QJsonDocument document;
    QJsonArray array;
    QJsonObject outputs;
    outputs["name"] = "outputs";
    QJsonArray outputsData;
    for (const auto &output : m_outputs) {
        QJsonObject o;
        if (!output.edidIdentifier.isEmpty()) {
            o["edidIdentifier"] = output.edidIdentifier;
        }
        if (!output.edidHash.isEmpty()) {
            o["edidHash"] = output.edidHash;
        }
        if (!output.connectorName.isEmpty()) {
            o["connectorName"] = output.connectorName;
        }
        if (!output.mstPath.isEmpty()) {
            o["mstPath"] = output.mstPath;
        }
        // output.legacyMode will be replaced by output.mode when the corresponding output is connected.
        // In meanwhile, the legacyMode has to be written back to avoid data loss.
        if (output.mode) {
            o["mode"] = saveMode(*output.mode);
        } else if (output.legacyMode) {
            o["mode"] = saveLegacyMode(*output.legacyMode);
        }
        if (output.scaleSetting) {
            o["scale"] = *output.scaleSetting;
        }
        if (output.manualTransform == OutputTransform::Kind::Normal) {
            o["transform"] = "Normal";
        } else if (output.manualTransform == OutputTransform::Kind::Rotate90) {
            o["transform"] = "Rotated90";
        } else if (output.manualTransform == OutputTransform::Kind::Rotate180) {
            o["transform"] = "Rotated180";
        } else if (output.manualTransform == OutputTransform::Kind::Rotate270) {
            o["transform"] = "Rotated270";
        } else if (output.manualTransform == OutputTransform::Kind::FlipX) {
            o["transform"] = "Flipped";
        } else if (output.manualTransform == OutputTransform::Kind::FlipX90) {
            o["transform"] = "Flipped90";
        } else if (output.manualTransform == OutputTransform::Kind::FlipX180) {
            o["transform"] = "Flipped180";
        } else if (output.manualTransform == OutputTransform::Kind::FlipX270) {
            o["transform"] = "Flipped270";
        }
        if (output.overscan) {
            o["overscan"] = int(*output.overscan);
        }
        if (output.rgbRange == BackendOutput::RgbRange::Automatic) {
            o["rgbRange"] = "Automatic";
        } else if (output.rgbRange == BackendOutput::RgbRange::Limited) {
            o["rgbRange"] = "Limited";
        } else if (output.rgbRange == BackendOutput::RgbRange::Full) {
            o["rgbRange"] = "Full";
        }
        if (output.vrrPolicy == VrrPolicy::Never) {
            o["vrrPolicy"] = "Never";
        } else if (output.vrrPolicy == VrrPolicy::Automatic) {
            o["vrrPolicy"] = "Automatic";
        } else if (output.vrrPolicy == VrrPolicy::Always) {
            o["vrrPolicy"] = "Always";
        }
        if (output.highDynamicRange) {
            o["highDynamicRange"] = *output.highDynamicRange;
        }
        if (output.referenceLuminance) {
            o["sdrBrightness"] = int(*output.referenceLuminance);
        }
        if (output.wideColorGamut) {
            o["wideColorGamut"] = *output.wideColorGamut;
        }
        if (output.autoRotation) {
            switch (*output.autoRotation) {
            case BackendOutput::AutoRotationPolicy::Never:
                o["autoRotation"] = "Never";
                break;
            case BackendOutput::AutoRotationPolicy::InTabletMode:
                o["autoRotation"] = "InTabletMode";
                break;
            case BackendOutput::AutoRotationPolicy::Always:
                o["autoRotation"] = "Always";
                break;
            }
        }
        if (output.iccProfilePath) {
            o["iccProfilePath"] = *output.iccProfilePath;
        }
        if (output.hdrIccProfilePath) {
            o["hdrIccProfilePath"] = *output.hdrIccProfilePath;
        }
        if (output.maxPeakBrightnessOverride) {
            o["maxPeakBrightnessOverride"] = *output.maxPeakBrightnessOverride;
        }
        if (output.maxAverageBrightnessOverride) {
            o["maxAverageBrightnessOverride"] = *output.maxAverageBrightnessOverride;
        }
        if (output.minBrightnessOverride) {
            o["minBrightnessOverride"] = *output.minBrightnessOverride;
        }
        if (output.sdrGamutWideness) {
            o["sdrGamutWideness"] = *output.sdrGamutWideness;
        }
        if (output.colorProfileSource) {
            o["colorProfileSource"] = profileSourceToString(*output.colorProfileSource);
        }
        if (output.hdrColorProfileSource) {
            o["hdrColorProfileSource"] = profileSourceToString(*output.hdrColorProfileSource);
        }
        if (output.brightness) {
            o["brightness"] = *output.brightness;
        }
        if (output.allowSdrSoftwareBrightness) {
            o["allowSdrSoftwareBrightness"] = *output.allowSdrSoftwareBrightness;
        }
        if (output.colorPowerTradeoff) {
            switch (*output.colorPowerTradeoff) {
            case BackendOutput::ColorPowerTradeoff::PreferEfficiency:
                o["colorPowerTradeoff"] = "PreferEfficiency";
                break;
            case BackendOutput::ColorPowerTradeoff::PreferAccuracy:
                o["colorPowerTradeoff"] = "PreferAccuracy";
                break;
            }
        }
        if (output.uuid.has_value()) {
            o["uuid"] = *output.uuid;
        }
        if (output.detectedDdcCi) {
            o["detectedDdcCi"] = *output.detectedDdcCi;
        }
        if (output.allowDdcCi) {
            o["allowDdcCi"] = *output.allowDdcCi;
        }
        if (output.maxBitsPerColor.has_value()) {
            o["maxBitsPerColor"] = int(*output.maxBitsPerColor);
        }
        if (output.edrPolicy.has_value()) {
            switch (*output.edrPolicy) {
            case BackendOutput::EdrPolicy::Never:
                o["edrPolicy"] = "never";
                break;
            case BackendOutput::EdrPolicy::Always:
                o["edrPolicy"] = "always";
                break;
            }
        }
        if (output.sharpness) {
            o["sharpness"] = *output.sharpness;
        }
        if (output.customModes.has_value()) {
            QJsonArray modes;
            for (const auto &mode : *output.customModes) {
                modes.append(saveMode(mode));
            }
            if (!modes.isEmpty()) {
                o["customModes"] = modes;
            }
        }
        if (output.automaticBrightness) {
            o["automaticBrightness"] = *output.automaticBrightness;
        }
        if (output.autoBrightnessCurve) {
            o["autoBrightnessCurve"] = output.autoBrightnessCurve->toArray();
        }
        if (output.abmLevel.has_value()) {
            o["abmLevel"] = int(*output.abmLevel);
        }
        outputsData.append(o);
    }
    outputs["data"] = outputsData;
    array.append(outputs);

    QJsonObject setups;
    setups["name"] = "setups";
    QJsonArray setupData;
    for (const auto &setup : m_setups) {
        QJsonObject o;
        o["lidClosed"] = setup.lidClosed;
        QJsonArray outputs;
        for (ssize_t i = 0; i < setup.outputs.size(); i++) {
            const auto &output = setup.outputs[i];
            QJsonObject o;
            o["enabled"] = output.enabled;
            o["outputIndex"] = int(output.outputIndex);
            o["priority"] = output.priority;
            QJsonObject pos;
            pos["x"] = output.position.x();
            pos["y"] = output.position.y();
            o["position"] = pos;
            o["replicationSource"] = output.replicationSource;

            outputs.append(o);
        }
        o["outputs"] = outputs;

        setupData.append(o);
    }
    setups["data"] = setupData;
    array.append(setups);

    const QString folderPath = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation);
    if (!QDir().mkpath(folderPath)) {
        qCWarning(KWIN_OUTPUT_CONFIG, "Couldn't create config folder for %s", qPrintable(folderPath));
        return;
    }
    const QString path = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation) + "/kwinoutputconfig.json";
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        qCWarning(KWIN_OUTPUT_CONFIG, "Couldn't open output config file %s", qPrintable(path));
        return;
    }
    document.setArray(array);
    f.write(document.toJson());
    f.flush();
}

bool OutputConfigurationStore::isAutoRotateActive(const QList<BackendOutput *> &outputs, bool isTabletMode) const
{
    const auto internalIt = std::find_if(outputs.begin(), outputs.end(), [](BackendOutput *output) {
        return output->isInternal() && output->isEnabled();
    });
    if (internalIt == outputs.end()) {
        return false;
    }
    BackendOutput *internal = *internalIt;
    // if output is not on, disable auto-rotate
    if (internal->dpmsMode() != BackendOutput::DpmsMode::On) {
        return false;
    }
    switch (internal->autoRotationPolicy()) {
    case BackendOutput::AutoRotationPolicy::Never:
        return false;
    case BackendOutput::AutoRotationPolicy::InTabletMode:
        return isTabletMode;
    case BackendOutput::AutoRotationPolicy::Always:
        return true;
    }
    Q_UNREACHABLE();
}

bool OutputConfigurationStore::isAutoBrightnessActive(const QList<BackendOutput *> &outputs) const
{
    return std::ranges::any_of(outputs, [](BackendOutput *output) {
        return output->isEnabled()
            && output->automaticBrightness()
            && output->dpmsMode() == BackendOutput::DpmsMode::On;
    });
}

}
