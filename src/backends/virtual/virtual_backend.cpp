/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2015 Martin Gräßlin <mgraesslin@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "virtual_backend.h"

#include "core/outputconfiguration.h"
#include "virtual_layer.h"
#include "virtual_output.h"

#include <fcntl.h>
#include <gbm.h>
#include <ranges>
#include <xf86drm.h>

namespace KWin
{

VirtualBackend::VirtualBackend(QObject *parent)
    : OutputBackend(parent)
{
}

VirtualBackend::~VirtualBackend()
{
    for (BackendOutput *output : m_outputs) {
        output->unref();
    }
}

bool VirtualBackend::initialize()
{
    return true;
}

BackendOutput *VirtualBackend::createVirtualOutput(const VirtualOutputParams &params)
{
    OutputInfo info{
        .size = params.size,
        .scale = params.scale,
        .capabilities = BackendOutput::Capability::CustomModes,
        .connectorName = QStringLiteral("Virtual-") + params.name,
    };
    if (params.allowDisabling) {
        info.capabilities |= BackendOutput::Capability::Disable;
    }
    return addOutput(info);
}

void VirtualBackend::removeVirtualOutput(BackendOutput *output)
{
    if (auto virtualOutput = qobject_cast<VirtualOutput *>(output)) {
        removeOutput(virtualOutput);
    }
}

QList<BackendOutput *> VirtualBackend::outputs() const
{
    return m_outputs | std::ranges::to<QList<BackendOutput *>>();
}

VirtualOutput *VirtualBackend::createOutput(const OutputInfo &info)
{
    VirtualOutput *output = new VirtualOutput(this, info.internal, info.physicalSizeInMM, info.panelOrientation, info.edid, info.edidIdentifierOverride, info.connectorName, info.mstPath, info.capabilities);
    output->init(info.size * info.scale, info.scale, info.modes);
    if (m_renderBackend) {
        output->setOutputLayer(std::make_unique<VirtualLayer>(output, m_renderBackend));
    }
    m_outputs.append(output);
    Q_EMIT outputAdded(output);
    return output;
}

BackendOutput *VirtualBackend::addOutput(const OutputInfo &info)
{
    VirtualOutput *output = createOutput(info);
    Q_EMIT outputsQueried();
    return output;
}

void VirtualBackend::removeOutput(VirtualOutput *output)
{
    if (m_outputs.removeOne(output)) {
        Q_EMIT outputRemoved(output);
        Q_EMIT outputsQueried();
        output->unref();
    }
}

void VirtualBackend::setVirtualOutputs(const QList<OutputInfo> &infos)
{
    const QList<VirtualOutput *> removed = m_outputs;

    for (const auto &info : infos) {
        createOutput(info);
    }

    for (VirtualOutput *output : removed) {
        m_outputs.removeOne(output);
        Q_EMIT outputRemoved(output);
        output->unref();
    }

    Q_EMIT outputsQueried();
}

void VirtualBackend::createOutputLayers(RenderBackend *renderBackend)
{
    m_renderBackend = renderBackend;
    for (VirtualOutput *output : m_outputs) {
        output->setOutputLayer(std::make_unique<VirtualLayer>(output, renderBackend));
    }
}

void VirtualBackend::destroyOutputLayers()
{
    m_renderBackend = nullptr;
    for (VirtualOutput *output : m_outputs) {
        output->setOutputLayer(nullptr);
    }
}

void VirtualBackend::setOutputChangeCheck(const std::function<std::expected<void, OutputError>(const OutputConfiguration &config)> &check)
{
    m_outputChangeCheck = check;
}

std::expected<void, OutputError> VirtualBackend::applyOutputChanges(const OutputConfiguration &config)
{
    if (m_outputChangeCheck) {
        auto err = m_outputChangeCheck(config);
        if (!err.has_value()) {
            if (config.forceApply) {
                std::ignore = OutputBackend::applyOutputChanges(config);
            }
            return err;
        }
    }
    return OutputBackend::applyOutputChanges(config);
}

} // namespace KWin

#include "moc_virtual_backend.cpp"
