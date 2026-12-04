/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2011 Arthur Arlt <a.arlt@stud.uni-heidelberg.de>
    SPDX-FileCopyrightText: 2012 Martin Gräßlin <mgraesslin@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once

#include "core/backendoutput.h"
#include "core/outputlayer.h"
#include "core/region.h"
#include "effect/globals.h"
#include "kwin_export.h"

#include <QHash>
#include <QObject>

#include <memory>

namespace KWin
{

class ColorDescription;
class GLTexture;
class LogicalOutput;
class RenderBackend;
class OutputLayer;
class RenderLoop;
class RenderTarget;
class WorkspaceScene;
class Window;
class OutputFrame;
class SceneView;
class ItemView;
class RenderLoopDrivenQAnimationDriver;
class RenderView;
class Item;
class RenderDevice;

class KWIN_EXPORT Compositor : public QObject
{
    Q_OBJECT

public:
    static Compositor *create(QObject *parent = nullptr);

    enum class State {
        On = 0,
        Off,
        Starting,
        Stopping,
    };

    ~Compositor() override;
    static Compositor *self();

    void start();
    void stop();

    /**
     * Re-initializes the Compositor completely.
     * Connected to the D-Bus signal org.kde.KWin /KWin reinitCompositing
     */
    void reinitialize();

    /**
     * Whether the Compositor is active. That is a Scene is present and the Compositor is
     * not shutting down itself.
     */
    bool isActive();

    RenderBackend *backend() const;
    RenderDevice *primaryDevice() const;
    SceneView *sceneView(BackendOutput *output) const;

    void createRenderer();

Q_SIGNALS:
    void compositingToggled(bool active);
    void aboutToDestroy();
    void aboutToToggleCompositing();
    void aboutToStop();
    void primaryGpuChanged();

protected:
    explicit Compositor(QObject *parent = nullptr);

    static Compositor *s_compositor;

protected Q_SLOTS:
    void composite(KWin::RenderLoop *renderLoop);

private Q_SLOTS:
    void handleFrameRequested(KWin::RenderLoop *renderLoop);
    void gpuResetDetected();

protected:
    BackendOutput *findOutput(RenderLoop *loop) const;

    bool attemptOpenGLCompositing();
    void handleOutputsChanged();
    void addOutput(LogicalOutput *logicalOutput, BackendOutput *backendOutput);
    void removeOutput(BackendOutput *output);
    void assignOutputLayers(LogicalOutput *logicalOutput, BackendOutput *backendOutput);
    void updateDpmsState();

    struct OutputState
    {
        std::unique_ptr<RenderLoop> loop;
        std::unique_ptr<SceneView> sceneView;
        std::unordered_map<OutputLayer *, std::unique_ptr<ItemView>> overlayViews;
        std::unordered_map<OutputLayer *, std::unique_ptr<QTimer>> overlayTimers;
        bool brokenCursor = false;
        bool dpmsOff = false;
    };

    struct LayerData
    {
        RenderView *view;
        bool directScanout = false;
        bool directScanoutOnly = false;
        bool highPriority = false;
        uint32_t requiredAlphaBits;
        std::optional<OutputLayerBeginFrameInfo> beginInfo;
    };
    std::pair<QList<Compositor::LayerData>, std::expected<void, OutputError>> setupLayers(OutputState &state,
                                                                                          LogicalOutput *logicalOutput,
                                                                                          BackendOutput *backendOutput,
                                                                                          const QList<OutputLayer *> &outputLayers,
                                                                                          const std::unordered_map<OutputLayer *, Item *> &assignments,
                                                                                          const std::shared_ptr<OutputFrame> &frame,
                                                                                          std::unordered_set<OutputLayer *> &toUpdate);

    State m_state = State::Off;
    std::unique_ptr<RenderBackend> m_backend;
    std::unordered_map<BackendOutput *, OutputState> m_outputs;
    std::optional<bool> m_allowOverlaysEnv;
    RenderLoopDrivenQAnimationDriver *m_renderLoopDrivenAnimationDriver;
    RenderDevice *m_primaryDevice = nullptr;

    std::unique_ptr<QTimer> m_resetTimer;
};

} // namespace KWin
