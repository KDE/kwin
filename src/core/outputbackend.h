/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2015 Martin Gräßlin <mgraesslin@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "effect/globals.h"
#include <epoxy/egl.h>
#include <kwin_export.h>

#include <QObject>

#include <expected>
#include <memory>
#include <optional>

namespace KWin
{

class LogicalOutput;
class InputBackend;
class EglBackend;
class OutputConfiguration;
class EglDisplay;
class Session;
class BackendOutput;
class EglContext;
class RenderDevice;
class RenderBackend;
class OutputLayer;

class KWIN_EXPORT OutputBackend : public QObject
{
    Q_OBJECT

public:
    ~OutputBackend() override;

    virtual bool initialize() = 0;
    virtual std::unique_ptr<InputBackend> createInputBackend();

    virtual QList<BackendOutput *> outputs() const = 0;
    BackendOutput *findOutput(const QString &name) const;

    /**
     * A string of information to include in kwin debug output
     * It should not be translated.
     *
     * The base implementation prints the name.
     * @since 5.12
     */
    virtual QString supportInformation() const;

    /**
     * After this function is called, the changes must either be applied, or reverted.
     */
    virtual std::expected<void, OutputError> testOutputChanges(const OutputConfiguration &config);
    /**
     * Applies the output changes. NOTE that the changes must be tested first!
     */
    virtual void applyOutputChanges(const OutputConfiguration &config);
    /**
     * Reverts tested output changes
     */
    virtual void revertOutputChanges();

    virtual Session *session() const;

    virtual void createOutputLayers(RenderBackend *renderBackend) = 0;
    virtual void destroyOutputLayers() = 0;

    RenderBackend *renderBackend() const;

Q_SIGNALS:
    void outputsQueried();
    /**
     * This signal is emitted when an output has been connected. The @a output is not ready
     * for compositing yet.
     */
    void outputAdded(KWin::BackendOutput *output);
    /**
     * This signal is emitted when an output has been disconnected.
     */
    void outputRemoved(KWin::BackendOutput *output);

protected:
    explicit OutputBackend(QObject *parent = nullptr);

    RenderBackend *m_renderBackend = nullptr;
    EglContext *m_globalShareContext = nullptr;
};

} // namespace KWin
