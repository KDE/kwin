/*
    SPDX-FileCopyrightText: 2021 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "renderbackend.h"
#include "compositor.h"
#include "core/backendoutput.h"
#include "core/gpumanager.h"
#include "renderloop_p.h"
#include "scene/item.h"
#include "scene/itemrenderer.h"
#include "syncobjtimeline.h"
#include "utils/envvar.h"

#include <QCoreApplication>
#include <QThread>
#include <drm_fourcc.h>
#include <ranges>

namespace KWin
{

const bool s_perGpuRendering = environmentVariableBoolValue("KWIN_ENABLE_PER_GPU_RENDERING").value_or(true);

RenderTimeSpan RenderTimeSpan::operator|(const RenderTimeSpan &other) const
{
    return RenderTimeSpan{
        .start = std::min(start, other.start),
        .end = std::max(end, other.end),
    };
}

CpuRenderTimeQuery::CpuRenderTimeQuery()
    : m_start(std::chrono::steady_clock::now())
{
}

void CpuRenderTimeQuery::end()
{
    m_end = std::chrono::steady_clock::now();
}

std::optional<RenderTimeSpan> CpuRenderTimeQuery::query()
{
    Q_ASSERT(m_end);
    return RenderTimeSpan{
        .start = m_start,
        .end = *m_end,
    };
}

OutputFrame::OutputFrame(RenderLoop *loop, std::chrono::nanoseconds refreshDuration)
    : m_loop(loop)
    , m_refreshDuration(refreshDuration)
    , m_targetPageflipTime(loop->nextPresentationTimestamp())
    , m_scheduledWakeupTime(loop->scheduledWakeupTime())
    , m_predictedRenderTime(loop->predictedRenderTime())
    , m_repaintDriver(m_loop->repaintDriver())
{
}

OutputFrame::~OutputFrame()
{
    Q_ASSERT(QThread::currentThread() == QCoreApplication::instance()->thread());
    if (!m_presented && m_scheduledByRenderloop && m_loop) {
        RenderLoopPrivate::get(m_loop)->notifyFrameDropped();
    }
}

void OutputFrame::setScheduledByRenderloop(bool scheduledByRenderloop)
{
    m_scheduledByRenderloop = scheduledByRenderloop;
}

void OutputFrame::addFeedback(std::shared_ptr<PresentationFeedback> &&feedback, PresentationFeedbackFlags flags)
{
    m_feedbacks.push_back(Feedback{
        .feedback = std::move(feedback),
        .flags = flags,
    });
}

std::optional<RenderTimeSpan> OutputFrame::queryRenderTime() const
{
    if (m_renderTimeQueries.empty()) {
        return RenderTimeSpan{};
    }
    const auto first = m_renderTimeQueries.front()->query();
    if (!first) {
        return std::nullopt;
    }
    RenderTimeSpan ret = *first;
    for (const auto &query : m_renderTimeQueries | std::views::drop(1)) {
        const auto opt = query->query();
        if (!opt) {
            return std::nullopt;
        }
        ret = ret | *opt;
    }
    return ret;
}

std::optional<RenderTimeSpan> OutputFrame::queryCpuRenderTime() const
{
    auto cpuOnly = m_renderTimeQueries | std::views::filter([](const auto &query) {
        return dynamic_cast<CpuRenderTimeQuery *>(query.get());
    });
    if (cpuOnly.empty()) {
        return RenderTimeSpan{};
    }
    const auto first = cpuOnly.front()->query();
    if (!first) {
        return std::nullopt;
    }
    RenderTimeSpan ret = *first;
    for (const auto &query : cpuOnly | std::views::drop(1)) {
        const auto opt = query->query();
        if (!opt) {
            return std::nullopt;
        }
        ret = ret | *opt;
    }
    return ret;
}

void OutputFrame::presented(std::chrono::nanoseconds timestamp, PresentationMode mode,
                            std::optional<std::chrono::nanoseconds> safetyMargin)
{
    Q_ASSERT(!m_presented);
    m_presented = true;

    const auto renderTime = queryRenderTime();
    if (m_loop) {
        if (safetyMargin) {
            m_loop->setPresentationSafetyMargin(*safetyMargin);
        }
        if (m_scheduledByRenderloop) {
            RenderLoopPrivate::get(m_loop)->notifyFrameCompleted(timestamp, renderTime, mode, this);
        } else {
            RenderLoopPrivate::get(m_loop)->notifyVblank(timestamp);
        }
    }
    for (const auto &[feedback, flags] : m_feedbacks) {
        feedback->presented(this, timestamp, mode, flags);
    }
}

void OutputFrame::setContentType(ContentType type)
{
    m_contentType = type;
}

std::optional<ContentType> OutputFrame::contentType() const
{
    return m_contentType;
}

void OutputFrame::setPresentationMode(PresentationMode mode)
{
    m_presentationMode = mode;
}

PresentationMode OutputFrame::presentationMode() const
{
    return m_presentationMode;
}

void OutputFrame::setDesiredPresentationMode(PresentationMode mode)
{
    m_desiredPresentationMode = mode;
}

PresentationMode OutputFrame::desiredPresentationMode() const
{
    return m_desiredPresentationMode;
}

void OutputFrame::addRenderTimeQuery(std::unique_ptr<RenderTimeQuery> &&query)
{
    m_renderTimeQueries.push_back(std::move(query));
}

std::chrono::steady_clock::time_point OutputFrame::targetPageflipTime() const
{
    return m_targetPageflipTime;
}

std::chrono::steady_clock::time_point OutputFrame::scheduledWakeupTime() const
{
    return m_scheduledWakeupTime;
}

std::chrono::nanoseconds OutputFrame::refreshDuration() const
{
    return m_refreshDuration;
}

std::chrono::nanoseconds OutputFrame::predictedRenderTime() const
{
    return m_predictedRenderTime;
}

RenderLoop *OutputFrame::renderLoop() const
{
    return m_loop;
}

std::optional<double> OutputFrame::brightness() const
{
    return m_brightness;
}

void OutputFrame::setBrightness(double brightness)
{
    m_brightness = brightness;
}

std::optional<double> OutputFrame::dimmingFactor() const
{
    return m_dimmingFactor;
}

void OutputFrame::setDimmingFactor(double factor)
{
    m_dimmingFactor = factor;
}

std::optional<double> OutputFrame::artificialHdrHeadroom() const
{
    return m_artificialHdrHeadroom;
}

void OutputFrame::setArtificialHdrHeadroom(double edr)
{
    m_artificialHdrHeadroom = edr;
}

Item *OutputFrame::repaintDriver() const
{
    return m_repaintDriver;
}

RenderBackend::~RenderBackend()
{
}

bool RenderBackend::testImportBuffer(GraphicsBuffer *buffer, dev_t targetDevice)
{
    return false;
}

RenderDevice *RenderBackend::renderDevice(BackendOutput *output) const
{
    RenderDevice *compat = nullptr;
    if (s_perGpuRendering && output->scanoutDevice()) {
        compat = GpuManager::self()->compatibleRenderDevice(output->scanoutDevice());
    }
    if (!compat || compat->isSoftwareDevice() || !m_renderers.contains(compat)) {
        compat = Compositor::self()->primaryDevice();
    }
    return compat;
}

ItemRenderer *RenderBackend::renderer(RenderDevice *device) const
{
    const auto it = m_renderers.find(device);
    return it == m_renderers.end() ? nullptr : it->second.get();
}

bool RenderBackend::testImportFramebuffer(RenderDevice *device, GraphicsBuffer *buffer)
{
    ItemRenderer *render = renderer(device);
    if (!render) {
        return false;
    }
    return render->testRenderTargetImport(buffer);
}

} // namespace KWin

#include "moc_renderbackend.cpp"
