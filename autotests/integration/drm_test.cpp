/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2025 Xaver Hugl <xaver.hugl@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "backends/drm/drm_gpu.h"
#include "backends/drm/drm_object.h"
#include "backends/drm/drm_output.h"
#include "backends/drm/drm_pointer.h"
#include "compositor.h"
#include "core/drmdevice.h"
#include "core/gpumanager.h"
#include "core/graphicsbuffer.h"
#include "core/outputconfiguration.h"
#include "core/outputlayer.h"
#include "core/renderbackend.h"
#include "core/renderdevice.h"
#include "kwin_wayland_test.h"
#include "scene/surfaceitem.h"
#include "wayland-client/linuxdmabuf.h"
#include "wayland-client/viewporter.h"
#include "wayland_server.h"
#include "workspace.h"

#include <KWayland/Client/seat.h>
#include <optional>
#include <ranges>
#include <xf86drmMode.h>

using namespace std::chrono_literals;

namespace KWin
{

class DrmTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void init();
    void initTestCase();
    void cleanup();

    void testModesets();
    void testPresentation();
    void testCursorLayer();
    void testDirectScanout_data();
    void testDirectScanout();
    void testOverlay_data();
    void testOverlay();
    void testDpms();
};

// testDrmLegacy turns atomic mode setting off with KWIN_DRM_NO_AMS
static bool atomicModeSetting(BackendOutput *output)
{
    return static_cast<DrmOutput *>(output)->connector()->gpu()->atomicModeSetting();
}

static uint32_t calculateRefreshRate(const drmModeModeInfo &info)
{
    uint64_t refreshRate = (info.clock * 1000000LL / info.htotal + info.vtotal / 2) / info.vtotal;

    if (info.flags & DRM_MODE_FLAG_INTERLACE) {
        refreshRate *= 2;
    }

    if (info.flags & DRM_MODE_FLAG_DBLSCAN) {
        refreshRate /= 2;
    }

    if (info.vscan > 1) {
        refreshRate /= info.vscan;
    }

    return refreshRate;
}

struct DrmCrtcState
{
    bool active;
    QSize modeSize;
    uint32_t refreshRateMilliHertz;

    static std::optional<DrmCrtcState> read(int fd, uint32_t id);
};
std::optional<DrmCrtcState> DrmCrtcState::read(int fd, uint32_t id)
{
    DrmUniquePtr<drmModeCrtc> crtc(drmModeGetCrtc(fd, id));
    if (!crtc) {
        return std::nullopt;
    }
    auto props = DrmObject::queryProperties(fd, id, DRM_MODE_OBJECT_CRTC);
    const auto active = props.takeProperty(QByteArrayLiteral("ACTIVE"));
    if (!active.has_value()) {
        return std::nullopt;
    }
    return DrmCrtcState{
        .active = active->second == 1,
        .modeSize = crtc->mode_valid ? QSize(crtc->mode.hdisplay, crtc->mode.vdisplay) : QSize(),
        .refreshRateMilliHertz = crtc->mode_valid ? calculateRefreshRate(crtc->mode) : 0,
    };
}

struct DrmPlaneState
{
    uint32_t crtcId;
    Rect destinationRect;
    uint32_t frambufferId;

    static std::optional<DrmPlaneState> read(int fd, uint32_t id);
};
std::optional<DrmPlaneState> DrmPlaneState::read(int fd, uint32_t id)
{
    auto props = DrmObject::queryProperties(fd, id, DRM_MODE_OBJECT_PLANE);
    const auto crtcId = props.takeProperty(QByteArrayLiteral("CRTC_ID"));
    const auto crtcX = props.takeProperty(QByteArrayLiteral("CRTC_X"));
    const auto crtcY = props.takeProperty(QByteArrayLiteral("CRTC_Y"));
    const auto crtcW = props.takeProperty(QByteArrayLiteral("CRTC_W"));
    const auto crtcH = props.takeProperty(QByteArrayLiteral("CRTC_H"));
    const auto fbId = props.takeProperty(QByteArrayLiteral("FB_ID"));
    if (!crtcId || !crtcX || !crtcY || !crtcW || !crtcH || !fbId) {
        return std::nullopt;
    }
    return DrmPlaneState{
        .crtcId = uint32_t(crtcId->second),
        .destinationRect = Rect(crtcX->second, crtcY->second, crtcW->second, crtcH->second),
        .frambufferId = uint32_t(fbId->second),
    };
}

struct DrmConnectorState
{
    uint32_t crtcId;

    static std::optional<DrmConnectorState> read(int fd, uint32_t id);
};
std::optional<DrmConnectorState> DrmConnectorState::read(int fd, uint32_t id)
{
    auto props = DrmObject::queryProperties(fd, id, DRM_MODE_OBJECT_CONNECTOR);
    const auto crtcId = props.takeProperty(QByteArrayLiteral("CRTC_ID"));
    if (!crtcId.has_value()) {
        return std::nullopt;
    }
    return DrmConnectorState{
        .crtcId = uint32_t(crtcId->second),
    };
}

struct DrmState
{
    std::unordered_map<uint32_t, DrmCrtcState> crtcs;
    std::unordered_map<uint32_t, DrmPlaneState> planes;
    std::unordered_map<uint32_t, DrmConnectorState> connectors;

    static std::optional<DrmState> read(int fd);
};
std::optional<DrmState> DrmState::read(int fd)
{
    DrmUniquePtr<drmModeRes> resources(drmModeGetResources(fd));
    DrmUniquePtr<drmModePlaneRes> planeResources(drmModeGetPlaneResources(fd));
    if (!resources || !planeResources) {
        return std::nullopt;
    }
    DrmState ret;
    for (uint32_t id : std::span(resources->connectors, resources->count_connectors)) {
        const auto state = DrmConnectorState::read(fd, id);
        if (!state) {
            return std::nullopt;
        }
        ret.connectors[id] = *state;
    }
    for (uint32_t id : std::span(resources->crtcs, resources->count_crtcs)) {
        const auto state = DrmCrtcState::read(fd, id);
        if (!state) {
            return std::nullopt;
        }
        ret.crtcs[id] = *state;
    }
    for (uint32_t id : std::span(planeResources->planes, planeResources->count_planes)) {
        const auto state = DrmPlaneState::read(fd, id);
        if (!state) {
            return std::nullopt;
        }
        ret.planes[id] = *state;
    }
    return ret;
}

struct DrmOutputState
{
    DrmConnectorState connector;
    std::optional<DrmCrtcState> crtc;
    std::unordered_map<uint32_t, DrmPlaneState> planes;

    static std::optional<DrmOutputState> read(BackendOutput *output);
};
std::optional<DrmOutputState> DrmOutputState::read(BackendOutput *output)
{
    const auto drmOutput = static_cast<DrmOutput *>(output);
    const auto allState = DrmState::read(drmOutput->connector()->gpu()->fd());
    if (!allState) {
        return std::nullopt;
    }
    const auto connector = allState->connectors.find(drmOutput->connector()->id());
    if (connector == allState->connectors.end()) {
        return std::nullopt;
    }
    DrmOutputState ret;
    ret.connector = connector->second;
    if (connector->second.crtcId == 0) {
        return ret;
    }
    const auto crtc = allState->crtcs.find(connector->second.crtcId);
    if (crtc == allState->crtcs.end()) {
        return std::nullopt;
    }
    ret.crtc = crtc->second;
    ret.planes = allState->planes | std::views::filter([crtcId = connector->second.crtcId](const auto &state) {
        return state.second.crtcId == crtcId;
    }) | std::ranges::to<std::unordered_map>();
    return ret;
}

// TODO move this stuff into XdgToplevelWindow instead?
class DmabufWindow : public QObject
{
    Q_OBJECT

public:
    explicit DmabufWindow(std::function<void(Test::XdgToplevel *toplevel)> setup = [](Test::XdgToplevel *toplevel) { })
        : m_surface(Test::createSurface())
        , m_shellSurface(Test::createXdgToplevelSurface(m_surface.get(), setup))
        , m_device(GpuManager::self()->compatibleRenderDevice(Test::linuxDmabuf()->mainDevice()))
        , m_surfaceFeedback(Test::linuxDmabuf()->getSurfaceFeedback(*m_surface))
    {
        connect(m_surfaceFeedback.get(), &WaylandClient::LinuxDmabufFeedbackV1::changed, this, &DmabufWindow::reactToDmabufFeedback);
    }

    bool renderAndWaitForShown(const QSize &size)
    {
        const auto formats = m_surfaceFeedback->formats().empty() ? Test::linuxDmabuf()->formats() : m_surfaceFeedback->formats();
        m_buffer = m_device->allocator()->allocate(GraphicsBufferOptions{
            .size = size,
            .format = DRM_FORMAT_XRGB8888,
            .modifiers = formats[DRM_FORMAT_XRGB8888],
            .software = false,
            .scanout = false,
        });
        if (!m_buffer) {
            qWarning("Allocating initial buffer on %s failed! %s", qPrintable(m_device->path()), strerror(errno));
            return false;
        }
        auto wlbuffer = Test::linuxDmabuf()->importBuffer(m_buffer.get());
        m_surface->attachBuffer(wlbuffer);
        m_surface->damage(QRect(QPoint(0, 0), size));
        m_surface->commit(KWayland::Client::Surface::CommitFlag::None);
        wl_buffer_destroy(wlbuffer);
        m_window = Test::waitForWaylandWindowShown();
        return m_window;
    }

    std::optional<PresentationFeedbackFlags> presentWait()
    {
        wl_buffer *wlbuffer = nullptr;
        if (m_needsRealloc) {
            const auto tranches = m_surfaceFeedback->tranches();
            for (const auto &tranche : tranches) {
                if (!tranche.formats.contains(m_buffer->dmabufAttributes()->format)) {
                    continue;
                }
                auto device = GpuManager::self()->compatibleRenderDevice(tranche.device);
                if (!device) {
                    continue;
                }
                auto buffer = device->allocator()->allocate(GraphicsBufferOptions{
                    .size = m_buffer->size(),
                    .format = m_buffer->dmabufAttributes()->format,
                    .modifiers = tranche.formats[m_buffer->dmabufAttributes()->format],
                    .software = false,
                    .scanout = tranche.scanout,
                });
                if (!buffer) {
                    qWarning("Allocating buffer on %s failed! %s", qPrintable(device->path()), strerror(errno));
                    continue;
                }
                m_buffer = buffer;
                auto wlbuffer = Test::linuxDmabuf()->importBuffer(m_buffer.get());
                m_surface->attachBuffer(wlbuffer);
                m_surface->damage(QRect(QPoint(0, 0), m_buffer->size()));
                m_needsRealloc = false;
                break;
            }
        }
        auto feedback = std::make_unique<Test::WpPresentationFeedback>(Test::presentationTime()->feedback(*m_surface));
        m_surface->commit(KWayland::Client::Surface::CommitFlag::None);
        if (wlbuffer) {
            wl_buffer_destroy(wlbuffer);
        }
        QSignalSpy spy(feedback.get(), &Test::WpPresentationFeedback::presented);
        if (!spy.wait()) {
            return std::nullopt;
        }
        return feedback->zeroCopy() ? PresentationFeedbackFlag::ZeroCopy : PresentationFeedbackFlags{};
    }

    void reactToDmabufFeedback()
    {
        m_needsRealloc = bool(m_buffer);
    }

    std::unique_ptr<KWayland::Client::Surface> m_surface;
    std::unique_ptr<Test::XdgToplevel> m_shellSurface;
    RenderDevice *m_device = nullptr;
    std::unique_ptr<WaylandClient::LinuxDmabufFeedbackV1> m_surfaceFeedback;
    GraphicsBufferRef m_buffer;
    bool m_needsRealloc = false;
    Window *m_window = nullptr;
};

void DrmTest::init()
{
    QVERIFY(Test::setupWaylandConnection(Test::AdditionalWaylandInterface::PresentationTime
                                         | Test::AdditionalWaylandInterface::Seat
                                         | Test::AdditionalWaylandInterface::CursorShapeV1
                                         | Test::AdditionalWaylandInterface::LinuxDmabuf));

    const auto allOutputs = workspace()->backendOutputs();
    QVERIFY(!allOutputs.isEmpty());

    // Create a simple setup that's useful for most tests.
    OutputConfiguration cfg;
    cfg.changeSet(allOutputs.front())->enabled = true;
    cfg.changeSet(allOutputs.front())->scaleSetting = 1;
    for (BackendOutput *output : allOutputs | std::views::drop(1)) {
        cfg.changeSet(output)->enabled = false;
    }
    QVERIFY(workspace()->applyOutputConfiguration(cfg));

    const auto state = DrmOutputState::read(allOutputs.front());
    QVERIFY(state.has_value());
    QVERIFY(state->crtc.has_value());

    for (BackendOutput *output : allOutputs | std::views::drop(1)) {
        const auto state = DrmOutputState::read(output);
        QVERIFY(state.has_value());
        QVERIFY(!state->crtc.has_value());
    }
}

QByteArray listKmsNodes()
{
    QByteArray drmNodes;
    int deviceCount = drmGetDevices2(0, nullptr, 0);
    if (deviceCount <= 0) {
        return {};
    }

    QList<drmDevice *> devices(deviceCount);
    deviceCount = drmGetDevices2(0, devices.data(), devices.size());
    if (deviceCount <= 0) {
        return {};
    }
    devices.resize(deviceCount);
    auto deviceCleanup = qScopeGuard([&devices]() {
        drmFreeDevices(devices.data(), devices.size());
    });

    for (drmDevice *device : devices) {
        const auto dev = DrmDevice::open(device->nodes[DRM_NODE_PRIMARY]);
        if (dev) {
            if (dev->isVirtualMachine()) {
                qWarning("Skipping broken VM driver %s!", dev->driverName().data());
                continue;
            }
            if (!drmNodes.isEmpty()) {
                drmNodes += ":";
            }
            QByteArray node(device->nodes[DRM_NODE_PRIMARY]);
            node.replace(":", "\\:");
            drmNodes += node;
        }
    }
    return drmNodes;
}

void DrmTest::initTestCase()
{
    if (!qEnvironmentVariableIsSet("KWIN_DRM_DEVICES")) {
        const auto nodes = listKmsNodes();
        if (nodes.isEmpty()) {
            QSKIP("No suitable KMS devices found!");
        }
        qputenv("KWIN_DRM_DEVICES", nodes);
    }

    // make sure overlays are allowed
    qputenv("KWIN_USE_OVERLAYS", "1");

    QVERIFY(waylandServer()->init(qAppName()));
    kwinApp()->start();
}

void DrmTest::cleanup()
{
    Test::destroyWaylandConnection();
}

void DrmTest::testModesets()
{
    // verify that modesetting works as expected
    // and doesn't cause crashes or issues with presentation time
    Test::XdgToplevelWindow window;
    QVERIFY(window.show());

    BackendOutput *output = workspace()->backendOutputs().front();
    window.m_window->move(output->position());

    // verify that we can cycle through modes
    for (const auto &mode : output->modes()) {
        OutputConfiguration cfg;
        cfg.changeSet(output)->currentMode = mode->modeline();
        QVERIFY(workspace()->applyOutputConfiguration(cfg));
        QVERIFY(window.presentWait());

        const auto state = DrmOutputState::read(output);
        QVERIFY(state);
        QVERIFY(state->crtc.has_value());
        QCOMPARE(state->crtc->modeSize, mode->size());
        QCOMPARE(state->crtc->refreshRateMilliHertz, mode->refreshRate());
    }
}

void DrmTest::testPresentation()
{
    // verify that normal presentation works as expected
    Test::XdgToplevelWindow window;
    QVERIFY(window.show());

    BackendOutput *output = workspace()->backendOutputs().front();
    window.m_window->move(output->position());

    for (int i = 0; i < 5; i++) {
        QVERIFY(window.presentWait());
    }
}

void DrmTest::testCursorLayer()
{
    // verify that the cursor layer is used, if it is available
    uint32_t time = 0;
    BackendOutput *output = workspace()->backendOutputs().front();

    const auto layers = output->compatibleOutputLayers();
    if (layers.size() == 1) {
        QSKIP("The driver only advertises a primary plane");
    }

    Test::XdgToplevelWindow window;
    QVERIFY(window.show());
    window.m_window->move(output->position());

    // if there's a visible cursor, a non-primary plane should be used to present it
    auto pointer = Test::kwinSeat()->getPointer();
    QSignalSpy enteredSpy(pointer.get(), &Test::WlPointer::entered);
    Test::pointerMotion(window.m_window->frameGeometry().center(), time++);
    QVERIFY(enteredSpy.wait());
    auto cursorShapeDevice = Test::createCursorShapeDeviceV1(pointer.get());
    cursorShapeDevice->set_shape(enteredSpy.last().at(0).value<quint32>(), Test::CursorShapeDeviceV1::shape_default);

    QVERIFY(window.presentWait());

    const int enabledLayers = std::ranges::count_if(layers, [](OutputLayer *layer) {
        return layer->isEnabled();
    });
    QCOMPARE(enabledLayers, 2);

    // NOTE that this *should* in principle work, but in practice doesn't work
    // with all drivers in legacy modesetting. VKMS doesn't report the cursor
    // plane as enabled if it was enabled through the legacy interface
    if (atomicModeSetting(output)) {
        const auto state = DrmOutputState::read(output);
        QVERIFY(state);
        QVERIFY(state->crtc.has_value());
        auto enabledPlanes = state->planes | std::views::values | std::views::filter([](const auto &state) {
            return state.crtcId != 0;
        });
        QCOMPARE(std::distance(enabledPlanes.begin(), enabledPlanes.end()), 2);
    }
}

static std::optional<DrmPlaneState> findBufferOnPlane(BackendOutput *output, GraphicsBuffer *kwinBuffer)
{
    const auto state = DrmOutputState::read(output);
    if (!state || !state->crtc.has_value()) {
        return std::nullopt;
    }
    const auto gpu = static_cast<DrmOutput *>(output)->connector()->gpu();
    const auto imported = gpu->importBuffer(kwinBuffer, FileDescriptor{});
    if (!imported) {
        return std::nullopt;
    }
    const auto values = state->planes | std::views::values;
    const auto it = std::ranges::find_if(values, [&imported](const DrmPlaneState &state) {
        return state.frambufferId == imported->framebufferId();
    });
    if (it == values.end()) {
        return std::nullopt;
    }
    return *it;
}

void DrmTest::testDirectScanout_data()
{
    BackendOutput *output = workspace()->backendOutputs().front();

    QTest::addColumn<double>("outputScale");
    QTest::addColumn<QSize>("bufferSize");
    QTest::addColumn<Rect>("sourceViewport");

    QTest::addRow("no scaling") << 1.0 << QSize(output->pixelSize()) << Rect(QPoint(), output->pixelSize());
    QTest::addRow("no effective scaling") << 2.0 << QSize(output->pixelSize()) << Rect(QPoint(), output->pixelSize());
    // TODO maybe also test that direct scanout does *not* happen with these cases and legacy modesetting?
    // VKMS doesn't support plane scaling yet
    if (atomicModeSetting(output) && static_cast<DrmOutput *>(output)->connector()->gpu()->drmDevice()->driverName() != "vkms") {
        QTest::addRow("scaled up by 2x") << 2.0 << QSize(output->pixelSize() / 2) << Rect(QPoint(), output->pixelSize() / 2);
        QTest::addRow("scaled up by 2x + partial source") << 2.0 << output->pixelSize() << Rect(QPoint(output->pixelSize().width() / 4, output->pixelSize().height() / 2), output->pixelSize() / 2);
        QTest::addRow("scaled down by 2x") << 2.0 << QSize(output->pixelSize() * 2) << Rect(QPoint(), output->pixelSize() * 2);
    }
}

void DrmTest::testDirectScanout()
{
    QVERIFY2(Test::linuxDmabuf(), "This test needs dmabuf support");
    uint32_t time = 0;
    BackendOutput *output = workspace()->backendOutputs().front();

    // Without modifiers the planes only take implicit modifiers, and udmabuf allocates linear
    // buffers only, so a GPU without render node cannot provide a buffer to scan out.
    DrmGpu *gpu = static_cast<DrmOutput *>(output)->connector()->gpu();
    RenderDevice *renderDevice = GpuManager::self()->compatibleRenderDevice(gpu->drmDevice());
    if (!gpu->addFB2ModifiersSupported() && renderDevice && renderDevice->isSoftwareDevice()) {
        QSKIP("Direct scanout without modifiers needs a render node");
    }

    QFETCH(double, outputScale);
    QFETCH(QSize, bufferSize);
    QFETCH(Rect, sourceViewport);

    {
        OutputConfiguration cfg;
        cfg.changeSet(output)->scaleSetting = outputScale;
        QVERIFY(workspace()->applyOutputConfiguration(cfg));
    }

    const auto layers = output->compatibleOutputLayers();
    if (layers.size() == 1) {
        QSKIP("The driver only advertises a primary plane");
    }

    DmabufWindow window{[](Test::XdgToplevel *toplevel) {
        toplevel->set_fullscreen(nullptr);
    }};
    auto viewport = Test::viewporter()->createViewport(*window.m_surface);
    viewport->setSource(sourceViewport);
    viewport->setDestination(output->pixelSize() / outputScale);
    QVERIFY(window.renderAndWaitForShown(bufferSize));

    // if there's a visible cursor, a non-primary plane should be used to present it
    auto pointer = Test::kwinSeat()->getPointer();
    QSignalSpy enteredSpy(pointer.get(), &Test::WlPointer::entered);
    Test::pointerMotion(window.m_window->frameGeometry().center(), time++);
    QVERIFY(enteredSpy.wait());
    auto cursorShapeDevice = Test::createCursorShapeDeviceV1(pointer.get());
    cursorShapeDevice->set_shape(enteredSpy.last().at(0).value<quint32>(), Test::CursorShapeDeviceV1::shape_default);

    // NOTE that a single presentWait is not enough, as reallocation may
    // be necessary to put the buffer on a drm plane
    QElapsedTimer timer;
    timer.start();
    while (timer.durationElapsed() < 5s) {
        window.m_surface->damageBuffer(QRect(QPoint(), QSize(100, 100)));
        const auto flags = window.presentWait();
        QVERIFY(flags);

        if (findBufferOnPlane(output, window.m_window->surfaceItem()->buffer())) {
            QVERIFY(flags->testFlag(PresentationFeedbackFlag::ZeroCopy));
            break;
        }
    }
    QCOMPARE_LE(timer.durationElapsed(), 5s);

    const int enabledLayers = std::ranges::count_if(layers, [](OutputLayer *layer) {
        return layer->isEnabled();
    });
    QCOMPARE(enabledLayers, 2);

    const auto state = DrmOutputState::read(output);
    QVERIFY(state);
    QVERIFY(state->crtc.has_value());
    if (atomicModeSetting(output)) {
        auto enabledPlanes = state->planes | std::views::values | std::views::filter([](const DrmPlaneState &state) {
            return state.crtcId != 0;
        });
        // NOTE that this *should* in principle work, but in practice doesn't work
        // with all drivers in legacy modesetting. VKMS doesn't report the cursor
        // plane as enabled if it was enabled through the legacy interface
        QCOMPARE(std::distance(enabledPlanes.begin(), enabledPlanes.end()), 2);
    }
}

void DrmTest::testOverlay_data()
{
    QTest::addColumn<bool>("occluded");
    QTest::addColumn<double>("scale");
    QTest::addColumn<Rect>("windowGeometry");
    QTest::addColumn<Rect>("planeGeometry");

    QTest::addRow("overlay") << false << 1.0 << Rect(0, 0, 100, 100) << Rect(0, 0, 100, 100);
    QTest::addRow("underlay") << true << 1.0 << Rect(0, 0, 100, 100) << Rect(0, 0, 100, 100);
    // this case verifies that sizes are rounded correctly for the plane geometry
    QTest::addRow("scaling + overlay") << false << 1.6 << Rect(52, 52, 63, 63) << Rect(83, 83, 101, 101);
    // TODO also add a test case for occluded == false + SSD with rounded corners?
}

void DrmTest::testOverlay()
{
    QVERIFY2(Test::linuxDmabuf(), "This test needs dmabuf support");
    uint32_t time = 0;
    BackendOutput *output = workspace()->backendOutputs().front();

    const auto layers = output->compatibleOutputLayers();
    if (layers.size() < 3) {
        QSKIP("The driver doesn't advertise an overlay plane");
    }

    QFETCH(bool, occluded);
    QFETCH(double, scale);
    QFETCH(Rect, windowGeometry);
    QFETCH(Rect, planeGeometry);

    Test::XdgToplevelWindow dummy;
    QVERIFY(dummy.show());
    dummy.m_window->move(windowGeometry.topLeft() + QPoint(50, 50));

    {
        OutputConfiguration cfg;
        cfg.changeSet(output)->scaleSetting = scale;
        cfg.changeSet(output)->pos = QPoint(51, 51);
        QVERIFY(workspace()->applyOutputConfiguration(cfg));
    }

    DmabufWindow window;
    auto viewport = Test::viewporter()->createViewport(*window.m_surface);
    viewport->setSource(planeGeometry.size());
    viewport->setDestination(windowGeometry.size());
    QVERIFY(window.renderAndWaitForShown(planeGeometry.size()));
    window.m_window->move(windowGeometry.topLeft());

    if (occluded) {
        workspace()->raiseWindow(dummy.m_window);
    }

    // if there's a visible cursor, a non-primary plane should be used to present it
    auto pointer = Test::kwinSeat()->getPointer();
    QSignalSpy enteredSpy(pointer.get(), &Test::WlPointer::entered);
    Test::pointerMotion(window.m_window->frameGeometry().center(), time++);
    QVERIFY(enteredSpy.wait());
    auto cursorShapeDevice = Test::createCursorShapeDeviceV1(pointer.get());
    cursorShapeDevice->set_shape(enteredSpy.last().at(0).value<quint32>(), Test::CursorShapeDeviceV1::shape_default);

    // NOTE that a single presentWait is not enough, as reallocation may
    // be necessary to put the buffer on a drm plane
    QElapsedTimer timer;
    timer.start();
    while (timer.durationElapsed() < 5s) {
        window.m_surface->damageBuffer(QRect(QPoint(), planeGeometry.size()));
        const auto flags = window.presentWait();
        QVERIFY(flags);

        if (findBufferOnPlane(output, window.m_window->surfaceItem()->buffer())) {
            QVERIFY(flags->testFlag(PresentationFeedbackFlag::ZeroCopy));
            break;
        }
    }
    QCOMPARE_LE(timer.durationElapsed(), 5s);

    const int enabledLayers = std::ranges::count_if(layers, [](OutputLayer *layer) {
        return layer->isEnabled();
    });
    QCOMPARE(enabledLayers, 3);

    const auto state = DrmOutputState::read(output);
    QVERIFY(state);
    QVERIFY(state->crtc.has_value());
    auto enabledPlanes = state->planes | std::views::values | std::views::filter([](const DrmPlaneState &state) {
        return state.crtcId != 0;
    });
    QCOMPARE(std::distance(enabledPlanes.begin(), enabledPlanes.end()), 3);

    const auto sceneIt = std::ranges::find_if(enabledPlanes, [output](const DrmPlaneState &state) {
        return state.destinationRect == Rect(QPoint(), output->modeSize());
    });
    QVERIFY(sceneIt != enabledPlanes.end());

    const auto overlayState = findBufferOnPlane(output, window.m_window->surfaceItem()->buffer());
    QVERIFY(overlayState);
    QCOMPARE(overlayState->destinationRect, planeGeometry);
    // TODO uncomment this once vkms supports the zpos property
    // QCOMPARE_GE(overlayState->zpos, (*sceneIt).zpos);
}

void DrmTest::testDpms()
{
    // the output should be enabled
    BackendOutput *output = workspace()->backendOutputs().front();
    auto state = DrmOutputState::read(output);
    QVERIFY(state.has_value());
    QVERIFY(state->crtc.has_value());

    Test::XdgToplevelWindow dummy;
    QVERIFY(dummy.show());

    workspace()->requestDpmsState(Workspace::DpmsState::Off);
    QSignalSpy stateChange(workspace(), &Workspace::dpmsStateChanged);
    // requesting dpms off multiple times must not mess up renderloop inhibition
    // or cause further state changes!
    workspace()->requestDpmsState(Workspace::DpmsState::Off);
    workspace()->requestDpmsState(Workspace::DpmsState::Off);
    QCOMPARE(stateChange.count(), 0);
    QVERIFY(stateChange.wait());
    if (atomicModeSetting(output)) {
        QCOMPARE(workspace()->dpmsState(), Workspace::DpmsState::TurningOff);
        QVERIFY(stateChange.wait());
    }
    QCOMPARE(workspace()->dpmsState(), Workspace::DpmsState::Off);

    state = DrmOutputState::read(output);
    QVERIFY(state.has_value());
    QVERIFY(!state->crtc.has_value() || !state->crtc->active);

    workspace()->requestDpmsState(Workspace::DpmsState::On);
    QVERIFY(dummy.presentWait());

    state = DrmOutputState::read(output);
    QVERIFY(state.has_value());
    QVERIFY(state->crtc.has_value());
    QVERIFY(state->crtc->active);
}

}

WAYLAND_DRM_TEST_MAIN(KWin::DrmTest)

#include "drm_test.moc"
