/*
    SPDX-FileCopyrightText: 2011 Martin Gräßlin <mgraesslin@kde.org>
    SPDX-FileCopyrightText: 2021 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "core/graphicsbuffer.h"
#include "core/rect.h"
#include "utils/filedescriptor.h"

#include <QQuickItem>
#include <QUuid>

#include <epoxy/gl.h>

namespace KWin
{

class Window;
class ThumbnailTextureProvider;
class WindowThumbnailSource;
class RenderDevice;
class SyncReleasePoint;
class Swapchain;
class SwapchainSlot;

class WindowThumbnailSource : public QObject
{
    Q_OBJECT

public:
    WindowThumbnailSource(RenderDevice *device, QQuickWindow *view, Window *handle);
    ~WindowThumbnailSource() override;

    static std::shared_ptr<WindowThumbnailSource> getOrCreate(QQuickWindow *window, Window *handle);

    struct Frame
    {
        GraphicsBufferRef buffer;
        FileDescriptor fence;
        std::shared_ptr<SyncReleasePoint> release;
    };
    std::optional<Frame> acquire();

Q_SIGNALS:
    void changed();

private:
    void update();

    QPointer<QQuickWindow> m_view;
    QPointer<Window> m_handle;

    RenderDevice *m_renderDevice = nullptr;
    std::unique_ptr<Swapchain> m_swapchain;
    std::shared_ptr<SwapchainSlot> m_slot;
    FileDescriptor m_fence;
    bool m_dirty = true;
};

/*!
 * \qmltype WindowThumbnail
 * \inqmlmodule org.kde.kwin
 * \inherits Item
 *
 * \brief Window Thumbnail.
 */
class WindowThumbnailItem : public QQuickItem
{
    Q_OBJECT
    QML_NAMED_ELEMENT(WindowThumbnail)

    /*!
     * \qmlproperty QUuid WindowThumbnail::wId
     */
    Q_PROPERTY(QUuid wId READ wId WRITE setWId NOTIFY wIdChanged)

    /*!
     * \qmlproperty Window WindowThumbnail::client
     */
    Q_PROPERTY(KWin::Window *client READ client WRITE setClient NOTIFY clientChanged)

    /*!
     * \qmlproperty bool WindowThumbnail::active
     */
    Q_PROPERTY(bool active READ isActive WRITE setActive NOTIFY activeChanged)

public:
    explicit WindowThumbnailItem(QQuickItem *parent = nullptr);
    ~WindowThumbnailItem() override;

    QUuid wId() const;
    void setWId(const QUuid &wId);

    Window *client() const;
    void setClient(Window *client);

    bool isActive() const;
    void setActive(bool active);

    QSGTextureProvider *textureProvider() const override;
    bool isTextureProvider() const override;
    QSGNode *updatePaintNode(QSGNode *oldNode, QQuickItem::UpdatePaintNodeData *) override;

protected:
    void releaseResources() override;
    void itemChange(QQuickItem::ItemChange change, const QQuickItem::ItemChangeData &value) override;

Q_SIGNALS:
    void wIdChanged();
    void clientChanged();
    void activeChanged();

private Q_SLOTS:
    /**
     * @brief Releases graphics resources of this object.
     *
     * This slot is called on the scene graph rendering thread to free graphics
     * resources associated with this object, typically when QQuickWindow is closed
     * or hidden. The OpenGL context is bound when this slot is called.
     *
     * @note Do not remove this slot. It is called directly by the scene graph
     * system via Qt's meta-object mechanism, not through signal-slot connections.
     */
    void invalidateSceneGraph();

private:
    RectF paintedRect() const;
    void updateImplicitSize();
    void updateSource();
    void releaseOpenGlResources();

    QUuid m_wId;
    QPointer<Window> m_client;
    bool m_active = true;

    mutable ThumbnailTextureProvider *m_provider = nullptr;
    std::shared_ptr<WindowThumbnailSource> m_source;
};

} // namespace KWin
