/*
    SPDX-FileCopyrightText: 2011 Martin Gräßlin <mgraesslin@kde.org>
    SPDX-FileCopyrightText: 2020 David Edmundson <davidedmundson@kde.org>
    SPDX-FileCopyrightText: 2021 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "windowthumbnailitem.h"
#include "compositor.h"
#include "core/renderbackend.h"
#include "core/renderdevice.h"
#include "core/rendertarget.h"
#include "core/renderviewport.h"
#include "core/syncobjtimeline.h"
#include "effect/effect.h"
#include "opengl/eglcontext.h"
#include "opengl/egldisplay.h"
#include "opengl/eglnativefence.h"
#include "opengl/gltexture.h"
#include "scene/itemrenderer.h"
#include "scene/windowitem.h"
#include "scene/workspacescene.h"
#include "scripting_logging.h"
#include "swapchain.h"
#include "window.h"
#include "workspace.h"

#include <QOpenGLContext>
#include <QQuickWindow>
#include <QRunnable>
#include <QSGImageNode>
#include <QSGTextureProvider>

namespace KWin
{

static bool useGlThumbnails()
{
    static bool qtQuickIsSoftware = QStringList({QStringLiteral("software"), QStringLiteral("softwarecontext")}).contains(QQuickWindow::sceneGraphBackend());
    return !qtQuickIsSoftware;
}

WindowThumbnailSource::WindowThumbnailSource(RenderDevice *device, QQuickWindow *view, Window *handle)
    : m_view(view)
    , m_handle(handle)
    , m_renderDevice(device)
{
    connect(handle, &Window::frameGeometryChanged, this, [this]() {
        m_dirty = true;
        Q_EMIT changed();
    });
    connect(handle, &Window::damaged, this, [this]() {
        m_dirty = true;
        Q_EMIT changed();
    });

    connect(kwinApp()->scene(), &WorkspaceScene::preFrameRender, this, &WindowThumbnailSource::update);

    m_handle->refOffscreenRendering();
}

WindowThumbnailSource::~WindowThumbnailSource()
{
    if (m_handle) {
        m_handle->unrefOffscreenRendering();
    }
}

std::shared_ptr<WindowThumbnailSource> WindowThumbnailSource::getOrCreate(QQuickWindow *window, Window *handle)
{
    using WindowThumbnailSourceKey = std::pair<QQuickWindow *, Window *>;
    const WindowThumbnailSourceKey key{window, handle};

    static std::map<WindowThumbnailSourceKey, std::weak_ptr<WindowThumbnailSource>> sources;
    auto &source = sources[key];
    if (!source.expired()) {
        return source.lock();
    }

    auto s = std::make_shared<WindowThumbnailSource>(Compositor::self()->primaryDevice(), window, handle);
    source = s;

    QObject::connect(handle, &Window::destroyed, handle, [key]() {
        sources.erase(key);
    });
    QObject::connect(window, &QQuickWindow::destroyed, handle, [key]() {
        sources.erase(key);
    });
    return s;
}

std::optional<WindowThumbnailSource::Frame> WindowThumbnailSource::acquire()
{
    if (!m_slot) {
        return std::nullopt;
    }
    return Frame{
        .buffer = m_slot->buffer(),
        .fence = std::move(m_fence),
        .release = m_slot->releasePoint(),
    };
}

void WindowThumbnailSource::update()
{
    if (!m_dirty || !m_handle) {
        return;
    }
    Q_ASSERT(m_view);

    const RectF geometry = m_handle->visibleGeometry();
    const qreal devicePixelRatio = m_view->devicePixelRatio();
    const QSize textureSize = geometry.toAlignedRect().size() * devicePixelRatio;

    if (!m_swapchain || m_swapchain->size() != textureSize) {
        const auto openglMods = m_renderDevice->eglDisplay()->nonExternalOnlySupportedDrmFormats().value(DRM_FORMAT_ARGB8888);
        const auto renderMods = Compositor::self()->backend()->supportedFormats(m_renderDevice).value(DRM_FORMAT_ARGB8888);
        const GraphicsBufferOptions options{
            .size = textureSize,
            .format = DRM_FORMAT_ARGB8888,
            .modifiers = openglMods.intersected(renderMods),
            .software = false,
            .scanout = false,
            .render = true,
        };
        m_swapchain = Swapchain::create(m_renderDevice->allocator(), options);
    }

    auto slot = m_swapchain->acquire();
    if (!slot) {
        return;
    }
    m_slot = std::move(slot);

    const int mask = Scene::PAINT_WINDOW_TRANSFORMED;
    ItemRenderer *renderer = kwinApp()->scene()->renderer(m_renderDevice);

    OutputLayerBeginFrameInfo beginInfo{
        .renderTarget = RenderTarget{m_slot->buffer(), OutputTransform::Normal},
        .repaint = Region::infinite(),
    };
    const auto newRenderInfo = renderer->beginFrame(beginInfo, nullptr, nullptr);
    if (!newRenderInfo) {
        return;
    }
    RenderViewport offscreenViewport(geometry, devicePixelRatio, newRenderInfo->renderTarget, QPoint());
    renderer->renderBackground(newRenderInfo->renderTarget, offscreenViewport, newRenderInfo->renderTarget.transformedRect());
    if (!renderer->renderItem(newRenderInfo->renderTarget, offscreenViewport, m_handle->windowItem(), mask, Region::infinite(), WindowPaintData{}, {}, {})) {
        return;
    }
    m_fence = renderer->endFrame(Region::infinite(), nullptr, nullptr);
    m_dirty = false;

    Q_EMIT changed();
}

class ThumbnailTextureProvider : public QSGTextureProvider
{
public:
    explicit ThumbnailTextureProvider(QQuickWindow *window);

    QSGTexture *texture() const override;
    void setTexture(GLTexture *nativeTexture, const std::shared_ptr<SyncReleasePoint> &release, const FileDescriptor &previousRelease);
    void setTexture(QSGTexture *texture);

private:
    QQuickWindow *m_window;
    std::unique_ptr<QSGTexture> m_texture;
    std::shared_ptr<SyncReleasePoint> m_release;
};

ThumbnailTextureProvider::ThumbnailTextureProvider(QQuickWindow *window)
    : m_window(window)
{
}

QSGTexture *ThumbnailTextureProvider::texture() const
{
    return m_texture.get();
}

void ThumbnailTextureProvider::setTexture(GLTexture *nativeTexture, const std::shared_ptr<SyncReleasePoint> &release, const FileDescriptor &previousRelease)
{
    if (m_release) {
        m_release->addReleaseFence(previousRelease);
    }
    if (m_release != release) {
        m_release = release;
        const GLuint textureId = nativeTexture->texture();
        m_texture.reset(QNativeInterface::QSGOpenGLTexture::fromNative(textureId, m_window,
                                                                       nativeTexture->size(),
                                                                       QQuickWindow::TextureHasAlphaChannel));
        m_texture->setFiltering(QSGTexture::Linear);
        m_texture->setHorizontalWrapMode(QSGTexture::ClampToEdge);
        m_texture->setVerticalWrapMode(QSGTexture::ClampToEdge);
    }

    // The textureChanged signal must be emitted also if only texture data changes.
    Q_EMIT textureChanged();
}

void ThumbnailTextureProvider::setTexture(QSGTexture *texture)
{
    m_release.reset();
    m_texture.reset(texture);
    Q_EMIT textureChanged();
}

class ThumbnailTextureProviderCleanupJob : public QRunnable
{
public:
    explicit ThumbnailTextureProviderCleanupJob(ThumbnailTextureProvider *provider)
        : m_provider(provider)
    {
    }

    void run() override
    {
        m_provider.reset();
    }

private:
    std::unique_ptr<ThumbnailTextureProvider> m_provider;
};

WindowThumbnailItem::WindowThumbnailItem(QQuickItem *parent)
    : QQuickItem(parent)
{
    setFlag(ItemHasContents);

    // NOTE this can't use the normal GPU reset handling of Qt,
    // since the source uses KWin's OpenGL context.
    connect(Compositor::self(), &Compositor::aboutToStop, this, &WindowThumbnailItem::releaseOpenGlResources);
    connect(Compositor::self(), &Compositor::compositingToggled, this, [this](bool active) {
        if (active) {
            updateSource();
        }
    });
}

WindowThumbnailItem::~WindowThumbnailItem()
{
    if (m_provider) {
        m_provider->setTexture(nullptr);
        if (window()) {
            window()->scheduleRenderJob(new ThumbnailTextureProviderCleanupJob(m_provider),
                                        QQuickWindow::AfterSynchronizingStage);
        } else {
            qCCritical(KWIN_SCRIPTING) << "Can't destroy thumbnail texture provider because window is null";
        }
    }
}

void WindowThumbnailItem::releaseResources()
{
    if (m_provider) {
        m_provider->setTexture(nullptr);
        window()->scheduleRenderJob(new ThumbnailTextureProviderCleanupJob(m_provider),
                                    QQuickWindow::AfterSynchronizingStage);
        m_provider = nullptr;
    }
}

void WindowThumbnailItem::invalidateSceneGraph()
{
    delete m_provider;
    m_provider = nullptr;
    m_source.reset();
}

void WindowThumbnailItem::itemChange(QQuickItem::ItemChange change, const QQuickItem::ItemChangeData &value)
{
    if (change == QQuickItem::ItemSceneChange) {
        updateSource();
    }
    QQuickItem::itemChange(change, value);
}

bool WindowThumbnailItem::isTextureProvider() const
{
    return true;
}

QSGTextureProvider *WindowThumbnailItem::textureProvider() const
{
    if (QQuickItem::isTextureProvider()) {
        return QQuickItem::textureProvider();
    }
    if (!m_provider) {
        m_provider = new ThumbnailTextureProvider(window());
    }
    return m_provider;
}

void WindowThumbnailItem::releaseOpenGlResources()
{
    m_source.reset();
    if (m_provider) {
        m_provider->setTexture(nullptr);
    }
}

void WindowThumbnailItem::updateSource()
{
    if (useGlThumbnails() && window() && m_client && m_active) {
        m_source = WindowThumbnailSource::getOrCreate(window(), m_client);
        connect(m_source.get(), &WindowThumbnailSource::changed, this, &WindowThumbnailItem::update);
    } else {
        if (m_provider) {
            m_provider->setTexture(nullptr);
        }
        m_source.reset();
    }
}

QSGNode *WindowThumbnailItem::updatePaintNode(QSGNode *oldNode, QQuickItem::UpdatePaintNodeData *)
{
    if (!m_source) {
        delete oldNode;
        return nullptr;
    }

    auto opt = m_source->acquire();
    if (!opt) {
        return oldNode;
    }
    auto &[buffer, fence, release] = *opt;

    // Wait for rendering commands to the offscreen texture complete if there are any.
    if (fence.isValid()) {
        if (!EGLNativeFence::importFence(EglContext::currentContext()->displayObject(), std::move(fence))) {
            return oldNode;
        }
    }

    auto texture = EglContext::currentContext()->importDmaBufAsTexture(buffer.get());
    if (!texture) {
        delete oldNode;
        return nullptr;
    }

    FileDescriptor sync;
    if (!m_provider) {
        m_provider = new ThumbnailTextureProvider(window());
    } else {
        EGLNativeFence releaseFence(EglContext::currentContext()->displayObject());
        sync = releaseFence.takeFileDescriptor();
    }
    m_provider->setTexture(texture, release, sync);

    QSGImageNode *node = static_cast<QSGImageNode *>(oldNode);
    if (!node) {
        node = window()->createImageNode();
        node->setFiltering(QSGTexture::Linear);
    }
    node->setTexture(m_provider->texture());
    node->setTextureCoordinatesTransform(QSGImageNode::NoTransform);
    node->setRect(paintedRect());

    return node;
}

QUuid WindowThumbnailItem::wId() const
{
    return m_wId;
}

void WindowThumbnailItem::setWId(const QUuid &wId)
{
    if (m_wId == wId) {
        return;
    }
    m_wId = wId;
    if (!m_wId.isNull()) {
        setClient(workspace()->findWindow(wId));
    } else if (m_client) {
        m_client = nullptr;
        updateSource();
        updateImplicitSize();
        Q_EMIT clientChanged();
    }

    Q_EMIT wIdChanged();
}

Window *WindowThumbnailItem::client() const
{
    return m_client;
}

void WindowThumbnailItem::setClient(Window *client)
{
    if (m_client == client) {
        return;
    }
    if (m_client) {
        disconnect(m_client, &Window::frameGeometryChanged,
                   this, &WindowThumbnailItem::updateImplicitSize);
    }
    m_client = client;
    if (m_client) {
        connect(m_client, &Window::frameGeometryChanged,
                this, &WindowThumbnailItem::updateImplicitSize);
        setWId(m_client->internalId());
    } else {
        setWId(QUuid());
    }
    updateSource();
    updateImplicitSize();
    Q_EMIT clientChanged();
}

bool WindowThumbnailItem::isActive() const
{
    return m_active;
}

void WindowThumbnailItem::setActive(bool active)
{
    if (m_active == active) {
        return;
    }
    m_active = active;
    updateSource();
    update();
    Q_EMIT activeChanged();
}

void WindowThumbnailItem::updateImplicitSize()
{
    QSize frameSize;
    if (m_client) {
        frameSize = m_client->frameGeometry().toAlignedRect().size();
    }
    setImplicitSize(frameSize.width(), frameSize.height());
}
RectF WindowThumbnailItem::paintedRect() const
{
    if (!m_client) {
        return RectF();
    }

    const RectF visibleGeometry = m_client->visibleGeometry();
    const RectF frameGeometry = m_client->frameGeometry();
    const QSizeF scaled = QSizeF(frameGeometry.size()).scaled(boundingRect().size(), Qt::KeepAspectRatio);

    const qreal xScale = scaled.width() / frameGeometry.width();
    const qreal yScale = scaled.height() / frameGeometry.height();

    RectF paintedRect(boundingRect().x() + (boundingRect().width() - scaled.width()) / 2,
                      boundingRect().y() + (boundingRect().height() - scaled.height()) / 2,
                      visibleGeometry.width() * xScale,
                      visibleGeometry.height() * yScale);

    paintedRect.moveLeft(paintedRect.x() + (visibleGeometry.x() - frameGeometry.x()) * xScale);
    paintedRect.moveTop(paintedRect.y() + (visibleGeometry.y() - frameGeometry.y()) * yScale);

    return paintedRect;
}

} // namespace KWin

#include "moc_windowthumbnailitem.cpp"
