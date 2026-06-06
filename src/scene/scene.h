/*
    SPDX-FileCopyrightText: 2022 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "core/outputlayer.h"
#include "kwin_export.h"

#include <QList>
#include <QObject>
#include <QPointer>
#include <memory>

namespace KWin
{

class ItemRenderer;
class LogicalOutput;
class Scene;
class OutputLayer;
class OutputFrame;
class Item;
class SurfaceItem;
class Window;
class RenderDevice;

class KWIN_EXPORT RenderView : public QObject
{
    Q_OBJECT

public:
    explicit RenderView(LogicalOutput *logicalOutput, BackendOutput *backendOutput,
                        OutputLayer *layer, RenderDevice *renderDevice,
                        RenderLoop *loop);

    LogicalOutput *logicalOutput() const;
    /**
     * may be nullptr.
     */
    BackendOutput *backendOutput() const;
    RenderDevice *renderDevice() const;

    OutputLayer *layer() const;
    void setLayer(OutputLayer *layer);

    virtual bool isVisible() const;
    virtual QPointF hotspot() const;
    virtual RectF viewport() const = 0;
    virtual qreal scale() const = 0;
    virtual SurfaceItem *scanoutCandidate() const = 0;
    virtual Region collectDamage(const Region &bufferRepair) = 0;
    struct PaintResult
    {
        FileDescriptor syncFd;
        /// repainted area *without* buffer repair
        Region repaint;
    };
    virtual PaintResult paint(const OutputLayerBeginFrameInfo &info,
                              const QPoint &deviceOffset,
                              OutputFrame *frame) = 0;
    virtual bool shouldRenderItem(Item *item) const;
    virtual bool shouldRenderHole(Item *item) const;
    virtual bool presentationIsZeroCopy(Item *item) const;
    virtual double desiredHdrHeadroom() const = 0;
    virtual std::chrono::nanoseconds nextPresentationTimestamp() const = 0;
    virtual uint refreshRate() const = 0;
    virtual Item *repaintDriver() const;

    /**
     * add a repaint in layer-local device coordinates
     */
    void addDeviceRepaint(const Region &deviceRegion);
    void scheduleRepaint(Item *item, std::optional<std::chrono::steady_clock::time_point> targetTime = std::nullopt);
    /**
     * @returns true if the layer can be moved with the Item
     * and thus no repaint is necessary
     */
    virtual bool canSkipMoveRepaint(Item *item);

    virtual void setExclusive(bool enable);

    RectF mapToDeviceCoordinates(const RectF &logicalGeometry) const;
    Rect mapToDeviceCoordinatesAligned(const Rect &logicalGeometry) const;
    Rect mapToDeviceCoordinatesAligned(const RectF &logicalGeometry) const;
    Rect mapToDeviceCoordinatesContained(const Rect &logicalGeometry) const;
    Region mapToDeviceCoordinatesAligned(const Region &logicalGeometry) const;
    Region mapToDeviceCoordinatesContained(const Region &logicalGeometry) const;

    RectF mapFromDeviceCoordinates(const RectF &deviceGeometry) const;
    Rect mapFromDeviceCoordinatesAligned(const Rect &deviceGeometry) const;
    Region mapFromDeviceCoordinatesAligned(const Region &deviceGeometry) const;

    /**
     * @returns Rect(renderOffset(), deviceSize())
     */
    Rect deviceRect() const;
    QSize deviceSize() const;

    QPoint renderOffset() const;
    void setRenderOffset(const QPoint &offset);

protected:
    LogicalOutput *m_logicalOutput = nullptr;
    BackendOutput *m_backendOutput = nullptr;
    OutputLayer *m_layer = nullptr;
    RenderDevice *const m_renderDevice;
    RenderLoop *const m_renderLoop;
    QPoint m_renderOffset;
};

class KWIN_EXPORT SceneView : public RenderView
{
    Q_OBJECT

public:
    explicit SceneView(Scene *scene, LogicalOutput *logicalOutput, BackendOutput *backendOutput,
                       OutputLayer *layer, RenderDevice *renderDevice,
                       RenderLoop *loop);
    ~SceneView() override;

    Scene *scene() const;
    RectF viewport() const override;
    qreal scale() const override;
    std::chrono::nanoseconds nextPresentationTimestamp() const override;
    uint refreshRate() const override;

    void setViewport(const RectF &viewport);
    void setScale(qreal scale);
    void setNextPresentationTimestamp(std::chrono::nanoseconds timestamp, uint32_t refreshRate, Item *repaintDriver);
    Item *repaintDriver() const override;

    SurfaceItem *scanoutCandidate() const override;
    virtual void prePaint(OutputFrame *frame = nullptr);
    Region collectDamage(const Region &bufferRepair) override;
    PaintResult paint(const OutputLayerBeginFrameInfo &info,
                      const QPoint &deviceOffset,
                      OutputFrame *frame) override;
    void postPaint();
    double desiredHdrHeadroom() const override;

    void addExclusiveView(RenderView *view);
    void removeExclusiveView(RenderView *view);
    void addUnderlay(RenderView *view);
    void removeUnderlay(RenderView *view);
    /**
     * @returns whether or not the Item should be rendered for this delegate specifically.
     */
    bool shouldRenderItem(Item *item) const override;
    bool shouldRenderHole(Item *item) const override;
    bool presentationIsZeroCopy(Item *item) const override;

    void addWindowFilter(std::function<bool(Window *)> filter);
    bool shouldHideWindow(Window *window) const;
    /**
     * @returns whether or not the Item and all its children should be hidden from this view
     *          and all overlays or underlays related to it.
     */
    bool shouldHideItem(Item *item) const;

protected:
    Scene *m_scene;
    LogicalOutput *m_logicalOutput = nullptr;
    OutputLayer *m_layer = nullptr;
    RectF m_viewport;
    qreal m_scale = 1.0;
    QList<RenderView *> m_exclusiveViews;
    QList<RenderView *> m_underlayViews;
    QList<std::function<bool(Window *)>> m_windowFilters;
    std::chrono::nanoseconds m_nextPresentationTimestamp;
    uint32_t m_refreshRate = 60'000;
    QPointer<Item> m_repaintDriver;
};

class KWIN_EXPORT ItemView : public RenderView
{
public:
    explicit ItemView(SceneView *parentView, Item *item,
                      LogicalOutput *logicalOutput, BackendOutput *backendOutput,
                      OutputLayer *layer, RenderLoop *loop);
    ~ItemView() override;

    qreal scale() const override;
    QPointF hotspot() const override;
    RectF viewport() const override;
    std::chrono::nanoseconds nextPresentationTimestamp() const override;
    uint refreshRate() const override;
    bool isVisible() const override;
    SurfaceItem *scanoutCandidate() const override;
    Region collectDamage(const Region &bufferRepair) override;
    PaintResult paint(const OutputLayerBeginFrameInfo &info,
                      const QPoint &deviceOffset,
                      OutputFrame *frame) override;
    bool shouldRenderItem(Item *item) const override;
    void setExclusive(bool enable) override;
    void setUnderlay(bool underlay);

    Item *item() const;

    virtual bool needsRepaint();
    bool canSkipMoveRepaint(Item *item) override;
    double desiredHdrHeadroom() const override;

protected:
    RectF calculateViewport(const RectF &itemRect) const;

    SceneView *const m_parentView;
    const QPointer<Item> m_item;
    bool m_exclusive = false;
    bool m_underlay = false;
};

class KWIN_EXPORT ItemTreeView : public ItemView
{
public:
    explicit ItemTreeView(SceneView *parentView, Item *item,
                          LogicalOutput *logicalOutput, BackendOutput *backendOutput,
                          OutputLayer *layer, RenderLoop *loop);
    ~ItemTreeView() override;

    RectF viewport() const override;
    bool isVisible() const override;
    SurfaceItem *scanoutCandidate() const override;
    Region collectDamage(const Region &bufferRepair) override;
    PaintResult paint(const OutputLayerBeginFrameInfo &info,
                      const QPoint &deviceOffset,
                      OutputFrame *frame) override;
    bool shouldRenderItem(Item *item) const override;
    void setExclusive(bool enable) override;
    bool needsRepaint() override;
    bool canSkipMoveRepaint(Item *item) override;
    double desiredHdrHeadroom() const override;
};

class KWIN_EXPORT Scene : public QObject
{
    Q_OBJECT

public:
    // Flags controlling how painting is done.
    enum {
        // WindowItem (or at least part of it) will be painted opaque.
        PAINT_WINDOW_OPAQUE = 1 << 0,
        // WindowItem (or at least part of it) will be painted translucent.
        PAINT_WINDOW_TRANSLUCENT = 1 << 1,
        // WindowItem will be painted with transformed geometry.
        PAINT_WINDOW_TRANSFORMED = 1 << 2,
        // Paint only a region of the screen (can be optimized, cannot
        // be used together with TRANSFORMED flags).
        PAINT_SCREEN_REGION = 1 << 3,
        // Whole screen will be painted with transformed geometry.
        PAINT_SCREEN_TRANSFORMED = 1 << 4,
        // At least one window will be painted with transformed geometry.
        PAINT_SCREEN_WITH_TRANSFORMED_WINDOWS = 1 << 5,
    };

    Scene();
    ~Scene() override;

    ItemRenderer *renderer(RenderDevice *device) const;
    virtual void attachRenderer(RenderDevice *device, std::unique_ptr<ItemRenderer> &&renderer) = 0;
    virtual void detachRenderer(RenderDevice *device) = 0;

    void addLogicalRepaint(const Region &logicalRegion);
    void addLogicalRepaint(RenderView *view, const Region &logicalRegion);
    void addDeviceRepaint(RenderView *view, const Region &deviceRegion);
    void addLogicalRepaint(int x, int y, int width, int height);
    void addRepaintFull();
    void scheduleFrame();
    virtual Region damage() const;

    Rect geometry() const;
    void setGeometry(const Rect &rect);

    QList<RenderView *> views() const;
    void addView(RenderView *view);
    void removeView(RenderView *view);
    std::span<SceneView *const> sceneViews() const;

    virtual QList<Item *> layerCandidates(ssize_t maxTotalCount) const = 0;
    virtual void prePaint(SceneView *view, OutputFrame *frame = nullptr) = 0;
    virtual Region collectDamage(const Region &bufferRepair) = 0;
    virtual RenderView::PaintResult paint(const OutputLayerBeginFrameInfo &info,
                                          const QPoint &deviceOffset,
                                          OutputFrame *frame) = 0;
    virtual void postPaint() = 0;
    virtual void frame(SceneView *delegate, OutputFrame *frame) = 0;
    virtual double desiredHdrHeadroom() const = 0;

Q_SIGNALS:
    void viewAdded(KWin::SceneView *view);
    void viewRemoved(KWin::RenderView *delegate);

protected:
    void releaseResources(RenderDevice *device, Item *item);

    std::unordered_map<RenderDevice *, std::unique_ptr<ItemRenderer>> m_renderers;
    QList<RenderView *> m_views;
    QList<SceneView *> m_sceneViews;
    Rect m_geometry;
};

} // namespace KWin
