/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2007 Lubos Lunak <l.lunak@kde.org>
    SPDX-FileCopyrightText: 2007 Christian Nitschkowski <christian.nitschkowski@kdemail.net>
    SPDX-FileCopyrightText: 2011 Martin Gräßlin <mgraesslin@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "magnifier.h"
// KConfigSkeleton
#include "magnifierconfig.h"

#include <QAction>
#include <QTimer>

#include <KGlobalAccel>
#include <KStandardActions>

#include "configurablegesture.h"
#include "core/renderdevice.h"
#include "core/renderviewport.h"
#include "effect/effecthandler.h"
#include "opengl/eglcontext.h"
#include "opengl/glutils.h"
#include "scene/scene.h"
#include "utils/keys.h"

using namespace std::chrono_literals;

namespace KWin
{

const int FRAME_WIDTH = 5;

MagnifierEffect::Fbo::~Fbo()
{
    if (m_context) {
        std::ignore = m_context->makeCurrent();
    }
}

MagnifierEffect::MagnifierEffect()
    : m_zoom(1)
    , m_targetZoom(1)
{
    m_configurationTimer = std::make_unique<QTimer>();
    m_configurationTimer->setSingleShot(true);
    m_configurationTimer->setInterval(1s);
    connect(m_configurationTimer.get(), &QTimer::timeout, this, &MagnifierEffect::saveInitialZoom);

    MagnifierConfig::instance(effects->config());

    QAction *a;

    a = KStandardActions::zoomIn(this, &MagnifierEffect::zoomIn, this);
    KGlobalAccel::setGlobalShortcut(a, QList<QKeySequence>{{Qt::META | Qt::Key_Plus}, {Qt::META | Qt::Key_Equal}});
    QAction *zoomInAction = a;

    a = KStandardActions::zoomOut(this, &MagnifierEffect::zoomOut, this);
    KGlobalAccel::setGlobalShortcut(a, QKeySequence(Qt::META | Qt::Key_Minus));
    QAction *zoomOutAction = a;

    KGlobalAccel::setInverseShortcutActions(zoomInAction, zoomOutAction);

    a = KStandardActions::actualSize(this, &MagnifierEffect::toggle, this);
    KGlobalAccel::setGlobalShortcut(a, QKeySequence(Qt::META | Qt::Key_0));

    m_touchpadAction = std::make_unique<QAction>();
    connect(m_touchpadAction.get(), &QAction::triggered, this, [this]() {
        const double threshold = 1.15;
        if (m_targetZoom < threshold) {
            setTargetZoom(1.0); // zoomTo
        }
        m_lastPinchProgress = 0;
    });
    ConfigurableGesture *zoomInGesture = effects->registerGesture(zoomInAction);
    ConfigurableGesture *zoomOutGesture = effects->registerGesture(zoomOutAction);
    connect(zoomInGesture, &ConfigurableGesture::released, m_touchpadAction.get(), &QAction::triggered);
    connect(zoomOutGesture, &ConfigurableGesture::released, m_touchpadAction.get(), &QAction::triggered);
    connect(zoomInGesture, &ConfigurableGesture::progress, this, [this](qreal progress) {
        const qreal delta = progress - m_lastPinchProgress;
        m_lastPinchProgress = progress;
        realtimeZoom(delta);
    });
    connect(zoomOutGesture, &ConfigurableGesture::progress, this, [this](qreal progress) {
        const qreal delta = progress - m_lastPinchProgress;
        m_lastPinchProgress = progress;
        realtimeZoom(-delta);
    });

    connect(effects, &EffectsHandler::mouseChanged, this, &MagnifierEffect::slotMouseChanged);
    connect(effects, &EffectsHandler::windowAdded, this, &MagnifierEffect::slotWindowAdded);
    connect(effects, &EffectsHandler::viewRemoved, this, [this](RenderView *view) {
        m_fbos.erase(view);
    });

    const auto windows = effects->stackingOrder();
    for (EffectWindow *window : windows) {
        slotWindowAdded(window);
    }

    reconfigure(ReconfigureAll);

    const double initialZoom = MagnifierConfig::initialZoom();
    if (initialZoom > 1.0) {
        setTargetZoom(initialZoom);
    }
}

MagnifierEffect::~MagnifierEffect()
{
    // Save the zoom value.
    saveInitialZoom();
}

bool MagnifierEffect::supported()
{
    return true;
}

void MagnifierEffect::reconfigure(ReconfigureFlags)
{
    MagnifierConfig::self()->read();

    const Rect oldVisibleArea = visibleArea();

    int width, height;
    width = MagnifierConfig::width();
    height = MagnifierConfig::height();
    m_magnifierSize = QSize(width, height);
    m_zoomFactor = MagnifierConfig::zoomFactor();

    const Qt::KeyboardModifiers pointerAxisModifiers = stringToKeyboardModifiers(MagnifierConfig::pointerAxisGestureModifiers());
    if (m_axisModifiers != pointerAxisModifiers) {
        m_zoomInAxisAction.reset();
        m_zoomOutAxisAction.reset();
        m_axisModifiers = pointerAxisModifiers;

        if (pointerAxisModifiers) {
            m_zoomInAxisAction = std::make_unique<QAction>();
            connect(m_zoomInAxisAction.get(), &QAction::triggered, this, &MagnifierEffect::zoomIn);
            effects->registerAxisShortcut(pointerAxisModifiers, PointerAxisUp, m_zoomInAxisAction.get());

            m_zoomOutAxisAction = std::make_unique<QAction>();
            connect(m_zoomOutAxisAction.get(), &QAction::triggered, this, &MagnifierEffect::zoomOut);
            effects->registerAxisShortcut(pointerAxisModifiers, PointerAxisDown, m_zoomOutAxisAction.get());
        }
    }

    if (m_zoom > 1.0) {
        effects->addRepaint(oldVisibleArea.united(visibleArea()));
    }
}

void MagnifierEffect::prePaintScreen(ScreenPrePaintData &data)
{
    m_currentView = data.view;

    if (m_zoom != m_targetZoom) {
        const auto deltaTime = m_clock.tick(data.view);
        const auto duration = animationTime(500ms);

        const double diff = progressRatio(deltaTime, duration);
        if (m_targetZoom > m_zoom) {
            m_zoom = std::min(m_zoom * std::max(1 + diff, 1.2), m_targetZoom);
        } else {
            m_zoom = std::max(m_zoom * std::min(1 - diff, 0.8), m_targetZoom);
        }
    }

    if (m_zoom == 1.0) {
        // zoom ended - delete FBO and texture
        m_fbos.erase(m_currentView);
    } else {
        auto &fbo = m_fbos[m_currentView];
        if (!fbo.m_texture || fbo.m_texture->size() != m_magnifierSize) {
            if (auto texture = GLTexture::allocate(GL_RGBA16F, m_magnifierSize)) {
                texture->setWrapMode(GL_CLAMP_TO_EDGE);
                texture->setFilter(GL_LINEAR);

                if (auto f = std::make_unique<GLFramebuffer>(texture.get()); f->valid()) {
                    fbo.m_context = EglContext::currentContext()->shared_from_this();
                    fbo.m_texture = std::move(texture);
                    fbo.m_fbo = std::move(f);
                }
            }
        }
    }

    if (m_zoom == m_targetZoom) {
        m_clock.reset();
    }

    effects->prePaintScreen(data);
    if (m_zoom != 1.0) {
        data.paint += visibleArea();
    }
}

bool MagnifierEffect::paintScreen(const RenderTarget &renderTarget, const RenderViewport &viewport, int mask, const Region &deviceRegion, LogicalOutput *screen)
{
    if (!effects->paintScreen(renderTarget, viewport, mask, deviceRegion, screen)) { // paint normal screen)
        return false;
    }
    if (m_zoom == 1.0) {
        return true;
    }
    auto &fbo = m_fbos[m_currentView];
    if (!fbo.m_fbo) {
        return true;
    }
    // get the right area from the current rendered screen
    const Rect area = magnifierArea();
    const QPointF cursor = cursorPos();
    const auto scale = viewport.scale();

    RectF srcArea(cursor.x() - (double)area.width() / (m_zoom * 2),
                  cursor.y() - (double)area.height() / (m_zoom * 2),
                  (double)area.width() / m_zoom, (double)area.height() / m_zoom);
    fbo.m_fbo->blitFromRenderTarget(renderTarget, viewport, srcArea.toRect(), Rect(QPoint(), fbo.m_fbo->size()));
    // paint magnifier
    auto s = ShaderManager::instance()->pushShader(ShaderTrait::MapTexture);
    QMatrix4x4 mvp = viewport.projectionMatrix();
    mvp.translate(area.x() * scale, area.y() * scale);
    s->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, mvp);
    fbo.m_texture->render(area.size() * scale);
    ShaderManager::instance()->popShader();

    GLVertexBuffer *vbo = GLVertexBuffer::streamingBuffer();
    vbo->reset();

    RectF areaF = area.scaled(scale);
    const RectF frame = area.adjusted(-FRAME_WIDTH, -FRAME_WIDTH, FRAME_WIDTH, FRAME_WIDTH).scaled(scale);
    QList<QVector2D> verts;
    verts.reserve(4 * 6 * 2);
    // top frame
    verts.push_back(QVector2D(frame.right(), frame.top()));
    verts.push_back(QVector2D(frame.left(), frame.top()));
    verts.push_back(QVector2D(frame.left(), areaF.top()));
    verts.push_back(QVector2D(frame.left(), areaF.top()));
    verts.push_back(QVector2D(frame.right(), areaF.top()));
    verts.push_back(QVector2D(frame.right(), frame.top()));
    // left frame
    verts.push_back(QVector2D(areaF.left(), frame.top()));
    verts.push_back(QVector2D(frame.left(), frame.top()));
    verts.push_back(QVector2D(frame.left(), frame.bottom()));
    verts.push_back(QVector2D(frame.left(), frame.bottom()));
    verts.push_back(QVector2D(areaF.left(), frame.bottom()));
    verts.push_back(QVector2D(areaF.left(), frame.top()));
    // right frame
    verts.push_back(QVector2D(frame.right(), frame.top()));
    verts.push_back(QVector2D(areaF.right(), frame.top()));
    verts.push_back(QVector2D(areaF.right(), frame.bottom()));
    verts.push_back(QVector2D(areaF.right(), frame.bottom()));
    verts.push_back(QVector2D(frame.right(), frame.bottom()));
    verts.push_back(QVector2D(frame.right(), frame.top()));
    // bottom frame
    verts.push_back(QVector2D(frame.right(), areaF.bottom()));
    verts.push_back(QVector2D(frame.left(), areaF.bottom()));
    verts.push_back(QVector2D(frame.left(), frame.bottom()));
    verts.push_back(QVector2D(frame.left(), frame.bottom()));
    verts.push_back(QVector2D(frame.right(), frame.bottom()));
    verts.push_back(QVector2D(frame.right(), areaF.bottom()));
    vbo->setVertices(verts);

    ShaderBinder binder(ShaderTrait::UniformColor);
    binder.shader()->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, viewport.projectionMatrix());
    binder.shader()->setUniform(GLShader::ColorUniform::Color, QColor(0, 0, 0));
    vbo->render(GL_TRIANGLES);
    return true;
}

void MagnifierEffect::postPaintScreen()
{
    if (m_zoom != m_targetZoom) {
        effects->addRepaint(visibleArea());
    }
    effects->postPaintScreen();
}

Rect MagnifierEffect::magnifierArea(QPointF pos) const
{
    return Rect(pos.x() - m_magnifierSize.width() / 2, pos.y() - m_magnifierSize.height() / 2,
                m_magnifierSize.width(), m_magnifierSize.height());
}

Rect MagnifierEffect::visibleArea(QPointF pos) const
{
    return magnifierArea(pos).adjusted(-FRAME_WIDTH, -FRAME_WIDTH, FRAME_WIDTH, FRAME_WIDTH);
}

void MagnifierEffect::zoomIn()
{
    setTargetZoom(m_targetZoom * m_zoomFactor);
}

void MagnifierEffect::zoomOut()
{
    setTargetZoom(m_targetZoom / m_zoomFactor);
}

void MagnifierEffect::toggle()
{
    if (m_zoom == 1.0) {
        if (m_targetZoom == 1.0) {
            setTargetZoom(2.0);
        }
    } else {
        setTargetZoom(1.0);
    }
}

void MagnifierEffect::slotMouseChanged(const QPointF &pos, const QPointF &old,
                                       Qt::MouseButtons, Qt::MouseButtons, Qt::KeyboardModifiers, Qt::KeyboardModifiers)
{
    if (pos != old && m_zoom != 1) {
        // need full repaint as we might lose some change events on fast mouse movements
        // see Bug 187658
        effects->addRepaintFull();
    }
}

void MagnifierEffect::slotWindowAdded(EffectWindow *w)
{
    connect(w, &EffectWindow::windowDamaged, this, &MagnifierEffect::slotWindowDamaged);
}

void MagnifierEffect::slotWindowDamaged()
{
    if (isActive()) {
        effects->addRepaint(magnifierArea());
    }
}

bool MagnifierEffect::isActive() const
{
    return m_zoom != 1.0 || m_zoom != m_targetZoom;
}

QSize MagnifierEffect::magnifierSize() const
{
    return m_magnifierSize;
}

qreal MagnifierEffect::targetZoom() const
{
    return m_targetZoom;
}

void MagnifierEffect::saveInitialZoom()
{
    MagnifierConfig::setInitialZoom(m_targetZoom);
    MagnifierConfig::self()->save();
}

void MagnifierEffect::setTargetZoom(double zoomFactor)
{
    const double effectiveTargetZoom = std::clamp(zoomFactor, 1.0, 100.0);
    if (m_targetZoom == effectiveTargetZoom) {
        return;
    }

    m_targetZoom = effectiveTargetZoom;
    effects->addRepaint(visibleArea());
    m_configurationTimer->start();
}

void MagnifierEffect::realtimeZoom(double delta)
{
    // for the change speed to feel roughly linear,
    // we have to increase the delta at higher zoom levels
    delta *= m_targetZoom / 2;
    setTargetZoom(m_targetZoom + delta);
    // skip the animation, we want this to be real time
    m_zoom = m_targetZoom;
}

} // namespace

#include "moc_magnifier.cpp"
