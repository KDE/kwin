/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2022 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once
#include "core/graphicsbuffer.h"
#include "drm_layer.h"
#include "utils/damagejournal.h"

#include <QMap>
#include <QPointer>
#include <epoxy/egl.h>
#include <optional>

namespace KWin
{

class Swapchain;
class SwapchainSlot;
class RenderBackend;
class DrmVirtualOutput;
class SurfaceInterface;
class RenderDevice;

class VirtualDrmLayer : public OutputLayer
{
public:
    VirtualDrmLayer(RenderBackend *backend, DrmVirtualOutput *output);
    ~VirtualDrmLayer() override;

    std::optional<OutputLayerBeginFrameInfo> beginFrame(OutputFrame *frame) override;
    bool endFrame(const Region &damagedDeviceRegion, FileDescriptor &&sync, OutputFrame *frame) override;
    void releaseBuffers() override;
    FormatModifierMap supportedDrmFormats() const override;

private:
    bool earlyScanoutChecks() override;
    bool importScanoutBuffer(GraphicsBuffer *buffer, FileDescriptor &&syncFd, const std::shared_ptr<OutputFrame> &frame) override;
    std::shared_ptr<Swapchain> createSwapchain() const;
    bool doesSwapchainFit(Swapchain *swapchain) const;

    RenderBackend *const m_backend;
    RenderDevice *const m_device;

    GraphicsBufferRef m_scanoutBuffer;
    DamageJournal m_damageJournal;
    DamageJournal m_oldDamageJournal;
    std::shared_ptr<Swapchain> m_swapchain;
    std::shared_ptr<Swapchain> m_oldSwapchain;
    std::shared_ptr<SwapchainSlot> m_currentSlot;
};

}
