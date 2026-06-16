/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2015 Martin Gräßlin <mgraesslin@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once

#include "core/backendoutput.h"
#include "core/output.h"
#include "core/outputbackend.h"
#include "utils/filedescriptor.h"

namespace KWin
{

class VirtualBackend;
class VirtualOutput;
class RenderDevice;

class KWIN_EXPORT VirtualBackend : public OutputBackend
{
    Q_OBJECT

public:
    VirtualBackend(QObject *parent = nullptr);
    ~VirtualBackend() override;

    bool initialize() override;

    struct OutputParams
    {
        QString name;
        QString description;
        QSize size;
        qreal scale = 1.0;
        bool allowDisabling = true;
    };
    BackendOutput *createVirtualOutput(const OutputParams &params);
    void removeVirtualOutput(BackendOutput *output);

    struct OutputInfo
    {
        QSize size;
        double scale = 1;
        bool internal = false;
        QSize physicalSizeInMM;
        BackendOutput::Capabilities capabilities = BackendOutput::Capability::CustomModes | BackendOutput::Capability::Disable;
        QList<OutputModeline> modes;
        OutputTransform panelOrientation = OutputTransform::Kind::Normal;
        QByteArray edid;
        std::optional<QByteArray> edidIdentifierOverride;
        std::optional<QString> connectorName;
        std::optional<QByteArray> mstPath;
    };
    BackendOutput *addOutput(const OutputInfo &info);
    void setVirtualOutputs(const QList<OutputInfo> &infos);

    QList<BackendOutput *> outputs() const override;

    void createOutputLayers(RenderBackend *renderBackend) override;
    void destroyOutputLayers() override;

    /**
     * The function passed in will be called before output changes are applied,
     * and any result other than "None" will prevent the config from being applied.
     * This should only be used by autotests.
     */
    void setOutputChangeCheck(const std::function<std::expected<void, OutputError>(const OutputConfiguration &config)> &check);
    std::expected<void, OutputError> testOutputChanges(const OutputConfiguration &config) override;

Q_SIGNALS:
    void virtualOutputsSet(bool countChanged);

private:
    VirtualOutput *createOutput(const OutputInfo &info);
    void removeOutput(VirtualOutput *output);

    QList<VirtualOutput *> m_outputs;
    std::function<std::expected<void, OutputError>(const OutputConfiguration &config)> m_outputChangeCheck;
};

} // namespace KWin
