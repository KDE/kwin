/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2015 Martin Gräßlin <mgraesslin@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "outputbackend.h"

#include "inputbackend.h"
#include "opengl/eglbackend.h"
#include "opengl/egldisplay.h"
#include "output.h"
#include "outputconfiguration.h"

namespace KWin
{

OutputBackend::OutputBackend(QObject *parent)
    : QObject(parent)
{
}

OutputBackend::~OutputBackend()
{
}

std::unique_ptr<InputBackend> OutputBackend::createInputBackend()
{
    return nullptr;
}

std::expected<void, OutputError> OutputBackend::testOutputChanges(const OutputConfiguration &config)
{
    return {};
}

void OutputBackend::applyOutputChanges(const OutputConfiguration &config)
{
    const auto availableOutputs = outputs();
    for (BackendOutput *output : availableOutputs) {
        output->applyChanges(config);
    }
}

void OutputBackend::revertOutputChanges()
{
}

BackendOutput *OutputBackend::findOutput(const QString &name) const
{
    const auto candidates = outputs();
    for (BackendOutput *candidate : candidates) {
        if (candidate->name() == name) {
            return candidate;
        }
    }
    return nullptr;
}

QString OutputBackend::supportInformation() const
{
    return QStringLiteral("Name: %1\n").arg(metaObject()->className());
}

Session *OutputBackend::session() const
{
    return nullptr;
}

RenderBackend *OutputBackend::renderBackend() const
{
    return m_renderBackend;
}

} // namespace KWin

#include "moc_outputbackend.cpp"
