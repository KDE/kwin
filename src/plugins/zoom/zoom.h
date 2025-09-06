/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2006 Lubos Lunak <l.lunak@kde.org>
    SPDX-FileCopyrightText: 2010 Sebastian Sauer <sebsauer@kdab.com>
    SPDX-FileCopyrightText: 2025 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "core/colorspace.h"
#include "effect/effect.h"
#include "effect/timeline.h"

#include <QAction>
#include <QTime>
#include <QTimeLine>

namespace KWin
{

class GLFramebuffer;
class GLTexture;
class GLVertexBuffer;
class GLShader;
class FocusTracker;
class TextCaretTracker;
class RenderView;
class SceneView;
class EglContext;
class ConfigurableGesture;

class ZoomEffect : public Effect
{
    Q_OBJECT
    Q_PROPERTY(qreal zoomFactor READ configuredZoomFactor)
    Q_PROPERTY(int mouseTracking READ configuredMouseTracking)
    Q_PROPERTY(int focusDelay READ configuredFocusDelay)
    Q_PROPERTY(qreal moveFactor READ configuredMoveFactor)
    Q_PROPERTY(qreal targetZoom READ targetZoom)

public:
    ZoomEffect();
    ~ZoomEffect() override;

    void reconfigure(ReconfigureFlags flags) override;
    void prePaintView(SceneView *view, OutputFrame *frame) override;
    void prePaintScreen(ScreenPrePaintData &data) override;
    bool paintScreen(const RenderTarget &renderTarget, const RenderViewport &viewport, int mask, const Region &deviceRegion, LogicalOutput *screen) override;
    void postPaintScreen() override;
    bool isActive() const override;
    int requestedEffectChainPosition() const override;

    // for properties
    qreal configuredZoomFactor() const;
    int configuredMouseTracking() const;
    int configuredFocusDelay() const;
    qreal configuredMoveFactor() const;
    qreal targetZoom() const;

private Q_SLOTS:
    void saveInitialZoom();
    void zoomIn();
    void zoomTo(double to);
    void zoomOut();
    void actualSize();
    void moveZoomLeft();
    void moveZoomRight();
    void moveZoomUp();
    void moveZoomDown();
    void timelineFrameChanged(int frame);
    void moveFocus(const QPointF &point);
    void slotMouseChanged(const QPointF &pos, const QPointF &old);
    void setTargetZoom(double value);

private:
    enum MouseTrackingType {
        MouseTrackingProportional = 0,
        MouseTrackingCentered = 1,
        MouseTrackingPush = 2,
        MouseTrackingDisabled = 3,
        MouseTrackingCenteredStrict = 4,
    };

    struct OffscreenData
    {
        ~OffscreenData();

        std::shared_ptr<EglContext> m_context;
        std::unique_ptr<GLTexture> texture;
        std::unique_ptr<GLFramebuffer> framebuffer;
        std::unique_ptr<GLShader> m_upscalerShader;
        std::unique_ptr<GLShader> m_pixelGridShader;

        RectF viewport;
        std::shared_ptr<ColorDescription> color = ColorDescription::sRGB;
        std::unique_ptr<SceneView> view;
    };

    void moveZoom(int x, int y);
    bool screenExistsAt(const QPoint &point) const;
    void realtimeZoom(double delta);
    bool updateZoomParameters(SceneView *view);

    GLShader *shaderForZoom(OffscreenData &data, double zoom);
    void trackTextCaret();
    void trackFocus();

    std::unique_ptr<QTimer> m_configurationTimer;
    double m_zoom = 1.0;
    double m_targetZoom = 1.0;
    double m_sourceZoom = 1.0;
    double m_prevZoom = 1.0;
    double m_zoomFactor = 1.25;
    MouseTrackingType m_mouseTracking = MouseTrackingProportional;
    QPoint m_cursorPoint;
    QPoint m_prevPoint;
    QTime m_lastMouseEvent;
    QTimeLine m_timeline;
    int m_xMove = 0;
    int m_yMove = 0;
    QPointF m_translation;
    double m_moveFactor = 20.0;
    AnimationClock m_clock;
    std::map<RenderView *, OffscreenData> m_offscreenData;
    RenderView *m_currentView = nullptr;
    bool m_paintingZoom = false;
    double m_pixelGridZoom;
    std::unique_ptr<QAction> m_zoomInAxisAction;
    std::unique_ptr<QAction> m_zoomOutAxisAction;
    Qt::KeyboardModifiers m_axisModifiers;
    std::unique_ptr<QAction> m_touchpadAction;
    std::unique_ptr<ConfigurableGesture> m_zoomInGesture;
    std::unique_ptr<ConfigurableGesture> m_zoomOutGesture;
    double m_lastPinchProgress = 0;
    bool m_usePatternUpscaler = true;
    bool m_zoomAllScreens = true;

    std::unique_ptr<TextCaretTracker> m_textCaretTracker;
    std::optional<QPoint> m_focusPoint = std::nullopt;
    QTime m_lastFocusEvent;
    int m_focusDelay = 350; // in milliseconds
};

} // namespace
