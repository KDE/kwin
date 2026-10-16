/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2026 Xaver Hugl <xaver.hugl@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "multigpuswapchain.h"
#include "core/drmdevice.h"
#include "core/gpumanager.h"
#include "core/graphicsbuffer.h"
#include "core/graphicsbufferview.h"
#include "core/hostmemoryallocator.h"
#include "core/renderbackend.h"
#include "core/syncobjtimeline.h"
#include "opengl/eglcontext.h"
#include "opengl/egldisplay.h"
#include "opengl/eglnativefence.h"
#include "opengl/glrendertimequery.h"
#include "opengl/glshader.h"
#include "opengl/glshadermanager.h"
#include "swapchain.h"
#include "utils/envvar.h"
#include "vulkan/vulkan_buffer.h"
#include "vulkan/vulkan_device.h"
#include "vulkan/vulkan_logging.h"
#include "vulkan/vulkan_render_time_query.h"
#include "vulkan/vulkan_shader.h"
#include "vulkan/vulkan_texture.h"

namespace KWin
{

class MultiGpuCopy : public QObject
{
    Q_OBJECT

public:
    explicit MultiGpuCopy(RenderDevice *device);
    virtual ~MultiGpuCopy() = default;

    virtual std::optional<MultiGpuSwapchain::Ret> copy(GraphicsBuffer *buffer,
                                                       const Region &damage,
                                                       FileDescriptor &&sync,
                                                       OutputFrame *frame,
                                                       const std::shared_ptr<SyncReleasePoint> &releasePoint,
                                                       const std::shared_ptr<ColorDescription> &color) = 0;
    virtual void resetDamageTracking() = 0;
    virtual QSize size() const = 0;
    virtual uint32_t format() const = 0;
    virtual uint64_t modifier() const = 0;

Q_SIGNALS:
    void gpuReset();

public:
    RenderDevice *m_device = nullptr;
    DamageJournal m_journal;
};

class VulkanMultiGpuCopy : public MultiGpuCopy
{
    Q_OBJECT

public:
    explicit VulkanMultiGpuCopy(RenderDevice *device, std::unique_ptr<Swapchain> &&swapchain,
                                const std::shared_ptr<HostMemoryGraphicsBufferAllocator> &hostAllocator);

    std::optional<MultiGpuSwapchain::Ret> copy(GraphicsBuffer *buffer,
                                               const Region &damage,
                                               FileDescriptor &&sync,
                                               OutputFrame *frame,
                                               const std::shared_ptr<SyncReleasePoint> &releasePoint,
                                               const std::shared_ptr<ColorDescription> &color) override;
    void resetDamageTracking() override;
    QSize size() const override;
    uint32_t format() const override;
    uint64_t modifier() const override;

    std::shared_ptr<HostMemoryGraphicsBufferAllocator> m_hostAllocator;
    std::unique_ptr<Swapchain> m_swapchain;
    std::shared_ptr<SwapchainSlot> m_currentSlot;
};

class EglMultiGpuCopy : public MultiGpuCopy
{
    Q_OBJECT

public:
    explicit EglMultiGpuCopy(RenderDevice *device, std::shared_ptr<Swapchain> &&swapchain, std::shared_ptr<EglContext> &&context);

    std::optional<MultiGpuSwapchain::Ret> copy(GraphicsBuffer *buffer,
                                               const Region &damage,
                                               FileDescriptor &&sync,
                                               OutputFrame *frame,
                                               const std::shared_ptr<SyncReleasePoint> &releasePoint,
                                               const std::shared_ptr<ColorDescription> &color) override;
    void resetDamageTracking() override;
    QSize size() const override;
    uint32_t format() const override;
    uint64_t modifier() const override;

    std::shared_ptr<EglContext> m_context;
    std::shared_ptr<Swapchain> m_swapchain;
    std::shared_ptr<SwapchainSlot> m_currentSlot;
    QImage m_cpuCopyCache;

private:
    std::optional<MultiGpuSwapchain::Ret> cpuCopy(GraphicsBuffer *buffer,
                                                  const Region &damage,
                                                  OutputFrame *frame,
                                                  const std::shared_ptr<SyncReleasePoint> &releasePoint,
                                                  const std::shared_ptr<ColorDescription> &color);
};

std::optional<DrmFormat> MultiGpuSwapchain::chooseFormat(uint32_t inputFormat, const FormatModifierMap &srcFormats, const FormatModifierMap &dstFormats)
{
    auto modifiers = srcFormats[inputFormat].intersected(dstFormats[inputFormat]);
    modifiers.erase(DRM_FORMAT_MOD_INVALID);
    if (!modifiers.empty()) {
        return DrmFormat{
            .format = inputFormat,
            .modifiers = modifiers,
        };
    }

    const auto info = *FormatInfo::get(inputFormat);
    std::optional<DrmFormat> ret;
    std::optional<uint32_t> retBPP;
    for (auto it = srcFormats.begin(); it != srcFormats.end(); it++) {
        const auto otherInfo = FormatInfo::get(it.key());
        // TODO sort the formats and accept suboptimal ones when needed
        if (otherInfo->bitsPerColor < info.bitsPerColor || otherInfo->alphaBits < info.alphaBits) {
            continue;
        }
        if (!retBPP || otherInfo->bitsPerPixel < retBPP) {
            const uint32_t fmt = it.key();
            auto mods = srcFormats[fmt].intersected(dstFormats[fmt]);
            mods.erase(DRM_FORMAT_MOD_INVALID);
            if (!mods.empty()) {
                ret = DrmFormat{
                    .format = fmt,
                    .modifiers = mods,
                };
                retBPP = otherInfo->bitsPerPixel;
            }
        }
    }
    return ret;
}

static const auto s_forceLinear = environmentVariableBoolValue("KWIN_VULKAN_FORCE_LINEAR_DST");
static const auto s_allowVulkanCopy = environmentVariableBoolValue("KWIN_ALLOW_VULKAN_MGPU_COPIES");

enum class BufferType {
    DeviceMemory,
    SystemMemory,
};

struct CopyRet
{
    std::unique_ptr<MultiGpuCopy> copy;
    ModifierList sourceModifiers;
};

static std::optional<CopyRet> createVulkanCopy(RenderDevice *device,
                                               RenderDevice *otherDevice,
                                               BufferType targetType,
                                               uint32_t sourceFormat,
                                               const ModifierList &sourceModifiers,
                                               GraphicsBufferAllocator *allocator,
                                               const FormatModifierMap &formats,
                                               GraphicsBufferOptions options,
                                               const std::shared_ptr<HostMemoryGraphicsBufferAllocator> &hostAllocator)
{
    // NOTE that using Vulkan to copy from an Nvidia GPU to a dmabuf in system memory
    // causes glitches due to a driver bug, so that path is disabled by default for now
    if (!device->vulkanDevice() || !s_allowVulkanCopy.value_or(!device->isNvidia() || !otherDevice->isIntel() || targetType != BufferType::SystemMemory || hostAllocator)) {
        return std::nullopt;
    }

    const auto info = FormatInfo::get(sourceFormat);
    if (hostAllocator && info->yuv) {
        // TODO allow this if destination supports the source format, too?
        return std::nullopt;
    }

    auto retModifiers = device->vulkanDevice()->sampleFormats()[sourceFormat].intersected(sourceModifiers);
    if (retModifiers.empty()) {
        return std::nullopt;
    }

    const auto dstFormats = info->yuv ? device->vulkanDevice()->storageFormats() : device->vulkanDevice()->sampleFormats();
    const auto fmt = MultiGpuSwapchain::chooseFormat(sourceFormat, dstFormats, formats);
    if (!fmt) {
        return std::nullopt;
    }
    options.format = fmt->format;
    if (s_forceLinear.value_or(device->drmDevice() && device->drmDevice()->isAmdgpu() && allocator == device->allocator())
        && fmt->modifiers.contains(DRM_FORMAT_MOD_LINEAR)) {
        options.modifiers = {DRM_FORMAT_MOD_LINEAR};
    } else {
        options.modifiers = fmt->modifiers;
    }
    options.render = false;

    if (info->yuv) {
        // NOTE that while allocating YUV buffers and copying YUV->YUV would be possible,
        // different stride requirements on different GPUs make that challenging to rely on
        std::vector descriptorLayouts{
            vk::DescriptorSetLayoutBinding(0, vk::DescriptorType::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute),
            vk::DescriptorSetLayoutBinding(0, vk::DescriptorType::eCombinedImageSampler, 1, vk::ShaderStageFlagBits::eCompute),
        };
        if (!device->vulkanDevice()->loadYuvShader(QStringLiteral(":/copy_image2image.spv"), std::move(descriptorLayouts), vk::Format(info->vulkanFormat))) {
            return std::nullopt;
        }
    }

    auto swapchain = Swapchain::create(allocator, options);
    if (!swapchain) {
        return std::nullopt;
    }

    return CopyRet{
        .copy = std::make_unique<VulkanMultiGpuCopy>(device, std::move(swapchain), hostAllocator),
        .sourceModifiers = retModifiers,
    };
}

static std::optional<CopyRet> createCopy(RenderDevice *device,
                                         RenderDevice *otherDevice,
                                         BufferType targetType,
                                         uint32_t sourceFormat,
                                         const ModifierList &sourceModifiers,
                                         GraphicsBufferAllocator *allocator,
                                         const FormatModifierMap &formats,
                                         GraphicsBufferOptions options,
                                         const std::shared_ptr<HostMemoryGraphicsBufferAllocator> &hostAllocator = nullptr)
{
    if (auto ret = createVulkanCopy(device, otherDevice, targetType, sourceFormat, sourceModifiers, allocator, formats, options, hostAllocator)) {
        return ret;
    }
    if (hostAllocator) {
        // this can't work with EGL
        return std::nullopt;
    }
    // fall back to EGL if not
    const auto retModifiers = device->eglDisplay()->allSupportedDrmFormats()[sourceFormat].intersected(sourceModifiers);
    if (retModifiers.empty()) {
        return std::nullopt;
    }
    const auto fmt = MultiGpuSwapchain::chooseFormat(sourceFormat, device->eglDisplay()->nonExternalOnlySupportedDrmFormats(), formats);
    if (!fmt) {
        return std::nullopt;
    }
    // creating the copy context will make it current
    const auto restoreContext = qScopeGuard([ctx = EglContext::currentContext()]() {
        if (ctx) {
            (void)ctx->makeCurrent();
        }
    });
    auto context = device->eglContext();
    if (!context || !context->makeCurrent()) {
        return std::nullopt;
    }
    options.format = fmt->format;
    options.modifiers = fmt->modifiers;
    options.render = true;
    auto swapchain = Swapchain::create(allocator, options);
    if (!swapchain) {
        return std::nullopt;
    }
    return CopyRet{
        .copy = std::make_unique<EglMultiGpuCopy>(device, std::move(swapchain), std::move(context)),
        .sourceModifiers = retModifiers,
    };
}

// There's a few constraints that decide which copy path we should take:
// - the kernel may implicitly migrate buffers to system memory when they're imported
//   into different GPUs, which can worsen performance significantly
// - for scanout, the destination buffer must be local, so it cannot ever be imported into the source device
// - we can't always directly access buffers on other GPUs, because of format/modifier
//   mismatches or simply missing hardware capabilities
// - importing a buffer allocated on Nvidia into another GPU causes GPU resets,
//   see https://github.com/NVIDIA/open-gpu-kernel-modules/issues/1037

std::unique_ptr<MultiGpuSwapchain> MultiGpuSwapchain::createForSampling(RenderDevice *sourceDevice, RenderDevice *destination, uint32_t format, uint64_t modifier, const QSize &size, const FormatModifierMap &importFormats)
{
    if (sourceDevice->isInReset() || destination->isInReset()) {
        // avoid creating a suboptimal swapchain while in a reset
        return nullptr;
    }

    if (!sourceDevice->allImportableFormats().containsFormat(format, modifier)) {
        // This should never happen
        return nullptr;
    }

    GraphicsBufferOptions options{
        .size = size,
        .software = false,
        .scanout = false,
    };

    RenderDevice *sysMemDevice = GpuManager::self()->softwareDevice();

    // NOTE that udmabuf has an arbitrary size limit of 64MB as of Linux 7.2,
    // so we need to have a fallback when creating the udmabuf fails.
    // Additionally, importing a dmabuf from Nvidia into a non-Nvidia GPU
    // will cause a hang because of a bug in the Nvidia driver:
    // https://github.com/NVIDIA/open-gpu-kernel-modules/issues/1037
    RenderDevice *fallbackDevice = !sourceDevice->drmDevice() || sourceDevice->drmDevice()->isNvidia() ? destination : sourceDevice;

    std::optional<KWin::CopyRet> firstCopy;

    // For implicit modifiers, we need to do a second copy, since accessing
    // them from multiple GPUs may not work as we expect.
    // For dedicated GPUs, the second copy improves performance.
    //
    // Copying from Nvidia to Intel (or udmabuf on Intel systems) also causes
    // glitches for yet unexplained reasons, so we need to go through host memory
    // for that.
    if (modifier == DRM_FORMAT_MOD_INVALID || !destination->isInternal() || (sourceDevice->isNvidia() && destination->isIntel())) {
        std::shared_ptr<HostMemoryGraphicsBufferAllocator> hostAllocator;
        if (sourceDevice->vulkanDevice() && sourceDevice->vulkanDevice()->minImportedHostPointerAlignment()
            && destination->vulkanDevice() && destination->vulkanDevice()->minImportedHostPointerAlignment()) {
            const auto alignment = std::lcm(*sourceDevice->vulkanDevice()->minImportedHostPointerAlignment(),
                                            *destination->vulkanDevice()->minImportedHostPointerAlignment());
            hostAllocator = std::make_shared<HostMemoryGraphicsBufferAllocator>(alignment);
            firstCopy = createCopy(sourceDevice, destination, BufferType::SystemMemory, format, {modifier}, hostAllocator.get(),
                                   destination->allImportableFormats(), options, hostAllocator);
            if (!firstCopy) {
                hostAllocator.reset();
            }
        }
        if (!firstCopy && sysMemDevice) {
            firstCopy = createCopy(sourceDevice, destination, BufferType::SystemMemory, format, {modifier},
                                   sysMemDevice->allocator(), destination->allImportableFormats(), options);
        }
        if (!firstCopy) {
            firstCopy = createCopy(sourceDevice, destination, BufferType::SystemMemory, format, {modifier}, fallbackDevice->allocator(), destination->allImportableFormats(), options);
        }
        if (!firstCopy) {
            return nullptr;
        }
        auto secondCopy = createCopy(destination, sourceDevice, BufferType::DeviceMemory, firstCopy->copy->format(), {firstCopy->copy->modifier()}, destination->allocator(), importFormats, options, hostAllocator);
        if (!secondCopy) {
            return nullptr;
        }
        return std::make_unique<MultiGpuSwapchain>(std::move(firstCopy->copy), std::move(secondCopy->copy), format);
    } else {
        if (sysMemDevice) {
            firstCopy = createCopy(sourceDevice, destination, BufferType::SystemMemory, format, {modifier}, sysMemDevice->allocator(), importFormats, options);
        }
        if (!firstCopy) {
            firstCopy = createCopy(sourceDevice, destination, BufferType::SystemMemory, format, {modifier}, fallbackDevice->allocator(), importFormats, options);
        }
        if (!firstCopy) {
            return nullptr;
        }
        return std::make_unique<MultiGpuSwapchain>(std::move(firstCopy->copy), nullptr, format);
    }
}

std::optional<MultiGpuSwapchain::AllocationInfo> MultiGpuSwapchain::createForScanout(RenderDevice *sourceDevice, DrmDevice *targetDevice,
                                                                                     GraphicsBufferOptions options,
                                                                                     const FormatModifierMap &importFormats)
{
    Q_ASSERT(options.scanout);
    Q_ASSERT(!FormatInfo::get(options.format)->yuv);
    RenderDevice *destination = GpuManager::self()->compatibleRenderDevice(targetDevice);
    if (sourceDevice->isInReset() || (destination && destination->isInReset())) {
        // avoid creating a suboptimal swapchain while in a reset
        return std::nullopt;
    }

    if (!destination || options.software) {
        options.software = true;
        // CPU copy only supports EGL and 8 bits per color atm

        const auto srcInfo = FormatInfo::get(options.format);
        if (srcInfo->bitsPerPixel != 32 || srcInfo->bitsPerColor != 8) {
            return std::nullopt;
        }
        for (const auto &[format, modifiers] : importFormats.asKeyValueRange()) {
            const auto info = FormatInfo::get(format);
            if (info->bitsPerPixel != 32
                || info->bitsPerColor != 8
                || info->alphaBits != srcInfo->alphaBits
                || !modifiers.contains(DRM_FORMAT_MOD_LINEAR)) {
                continue;
            }
            options.format = format;
            options.modifiers = {DRM_FORMAT_MOD_LINEAR};
            options.render = true;

            const auto restoreContext = qScopeGuard([ctx = EglContext::currentContext()]() {
                if (ctx) {
                    (void)ctx->makeCurrent();
                }
            });
            auto context = sourceDevice->eglContext();
            if (!context || !context->makeCurrent()) {
                return std::nullopt;
            }

            auto swapchain = Swapchain::create(targetDevice->allocator(), options);
            if (!swapchain) {
                return std::nullopt;
            }

            auto copy = std::make_unique<EglMultiGpuCopy>(sourceDevice, std::move(swapchain), std::move(context));
            return MultiGpuSwapchain::AllocationInfo{
                .swapchain = std::make_unique<MultiGpuSwapchain>(std::move(copy), nullptr, options.format),
                .importModifiers = sourceDevice->eglDisplay()->nonExternalOnlySupportedDrmFormats()[format],
            };
        }
        return std::nullopt;
    }

    if (!sourceDevice->allImportableFormats().contains(options.format)) {
        // This should never happen
        return std::nullopt;
    }

    // The destination buffer must not be migrated, or scanout will fail.
    if (sourceDevice->isInternal()) {
        auto retModifiers = destination->allImportableFormats()[options.format].intersected(options.modifiers);
        if (!retModifiers.isEmpty()) {
            // We can use the source buffer directly, since it's already in system memory.
            options.scanout = true;
            auto copy = createCopy(destination, sourceDevice, BufferType::SystemMemory, options.format, options.modifiers, targetDevice->allocator(), importFormats, options);
            if (copy) {
                return AllocationInfo{
                    .swapchain = std::make_unique<MultiGpuSwapchain>(std::move(copy->copy), nullptr, options.format),
                    .importModifiers = copy->sourceModifiers,
                };
            }
        }
        // If there's no matching formats, fall back to double copy
    }

    RenderDevice *sysMemDevice = GpuManager::self()->softwareDevice();
    RenderDevice *fallbackDevice = !sourceDevice->drmDevice() || sourceDevice->drmDevice()->isNvidia() ? destination : sourceDevice;

    options.scanout = false;
    std::optional<KWin::CopyRet> firstCopy;
    std::shared_ptr<HostMemoryGraphicsBufferAllocator> hostAllocator;
    if (sourceDevice->vulkanDevice() && sourceDevice->vulkanDevice()->minImportedHostPointerAlignment()
        && destination->vulkanDevice() && destination->vulkanDevice()->minImportedHostPointerAlignment()) {
        const auto alignment = std::lcm(*sourceDevice->vulkanDevice()->minImportedHostPointerAlignment(),
                                        *destination->vulkanDevice()->minImportedHostPointerAlignment());
        hostAllocator = std::make_shared<HostMemoryGraphicsBufferAllocator>(alignment);
        firstCopy = createCopy(sourceDevice, destination, BufferType::SystemMemory, options.format, options.modifiers, hostAllocator.get(), destination->allImportableFormats(), options, hostAllocator);
        if (!firstCopy) {
            hostAllocator.reset();
        }
    }
    if (!firstCopy && sysMemDevice) {
        firstCopy = createCopy(sourceDevice, destination, BufferType::SystemMemory, options.format, options.modifiers, sysMemDevice->allocator(), destination->allImportableFormats(), options);
    }
    if (!firstCopy) {
        firstCopy = createCopy(sourceDevice, destination, BufferType::SystemMemory, options.format, options.modifiers, fallbackDevice->allocator(), destination->allImportableFormats(), options);
    }
    if (!firstCopy) {
        return std::nullopt;
    }
    options.scanout = true;
    auto secondCopy = createCopy(destination, sourceDevice, BufferType::DeviceMemory, options.format, {firstCopy->copy->modifier()}, targetDevice->allocator(), importFormats, options, hostAllocator);
    if (!secondCopy) {
        return std::nullopt;
    }
    return AllocationInfo{
        .swapchain = std::make_unique<MultiGpuSwapchain>(std::move(firstCopy->copy), std::move(secondCopy->copy), options.format),
        .importModifiers = firstCopy->sourceModifiers,
    };
}

MultiGpuSwapchain::MultiGpuSwapchain(std::unique_ptr<MultiGpuCopy> &&firstCopy, std::unique_ptr<MultiGpuCopy> &&secondCopy, uint32_t sourceFormat)
    : m_firstCopy(std::move(firstCopy))
    , m_secondCopy(std::move(secondCopy))
    , m_format(m_secondCopy ? m_secondCopy->format() : m_firstCopy->format())
    , m_modifier(m_secondCopy ? m_secondCopy->modifier() : m_firstCopy->modifier())
    , m_size(m_firstCopy->size())
    , m_sourceFormat(sourceFormat)
{
    connect(GpuManager::self(), &GpuManager::renderDeviceRemoved, this, &MultiGpuSwapchain::handleDeviceRemoved);
    connect(m_firstCopy.get(), &MultiGpuCopy::gpuReset, this, &MultiGpuSwapchain::handleGpuReset);
    if (m_secondCopy) {
        connect(m_secondCopy.get(), &MultiGpuCopy::gpuReset, this, &MultiGpuSwapchain::handleGpuReset);
    }
}

MultiGpuSwapchain::~MultiGpuSwapchain()
{
}

std::optional<MultiGpuSwapchain::Ret> MultiGpuSwapchain::copyBuffer(GraphicsBuffer *buffer, const Region &damage, FileDescriptor &&sync, OutputFrame *frame,
                                                                    const std::shared_ptr<SyncReleasePoint> &releasePoint,
                                                                    const std::shared_ptr<ColorDescription> &color)
{
    if (!m_firstCopy) {
        return std::nullopt;
    }
    auto ret = m_firstCopy->copy(buffer, damage, std::move(sync), frame, releasePoint, color);
    if (m_secondCopy && ret) {
        ret = m_secondCopy->copy(ret->buffer, damage, std::move(ret->sync), frame, std::move(ret->releasePoint), ret->color);
    }
    return ret;
}

MultiGpuCopy::MultiGpuCopy(RenderDevice *device)
    : m_device(device)
{
}

VulkanMultiGpuCopy::VulkanMultiGpuCopy(RenderDevice *device, std::unique_ptr<Swapchain> &&swapchain,
                                       const std::shared_ptr<HostMemoryGraphicsBufferAllocator> &hostAllocator)
    : MultiGpuCopy(device)
    , m_hostAllocator(hostAllocator)
    , m_swapchain(std::move(swapchain))
{
    connect(m_device->vulkanDevice(), &VulkanDevice::deviceLost, this, &MultiGpuCopy::gpuReset);
}

static std::vector<vk::BufferImageCopy> bufferImageRegion(GraphicsBuffer *buffer, const Region &region)
{
    const uint32_t pitch = buffer->pitch();
    const uint32_t bytesPerPixel = FormatInfo::get(buffer->format())->bitsPerPixel / 8;
    return region.rects() | std::views::transform([&](const Rect &rect) {
        return vk::BufferImageCopy{
            // offset in bytes
            uint32_t(pitch * rect.y() + rect.x() * bytesPerPixel),
            // width and height in texels
            uint32_t(pitch / bytesPerPixel),
            uint32_t(buffer->size().height()),
            // image info
            vk::ImageSubresourceLayers{
                vk::ImageAspectFlagBits::eColor,
                0,
                0,
                1,
            },
            vk::Offset3D{rect.left(), rect.top(), 0},
            vk::Extent3D{uint32_t(rect.width()), uint32_t(rect.height()), 1},
        };
    }) | std::ranges::to<std::vector>();
}

/**
 * This method implements 4 different copy paths, in order of preference:
 * 1. import the source as VkImage, destination as VkBuffer, copy from image to buffer
 *   - this only works if the destination is linear, and formats match
 *   - this can handle the source buffer pointing to host memory
 * 2. import the source as VkBuffer, destination as VkImage, copy from buffer to image
 *   - this only works if the source is linear, and formats match
 *   - this can handle the destination buffer pointing to host memory
 * 3. import source and destination as VkImage, copy from image to image
 *   - this only works if the formats have the same texel size (for our purposes, bits per pixel)
 * 4. import source and destination as VkImage, blit from image to image
 *   - this works in all cases where the stride is compatible, but is slower than a copy
 * 5. import source and destination as VkImage, copy from image to image with a compute shader
 *   - this is required for YCbCr buffers
 *
 * GPUs can have very different stride alignment requirements for operations on images, and
 * importing a dmabuf as an image into a different GPU can be successful but then yield incorrect
 * results. It's also not possible to query the stride requirements and check them manually.
 *
 * With paths 1 and 2, we import the relevant dmabuf from the "other" GPU as a VkBuffer and
 * handle the stride correctly that way.
 * That's why they're always preferred, even if they're not faster than path 3.
 */
std::optional<MultiGpuSwapchain::Ret> VulkanMultiGpuCopy::copy(GraphicsBuffer *buffer,
                                                               const Region &damage,
                                                               FileDescriptor &&sync,
                                                               OutputFrame *frame,
                                                               const std::shared_ptr<SyncReleasePoint> &releasePoint,
                                                               const std::shared_ptr<ColorDescription> &color)
{
    if (damage.isEmpty() && m_currentSlot) {
        return MultiGpuSwapchain::Ret{
            .buffer = m_currentSlot->buffer(),
            .sync = m_currentSlot->releaseFd().duplicate(),
            .releasePoint = m_currentSlot->releasePoint(),
            .color = color,
        };
    }

    const auto copyVk = m_device->vulkanDevice();

    const auto sourceFormat = FormatInfo::get(buffer->format());

    const uint32_t swapchainBPC = FormatInfo::get(m_swapchain->format())->bitsPerPixel;
    const bool useTransferQueue = copyVk->transferQueue()
        && !sourceFormat->yuv
        && sourceFormat->bitsPerPixel == swapchainBPC;

    VulkanQueue *queue = nullptr;
    if (useTransferQueue) {
        queue = copyVk->transferQueue();
    } else if (sourceFormat->yuv) {
        queue = copyVk->computeQueue();
    } else {
        queue = copyVk->graphicsQueue();
    }

    m_currentSlot = m_swapchain->acquire();
    if (!m_currentSlot) {
        qCWarning(KWIN_VULKAN, "Swapchain acquire failed!");
        m_journal.clear();
        return std::nullopt;
    }

    // NOTE we can't have both source and destination as VkBuffer, since there's
    // no fitting command for copying between two image-like buffers in Vulkan.
    const bool useBufferCopy = useTransferQueue && buffer->format() == m_swapchain->format();
    const bool dstBufferAsBuffer = useBufferCopy
        && !buffer->hostDataAttributes()
        && m_swapchain->modifier() == DRM_FORMAT_MOD_LINEAR
        && !m_device->isCompatibleAsImage(m_currentSlot->buffer());
    const bool srcBufferAsBuffer = useBufferCopy
        && !dstBufferAsBuffer
        && buffer->modifier() == DRM_FORMAT_MOD_LINEAR
        && !m_device->isCompatibleAsImage(buffer);

    std::shared_ptr<VulkanBuffer> dstBuffer;
    if (dstBufferAsBuffer) {
        dstBuffer = copyVk->importBufferAsBuffer(m_currentSlot->buffer());
    }
    std::shared_ptr<VulkanTexture> dstTexture;
    if (!dstBuffer) {
        dstTexture = copyVk->importBuffer(m_currentSlot->buffer(), sourceFormat->yuv ? VulkanDevice::s_imageStorageFlags : VulkanDevice::s_imageSampleFlags);
    }
    if (!dstBuffer && !dstTexture) {
        qCWarning(KWIN_VULKAN, "Could not import destination buffer for multi GPU copy!");
        m_journal.clear();
        return std::nullopt;
    }

    std::shared_ptr<VulkanBuffer> srcBuffer;
    if (srcBufferAsBuffer) {
        srcBuffer = copyVk->importBufferAsBuffer(buffer);
    }
    std::shared_ptr<VulkanTexture> srcTexture;
    if (!srcBuffer) {
        srcTexture = copyVk->importBuffer(buffer, VulkanDevice::s_imageSampleFlags, color->yuvCoefficients(), color->range());
    }
    if (!srcBuffer && !srcTexture) {
        qCWarning(KWIN_VULKAN, "Could not import source buffer for multi GPU copy!");
        m_journal.clear();
        return std::nullopt;
    }

    const Rect completeRect{QPoint(), m_swapchain->size()};
    const Region toRender = (m_journal.accumulate(m_currentSlot->age(), completeRect) | damage) & completeRect;
    if (toRender.isEmpty()) {
        return MultiGpuSwapchain::Ret{
            .buffer = m_currentSlot->buffer(),
            .sync = m_currentSlot->releaseFd().duplicate(),
            .releasePoint = m_currentSlot->releasePoint(),
            .color = color,
        };
    }
    m_journal.add(damage);

    auto commandBuffer = queue->createCommandBuffer();
    vk::Result result = commandBuffer.begin(vk::CommandBufferBeginInfo{
        vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
    });
    if (result != vk::Result::eSuccess) {
        m_journal.clear();
        return std::nullopt;
    }

    std::unique_ptr<VulkanRenderTimeQuery> query;
    if (frame) {
        query = VulkanRenderTimeQuery::begin(copyVk, commandBuffer, queue->familyIndex());
    }

    std::vector<vk::BufferMemoryBarrier2> bufferBarriers;
    std::vector<vk::ImageMemoryBarrier2> imageBarriers;

    if (srcBuffer) {
        bufferBarriers.push_back(vk::BufferMemoryBarrier2{
            vk::PipelineStageFlagBits2::eAllCommands,
            vk::AccessFlagBits2::eMemoryWrite | vk::AccessFlagBits2::eMemoryRead,
            vk::PipelineStageFlagBits2::eAllCommands,
            vk::AccessFlagBits2::eMemoryWrite | vk::AccessFlagBits2::eMemoryRead,
            vk::QueueFamilyExternal,
            queue->familyIndex(),
            srcBuffer->handle(),
            0,
            srcBuffer->size(),
        });
    } else {
        imageBarriers.push_back(vk::ImageMemoryBarrier2{
            vk::PipelineStageFlagBits2::eAllCommands,
            vk::AccessFlagBits2::eMemoryWrite | vk::AccessFlagBits2::eMemoryRead,
            vk::PipelineStageFlagBits2::eAllCommands,
            vk::AccessFlagBits2::eMemoryWrite | vk::AccessFlagBits2::eMemoryRead,
            vk::ImageLayout::eGeneral,
            vk::ImageLayout::eGeneral,
            vk::QueueFamilyExternal,
            queue->familyIndex(),
            srcTexture->handle(),
            vk::ImageSubresourceRange{
                vk::ImageAspectFlagBits::eColor,
                0,
                1,
                0,
                1,
            },
        });
    }
    if (dstBuffer) {
        bufferBarriers.push_back(vk::BufferMemoryBarrier2{
            vk::PipelineStageFlagBits2::eAllCommands,
            vk::AccessFlagBits2::eMemoryWrite | vk::AccessFlagBits2::eMemoryRead,
            vk::PipelineStageFlagBits2::eAllCommands,
            vk::AccessFlagBits2::eMemoryWrite | vk::AccessFlagBits2::eMemoryRead,
            vk::QueueFamilyExternal,
            queue->familyIndex(),
            dstBuffer->handle(),
            0,
            dstBuffer->size(),
        });
    } else {
        imageBarriers.push_back(vk::ImageMemoryBarrier2{
            vk::PipelineStageFlagBits2::eAllCommands,
            vk::AccessFlagBits2::eMemoryWrite | vk::AccessFlagBits2::eMemoryRead,
            vk::PipelineStageFlagBits2::eAllCommands,
            vk::AccessFlagBits2::eMemoryWrite | vk::AccessFlagBits2::eMemoryRead,
            vk::ImageLayout::eGeneral,
            vk::ImageLayout::eGeneral,
            vk::QueueFamilyExternal,
            queue->familyIndex(),
            dstTexture->handle(),
            vk::ImageSubresourceRange{
                vk::ImageAspectFlagBits::eColor,
                0,
                1,
                0,
                1,
            },
        });
    }
    commandBuffer.pipelineBarrier2(vk::DependencyInfo{
        vk::DependencyFlags{},
        {},
        bufferBarriers,
        imageBarriers,
    });

    std::vector<VulkanDescriptor> descriptors;
    if (srcBuffer) {
        Q_ASSERT(dstTexture);
        const auto regions = bufferImageRegion(buffer, toRender);
        commandBuffer.copyBufferToImage(srcBuffer->handle(), dstTexture->handle(), vk::ImageLayout::eGeneral, regions);
    } else if (dstBuffer) {
        Q_ASSERT(srcTexture);
        const auto regions = bufferImageRegion(m_currentSlot->buffer(), toRender);
        commandBuffer.copyImageToBuffer(srcTexture->handle(), vk::ImageLayout::eGeneral, dstBuffer->handle(), regions);
    } else if (useTransferQueue) {
        const std::vector<vk::ImageCopy> regions = toRender.rects() | std::views::transform([](const Rect &rect) {
            return vk::ImageCopy{
                // src
                vk::ImageSubresourceLayers{
                    vk::ImageAspectFlagBits::eColor,
                    0,
                    0,
                    1,
                },
                vk::Offset3D{rect.left(), rect.top(), 0},
                // dst
                vk::ImageSubresourceLayers{
                    vk::ImageAspectFlagBits::eColor,
                    0,
                    0,
                    1,
                },
                vk::Offset3D{rect.left(), rect.top(), 0},
                vk::Extent3D{uint32_t(rect.width()), uint32_t(rect.height()), 1},
            };
        }) | std::ranges::to<std::vector>();
        commandBuffer.copyImage(srcTexture->handle(), vk::ImageLayout::eGeneral,
                                dstTexture->handle(), vk::ImageLayout::eGeneral,
                                regions);
    } else if (sourceFormat->yuv) {
        VulkanShader *shader = copyVk->findShader(QStringLiteral(":/copy_image2image.spv"),
                                                  vk::Format(sourceFormat->vulkanFormat),
                                                  color->yuvCoefficients(),
                                                  color->range());
        if (!shader) {
            return std::nullopt;
        }

        commandBuffer.bindShadersEXT(vk::ShaderStageFlagBits::eCompute, *shader->handle());

        auto inDescriptor = VulkanDescriptor::allocate(copyVk, shader->descriptorSetLayouts()[1], vk::DescriptorType::eCombinedImageSampler,
                                                       copyVk->ycbcrSamplerDescriptorCount(srcTexture->format()));
        auto outDescriptor = VulkanDescriptor::allocate(copyVk, shader->descriptorSetLayouts()[0], vk::DescriptorType::eStorageImage, 1);
        if (!inDescriptor || !outDescriptor) {
            return std::nullopt;
        }
        inDescriptor->write(srcTexture.get());
        outDescriptor->write(dstTexture.get());

        commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *shader->pipelineLayout(), 0, {*outDescriptor->set(), *inDescriptor->set()}, {});
        commandBuffer.dispatch(std::ceil(dstTexture->size().width() / 16.0), std::ceil(dstTexture->size().height() / 16.0), 1);

        descriptors.push_back(std::move(*inDescriptor));
        descriptors.push_back(std::move(*outDescriptor));
    } else {
        const std::vector<vk::ImageBlit> regions = toRender.rects() | std::views::transform([](const Rect &rect) {
            return vk::ImageBlit{
                // src
                vk::ImageSubresourceLayers{
                    vk::ImageAspectFlagBits::eColor,
                    0,
                    0,
                    1,
                },
                std::array{
                    vk::Offset3D{rect.left(), rect.top(), 0},
                    vk::Offset3D{rect.right(), rect.bottom(), 1},
                },
                // dst
                vk::ImageSubresourceLayers{
                    vk::ImageAspectFlagBits::eColor,
                    0,
                    0,
                    1,
                },
                std::array{
                    vk::Offset3D{rect.left(), rect.top(), 0},
                    vk::Offset3D{rect.right(), rect.bottom(), 1},
                },
            };
        }) | std::ranges::to<std::vector>();
        commandBuffer.blitImage(srcTexture->handle(), vk::ImageLayout::eGeneral,
                                dstTexture->handle(), vk::ImageLayout::eGeneral,
                                regions, vk::Filter::eNearest);
    }

    for (auto &barrier : imageBarriers) {
        barrier.setSrcQueueFamilyIndex(queue->familyIndex());
        barrier.setDstQueueFamilyIndex(vk::QueueFamilyExternal);
    }
    for (auto &barrier : bufferBarriers) {
        barrier.setSrcQueueFamilyIndex(queue->familyIndex());
        barrier.setDstQueueFamilyIndex(vk::QueueFamilyExternal);
    }
    commandBuffer.pipelineBarrier2(vk::DependencyInfo{
        vk::DependencyFlags{},
        {},
        bufferBarriers,
        imageBarriers,
    });

    if (query) {
        query->end(commandBuffer);
        frame->addRenderTimeQuery(std::move(query));
    }

    result = commandBuffer.end();
    if (result != vk::Result::eSuccess) {
        m_journal.clear();
        return std::nullopt;
    }
    auto completionFd = queue->submit(std::move(commandBuffer), std::move(sync), {buffer, m_currentSlot->buffer()}, {}, std::move(descriptors));
    if (!completionFd.has_value()) {
        return std::nullopt;
    }
    if (releasePoint) {
        releasePoint->addReleaseFence(*completionFd);
    }
    m_swapchain->release(m_currentSlot.get(), *completionFd);
    return MultiGpuSwapchain::Ret{
        .buffer = m_currentSlot->buffer(),
        .sync = std::move(*completionFd),
        .releasePoint = m_currentSlot->releasePoint(),
        .color = color,
    };
}

void VulkanMultiGpuCopy::resetDamageTracking()
{
    m_currentSlot.reset();
    m_swapchain->resetBufferAge();
    m_journal.clear();
}

QSize VulkanMultiGpuCopy::size() const
{
    return m_swapchain->size();
}

uint32_t VulkanMultiGpuCopy::format() const
{
    return m_swapchain->format();
}

uint64_t VulkanMultiGpuCopy::modifier() const
{
    return m_swapchain->modifier();
}

EglMultiGpuCopy::EglMultiGpuCopy(RenderDevice *device, std::shared_ptr<Swapchain> &&swapchain, std::shared_ptr<EglContext> &&context)
    : MultiGpuCopy(device)
    , m_context(std::move(context))
    , m_swapchain(std::move(swapchain))
{
}

std::optional<MultiGpuSwapchain::Ret> EglMultiGpuCopy::copy(GraphicsBuffer *buffer, const Region &damage, FileDescriptor &&sync, OutputFrame *frame,
                                                            const std::shared_ptr<SyncReleasePoint> &releasePoint,
                                                            const std::shared_ptr<ColorDescription> &color)
{
    const auto rgbColor = color->yuvCoefficients() == YUVMatrixCoefficients::Identity ? color : color->withYuvCoefficients(YUVMatrixCoefficients::Identity, EncodingRange::Full);
    if (damage.isEmpty() && m_currentSlot) {
        return MultiGpuSwapchain::Ret{
            .buffer = m_currentSlot->buffer(),
            .sync = m_currentSlot->releaseFd().duplicate(),
            .releasePoint = m_currentSlot->releasePoint(),
            .color = rgbColor,
        };
    }

    EglContext *previousContext = EglContext::currentContext();
    const auto restoreContext = qScopeGuard([previousContext]() {
        if (previousContext) {
            // TODO make the calling code responsible for this?
            // If this makeCurrent fails, things might crash :/
            (void)previousContext->makeCurrent();
        }
    });
    if (!m_context || !m_context->makeCurrent()) {
        Q_EMIT gpuReset();
        return std::nullopt;
    }

    EGLNativeFence importFence = EGLNativeFence::importFence(m_context->displayObject(), std::move(sync));
    importFence.waitSync();

    if (m_swapchain->options().software) {
        return cpuCopy(buffer, damage, frame, releasePoint, color);
    }

    std::unique_ptr<GLRenderTimeQuery> renderTime;
    if (frame) {
        renderTime = GLRenderTimeQuery::begin(m_context);
    }
    m_currentSlot = m_swapchain->acquire();
    if (!m_currentSlot) {
        m_journal.clear();
        return std::nullopt;
    }
    auto sourceTex = m_context->importDmaBufAsTexture(*buffer->dmabufAttributes(), color->yuvCoefficients(), color->range());
    if (!sourceTex) {
        m_journal.clear();
        return std::nullopt;
    }
    auto destinationFbo = m_context->importDmaBufAsFbo(m_currentSlot->buffer());
    if (!destinationFbo) {
        m_journal.clear();
        return std::nullopt;
    }

    const Rect completeRect{QPoint(), m_swapchain->size()};
    // GLVertexBuffer flips the clip region vertically. In other words, it maps (0, 0) to the
    // top-left corner of the render target. It does so because it's more convenient in the
    // rendering code.
    //
    // However, the input damage region is specified in the final graphics buffer coordinates,
    // with the origin in the top-left corner. In other words, damage = flipVertically(toRender),
    // so we apply a flip-y transform to get a toRender region so when GLVertexBuffer flips it,
    // we get the original input damage region.
    const Region toRender = OutputTransform(OutputTransform::FlipY).map((m_journal.accumulate(m_currentSlot->age(), completeRect) | damage) & completeRect, m_swapchain->size());
    m_journal.add(damage);

    m_context->pushFramebuffer(destinationFbo);
    ShaderBinder binder(sourceTex->target() == GL_TEXTURE_EXTERNAL_OES ? ShaderTrait::MapExternalTexture : ShaderTrait::MapTexture);
    QMatrix4x4 proj;
    proj.scale(1, -1);
    proj.ortho(QRectF(QPointF(), buffer->size()));
    binder.shader()->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, proj);

    sourceTex->render(toRender, buffer->size());

    m_context->popFramebuffer();
    EGLNativeFence fence(m_context->displayObject());
    m_swapchain->release(m_currentSlot.get(), fence.fileDescriptor());

    if (renderTime) {
        renderTime->end();
        frame->addRenderTimeQuery(std::move(renderTime));
    }
    if (releasePoint) {
        releasePoint->addReleaseFence(fence.fileDescriptor());
    }
    return MultiGpuSwapchain::Ret{
        .buffer = m_currentSlot->buffer(),
        .sync = fence.takeFileDescriptor(),
        .releasePoint = m_currentSlot->releasePoint(),
        .color = rgbColor,
    };
}

std::optional<MultiGpuSwapchain::Ret> EglMultiGpuCopy::cpuCopy(GraphicsBuffer *buffer,
                                                               const Region &damage,
                                                               OutputFrame *frame,
                                                               const std::shared_ptr<SyncReleasePoint> &releasePoint,
                                                               const std::shared_ptr<ColorDescription> &color)
{
    std::unique_ptr<CpuRenderTimeQuery> copyTime;
    if (frame) {
        copyTime = std::make_unique<CpuRenderTimeQuery>();
    }

    const auto slot = m_swapchain->acquire();
    if (!slot) {
        return std::nullopt;
    }

    auto fbo = m_context->importDmaBufAsFbo(buffer);
    if (!fbo) {
        return std::nullopt;
    }

    GraphicsBufferView view(slot->buffer(), GraphicsBuffer::MapFlag::Write);
    if (view.isNull()) {
        return std::nullopt;
    }

    m_context->pushFramebuffer(fbo);

    const auto size = buffer->size();
    const qsizetype srcStride = 4 * size.width();

    QImage *const dst = view.image();
    if (dst->bytesPerLine() == srcStride) {
        m_context->glReadnPixels(0, 0, dst->width(), dst->height(), GL_BGRA, GL_UNSIGNED_BYTE, dst->sizeInBytes(), dst->bits());
    } else {
        // there's padding, need to copy line by line
        if (m_cpuCopyCache.size() != dst->size()) {
            m_cpuCopyCache = QImage(dst->size(), QImage::Format_RGBA8888);
        }
        m_context->glReadnPixels(0, 0, dst->width(), dst->height(), GL_BGRA, GL_UNSIGNED_BYTE, m_cpuCopyCache.sizeInBytes(), m_cpuCopyCache.bits());
        for (int i = 0; i < dst->height(); i++) {
            std::memcpy(dst->scanLine(i), m_cpuCopyCache.scanLine(i), srcStride);
        }
    }

    m_context->popFramebuffer();

    m_swapchain->release(slot.get(), FileDescriptor{});
    if (frame) {
        copyTime->end();
        frame->addRenderTimeQuery(std::move(copyTime));
    }
    return MultiGpuSwapchain::Ret{
        .buffer = slot->buffer(),
        .sync = FileDescriptor{},
        .releasePoint = slot->releasePoint(),
        .color = color,
    };
}

void EglMultiGpuCopy::resetDamageTracking()
{
    m_currentSlot.reset();
    m_swapchain->resetBufferAge();
    m_journal.clear();
}

QSize EglMultiGpuCopy::size() const
{
    return m_swapchain->size();
}

uint32_t EglMultiGpuCopy::format() const
{
    return m_swapchain->format();
}

uint64_t EglMultiGpuCopy::modifier() const
{
    return m_swapchain->modifier();
}

void MultiGpuSwapchain::handleDeviceRemoved(RenderDevice *device)
{
    if (!m_firstCopy) {
        return;
    }
    if (m_firstCopy->m_device == device || (m_secondCopy && m_secondCopy->m_device == device)) {
        m_firstCopy.reset();
        m_secondCopy.reset();
    }
}

void MultiGpuSwapchain::resetDamageTracking()
{
    if (m_firstCopy) {
        m_firstCopy->resetDamageTracking();
    }
    if (m_secondCopy) {
        m_secondCopy->resetDamageTracking();
    }
}

void MultiGpuSwapchain::handleGpuReset()
{
    m_firstCopy.reset();
    m_secondCopy.reset();
    m_needsRecreation = true;
}

uint32_t MultiGpuSwapchain::format() const
{
    return m_format;
}

uint64_t MultiGpuSwapchain::modifier() const
{
    return m_modifier;
}

QSize MultiGpuSwapchain::size() const
{
    return m_size;
}

bool MultiGpuSwapchain::needsRecreation() const
{
    return m_needsRecreation;
}

bool MultiGpuSwapchain::isSuitableFor(GraphicsBuffer *buffer) const
{
    if (!m_firstCopy || needsRecreation()) {
        return false;
    }
    const auto attrs = buffer->dmabufAttributes();
    if (!attrs || attrs->format != m_sourceFormat || buffer->size() != m_size) {
        return false;
    }
    if (qobject_cast<VulkanMultiGpuCopy *>(m_firstCopy.get())) {
        return m_firstCopy->m_device->vulkanDevice()->sampleFormats().containsFormat(attrs->format, attrs->modifier);
    } else {
        return m_firstCopy->m_device->eglDisplay()->allSupportedDrmFormats().containsFormat(attrs->format, attrs->modifier);
    }
}

}

#include "moc_multigpuswapchain.cpp"
#include "multigpuswapchain.moc"
