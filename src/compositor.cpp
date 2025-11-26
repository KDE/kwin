/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2006 Lubos Lunak <l.lunak@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "compositor.h"

#include "config-kwin.h"

#include "core/backendoutput.h"
#include "core/brightnessdevice.h"
#include "core/drm_formats.h"
#include "core/drmdevice.h"
#include "core/gpumanager.h"
#include "core/graphicsbufferview.h"
#include "core/outputbackend.h"
#include "core/outputlayer.h"
#include "core/renderbackend.h"
#include "core/renderdevice.h"
#include "core/renderloop.h"
#include "cursor.h"
#include "cursorsource.h"
#include "dbusinterface.h"
#include "effect/effecthandler.h"
#include "ftrace.h"
#include "opengl/eglbackend.h"
#include "opengl/glplatform.h"
#include "renderloopdrivenqanimationdriver.h"
#include "scene/cursoritem.h"
#include "scene/itemrenderer_opengl.h"
#include "scene/surfaceitem.h"
#include "scene/surfaceitem_wayland.h"
#include "scene/windowitem.h"
#include "scene/workspacescene.h"
#include "utils/common.h"
#include "utils/envvar.h"
#include "wayland/surface.h"
#include "wayland_server.h"
#include "window.h"
#include "workspace.h"

#include <KCrash>
#include <QQuickWindow>
#include <optional>
#include <ranges>
#include <sys/stat.h>

namespace KWin
{

Compositor *Compositor::create(QObject *parent)
{
    Q_ASSERT(!s_compositor);
    auto *compositor = new Compositor(parent);
    s_compositor = compositor;
    return compositor;
}

Compositor *Compositor::s_compositor = nullptr;
Compositor *Compositor::self()
{
    return s_compositor;
}

Compositor::Compositor(QObject *workspace)
    : QObject(workspace)
    , m_allowOverlaysEnv(environmentVariableBoolValue("KWIN_USE_OVERLAYS"))
    , m_renderLoopDrivenAnimationDriver(new RenderLoopDrivenQAnimationDriver(this))
    , m_resetTimer(std::make_unique<QTimer>())
{
    // register DBus
    new CompositorDBusInterface(this);

    m_renderLoopDrivenAnimationDriver->install();
    connect(m_renderLoopDrivenAnimationDriver, &RenderLoopDrivenQAnimationDriver::started, this, [this]() {
        for (const auto &[output, state] : m_outputs) {
            state.loop->scheduleRepaint();
        }
    });

    FTraceLogger::create();

    connect(GpuManager::self(), &GpuManager::renderDeviceRemoved, this, [this](RenderDevice *device) {
        if (m_primaryDevice != device) {
            kwinApp()->scene()->detachRenderer(device);
            return;
        }
        if (GpuManager::self()->renderDevices().empty()) {
            qCFatal(KWIN_CORE, "All GPUs were removed!");
            return;
        }
        qCWarning(KWIN_CORE, "Primary GPU %s was removed", qPrintable(m_primaryDevice->path()));
        stop();
        m_primaryDevice = nullptr;
        // this will choose a new render device
        start();
        qCWarning(KWIN_CORE, "Switched primary GPU to %s", qPrintable(m_primaryDevice->path()));
        Q_EMIT primaryGpuChanged();
    });

    m_resetTimer->setSingleShot(true);
    m_resetTimer->setInterval(0);
    connect(m_resetTimer.get(), &QTimer::timeout, this, &Compositor::reinitialize);
}

Compositor::~Compositor()
{
    Q_EMIT aboutToDestroy();
    stop(); // this can't be called in the destructor of Compositor
    s_compositor = nullptr;
}

BackendOutput *Compositor::findOutput(RenderLoop *loop) const
{
    for (const auto &[output, state] : m_outputs) {
        if (state.loop.get() == loop) {
            return output;
        }
    }
    return nullptr;
}

void Compositor::reinitialize()
{
    // Restart compositing
    stop();
    start();
}

void Compositor::handleFrameRequested(RenderLoop *renderLoop)
{
    composite(renderLoop);
}

bool Compositor::isActive()
{
    return m_state == State::On;
}

RenderBackend *Compositor::backend() const
{
    return m_backend.get();
}

RenderDevice *Compositor::primaryDevice() const
{
    return m_primaryDevice;
}

SceneView *Compositor::sceneView(BackendOutput *output) const
{
    const auto it = m_outputs.find(output);
    return it == m_outputs.end() ? nullptr : it->second.sceneView.get();
}

static QVariantHash collectCrashInformation(const EglBackend *backend)
{
    const GLPlatform *glPlatform = backend->openglContext()->glPlatform();

    QVariantHash gpuInformation;
    gpuInformation[QStringLiteral("api_type")] = QStringLiteral("OpenGL");
    gpuInformation[QStringLiteral("name")] = QString::fromUtf8(glPlatform->glRendererString());
    if (backend->renderDevice()->drmDevice() && backend->renderDevice()->drmDevice()->pciDeviceInfo()) {
        const auto pciInfo = backend->renderDevice()->drmDevice()->pciDeviceInfo();
        gpuInformation[QStringLiteral("id")] = QString::number(pciInfo->device_id, 16);
        gpuInformation[QStringLiteral("vendor_id")] = QString::number(pciInfo->vendor_id, 16);
    }
    if (glPlatform->driverVersion().isValid()) {
        gpuInformation[QStringLiteral("version")] = glPlatform->driverVersion().toString();
    }

    return gpuInformation;
}

static QList<QByteArray> splitPathList(const QByteArray &input, const char delimiter)
{
    QList<QByteArray> ret;
    QByteArray tmp;
    for (int i = 0; i < input.size(); i++) {
        if (input[i] == delimiter) {
            if (i > 0 && input[i - 1] == '\\') {
                tmp[tmp.size() - 1] = delimiter;
            } else if (!tmp.isEmpty()) {
                ret.append(tmp);
                tmp = QByteArray();
            }
        } else {
            tmp.append(input[i]);
        }
    }
    if (!tmp.isEmpty()) {
        ret.append(tmp);
    }
    return ret;
}

const auto s_drmDevicesEnv = splitPathList(qgetenv("KWIN_DRM_DEVICES"), ':');

static RenderDevice *selectRenderDevice()
{
    for (const QByteArray &path : s_drmDevicesEnv) {
        struct stat buf;
        if (stat(path.data(), &buf) == -1) {
            qCWarning(KWIN_CORE) << "Failed to fstat drm fd" << path;
            continue;
        }
        RenderDevice *device = GpuManager::self()->compatibleRenderDevice(buf.st_rdev);
        if (device) {
            return device;
        }
    }
    if (!s_drmDevicesEnv.isEmpty()) {
        return GpuManager::self()->softwareDevice();
    }

    const auto &devices = GpuManager::self()->renderDevices();
    if (devices.empty()) {
        return nullptr;
    }
    const auto filterOutputs = [](RenderDevice *device) {
        return kwinApp()->outputBackend()->outputs()
            | std::views::filter([device](BackendOutput *output) {
            return output->scanoutDevice()
                && GpuManager::self()->compatibleRenderDevice(&*output->scanoutDevice()) == device;
        })
            | std::ranges::to<QList>();
    };
    std::unordered_map<RenderDevice *, QList<BackendOutput *>> outputs;
    for (const auto &device : devices) {
        outputs[device.get()] = filterOutputs(device.get());
    }

    return std::ranges::min_element(devices, [&outputs](const auto &gpu1, const auto &gpu2) {
        const bool software1 = gpu1->eglDisplay()->isSoftwareRenderer();
        const bool software2 = gpu2->eglDisplay()->isSoftwareRenderer();
        if (software1 != software2) {
            // avoid needing to do software rendering with the primary GPU
            return !software1;
        }

        const auto &outputs1 = outputs[gpu1.get()];
        const auto &outputs2 = outputs[gpu2.get()];
        const size_t internalOutputs1 = std::ranges::count_if(outputs1, &BackendOutput::isInternal);
        const size_t internalOutputs2 = std::ranges::count_if(outputs2, &BackendOutput::isInternal);
        if (internalOutputs1 != internalOutputs2) {
            return internalOutputs1 > internalOutputs2;
        }
        const size_t desktopOutputs1 = std::ranges::count_if(outputs1, std::not_fn(&BackendOutput::isNonDesktop));
        const size_t desktopOutputs2 = std::ranges::count_if(outputs2, std::not_fn(&BackendOutput::isNonDesktop));
        if (desktopOutputs1 != desktopOutputs2) {
            return desktopOutputs1 > desktopOutputs2;
        }
        return outputs1.size() > outputs2.size();
    })->get();
}

bool Compositor::attemptOpenGLCompositing()
{
    RenderDevice *device = m_primaryDevice;
    if (!device) {
        device = selectRenderDevice();
        if (!device) {
            qCWarning(KWIN_CORE, "Found no render device!");
            return false;
        }
        qCDebug(KWIN_CORE, "Chose %s as the primary GPU", qPrintable(device->path()));
    }
    std::unique_ptr<EglBackend> backend = std::make_unique<EglBackend>(device);
    if (!backend->init()) {
        if (!m_primaryDevice) {
            device = GpuManager::self()->softwareDevice();
            backend = std::make_unique<EglBackend>(device);
            if (backend->init()) {
                qCWarning(KWIN_CORE, "Falling back to a software device!");
            } else {
                return false;
            }
        } else {
            qCWarning(KWIN_CORE, "Initializing OpenGL renderer failed!");
            return false;
        }
    }
    m_primaryDevice = device;

    KCrash::setGPUData(collectCrashInformation(backend.get()));

    // We only support the OpenGL 2+ shader API, not GL_ARB_shader_objects
    if (!backend->openglContext()->hasVersion(Version(2, 0))) {
        qCDebug(KWIN_CORE) << "OpenGL 2.0 is not supported";
        return false;
    }
    m_backend = std::move(backend);
    qCDebug(KWIN_CORE) << "OpenGL compositing has been successfully initialized";

    QQuickWindow::setGraphicsApi(QSGRendererInterface::OpenGL);
    return true;
}

void Compositor::createRenderer()
{
    if (!attemptOpenGLCompositing()) {
        qCFatal(KWIN_CORE) << "Couldn't create a renderer. We are going to quit KWin now as it is broken";
    }

    kwinApp()->outputBackend()->createOutputLayers(m_backend.get());
}

void Compositor::start()
{
    if (kwinApp()->isTerminating()) {
        return;
    }
    if (m_state != State::Off) {
        return;
    }

    Q_EMIT aboutToToggleCompositing();
    m_state = State::Starting;

    if (!m_backend) {
        createRenderer();
    }

    const auto &devices = GpuManager::self()->renderDevices();
    for (const auto &device : devices) {
        kwinApp()->scene()->attachRenderer(device.get(), std::make_unique<ItemRendererOpenGL>(device.get()));
        connect(device.get(), &RenderDevice::resetDetected, this, &Compositor::gpuResetDetected);
    }

    handleOutputsChanged();
    connect(workspace(), &Workspace::outputsChanged, this, &Compositor::handleOutputsChanged);
    connect(kwinApp()->outputBackend(), &OutputBackend::outputRemoved, this, &Compositor::removeOutput);

    m_state = State::On;

    // Sets also the 'effects' pointer.
    new EffectsHandler(this, kwinApp()->scene());

    Q_EMIT compositingToggled(true);
}

void Compositor::stop()
{
    if (m_state == State::Off || m_state == State::Stopping) {
        return;
    }
    m_state = State::Stopping;
    Q_EMIT aboutToToggleCompositing();
    Q_EMIT aboutToStop();

    // Some effects might need access to effect windows when they are about to
    // be destroyed, for example to unreference deleted windows, so we have to
    // make sure that effect windows outlive effects.
    delete effects;
    effects = nullptr;

    disconnect(workspace(), &Workspace::outputsChanged, this, &Compositor::handleOutputsChanged);
    disconnect(kwinApp()->outputBackend(), &OutputBackend::outputRemoved, this, &Compositor::removeOutput);

    const auto loops = m_outputs | std::views::keys | std::ranges::to<QList>();
    for (BackendOutput *output : loops) {
        removeOutput(output);
    }

    const auto &devices = GpuManager::self()->renderDevices();
    for (const auto &device : devices) {
        kwinApp()->scene()->detachRenderer(device.get());
        disconnect(device.get(), &RenderDevice::resetDetected, this, &Compositor::gpuResetDetected);
    }

    kwinApp()->outputBackend()->destroyOutputLayers();
    m_backend.reset();

    m_state = State::Off;
    Q_EMIT compositingToggled(false);
}

void Compositor::gpuResetDetected()
{
    m_resetTimer->start();
}

static bool isTearingRequested(const Item *item)
{
    if (item->presentationHint() == PresentationModeHint::Async) {
        return true;
    }

    const auto childItems = item->childItems();
    return std::ranges::any_of(childItems, [](const Item *childItem) {
        return isTearingRequested(childItem);
    });
}

static Rect mapGlobalLogicalToOutputDeviceCoordinates(SceneView *primaryView, const RectF &logicalGeometry, LogicalOutput *logicalOutput, BackendOutput *backendOutput)
{
    const Rect localDevice = logicalGeometry.scaled(backendOutput->scale()).rounded();
    const QPoint scaledOutputPos = (primaryView->viewport().topLeft() * backendOutput->scale()).toPoint();
    return backendOutput->transform().map(localDevice.translated(backendOutput->deviceOffset() - scaledOutputPos), backendOutput->pixelSize());
}

static Rect mapItemToOutputDeviceCoordinates(Item *item, SceneView *primaryView, LogicalOutput *logicalOutput, BackendOutput *backendOutput)
{
    return mapGlobalLogicalToOutputDeviceCoordinates(primaryView, item->mapToView(item->rect(), primaryView), logicalOutput, backendOutput);
}

static bool prepareDirectScanout(SceneView *primaryView, RenderView *view,
                                 LogicalOutput *logicalOutput, BackendOutput *backendOutput,
                                 const std::shared_ptr<OutputFrame> &frame)
{
    if (!view->isVisible() || !view->layer()->scanoutDevice()) {
        return false;
    }
    const auto layer = view->layer();
    const auto candidate = view->scanoutCandidate();
    layer->setScanoutCandidate(candidate);
    if (!candidate) {
        return false;
    }
    const auto buffer = candidate->buffer();
    if (!buffer) {
        return false;
    }
    const auto attrs = buffer->dmabufAttributes();
    if (!attrs) {
        return false;
    }
    const auto compatibleDevice = GpuManager::self()->compatibleRenderDevice(layer->scanoutDevice());
    if (attrs->device != layer->scanoutDevice()->deviceId() && (!compatibleDevice || attrs->device != compatibleDevice->deviceId())) {
        // Disallow direct scanout between GPUs, as
        // - there are some significant driver bugs with direct scanout from other GPUs,
        //   like https://gitlab.freedesktop.org/drm/amd/-/issues/2075
        // - with implicit modifiers, direct scanout on secondary GPUs
        //   is also very unlikely to yield the correct results.
        // - requesting clients to re-allocate from an incompatible device can trigger
        //   driver bugs as well (like rendering freezing on Nvidia, when asked to
        //   re-allocate for an integrated GPU)
        return false;
    }

    const auto info = FormatInfo::get(attrs->format);
    const auto bufferType = info->floatingPoint ? ColorPipeline::InputType::FloatingPoint : ColorPipeline::InputType::FixedPoint;

    layer->setTargetRect(mapItemToOutputDeviceCoordinates(candidate, primaryView, logicalOutput, backendOutput));

    layer->setEnabled(true);
    layer->setSourceRect(candidate->bufferSourceBox());
    layer->setBufferTransform(candidate->bufferTransform());
    layer->setOffloadTransform(candidate->bufferTransform().combine(backendOutput->transform().inverted()));
    layer->setColor(candidate->colorDescription(), candidate->renderingIntent(), ColorPipeline::create(candidate->colorDescription(), backendOutput->layerBlendingColor(), candidate->renderingIntent(), bufferType));
    if (!layer->earlyScanoutChecks()) {
        return false;
    }
    const bool tearing = frame->presentationMode() == PresentationMode::Async || frame->presentationMode() == PresentationMode::AdaptiveAsync;
    const auto formats = tearing ? layer->supportedAsyncDrmFormats() : layer->supportedDrmFormats();
    if (!formats.containsFormat(attrs->format, attrs->modifier) || !layer->importScanoutBuffer(candidate->buffer(), candidate->syncFd().duplicate(), frame)) {
        candidate->setScanoutHint(layer->scanoutDevice(), formats);
        return false;
    }
    return true;
}

static std::optional<OutputLayerBeginFrameInfo> prepareRendering(SceneView *sceneView, RenderView *view,
                                                                 LogicalOutput *logicalOutput,
                                                                 BackendOutput *backendOutput,
                                                                 uint32_t requiredAlphaBits,
                                                                 const std::shared_ptr<OutputFrame> &frame)
{
    if (!view->isVisible()) {
        return std::nullopt;
    }
    auto nativeRect = mapGlobalLogicalToOutputDeviceCoordinates(sceneView, view->viewport(), logicalOutput, backendOutput);
    // we need to render black bars for mirroring,
    // so add the relevant area to the source and target rect
    const QSize renderOffset = backendOutput->transform().map(QSize(view->renderOffset().x(), view->renderOffset().y()));
    nativeRect.adjust(-renderOffset.width(), -renderOffset.height(), renderOffset.width(), renderOffset.height());
    if ((nativeRect & Rect(QPoint(), backendOutput->modeSize())).isEmpty()) {
        return std::nullopt;
    }

    const auto layer = view->layer();
    const double reference = backendOutput->colorDescription()->referenceLuminance();
    const double maxOutputLuminance = backendOutput->colorDescription()->maxHdrLuminance().value_or(reference);
    const double usedMaxLuminance = std::min(view->desiredHdrHeadroom() * reference, maxOutputLuminance);
    layer->setSourceRect(Rect(QPoint(0, 0), nativeRect.size()));
    layer->setTargetRect(nativeRect);
    layer->setHotspot(backendOutput->transform().map(view->hotspot() * view->scale(), nativeRect.size()));
    layer->setEnabled(true);
    layer->setOffloadTransform(OutputTransform::Normal);
    layer->setBufferTransform(backendOutput->transform());
    layer->setColor(backendOutput->layerBlendingColor()->withHdrMetadata(reference, usedMaxLuminance), RenderingIntent::AbsoluteColorimetricNoAdaptation, ColorPipeline{});
    layer->setRequiredAlphaBits(requiredAlphaBits);
    return layer->beginFrame(frame.get());
}

static bool renderLayer(RenderView *view,
                        LogicalOutput *logicalOutput,
                        BackendOutput *backendOutput,
                        const OutputLayerBeginFrameInfo &beginInfo,
                        const std::shared_ptr<OutputFrame> &frame)
{
    auto [sync, repaint] = view->paint(beginInfo, view->renderOffset(), frame.get());
    return view->layer()->endFrame(repaint, std::move(sync), frame.get());
}

static OutputLayer *findLayer(std::span<OutputLayer *const> layers, OutputLayerType type)
{
    const auto it = std::ranges::find_if(layers, [type](OutputLayer *layer) {
        return layer->type() == type;
    });
    return it == layers.end() ? nullptr : *it;
}

/**
 * items and layers need to be sorted top to bottom
 */
static std::optional<std::unordered_map<OutputLayer *, Item *>> assignLayers(RenderView *sceneView, std::span<Item *const> items, std::span<OutputLayer *const> layers)
{
    if (layers.empty() || items.empty()) {
        return std::nullopt;
    }
    auto layerIt = layers.begin();
    int zpos = (*layerIt)->maxZpos();
    std::unordered_map<OutputLayer *, Item *> ret;
    for (auto itemIt = items.begin(); itemIt != items.end();) {
        Item *item = *itemIt;
        if (layerIt == layers.end()) {
            return std::nullopt;
        }
        OutputLayer *layer = *layerIt;
        const int nextZpos = std::min(zpos, layer->maxZpos());
        if (layer->minZpos() > nextZpos) {
            layerIt++;
            continue;
        }
        if (layer->type() == OutputLayerType::CursorOnly && qobject_cast<CursorItem *>(item) == nullptr) {
            layerIt++;
            continue;
        }
        const auto recommendedSizes = layer->recommendedSizes();
        if (!recommendedSizes.isEmpty()) {
            // it's likely that sizes other than the recommended ones won't work
            const bool compositingAllowed = qobject_cast<CursorItem *>(item) != nullptr;
            const RectF sceneRect = item->mapToView(compositingAllowed ?  item->boundingRect() : item->rect(), sceneView);
            const Rect deviceRect = sceneRect.translated(-sceneView->viewport().topLeft()).scaled(sceneView->scale()).rounded();
            const bool hasFittingSize = std::ranges::any_of(recommendedSizes, [compositingAllowed, deviceRect](const QSize &size) {
                if (compositingAllowed) {
                    return deviceRect.size().width() <= size.width()
                        && deviceRect.size().height() <= size.height();
                } else {
                    return deviceRect.size() == size;
                }
            });
            if (!hasFittingSize) {
                layerIt++;
                continue;
            }
        }
        layer->setZpos(nextZpos);
        ret[layer] = item;
        itemIt++;
        layerIt++;
        zpos = nextZpos - 1;
    }
    const bool primaryUsed = std::ranges::any_of(ret, [](const auto &pair) {
        return pair.first->type() == OutputLayerType::Primary;
    });
    if (primaryUsed) {
        return ret;
    }
    // the primary plane *must* be used, so swap a different layer out for it
    const auto primary = findLayer(layers, OutputLayerType::Primary);
    Q_ASSERT(primary);
    auto sortedLayers = ret | std::views::keys | std::ranges::to<QList>();
    std::ranges::sort(sortedLayers, [](OutputLayer *left, OutputLayer *right) {
        return left->zpos() < right->zpos();
    });
    for (ssize_t i = 0; i < sortedLayers.size(); i++) {
        // the primary layer has to fit in between the previous
        // and the next layer
        if (i > 0) {
            OutputLayer *previous = sortedLayers[i - 1];
            if (primary->maxZpos() < previous->zpos()) {
                continue;
            }
        }
        if (i < sortedLayers.size() - 1) {
            OutputLayer *next = sortedLayers[i + 1];
            if (primary->minZpos() > next->zpos()) {
                continue;
            }
        }
        primary->setZpos(std::clamp(sortedLayers[i]->zpos(), primary->minZpos(), primary->maxZpos()));
        Item *item = ret[sortedLayers[i]];
        ret.erase(sortedLayers[i]);
        ret[primary] = item;
        return ret;
    }
    return std::nullopt;
}

std::pair<QList<Compositor::LayerData>, std::expected<void, OutputError>> Compositor::setupLayers(OutputState &state,
                                                                                                  LogicalOutput *logicalOutput,
                                                                                                  BackendOutput *backendOutput,
                                                                                                  const QList<OutputLayer *> &outputLayers,
                                                                                                  const std::unordered_map<OutputLayer *, Item *> &assignments,
                                                                                                  const std::shared_ptr<OutputFrame> &frame,
                                                                                                  std::unordered_set<OutputLayer *> &toUpdate)
{
    QList<OutputLayer *> unusedOutputLayers = outputLayers;
    QList<LayerData> layers;
    SceneView *sceneView = state.sceneView.get();

    auto sortedLayers = assignments | std::views::keys | std::ranges::to<QList>();
    std::ranges::sort(sortedLayers, [](OutputLayer *left, OutputLayer *right) {
        return left->zpos() < right->zpos();
    });

    // every item below the scene needs to be treated as an underlay
    bool underlay = std::ranges::any_of(assignments | std::views::values, [](Item *item) {
        return item == kwinApp()->scene()->containerItem();
    });
    for (auto it = sortedLayers.begin(); it != sortedLayers.end(); it++) {
        OutputLayer *layer = *it;
        Item *item = assignments.at(layer);
        const bool isCursor = qobject_cast<CursorItem *>(item) != nullptr;
        const bool isScene = item == kwinApp()->scene()->containerItem();
        if (isScene) {
            sceneView->setLayer(layer);
            underlay = false;
            layers.push_back(LayerData{
                .view = sceneView,
                .directScanout = false,
                .directScanoutOnly = false,
                .highPriority = true,
                .requiredAlphaBits = 0,
            });
            if (it != sortedLayers.begin()) {
                // require more alpha bits for the scene if there is an underlay,
                // otherwise shadows from windows on top of the underlay will look terrible
                // TODO also make sure we still use more than 8 color bits when possible?
                layers.back().requiredAlphaBits = 8;
            }
            state.overlayViews.erase(layer);
            state.overlayTimers.erase(layer);
            unusedOutputLayers.removeOne(layer);
            continue;
        }
        auto &view = state.overlayViews[layer];
        if (!view || view->item() != item) {
            if (isCursor) {
                // special handling for the cursor
                view = std::make_unique<ItemTreeView>(sceneView, item, logicalOutput, backendOutput, layer, state.loop.get());
                const auto &timer = state.overlayTimers[layer] = std::make_unique<QTimer>();
                timer->setSingleShot(true);
                timer->setInterval(0);

                connect(layer, &OutputLayer::repaintScheduled, timer.get(), qOverload<>(&QTimer::start));
                connect(timer.get(), &QTimer::timeout, view.get(), [logicalOutput, backendOutput, loop = state.loop.get(), sceneView, cursorView = view.get()]() {
                    // this just deals with moving the plane asynchronously, for improved latency.
                    // enabling and disabling the cursor image still happen in composite()
                    const auto outputLayer = cursorView->layer();
                    if (!outputLayer->isEnabled()
                        || !outputLayer->deviceRepaints().isEmpty()
                        || !cursorView->isVisible()) {
                        // composite() handles this
                        return;
                    }
                    std::optional<std::chrono::nanoseconds> maxVrrCursorDelay;
                    if (loop->repaintDriver()) {
                        const auto effectiveMinRate = backendOutput->minVrrRefreshRateHz().transform([](uint32_t value) {
                            // this is intentionally using a tiny bit higher refresh rate than the minimum
                            // so that slight differences in timing don't drop us below the minimum
                            return value + 2;
                        }).value_or(30);
                        maxVrrCursorDelay = std::chrono::nanoseconds(1'000'000'000) / std::max(effectiveMinRate, 30u);
                    }
                    outputLayer->setTargetRect(mapGlobalLogicalToOutputDeviceCoordinates(sceneView, cursorView->viewport(), logicalOutput, backendOutput));
                    outputLayer->setEnabled(true);
                    auto frame = std::make_shared<OutputFrame>(loop, backendOutput->refreshDuration());
                    frame->setScheduledByRenderloop(false);
                    if (cursorView->needsRepaint()) {
                        auto info = prepareRendering(sceneView, cursorView, logicalOutput, backendOutput, 8, frame);
                        if (!info) {
                            return;
                        }
                        if (!renderLayer(cursorView, logicalOutput, backendOutput, *info, frame)) {
                            return;
                        }
                    }
                    if (backendOutput->presentAsync(outputLayer, maxVrrCursorDelay, frame)) {
                        // prevent composite() from also pushing an update with the cursor layer
                        // to avoid adding cursor updates that are synchronized with primary layer updates
                        outputLayer->takeDeviceRepaints();
                    }
                });
            } else {
                view = std::make_unique<ItemView>(sceneView, item, logicalOutput, backendOutput, layer, state.loop.get());
                state.overlayTimers.erase(layer);
            }
        } else {
            const auto it = state.overlayTimers.find(layer);
            if (it != state.overlayTimers.end()) {
                it->second->stop();
            }
        }
        layers.push_back(LayerData{
            .view = view.get(),
            .directScanout = !isCursor,
            .directScanoutOnly = !isCursor,
            .highPriority = isCursor,
            .requiredAlphaBits = isCursor ? 8u : 0u,
        });
        view->setUnderlay(underlay);
        unusedOutputLayers.removeOne(layer);
    }

    // disable entirely unused output layers
    for (OutputLayer *layer : unusedOutputLayers) {
        state.overlayViews.erase(layer);
        state.overlayTimers.erase(layer);
        layer->setEnabled(false);
        // TODO only add the layer to `toUpdate` when necessary
        toUpdate.insert(layer);
    }

    // If a single layer covers the whole output, try to move the trailing encode of its color
    // pipeline (the panel OETF, which the plane's own gamma often can't represent) to the
    // output's post blending stage, by re-targeting the layer at a linear intermediate
    // colorspace. That keeps the layer on direct scanout instead of falling back to shader
    // composition. It's only safe with a single layer though, as the post blending stage
    // applies to the whole output
    bool postBlendOffloaded = false;
    if (layers.size() == 1 && layers[0].directScanout) {
        RenderView *const view = layers[0].view;
        SurfaceItem *const candidate = view->layer()->scanoutDevice() ? view->scanoutCandidate() : nullptr;
        // note that layerBlendingColor may already be an intermediate from the last frame's offload
        const auto baseBlend = backendOutput->blendingColor();
        if (candidate && !ColorPipeline::create(candidate->colorDescription(), baseBlend, candidate->renderingIntent(), ColorPipeline::InputType::FixedPoint).isIdentity()) {
            const auto linearBlend = baseBlend->withTransferFunction(TransferFunction(TransferFunction::linear, 0, baseBlend->transferFunction().maxLuminance));
            // the output merges this before its own post blending color management, so that the
            // shared blend space encode cancels and the panel OETF ends up after blending
            const auto postBlend = ColorPipeline::create(linearBlend, baseBlend, RenderingIntent::AbsoluteColorimetricNoAdaptation, ColorPipeline::InputType::FixedPoint);
            postBlendOffloaded = backendOutput->setPostBlendPipeline(postBlend, linearBlend);
        }
    }
    if (!postBlendOffloaded) {
        backendOutput->resetPostBlendPipeline();
    }

    // import buffers and prepare rendering
    for (auto &layer : layers) {
        if (layer.directScanout && !prepareDirectScanout(sceneView, layer.view, logicalOutput, backendOutput, frame)) {
            return std::make_pair(layers, std::unexpected(OutputError{
                                              .code = OutputErrorCode::Other,
                                              .message = QStringLiteral("preparing direct scanout failed"),
                                          }));
        }
    }
    for (auto &layer : layers) {
        if (layer.directScanout) {
            continue;
        }
        layer.beginInfo = prepareRendering(sceneView, layer.view, logicalOutput, backendOutput, layer.requiredAlphaBits, frame);
        if (!layer.beginInfo) {
            return std::make_pair(layers, std::unexpected(OutputError{
                                              .code = OutputErrorCode::Other,
                                              .message = QStringLiteral("preparing rendering failed"),
                                          }));
        }
    }

    // non-VSync presentation modes may not always work,
    // so downgrade it to simple modes if necessary
    frame->setPresentationMode(frame->desiredPresentationMode());
    auto result = backendOutput->testPresentation(frame);
    if (!result && frame->presentationMode() == PresentationMode::AdaptiveAsync) {
        frame->setPresentationMode(PresentationMode::AdaptiveSync);
        result = backendOutput->testPresentation(frame);
    }
    if (!result && frame->presentationMode() != PresentationMode::VSync) {
        frame->setPresentationMode(PresentationMode::VSync);
        result = backendOutput->testPresentation(frame);
    }

    return std::make_pair(layers, result);
}

static SurfaceItem *selectRepaintDriver(LogicalOutput *logicalOutput, Item *item, std::chrono::steady_clock::time_point timestamp)
{
    const auto childItems = item->sortedChildItems();
    auto childIt = childItems.rbegin();
    for (; childIt != childItems.rend(); childIt++) {
        Item *child = *childIt;
        if (child->z() < 0) {
            break;
        }
        if (SurfaceItem *ret = selectRepaintDriver(logicalOutput, child, timestamp)) {
            return ret;
        }
    }

    // TODO add frame time estimation to non-surface items?
    SurfaceItem *surface = qobject_cast<SurfaceItem *>(item);

    const RectF geo = item->mapToScene(item->rect());
    const bool suitable = geo.intersects(logicalOutput->geometryF())
        && surface
        && surface->recursiveFrameTimeEstimation(timestamp).transform([](const auto t) {
        return t <= std::chrono::nanoseconds(1'000'000'000) / 30;
    }).value_or(false);
    if (suitable) {
        return surface;
    }

    for (; childIt != childItems.rend(); childIt++) {
        Item *child = *childIt;
        if (SurfaceItem *ret = selectRepaintDriver(logicalOutput, child, timestamp)) {
            return ret;
        }
    }
    return nullptr;
}

static Item *selectRepaintDriver(RenderLoop *renderLoop, LogicalOutput *logicalOutput)
{
    const bool vrr = renderLoop->presentationMode() == PresentationMode::AdaptiveSync || renderLoop->presentationMode() == PresentationMode::AdaptiveAsync;
    const bool tearing = renderLoop->presentationMode() == PresentationMode::Async || renderLoop->presentationMode() == PresentationMode::AdaptiveAsync;
    if (!vrr && !tearing) {
        return nullptr;
    }
    if (!workspace()->activeWindow()) {
        return nullptr;
    }
    return selectRepaintDriver(logicalOutput, workspace()->activeWindow()->surfaceItem(),
                               std::chrono::steady_clock::time_point(renderLoop->nextPresentationTimestamp()));
}

void Compositor::composite(RenderLoop *renderLoop)
{
    WorkspaceScene *scene = kwinApp()->scene();
    BackendOutput *output = findOutput(renderLoop);
    LogicalOutput *logicalOutput = workspace()->findOutput(output);
    auto &state = m_outputs[output];
    SceneView *primaryView = state.sceneView.get();
    fTraceDuration("Paint (", output->name(), ")");

    // This must come first.
    renderLoop->prepareNewFrame();
    primaryView->setNextPresentationTimestamp(renderLoop->nextPresentationTimestamp(), output->refreshRate(), renderLoop->repaintDriver());

    if (m_renderLoopDrivenAnimationDriver->isRunning()) {
        m_renderLoopDrivenAnimationDriver->advanceToNextFrame(renderLoop->nextPresentationTimestamp());
    }

    auto totalTimeQuery = std::make_unique<CpuRenderTimeQuery>();
    auto frame = std::make_shared<OutputFrame>(renderLoop, output->refreshDuration());
    std::optional<double> desiredArtificalHdrHeadroom;

    // brightness animations should be skipped when
    // - the output is new, and we didn't have the output configuration applied yet
    // - there's not enough steps to do a smooth animation
    // - the brightness device is external, most of them do an animation on their own
    if (!output->currentBrightness().has_value()
        || (!output->highDynamicRange() && output->brightnessDevice() && !output->isInternal())
        || (!output->highDynamicRange() && output->brightnessDevice() && output->brightnessDevice()->brightnessSteps() < 5)) {
        frame->setBrightness(output->brightnessSetting());
    } else {
        // animate much slower for automatic brightness
        double changePerSecond = 3;
        if (output->lastBrightnessAdjustmentReason() == BackendOutput::BrightnessReason::AutomaticBrightness) {
            if (output->brightnessSetting() < output->currentBrightness()) {
                // brightness should be reduced slowly, or it'll be annoying
                changePerSecond = 0.1;
            } else {
                // but increased more quickly, so that you can still read your screen
                changePerSecond = 0.5;
            }
        }
        const double maxChangePerFrame = changePerSecond * 1'000.0 / renderLoop->refreshRate();
        // brightness perception is non-linear, gamma 2.2 encoding *roughly* represents that
        const double current = std::pow(*output->currentBrightness(), 1.0 / 2.2);
        frame->setBrightness(std::pow(std::clamp(std::pow(output->brightnessSetting(), 1.0 / 2.2), current - maxChangePerFrame, current + maxChangePerFrame), 2.2));
    }
    // always animate the dimming factor
    const double maxDimChange = 0.5 * 1'000.0 / renderLoop->refreshRate();
    // undim more quickly to not get into the way of using the system again after it's been idle.
    const double maxUndimChange = 6 * maxDimChange;
    frame->setDimmingFactor(std::clamp(output->dimming(), output->currentDimming() - maxDimChange, output->currentDimming() + maxUndimChange));

    Window *const activeWindow = workspace()->activeWindow();
    SurfaceItem *const activeFullscreenItem = activeWindow && activeWindow->isFullScreen() && activeWindow->frameGeometry().intersects(primaryView->viewport()) ? activeWindow->surfaceItem() : nullptr;
    frame->setContentType(activeWindow && activeFullscreenItem ? activeFullscreenItem->contentType() : ContentType::None);

    const bool wantsAdaptiveSync = activeWindow && activeWindow->frameGeometry().intersects(primaryView->viewport()) && activeWindow->wantsAdaptiveSync();
    const bool vrr = (output->capabilities() & BackendOutput::Capability::Vrr) && (output->vrrPolicy() == VrrPolicy::Always || (output->vrrPolicy() == VrrPolicy::Automatic && wantsAdaptiveSync));
    const bool tearing = (output->capabilities() & BackendOutput::Capability::Tearing) && options->allowTearing() && activeFullscreenItem && activeWindow->wantsTearing(isTearingRequested(activeFullscreenItem));
    if (vrr) {
        frame->setDesiredPresentationMode(tearing ? PresentationMode::AdaptiveAsync : PresentationMode::AdaptiveSync);
    } else {
        frame->setDesiredPresentationMode(tearing ? PresentationMode::Async : PresentationMode::VSync);
    }

    primaryView->prePaint(frame.get());

    // slowly adjust the artificial HDR headroom for the next frame. Note that
    // - this has to happen (right) after prePaint, so that the scene's stacking order is valid
    // - this is only done for internal displays, because external displays usually apply slow animations to brightness changes
    if (!output->highDynamicRange() && output->brightnessDevice() && output->currentBrightness() && output->isInternal()) {
        const auto desiredHdrHeadroom = output->edrPolicy() == BackendOutput::EdrPolicy::Always ? primaryView->desiredHdrHeadroom() : 1.0;
        // the higher this is, the more likely the user is to notice the change in backlight brightness
        // at the same time, if it's too low, it takes ages until the user sees the HDR effect
        constexpr double changePerSecond = 0.5;
        desiredArtificalHdrHeadroom = std::clamp(desiredHdrHeadroom, 1.0, output->maxPossibleArtificialHdrHeadroom());
        const double changePerFrame = changePerSecond * double(frame->refreshDuration().count()) / 1'000'000'000;
        const double newHeadroom = std::clamp(*desiredArtificalHdrHeadroom, output->artificialHdrHeadroom() - changePerFrame, output->artificialHdrHeadroom() + changePerFrame);
        frame->setArtificialHdrHeadroom(newHeadroom);
    } else {
        frame->setArtificialHdrHeadroom(1);
    }

    QList<OutputLayer *> unusedOutputLayers = output->compatibleOutputLayers();

    const bool overlaysAllowed = m_allowOverlaysEnv.value_or(output->recommendsOverlayUse());
    QList<OutputLayer *> allowedOutputLayers = unusedOutputLayers | std::views::filter([&](OutputLayer *layer) {
        return (!state.brokenCursor || layer->type() != OutputLayerType::CursorOnly)
            && (overlaysAllowed || layer->type() != OutputLayerType::GenericLayer);
    }) | std::ranges::to<QList>();
    std::ranges::sort(allowedOutputLayers, [](OutputLayer *left, OutputLayer *right) {
        return left->maxZpos() > right->maxZpos();
    });
    const QList<Item *> layerCandidates = scene->layerCandidates(allowedOutputLayers.size());
    auto idealLayerAssignments = assignLayers(primaryView, layerCandidates, allowedOutputLayers);

    // fallback 1
    auto scenePlusCursor = layerCandidates | std::views::filter([](Item *item) {
        return qobject_cast<CursorItem *>(item) != nullptr;
    }) | std::ranges::to<QList>();
    scenePlusCursor.push_back(scene->containerItem());
    if (!idealLayerAssignments.has_value()) {
        idealLayerAssignments = assignLayers(primaryView, scenePlusCursor, allowedOutputLayers);
    }

    // fallback 2
    QList<Item *> sceneOnly{scene->containerItem()};
    if (!idealLayerAssignments.has_value()) {
        idealLayerAssignments = assignLayers(primaryView, sceneOnly, allowedOutputLayers);
        // this must always work
        Q_ASSERT(idealLayerAssignments.has_value());
    }

    std::unordered_set<OutputLayer *> toUpdate;
    auto [layers, result] = setupLayers(state, logicalOutput, output, allowedOutputLayers,
                                        *idealLayerAssignments, frame, toUpdate);

    // test and downgrade the configuration until the test is successful
    if (!result) {
        // first, fall back to composited primary + hardware cursor, if that's not already done
        const bool fallback1 = layers.size() <= 2 && std::ranges::all_of(layers, [](const LayerData &layer) {
            return layer.highPriority;
        });
        if (!fallback1) {
            idealLayerAssignments = assignLayers(primaryView, scenePlusCursor, allowedOutputLayers);
            std::tie(layers, result) = setupLayers(state, logicalOutput, output, allowedOutputLayers,
                                                   *idealLayerAssignments, frame, toUpdate);
        }

        // if this still doesn't work, fall back to primary only
        const bool fallback2 = layers.size() == 1 && layers.front().view == primaryView;
        if (!result && !fallback2) {
            idealLayerAssignments = assignLayers(primaryView, sceneOnly, allowedOutputLayers);
            std::tie(layers, result) = setupLayers(state, logicalOutput, output, allowedOutputLayers,
                                                   *idealLayerAssignments, frame, toUpdate);
        }
    }

    const auto renderLayers = [&]() -> std::expected<void, OutputError> {
        for (auto &layer : layers) {
            if (!layer.view->layer()->needsRepaint()) {
                continue;
            }
            toUpdate.insert(layer.view->layer());
            if (layer.view->layer()->isEnabled() && !layer.directScanout) {
                if (!renderLayer(layer.view, logicalOutput, output, *layer.beginInfo, frame)) {
                    return std::unexpected(OutputError{
                        .code = OutputErrorCode::Other,
                        .message = QStringLiteral("Rendering a layer failed"),
                    });
                }
            }
        }
        return {};
    };
    const auto present = [&]() {
        // TODO make Output::present take a set instead of a list
        return output->present(toUpdate | std::ranges::to<QList>(), frame);
    };

    // now actually render the layers that need rendering
    if (result) {
        // before rendering, enable and disable all the views that need it,
        // which may add repaints to other layers
        for (auto &layer : layers) {
            layer.view->setExclusive(layer.view->layer()->isEnabled());
        }

        // Note that effects may schedule repaints while rendering
        renderLoop->newFramePrepared();
        result = renderLayers();
    } else {
        renderLoop->newFramePrepared();
    }

    // NOTE that this does not count the time spent in BackendOutput::present,
    // but the drm backend, where that's necessary, tracks that time itself
    totalTimeQuery->end();
    frame->addRenderTimeQuery(std::move(totalTimeQuery));
    result = result.and_then(present);
    if (!result) {
        // legacy modesetting can't do (useful) presentation tests
        // and even with atomic modesetting, drivers are buggy and atomic tests
        // sometimes have false positives

        // same fallbacks as above:
        // first, fall back to composited primary + hardware cursor, if that's not already done
        const bool fallback1 = layers.size() <= 2 && std::ranges::all_of(layers, [](const LayerData &layer) {
            return layer.highPriority;
        });
        if (!fallback1) {
            idealLayerAssignments = assignLayers(primaryView, scenePlusCursor, allowedOutputLayers);
            std::tie(layers, result) = setupLayers(state, logicalOutput, output, allowedOutputLayers, *idealLayerAssignments, frame, toUpdate);
            result = result.and_then(renderLayers).and_then(present);
        }

        // if this still doesn't work, fall back to primary only
        const bool fallback2 = layers.size() == 1 && layers.front().view == primaryView;
        if (!result && !fallback2) {
            idealLayerAssignments = assignLayers(primaryView, sceneOnly, allowedOutputLayers);
            std::tie(layers, result) = setupLayers(state, logicalOutput, output, allowedOutputLayers, *idealLayerAssignments, frame, toUpdate);
            result = result.and_then(renderLayers).and_then(present);
            if (result && !fallback1) {
                // Disabling the cursor layer helped... so disable it permanently,
                // to prevent constantly attempting to render the hardware cursor again.
                // This should only ever happen with legacy modesetting, where
                // presentation can't be tested.
                // TODO move this to the drm backend?
                qCWarning(KWIN_CORE, "Disabling hardware cursor because of presentation failure");
                state.brokenCursor = true;
            }
        }
    }

    scene->frame(primaryView, frame.get());
    primaryView->postPaint();

    // the layers have to stay valid until after postPaint, so this needs to happen after it
    if (!result) {
        qCWarning(KWIN_CORE, "Failed to find a working output layer configuration for %s: %s", qPrintable(output->name()), qPrintable(result.error().message));
        qCWarning(KWIN_CORE, "Enabled layers:");
        for (const auto &layer : layers) {
            if (!layer.view->layer()->isEnabled()) {
                continue;
            }
            qCWarning(KWIN_CORE) << "src" << layer.view->layer()->sourceRect() << "-> dst" << layer.view->layer()->targetRect();
        }
        output->repairPresentation();
    }

    renderLoop->setRepaintDriver(selectRepaintDriver(renderLoop, logicalOutput));

    const bool forceRepaintForBrightness = (frame->brightness() && std::abs(*frame->brightness() - output->brightnessSetting()) > 0.001)
        || (desiredArtificalHdrHeadroom && frame->artificialHdrHeadroom() && std::abs(*frame->artificialHdrHeadroom() - *desiredArtificalHdrHeadroom) > 0.001);
    const bool forceRepaintForDimming = frame->dimmingFactor() && std::abs(*frame->dimmingFactor() - output->currentDimming()) > 0.001;

    const bool forceRepaintForOffscreenAnimations = m_renderLoopDrivenAnimationDriver->isRunning();

    if (forceRepaintForBrightness || forceRepaintForOffscreenAnimations || forceRepaintForDimming) {
        // we're currently running an animation to change the brightness
        renderLoop->scheduleRepaint();
    }
}

void Compositor::handleOutputsChanged()
{
    for (auto &[output, state] : m_outputs) {
        disconnect(output, nullptr, this, nullptr);
    }
    m_outputs.clear();
    const auto outputs = kwinApp()->outputBackend()->outputs();
    for (BackendOutput *output : outputs) {
        if (LogicalOutput *logicalOutput = workspace()->findOutput(output)) {
            addOutput(logicalOutput, output);
        }
    }
    updateDpmsState();
}

void Compositor::addOutput(LogicalOutput *logicalOutput, BackendOutput *backendOutput)
{
    if (backendOutput->isPlaceholder()) {
        return;
    }
    assignOutputLayers(logicalOutput, backendOutput);
    connect(backendOutput, &BackendOutput::dpmsModeChanged, this, &Compositor::updateDpmsState);
}

void Compositor::removeOutput(BackendOutput *output)
{
    if (output->isPlaceholder()) {
        return;
    }
    disconnect(output, nullptr, this, nullptr);
    m_outputs.erase(output);
}

void Compositor::assignOutputLayers(LogicalOutput *logicalOutput, BackendOutput *backendOutput)
{
    const auto layers = backendOutput->compatibleOutputLayers();
    const auto primaryLayer = findLayer(layers, OutputLayerType::Primary);
    Q_ASSERT(primaryLayer);
    auto &state = m_outputs[backendOutput];
    if (!state.loop) {
        state.loop = std::make_unique<RenderLoop>();
        connect(state.loop.get(), &RenderLoop::frameRequested, this, &Compositor::handleFrameRequested);
    }
    if (state.sceneView) {
        state.sceneView->setLayer(primaryLayer);
    } else {
        state.sceneView = std::make_unique<SceneView>(kwinApp()->scene(), logicalOutput, backendOutput, primaryLayer, m_primaryDevice, state.loop.get());
        state.sceneView->setScale(backendOutput->scale());
        state.sceneView->setRenderOffset(backendOutput->deviceOffset());
        const auto updateViewport = [view = state.sceneView.get(), logicalOutput, backendOutput]() {
            // this matches how the renderer snaps elements to the pixel grid
            Rect scaled = logicalOutput->geometryF().scaled(backendOutput->scale()).rounded();
            if (const auto tileInfo = backendOutput->tileInfo(); tileInfo && workspace()->primaryTileGroupOutput(tileInfo->groupId)) {
                const RectF relative = backendOutput->transform().inverted().map(tileInfo->relativeGeometry(), QSizeF(1, 1));
                const int32_t x = std::round(scaled.x() + scaled.width() * relative.x());
                const int32_t y = std::round(scaled.y() + scaled.height() * relative.y());
                const int32_t w = std::round(scaled.width() * relative.width());
                const int32_t h = std::round(scaled.height() * relative.height());
                scaled = Rect(x, y, w, h);
            }
            view->setViewport(scaled.scaled(1.0 / backendOutput->scale()));
        };
        updateViewport();
        connect(logicalOutput, &LogicalOutput::geometryChanged, state.sceneView.get(), updateViewport);
        connect(backendOutput, &BackendOutput::scaleChanged, state.sceneView.get(), [view = state.sceneView.get(), backendOutput]() {
            view->setScale(backendOutput->scale());
        });
        connect(backendOutput, &BackendOutput::deviceOffsetChanged, state.sceneView.get(), [view = state.sceneView.get(), backendOutput]() {
            view->setRenderOffset(backendOutput->deviceOffset());
        });
    }
    // will be re-assigned in the next composite() pass
    state.overlayViews.clear();
    state.overlayTimers.clear();

    state.loop->setMaxPendingFrameCount(backendOutput->maxPendingFrameCount());
    state.loop->setRefreshRate(backendOutput->refreshRate());
    state.loop->setName(backendOutput->name());
    state.loop->scheduleRepaint();
}

void Compositor::updateDpmsState()
{
    for (auto &[output, state] : m_outputs) {
        const bool off = output->dpmsMode() == BackendOutput::DpmsMode::Off;
        if (off == state.dpmsOff) {
            continue;
        }
        state.dpmsOff = off;
        if (off) {
            state.loop->inhibit();
        } else {
            state.loop->uninhibit();
        }
    }
}

} // namespace KWin

#include "moc_compositor.cpp"
