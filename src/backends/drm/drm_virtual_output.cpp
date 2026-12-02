/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2018 Roman Gilg <subdiff@gmail.com>
    SPDX-FileCopyrightText: 2021 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "drm_virtual_output.h"

#include "core/outputconfiguration.h"
#include "core/renderbackend.h"
#include "drm_backend.h"
#include "drm_gpu.h"
#include "drm_layer.h"
#include "drm_virtual_layer.h"
#include "utils/vsyncsource.h"

namespace KWin
{

DrmVirtualOutput::DrmVirtualOutput(DrmBackend *backend, const QString &name, const QString &description, const QSize &size, qreal scale, Capabilities capabilities)
    : m_backend(backend)
    , m_vsyncMonitor(std::make_unique<VsyncSource>())
{
    connect(m_vsyncMonitor.get(), &VsyncSource::vblankOccurred, this, &DrmVirtualOutput::vblank);

    auto mode = std::make_shared<OutputMode>(OutputModeline(size, 60000, OutputModeline::Flag::Preferred));
    m_renderLoop->setRefreshRate(mode->refreshRate());

    setInformation(Information{
        .name = QStringLiteral("Virtual-") + name,
        .model = description,
        .physicalSize = size,
        .capabilities = capabilities,
    });

    setState(State{
        .scale = scale,
        .modes = {mode},
        .currentMode = mode,
    });

    recreateLayer();
}

DrmVirtualOutput::~DrmVirtualOutput()
{
}

std::expected<void, OutputError> DrmVirtualOutput::testPresentation(const std::shared_ptr<OutputFrame> &frame)
{
    return {};
}

std::expected<void, OutputError> DrmVirtualOutput::present(const QList<OutputLayer *> &layersToUpdate, const std::shared_ptr<OutputFrame> &frame)
{
    m_frame = frame;
    if (m_frame) {
        m_vsyncMonitor->arm(m_frame->targetPageflipTime().time_since_epoch());
    }
    return {};
}

void DrmVirtualOutput::vblank(std::chrono::nanoseconds timestamp)
{
    if (m_frame) {
        m_frame->presented(timestamp, PresentationMode::VSync);
        m_frame.reset();
    }
}

VirtualDrmLayer *DrmVirtualOutput::primaryLayer() const
{
    return m_layer.get();
}

void DrmVirtualOutput::recreateLayer()
{
    m_layer = std::make_unique<VirtualDrmLayer>(m_backend->renderBackend(), this);
}

void DrmVirtualOutput::releaseLayer()
{
    m_layer.reset();
}

void DrmVirtualOutput::applyChanges(const OutputConfiguration &config)
{
    auto props = config.constChangeSet(this);
    if (!props) {
        return;
    }
    Q_EMIT aboutToChange(props.get());

    State next = m_state;
    next.enabled = props->enabled.value_or(m_state.enabled);
    next.enableSetting = props->enableSetting.value_or(m_state.enableSetting);
    next.transform = props->transform.value_or(m_state.transform);
    next.position = props->pos.value_or(m_state.position);
    next.scale = props->scale.value_or(m_state.scale);
    next.scaleSetting = props->scaleSetting.value_or(m_state.scaleSetting);
    next.uuid = props->uuid.value_or(m_state.uuid);
    next.replicationSource = props->replicationSource.value_or(m_state.replicationSource);
    next.priority = props->priority.value_or(m_state.priority);
    next.deviceOffset = props->deviceOffset.value_or(m_state.deviceOffset);
    if (props->customModes.has_value()) {
        next.customModes = *props->customModes | std::views::transform([](const OutputModeline &modeline) {
            return modeline.withFlags(OutputModeline::Flag::Generated | OutputModeline::Flag::Custom);
        }) | std::ranges::to<QList>();

        QList<std::shared_ptr<OutputMode>> newModes;
        for (const auto &mode : next.modes) {
            if (mode->flags() & OutputModeline::Flag::Custom) {
                continue;
            }
            newModes.push_back(mode);
        }
        for (const auto &modeline : next.customModes) {
            if (auto mode = modeline.match(next.modes)) {
                newModes.push_back(mode);
            } else {
                newModes.push_back(std::make_shared<OutputMode>(modeline));
            }
        }
        next.modes = newModes;
    }

    next.desiredMode = props->desiredMode.value_or(m_state.desiredMode);
    if (props->currentMode) {
        next.currentMode = props->currentMode->match(next.modes);
    }

    if (!next.currentMode) {
        next.currentMode = next.modes.front();
    } else if (!next.modes.contains(next.currentMode)) {
        next.modes.push_front(next.currentMode);
        next.currentMode->setRemoved();
    }

    setState(next);
    m_renderLoop->setRefreshRate(next.currentMode->refreshRate());
    m_vsyncMonitor->setRefreshRate(next.currentMode->refreshRate());

    Q_EMIT changed();
}

bool DrmVirtualOutput::canResize() const
{
    return true;
}

void DrmVirtualOutput::resize(const QSize &size, std::optional<qreal> scale)
{
    auto mode = std::make_shared<OutputMode>(OutputModeline(size, 60000, OutputModeline::Flag::Preferred));
    auto next = m_state;
    next.modes = {mode};
    next.currentMode = mode;
    if (scale) {
        next.scale = *scale;
        next.scaleSetting = *scale;
        if (!(m_information.capabilities & Capability::ExternallyManagedScale)) {
            auto info = m_information;
            info.capabilities |= Capability::ExternallyManagedScale;
            setInformation(info);
        }
    }
    setState(next);
    Q_EMIT m_backend->outputsQueried();
}

QList<OutputLayer *> DrmVirtualOutput::compatibleOutputLayers() const
{
    return {m_layer.get()};
}

}

#include "moc_drm_virtual_output.cpp"
