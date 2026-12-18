/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2006 Lubos Lunak <l.lunak@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

/*
 Design:

 When compositing is turned on, XComposite extension is used to redirect
 drawing of windows to pixmaps and XDamage extension is used to get informed
 about damage (changes) to window contents. This code is mostly in composite.cpp .

 Compositor::performCompositing() starts one painting pass. Painting is done
 by painting the screen, which in turn paints every window. Painting can be affected
 using effects, which are chained. E.g. painting a screen means that actually
 paintScreen() of the first effect is called, which possibly does modifications
 and calls next effect's paintScreen() and so on, until Scene::finalPaintScreen()
 is called.

 There are 3 phases of every paint (not necessarily done together):
 The pre-paint phase, the paint phase and the post-paint phase.

 The pre-paint phase is used to find out about how the painting will be actually
 done (i.e. what the effects will do). For example when only a part of the screen
 needs to be updated and no effect will do any transformation it is possible to use
 an optimized paint function. How the painting will be done is controlled
 by the mask argument, see PAINT_WINDOW_* and PAINT_SCREEN_* flags in scene.h .
 For example an effect that decides to paint a normal windows as translucent
 will need to modify the mask in its prePaintWindow() to include
 the PAINT_WINDOW_TRANSLUCENT flag. The paintWindow() function will then get
 the mask with this flag turned on and will also paint using transparency.

 The paint pass does the actual painting, based on the information collected
 using the pre-paint pass. After running through the effects' paintScreen()
 either paintGenericScreen() or optimized paintSimpleScreen() are called.
 Those call paintWindow() on windows (not necessarily all), possibly using
 clipping to optimize performance and calling paintWindow() first with only
 PAINT_WINDOW_OPAQUE to paint the opaque parts and then later
 with PAINT_WINDOW_TRANSLUCENT to paint the transparent parts. Function
 paintWindow() again goes through effects' paintWindow() until
 finalPaintWindow() is called, which calls the window's performPaint() to
 do the actual painting.

 The post-paint can be used for cleanups and is also used for scheduling
 repaints during the next painting pass for animations. Effects wanting to
 repaint certain parts can manually damage them during post-paint and repaint
 of these parts will be done during the next paint pass.

*/

#include "scene/workspacescene.h"
#include "compositor.h"
#include "core/backendoutput.h"
#include "core/graphicsbufferview.h"
#include "core/output.h"
#include "core/outputlayer.h"
#include "core/pixelgrid.h"
#include "core/renderdevice.h"
#include "core/renderloop.h"
#include "core/renderviewport.h"
#include "cursoritem.h"
#include "effect/effecthandler.h"
#include "opengl/eglbackend.h"
#include "opengl/eglcontext.h"
#include "scene/backgroundeffectitem.h"
#include "scene/decorationitem.h"
#include "scene/dndiconitem.h"
#include "scene/itemrenderer.h"
#include "scene/rootitem.h"
#include "scene/surfaceitem.h"
#include "scene/windowitem.h"
#include "utils/envvar.h"
#include "wayland/seat.h"
#include "wayland_server.h"
#include "window.h"
#include "workspace.h"

#include <KGlobalAccel>
#include <KLocalizedString>
#include <QAction>
#include <QtMath>

namespace KWin
{

//****************************************
// Scene
//****************************************

WorkspaceScene::WorkspaceScene()
    : m_containerItem(std::make_unique<RootItem>(this))
    , m_overlayItem(std::make_unique<RootItem>(this))
    , m_cursorItem(std::make_unique<CursorItem>(m_overlayItem.get()))
{
    setGeometry(workspace()->geometry());
    connect(workspace(), &Workspace::geometryChanged, this, [this]() {
        setGeometry(workspace()->geometry());
    });

    connect(waylandServer()->seat(), &SeatInterface::dragStarted, this, &WorkspaceScene::createDndIconItem);
    connect(waylandServer()->seat(), &SeatInterface::dragEnded, this, &WorkspaceScene::destroyDndIconItem);

    // make sure it's over the dnd icon
    m_cursorItem->setZ(1);
    connect(Cursors::self(), &Cursors::hiddenChanged, this, &WorkspaceScene::updateCursor);
    connect(Cursors::self(), &Cursors::positionChanged, this, &WorkspaceScene::updateCursor);
    updateCursor();

    QAction *toggleAction = new QAction(this);
    toggleAction->setProperty("componentName", QStringLiteral("kwin"));
    toggleAction->setObjectName("Toggle Show Compositing");
    toggleAction->setText(i18n("Toggle “Show Compositing” effect"));
    KGlobalAccel::self()->setDefaultShortcut(toggleAction, QList<QKeySequence>());
    KGlobalAccel::self()->setShortcut(toggleAction, QList<QKeySequence>());
    connect(toggleAction, &QAction::triggered, this, [this]() {
        setLayerDebugging(!m_layerDebugging);
    });
}

WorkspaceScene::~WorkspaceScene()
{
}

void WorkspaceScene::clearRenderers()
{
    for (const auto &[device, renderer] : m_renderers) {
        releaseResources(device, m_containerItem.get());
        releaseResources(device, m_overlayItem.get());
        releaseResources(device, m_cursorItem.get());
    }

    m_renderers.clear();
}

void WorkspaceScene::addRenderer(RenderDevice *device, ItemRenderer *renderer)
{
    m_renderers[device] = renderer;
    renderer->setLayerDebugging(m_layerDebugging);
}

void WorkspaceScene::createDndIconItem()
{
    DragAndDropIcon *dragIcon = waylandServer()->seat()->dragIcon();
    if (!dragIcon) {
        return;
    }
    m_dndIcon = std::make_unique<DragAndDropIconItem>(dragIcon, m_overlayItem.get());

    auto updatePosition = [this]() {
        const auto position = waylandServer()->seat()->dragPosition();
        m_dndIcon->setPosition(position);
        m_dndIcon->setOutput(workspace()->outputAt(position));
    };

    updatePosition();
    connect(waylandServer()->seat(), &SeatInterface::dragMoved, m_dndIcon.get(), updatePosition);
}

void WorkspaceScene::destroyDndIconItem()
{
    m_dndIcon.reset();
}

void WorkspaceScene::updateCursor()
{
    if (Cursors::self()->isCursorHidden()) {
        m_cursorItem->setVisible(false);
    } else {
        m_cursorItem->setVisible(true);
        m_cursorItem->setPosition(Cursors::self()->currentCursor()->pos());
    }
}

Item *WorkspaceScene::containerItem() const
{
    return m_containerItem.get();
}

Item *WorkspaceScene::overlayItem() const
{
    return m_overlayItem.get();
}

Item *WorkspaceScene::cursorItem() const
{
    return m_cursorItem.get();
}

struct ClipCorner
{
    RectF box;
    BorderRadius radius;
};

static std::optional<ClipCorner> calculateClipCorner(Item *item, const std::optional<ClipCorner> &parentClip)
{
    if (!item->borderRadius().isNull()) {
        return ClipCorner{
            .box = item->rect(),
            .radius = item->borderRadius(),
        };
    } else if (parentClip.has_value()) {
        return ClipCorner{
            .box = item->transform().inverted().mapRect(parentClip->box.translated(-item->position())),
            .radius = parentClip->radius,
        };
    } else {
        return std::nullopt;
    }
}

static void maybePushCorners(Item *item, QStack<ClipCorner> &corners)
{
    std::optional<ClipCorner> top;
    if (!corners.isEmpty()) {
        top = corners.top();
    }
    if (const auto clip = calculateClipCorner(item, top)) {
        corners.push(*clip);
    }
}

static bool checkForBlackBackground(Item *background)
{
    SurfaceItem *surface = qobject_cast<SurfaceItem *>(background);
    if (!surface) {
        return false;
    }
    if (!surface->buffer()
        || (!surface->buffer()->singlePixelAttributes() && !surface->buffer()->shmAttributes())
        || surface->buffer()->size() != QSize(1, 1)) {
        return false;
    }
    const GraphicsBufferView view(surface->buffer());
    if (!view.image()) {
        return false;
    }
    const QRgb rgb = view.image()->pixel(0, 0);
    const QVector3D encoded(qRed(rgb) / 255.0, qGreen(rgb) / 255.0, qBlue(rgb) / 255.0);
    const QVector3D nits = surface->colorDescription()->mapTo(encoded, ColorDescription(Colorimetry::BT709, TransferFunction(TransferFunction::linear), 100, 0, std::nullopt, std::nullopt), surface->renderingIntent());
    // below 0.1 nits, it shouldn't be noticeable that we replace it with black
    return nits.lengthSquared() <= (0.1 * 0.1);
}

static Rect mapToDevice(SceneView *view, Item *item, const RectF &itemLocal)
{
    const RectF localLogical = item->mapToView(itemLocal, view).translated(-view->viewport().topLeft());
    return localLogical.scaled(view->scale()).rounded();
}

static Region mapToDevice(SceneView *view, Item *item, const RegionF &itemLocal)
{
    Region ret;
    for (const RectF &local : itemLocal.rects()) {
        ret |= mapToDevice(view, item, local);
    }
    return ret;
}

static bool isCandidate(SurfaceItem *item, const Rect &deviceRect, bool isOpaque, SceneView *view, std::chrono::steady_clock::time_point now)
{
    if (!item || !item->buffer() || !item->buffer()->dmabufAttributes()) {
        return false;
    }
    // Clients may recreate, resize or rescale a surface on every frame while
    // its window is being resized. Moving such a surface on and off a hardware
    // plane, or rescaling it on one, each time is expensive, so only consider
    // it once its size has settled.
    constexpr std::chrono::seconds sizeSettleTime(1);
    const auto lastChange = item->lastSizeChange();
    if (lastChange && now - *lastChange < sizeSettleTime) {
        return false;
    }
    const bool updatesQuickly = item->frameTimeEstimation(now).transform([](const auto t) {
        return t < std::chrono::nanoseconds(1'000'000'000) / 20;
    }).value_or(false);
    if (updatesQuickly) {
        return true;
    }
    // fullscreen with low enough bandwidth requirements are always good to scanout
    const auto info = FormatInfo::get(item->buffer()->format());
    return isOpaque && info->bitsPerPixel <= 32 && deviceRect.contains(view->deviceRect());
}

/**
 * This returns
 * - true if the search is complete and the visible parts of
          the scene are fully represented in underlays and overlays,
 * - std::nullopt if it can still be continued,
 * - false if the search failed and should be stopped
 */
static std::optional<bool> findOverlayCandidates(SceneView *view, Item *item, ssize_t maxTotalCount,
                                                 Region &occupied, Region &opaque, Region &effected,
                                                 QList<Item *> &overlays, QList<Item *> &underlays,
                                                 QStack<ClipCorner> &corners,
                                                 double opacity, bool &needsCompositedScene, std::chrono::steady_clock::time_point now)
{
    if (opaque.contains(view->deviceRect())) {
        return true;
    }
    if (!item || !item->isVisible() || item->opacity() == 0.0 || item->boundingRect().isEmpty()
        || !view->viewport().intersects(item->mapToView(item->boundingRect(), view))) {
        return std::nullopt;
    }
    if (item->hasEffects()) {
        // can't put this item, any children on items below this one
        // on an overlay/underlay, as we don't know what the effect does
        effected += mapToDevice(view, item, item->boundingRect());
        needsCompositedScene = true;
        return std::nullopt;
    }
    opacity *= item->opacity();
    if (opacity < 1.0) {
        // TODO make the compositor handle this
        occupied += mapToDevice(view, item, item->boundingRect());
        needsCompositedScene = true;
        return std::nullopt;
    }
    maybePushCorners(item, corners);
    auto cleanupCorners = qScopeGuard([&corners]() {
        if (!corners.isEmpty()) {
            corners.pop();
        }
    });

    const QList<Item *> children = item->sortedChildItems();
    auto it = children.rbegin();
    for (; it != children.rend(); it++) {
        Item *const child = *it;
        if (child->z() < 0) {
            break;
        }
        if (auto ret = findOverlayCandidates(view, child, maxTotalCount, occupied, opaque, effected, overlays, underlays, corners, opacity, needsCompositedScene, now)) {
            return ret;
        }
    }

    const Rect deviceRect = mapToDevice(view, item, item->rect()) & view->deviceRect();
    // if the item is empty or completely covered, ignore it
    if (!deviceRect.isEmpty() && !opaque.contains(deviceRect)) {
        // for the Item to be possibly relevant for over- or underlays, it needs to
        // - be a SurfaceItem (for now at least)
        // - use dmabufs
        // - regularly get updates
        // - not be covered by any effects
        // - not have any surface-wide opacity (for now)
        const Region deviceOpaque = mapToDevice(view, item, item->opaque());
        SurfaceItem *surfaceItem = dynamic_cast<SurfaceItem *>(item);
        const bool isOpaque = deviceOpaque.contains(deviceRect);
        if (!effected.intersects(deviceRect) && isCandidate(surfaceItem, deviceRect, isOpaque, view, now)) {
            if (occupied.intersects(deviceRect) || (!corners.isEmpty() && corners.top().radius.clips(item->rect(), corners.top().box))) {
                if (!isOpaque) {
                    // only fully opaque items can be used as underlays
                    return false;
                }
                underlays.push_back(surfaceItem);
            } else {
                overlays.push_back(surfaceItem);
            }
            // if the scene will need to be composited, we need a layer to put it on,
            // so the max total number of layers is effectively reduced by one
            const ssize_t effectiveMax = needsCompositedScene ? maxTotalCount - 1 : maxTotalCount;
            if (overlays.size() + underlays.size() > effectiveMax) {
                // If we have to repaint the primary plane anyways, it's not going to provide an efficiency
                // or latency improvement to put some but not all quickly updating surfaces on overlays,
                // at least not with the current way we use them.
                return false;
            }
        } else {
            occupied += deviceRect;
            if (!needsCompositedScene
                && deviceOpaque.contains(view->deviceRect())
                && checkForBlackBackground(item)) {
                opaque = deviceOpaque;
                // completely black background -> this item can be skipped,
                // and we don't need to consider any items below it either
                return true;
            }
            needsCompositedScene = true;
        }
        opaque += deviceOpaque;
        if (opaque.contains(view->deviceRect())) {
            return true;
        }
    }

    for (; it != children.rend(); it++) {
        Item *const child = *it;
        if (auto ret = findOverlayCandidates(view, child, maxTotalCount, occupied, opaque, effected, overlays, underlays, corners, opacity, needsCompositedScene, now)) {
            return ret;
        }
    }
    return std::nullopt;
}

static const bool s_forceSoftwareCursor = environmentVariableBoolValue("KWIN_FORCE_SW_CURSOR").value_or(false);

QList<Item *> WorkspaceScene::layerCandidates(ssize_t maxTotalCount) const
{
    // This algorithm searches for candidates to put on their own layers.
    // These are the cases we care about:
    // - compositing. There are either no quickly updating items, or none
    //   are suitable for direct scanout.
    //   This case will return [containerItem]
    // - fullscreen direct scanout. One or more items cover the entire screen,
    //   and the scene itself does not have to be rendered at all.
    //   This case will return for example [overlay, overlay, overlay]
    // - overlay direct scanout. One or more items update quickly, and can be
    //   put above the scene.
    //   This case will return for example [containerItem, overlay, overlay]
    // - underlay direct scanout. One or more items update quickly and require
    //   compositing above them (because of a composited item on top, or rounded
    //   corners)
    //   This case will return for example [underlay, underlay, containerItem]
    // - mixed underlay and overlay direct scanout.
    //   This case will return for example [underlay, containerItem, overlay]
    //
    // One notable special case is that the cursor is (currently) always treated
    // as the highest priority item for an overlay, since its responsiveness
    // is especially noticeable to users.

    if (effects->blocksDirectScanout()) {
        return {containerItem()};
    }

    const auto fallback = [this, maxTotalCount]() {
        QList<Item *> ret;
        if (maxTotalCount > 1
            && !s_forceSoftwareCursor
            && cursorItem()->isVisible()
            && painted_delegate->viewport().intersects(cursorItem()->mapToView(cursorItem()->boundingRect(), painted_delegate))) {
            ret.push_back(cursorItem());
        }
        ret.push_back(containerItem());
        return ret;
    };
    Region occupied;
    Region opaque;
    Region effected;
    QList<Item *> overlays;
    QList<Item *> underlays;
    QStack<ClipCorner> cornerStack;
    bool needsCompositedScene = false;
    std::optional<bool> result;
    const auto now = std::chrono::steady_clock::now();

    const auto overlayItems = m_overlayItem->sortedChildItems();
    for (Item *item : overlayItems | std::views::reverse) {
        if (!item->isVisible() || !painted_delegate->viewport().intersects(item->mapToView(item->boundingRect(), painted_delegate))) {
            continue;
        }
        if (item == cursorItem()) {
            if (s_forceSoftwareCursor) {
                needsCompositedScene = true;
                occupied |= mapToDevice(painted_delegate, item, item->boundingRect()) & painted_delegate->deviceRect();
                continue;
            }
            // for the time being, prioritize the cursor above all else,
            // even while it's not moving
            overlays.push_back(item);
            // if the scene will need to be composited, we need a layer to put it on,
            // so the max total number of layers is effectively reduced by one
            const ssize_t effectiveMax = needsCompositedScene ? maxTotalCount - 1 : maxTotalCount;
            if (underlays.size() + overlays.size() > effectiveMax) {
                return fallback();
            }
            continue;
        }
        result = findOverlayCandidates(painted_delegate, item, maxTotalCount, occupied, opaque, effected, overlays, underlays, cornerStack, 1.0, needsCompositedScene, now);
        if (result.has_value()) {
            if (*result) {
                break;
            } else {
                return fallback();
            }
        }
    }

    if (!result) {
        result = findOverlayCandidates(painted_delegate, m_containerItem.get(), maxTotalCount, occupied, opaque, effected, overlays, underlays, cornerStack, 1.0, needsCompositedScene, now);
        if (result.has_value() && !*result) {
            return fallback();
        }
    }

    // NOTE the return list needs to be sorted top to bottom
    QList<Item *> ret;
    ret.reserve(underlays.size() + 1 + overlays.size());
    std::ranges::copy(overlays, std::back_inserter(ret));
    if (needsCompositedScene || (underlays.empty() && overlays.empty())) {
        ret.push_back(containerItem());
    }
    std::ranges::copy(underlays, std::back_inserter(ret));
    return ret;
}

static double getDesiredHdrHeadroom(Item *item)
{
    if (!item->isVisible()) {
        return 1;
    }
    double ret = 1;
    const auto children = item->childItems();
    for (const auto &child : children) {
        ret = std::max(ret, getDesiredHdrHeadroom(child));
    }
    const auto &color = item->colorDescription();
    if (color->maxHdrLuminance() && *color->maxHdrLuminance() > color->referenceLuminance()) {
        return std::max(ret, *color->maxHdrLuminance() / color->referenceLuminance());
    } else {
        return ret;
    }
}

double WorkspaceScene::desiredHdrHeadroom() const
{
    double maxHeadroom = 1;
    for (const auto &item : stacking_order) {
        if (!item->window()->frameGeometry().intersects(painted_delegate->viewport())) {
            continue;
        }
        maxHeadroom = std::max(maxHeadroom, getDesiredHdrHeadroom(item));
    }
    return maxHeadroom;
}

void WorkspaceScene::frame(SceneView *delegate, OutputFrame *frame)
{
    Q_ASSERT(frame);
    const auto frameTime = std::chrono::duration_cast<std::chrono::milliseconds>(frame->renderLoop()->lastPresentationTimestamp());
    LogicalOutput *logicalOutput = delegate->logicalOutput();
    m_containerItem->framePainted(delegate, logicalOutput, frame, frameTime);
    if (m_overlayItem) {
        m_overlayItem->framePainted(delegate, logicalOutput, frame, frameTime);
    }
}

void WorkspaceScene::prePaint(SceneView *delegate, OutputFrame *frame)
{
    // prePaintView allows effects to call prePaint again,
    // so this part needs to be re-entrant.
    effects->prePaintView(delegate, frame);
    // everything afterwards can only be called in combination with postPaint

    painted_delegate = delegate;
    painted_screen = painted_delegate->logicalOutput();

    m_containerItem->prepareFrame(painted_delegate, painted_screen, painted_delegate->nextPresentationTimestamp());
    m_overlayItem->prepareFrame(painted_delegate, painted_screen, painted_delegate->nextPresentationTimestamp());

    createStackingOrder();

    // preparation step
    effects->startPaint();

    ScreenPrePaintData prePaintData;
    prePaintData.mask = 0;
    prePaintData.screen = painted_screen;
    prePaintData.view = delegate;
    prePaintData.frame = frame;

    Q_EMIT preFrameRender();

    effects->prePaintScreen(prePaintData);
    m_paintContext.deviceDamage = painted_delegate->mapToDeviceCoordinatesAligned(prePaintData.paint) & painted_delegate->deviceRect();
    m_paintContext.mask = prePaintData.mask;
    m_paintContext.phase2Data.clear();

    if (m_paintContext.mask & (PAINT_SCREEN_TRANSFORMED | PAINT_SCREEN_WITH_TRANSFORMED_WINDOWS)) {
        preparePaintGenericScreen();
    } else {
        preparePaintSimpleScreen();
    }
}

static void resetRepaintsHelper(Item *item, SceneView *delegate)
{
    if (delegate->shouldRenderItem(item)) {
        item->resetRepaints(delegate);
    }

    const auto childItems = item->childItems();
    for (Item *childItem : childItems) {
        resetRepaintsHelper(childItem, delegate);
    }
}

static void accumulateRepaints(Item *item, SceneView *view, Region *windowRepaints, Region *accumulatedRepaints, Region *forceTranslucent)
{
    const auto childItems = item->sortedChildItems();
    auto childIt = childItems.begin();
    for (; childIt != childItems.end() && (*childIt)->z() < 0; childIt++) {
        accumulateRepaints(*childIt, view, windowRepaints, accumulatedRepaints, forceTranslucent);
    }
    if (view->shouldRenderItem(item)) {
        const Region repaints = item->takeDeviceRepaints(view) & view->deviceRect();
        *windowRepaints |= repaints;
        *accumulatedRepaints |= repaints;
    }
    if (auto background = qobject_cast<BackgroundEffectItem *>(item)) {
        const Rect viewRect = view->mapToDeviceCoordinates(item->mapToView(item->rect(), view)).rounded() & view->deviceRect();
        if (accumulatedRepaints->intersects(viewRect)) {
            *windowRepaints |= viewRect;
            *accumulatedRepaints |= viewRect;
            if (uint32_t pixels = std::ceil(background->pixelsToExpandRepaintsBelowOpaqueRegions() * view->scale())) {
                *forceTranslucent |= accumulatedRepaints->grownBy(QMargins(pixels, pixels, pixels, pixels)) & viewRect;
            }
        }
    }

    for (; childIt != childItems.end(); childIt++) {
        accumulateRepaints(*childIt, view, windowRepaints, accumulatedRepaints, forceTranslucent);
    }
}

void WorkspaceScene::preparePaintGenericScreen()
{
    for (WindowItem *windowItem : std::as_const(stacking_order)) {
        resetRepaintsHelper(windowItem, painted_delegate);

        WindowPrePaintData data;
        data.mask = m_paintContext.mask;

        effects->prePaintWindow(painted_delegate, windowItem->effectWindow(), data);
        m_paintContext.phase2Data.append(Phase2Data{
            .item = windowItem,
            .deviceRegion = Region::infinite(),
            .deviceOpaque = Region{},
            .mask = data.mask,
        });
    }
}

static void addOpaqueRegionRecursive(SceneView *view, Item *item, const std::optional<ClipCorner> &parentCorner, Region &ret)
{
    if (!item->isVisible() || item->opacity() < 1.0) {
        return;
    }
    const std::optional<ClipCorner> corner = calculateClipCorner(item, parentCorner);
    if (view->shouldRenderItem(item) || view->shouldRenderHole(item)) {
        RegionF opaque = item->opaque();
        if (corner.has_value()) {
            opaque = corner->radius.clip(item->opaque(), corner->box);
        }
        const Rect deviceRect = view->mapToDeviceCoordinates(item->mapToView(item->rect(), view)).rounded();
        for (const RectF &rect : opaque.rects()) {
            ret |= view->mapToDeviceCoordinates(item->mapToView(rect, view)).rounded() & deviceRect;
        }
    }
    const auto children = item->childItems();
    for (Item *child : children) {
        addOpaqueRegionRecursive(view, child, corner, ret);
    }
}

void WorkspaceScene::preparePaintSimpleScreen()
{
    for (WindowItem *windowItem : std::as_const(stacking_order)) {
        Window *window = windowItem->window();
        WindowPrePaintData data;
        data.mask = m_paintContext.mask;

        effects->prePaintWindow(painted_delegate, windowItem->effectWindow(), data);

        Region opaque;
        if (window->opacity() == 1.0 && !(data.mask & PAINT_WINDOW_TRANSLUCENT)) {
            addOpaqueRegionRecursive(painted_delegate, windowItem, std::nullopt, opaque);
        }
        m_paintContext.phase2Data.append(Phase2Data{
            .item = windowItem,
            .deviceRegion = Region{},
            .deviceOpaque = std::move(opaque),
            .mask = data.mask,
        });
    }
}

Region WorkspaceScene::collectDamage(const Region &bufferRepair)
{
    const Region layerDamage = painted_delegate->layer() ? painted_delegate->layer()->takeDeviceRepaints() : painted_delegate->deviceRect();
    if (m_paintContext.mask & (PAINT_SCREEN_TRANSFORMED | PAINT_SCREEN_WITH_TRANSFORMED_WINDOWS)) {
        resetRepaintsHelper(m_overlayItem.get(), painted_delegate);
        m_paintContext.deviceDamage = layerDamage | painted_delegate->deviceRect();
        return m_paintContext.deviceDamage;
    } else {
        // collect all damage, from bottom to top
        // NOTE that layer damage must not be clipped to painted_delegate->deviceRect(),
        // since it can contain damage outside the viewport for mirroring purposes
        Region accumulatedRepaints = layerDamage | bufferRepair;
        Region forceTranslucent = layerDamage;
        for (auto &data : m_paintContext.phase2Data) {
            accumulateRepaints(data.item, painted_delegate, &data.deviceRegion, &accumulatedRepaints, &forceTranslucent);
            data.deviceOpaque -= forceTranslucent;
        }
        accumulateRepaints(m_overlayItem.get(), painted_delegate, &m_paintContext.deviceDamage, &accumulatedRepaints, &forceTranslucent);

        m_paintContext.deviceDamage |= layerDamage;

        // Perform an occlusion cull pass, to remove surface damage occluded by opaque windows.
        Region opaque;
        addOpaqueRegionRecursive(painted_delegate, m_overlayItem.get(), std::nullopt, opaque);
        for (auto &paintData : m_paintContext.phase2Data | std::views::reverse) {
            m_paintContext.deviceDamage |= paintData.deviceRegion - opaque;

            // TODO make occlusion culling per item, rather than per window
            const bool canCover = painted_delegate->shouldRenderItem(paintData.item->surfaceItem())
                || painted_delegate->shouldRenderHole(paintData.item->surfaceItem());
            if (!(paintData.mask & (PAINT_WINDOW_TRANSLUCENT | PAINT_WINDOW_TRANSFORMED)) && canCover) {
                opaque += paintData.deviceOpaque;
            }
        }

        return m_paintContext.deviceDamage;
    }
}

void WorkspaceScene::postPaint()
{
    effects->postPaintScreen();

    painted_delegate = nullptr;
    painted_screen = nullptr;
    clearStackingOrder();
}

RenderView::PaintResult WorkspaceScene::paint(const OutputLayerBeginFrameInfo &info,
                                              const QPoint &deviceOffset,
                                              OutputFrame *frame)
{
    auto &renderer = m_renderers[painted_delegate->renderDevice()];

    auto renderInfo = renderer->beginFrame(info, painted_delegate, frame);
    if (!renderInfo) {
        return RenderView::PaintResult{};
    }

    RenderViewport viewport(painted_delegate->viewport(), painted_delegate->scale(), renderInfo->renderTarget, deviceOffset);
    const Region deviceDamage = collectDamage(renderInfo->repaint);
    const Region repaint = (renderInfo->repaint | deviceDamage) & renderInfo->renderTarget.transformedRect();
    if (!effects->paintScreen(renderInfo->renderTarget, viewport, m_paintContext.mask, repaint, painted_screen)) {
        return RenderView::PaintResult{};
    }

    Q_EMIT frameRendered();
    return RenderView::PaintResult{
        .syncFd = renderer->endFrame(repaint, painted_delegate, frame),
        .repaint = deviceDamage,
    };
}

// the function that'll be eventually called by paintScreen() above
bool WorkspaceScene::finalPaintScreen(const RenderTarget &renderTarget, const RenderViewport &viewport, int mask, const Region &deviceRegion, LogicalOutput *screen)
{
    if (mask & (PAINT_SCREEN_TRANSFORMED | PAINT_SCREEN_WITH_TRANSFORMED_WINDOWS)) {
        return paintGenericScreen(renderTarget, viewport, mask, screen);
    } else {
        return paintSimpleScreen(renderTarget, viewport, mask, deviceRegion);
    }
}

// The generic painting code that can handle even transformations.
// It simply paints bottom-to-top.
bool WorkspaceScene::paintGenericScreen(const RenderTarget &renderTarget, const RenderViewport &viewport, int, LogicalOutput *screen)
{
    auto &renderer = m_renderers[painted_delegate->renderDevice()];
    renderer->renderBackground(renderTarget, viewport, Region::infinite());

    for (const Phase2Data &paintData : std::as_const(m_paintContext.phase2Data)) {
        if (!paintWindow(renderTarget, viewport, paintData.item, paintData.mask, paintData.deviceRegion)) {
            return false;
        }
    }

    const Rect bounds = viewport.mapToDeviceCoordinates(m_overlayItem->mapToScene(m_overlayItem->boundingRect())).toRect();
    return renderer->renderItem(renderTarget, viewport, m_overlayItem.get(), PAINT_SCREEN_TRANSFORMED, bounds, WindowPaintData{}, [this](Item *item) {
        return !painted_delegate->shouldRenderItem(item);
    }, [this](Item *item) {
        return painted_delegate->shouldRenderHole(item);
    });
}

// The optimized case without any transformations at all.
// It can paint only the requested region and can use clipping
// to reduce painting and improve performance.
bool WorkspaceScene::paintSimpleScreen(const RenderTarget &renderTarget, const RenderViewport &viewport, int, const Region &deviceRegion)
{
    auto &renderer = m_renderers[painted_delegate->renderDevice()];

    // This is the occlusion culling pass
    Region visible = deviceRegion;
    for (int i = m_paintContext.phase2Data.size() - 1; i >= 0; --i) {
        Phase2Data *data = &m_paintContext.phase2Data[i];
        data->deviceRegion = visible & viewport.deviceRect();

        if (!(data->mask & PAINT_WINDOW_TRANSFORMED)) {
            data->deviceRegion &= viewport.mapToDeviceCoordinatesAligned(data->item->mapToScene(data->item->boundingRect()));

            // TODO change effects API, so occlusion culling is per item, rather than per window
            const bool canCover = painted_delegate->shouldRenderItem(data->item->surfaceItem())
                || painted_delegate->shouldRenderHole(data->item->surfaceItem());
            if (!(data->mask & PAINT_WINDOW_TRANSLUCENT) && canCover) {
                visible -= data->deviceOpaque;
            }
        }
    }

    renderer->renderBackground(renderTarget, viewport, visible);

    for (const Phase2Data &paintData : std::as_const(m_paintContext.phase2Data)) {
        if (!paintWindow(renderTarget, viewport, paintData.item, paintData.mask, paintData.deviceRegion)) {
            return false;
        }
    }

    const Rect bounds = viewport.mapToDeviceCoordinates(m_overlayItem->mapToScene(m_overlayItem->boundingRect())).toRect();
    const Region deviceRepaint = deviceRegion & bounds;
    if (!deviceRepaint.isEmpty()) {
        return renderer->renderItem(renderTarget, viewport, m_overlayItem.get(), PAINT_SCREEN_TRANSFORMED, deviceRepaint, WindowPaintData{}, [this](Item *item) {
            return !painted_delegate->shouldRenderItem(item);
        }, [this](Item *item) {
            return painted_delegate->shouldRenderHole(item);
        });
    } else {
        return true;
    }
}

void WorkspaceScene::createStackingOrder()
{
    QList<Item *> items = m_containerItem->sortedChildItems();
    for (Item *item : std::as_const(items)) {
        WindowItem *windowItem = static_cast<WindowItem *>(item);
        if (painted_delegate && painted_delegate->shouldHideWindow(windowItem->window())) {
            continue;
        }
        if (windowItem->isVisible()) {
            windowItem->window()->ref();
            stacking_order.append(windowItem);
        }
    }
}

void WorkspaceScene::clearStackingOrder()
{
    for (WindowItem *windowItem : std::as_const(stacking_order)) {
        windowItem->window()->unref();
    }
    stacking_order.clear();
}

bool WorkspaceScene::paintWindow(const RenderTarget &renderTarget, const RenderViewport &viewport, WindowItem *item, int mask, const Region &deviceRegion)
{
    if (deviceRegion.isEmpty()) { // completely clipped
        return true;
    }

    WindowPaintData data;
    return effects->paintWindow(renderTarget, viewport, item->effectWindow(), mask, deviceRegion, data);
}

// the function that'll be eventually called by paintWindow() above
bool WorkspaceScene::finalPaintWindow(const RenderTarget &renderTarget, const RenderViewport &viewport, EffectWindow *w, int mask, const Region &deviceRegion, WindowPaintData &data)
{
    return effects->drawWindow(painted_delegate->renderDevice(), renderTarget, viewport, w, mask, deviceRegion, data);
}

// will be eventually called from drawWindow()
bool WorkspaceScene::finalDrawWindow(RenderDevice *device, const RenderTarget &renderTarget, const RenderViewport &viewport, EffectWindow *w, int mask, const Region &deviceRegion, WindowPaintData &data)
{
    // TODO: Reconsider how the CrossFadeEffect captures the initial window contents to remove
    // null pointer delegate checks

    auto &renderer = m_renderers[device];
    return renderer->renderItem(renderTarget, viewport, w->windowItem(), mask, deviceRegion, data, [this](Item *item) {
        return painted_delegate && !painted_delegate->shouldRenderItem(item);
    }, [this](Item *item) {
        return painted_delegate && painted_delegate->shouldRenderHole(item);
    });
}

bool WorkspaceScene::animationsSupported() const
{
    return !Compositor::self()->primaryDevice()->eglDisplay()->isSoftwareRenderer();
}

void WorkspaceScene::setLayerDebugging(bool enable)
{
    if (m_layerDebugging == enable) {
        return;
    }
    m_layerDebugging = enable;
    for (const auto &[device, renderer] : m_renderers) {
        renderer->setLayerDebugging(enable);
    }
    addRepaintFull();
}

} // namespace

#include "moc_workspacescene.cpp"
