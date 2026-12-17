/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2023-2026 Xaver Hugl <xaver.hugl@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "vulkan_texture.h"
#include "vulkan_descriptor.h"
#include "vulkan_device.h"
#include "vulkan_logging.h"
#include "vulkan_shader.h"

#include <utility>

namespace KWin
{

std::optional<std::pair<vk::Format, vk::ComponentMapping>> VulkanTexture::qImageToVulkanFormat(QImage::Format format)
{
    // TODO support the rest of the formats using swizzles?
    switch (format) {
    case QImage::Format_Alpha8:
    case QImage::Format_Grayscale8:
        return std::make_pair(vk::Format::eR8Unorm, s_identitySwizzle);
    case QImage::Format_Grayscale16:
        return std::make_pair(vk::Format::eR16Unorm, s_identitySwizzle);
    case QImage::Format_RGB16:
        return std::make_pair(vk::Format::eR5G6B5UnormPack16, s_identitySwizzle);
    case QImage::Format_RGB555:
        return std::make_pair(vk::Format::eA1R5G5B5UnormPack16, s_identitySwizzle);
    case QImage::Format_RGB888:
        return std::make_pair(vk::Format::eR8G8B8Unorm, s_identitySwizzle);
    case QImage::Format_RGB444:
        return std::make_pair(vk::Format::eR4G4B4A4UnormPack16, s_opaqueSwizzle);
    case QImage::Format_ARGB4444_Premultiplied:
        return std::make_pair(vk::Format::eR4G4B4A4UnormPack16, s_identitySwizzle);
    case QImage::Format_RGBX8888:
        return std::make_pair(vk::Format::eR8G8B8A8Unorm, s_opaqueSwizzle);
    case QImage::Format_RGBA8888_Premultiplied:
        return std::make_pair(vk::Format::eR8G8B8A8Unorm, s_identitySwizzle);
    case QImage::Format_RGB32:
        return std::make_pair(vk::Format::eB8G8R8A8Unorm, s_opaqueSwizzle);
    case QImage::Format_ARGB32:
    case QImage::Format_ARGB32_Premultiplied:
        return std::make_pair(vk::Format::eB8G8R8A8Unorm, s_identitySwizzle);
    case QImage::Format_BGR30:
        return std::make_pair(vk::Format::eA2B10G10R10UnormPack32, s_opaqueSwizzle);
    case QImage::Format_A2BGR30_Premultiplied:
        return std::make_pair(vk::Format::eA2B10G10R10UnormPack32, s_identitySwizzle);
    case QImage::Format_RGBX64:
        return std::make_pair(vk::Format::eR16G16B16A16Unorm, s_opaqueSwizzle);
    case QImage::Format_RGBA64_Premultiplied:
        return std::make_pair(vk::Format::eR16G16B16A16Unorm, s_identitySwizzle);
    case QImage::Format_RGBX16FPx4:
        return std::make_pair(vk::Format::eR16G16B16A16Sfloat, s_opaqueSwizzle);
    case QImage::Format_RGBA16FPx4_Premultiplied:
        return std::make_pair(vk::Format::eR16G16B16A16Sfloat, s_identitySwizzle);
    case QImage::Format_RGBX32FPx4:
        return std::make_pair(vk::Format::eR32G32B32A32Sfloat, s_opaqueSwizzle);
    case QImage::Format_RGBA32FPx4_Premultiplied:
        return std::make_pair(vk::Format::eR32G32B32A32Sfloat, s_identitySwizzle);
    default:
        return std::nullopt;
    }
}

std::optional<QImage::Format> VulkanTexture::vulkanToQImageFormat(vk::Format format)
{
    // TODO support the rest of the formats using swizzles
    switch (format) {
    case vk::Format::eR8Unorm:
        return QImage::Format_Grayscale8;
    case vk::Format::eR16Unorm:
        return QImage::Format_Grayscale16;
    case vk::Format::eR8G8B8A8Unorm:
        return QImage::Format_RGBA8888_Premultiplied;
    case vk::Format::eR16G16B16A16Unorm:
        return QImage::Format_RGBA64_Premultiplied;
    case vk::Format::eR16G16B16A16Sfloat:
        return QImage::Format_RGBA16FPx4_Premultiplied;
    case vk::Format::eR32G32B32A32Sfloat:
        return QImage::Format_RGBA32FPx4_Premultiplied;
    case vk::Format::eB8G8R8A8Unorm:
        return QImage::Format_ARGB32_Premultiplied;
    default:
        return std::nullopt;
    }
}

VulkanTexture::VulkanTexture(VulkanDevice *device, vk::Format format, vk::raii::Image &&image,
                             vk::raii::ImageView &&view, vk::raii::Sampler &&sampler,
                             std::vector<vk::raii::DeviceMemory> &&memory, const QSize &size,
                             vk::ComponentMapping swizzles)
    : m_device(device)
    , m_format(format)
    , m_memory(std::move(memory))
    , m_image(std::move(image))
    , m_view(std::move(view))
    , m_sampler(std::move(sampler))
    , m_size(size)
    , m_swizzles(swizzles)
{
}

VulkanTexture::~VulkanTexture()
{
}

VulkanDevice *VulkanTexture::device() const
{
    return m_device;
}

QSize VulkanTexture::size() const
{
    return m_size;
}

const vk::ComponentMapping &VulkanTexture::swizzles() const
{
    return m_swizzles;
}

const vk::raii::Image &VulkanTexture::handle() const
{
    return m_image;
}

const vk::raii::ImageView &VulkanTexture::view() const
{
    return m_view;
}

const vk::raii::Sampler &VulkanTexture::sampler() const
{
    return m_sampler;
}

vk::Format VulkanTexture::format() const
{
    return m_format;
}

std::optional<std::vector<VulkanDescriptor>> VulkanTexture::copyTo(VulkanTexture *other,
                                                                   vk::raii::CommandBuffer &commandBuffer) const
{
    VulkanShader *shader = m_device->findShader(QStringLiteral(":/copy_image2image.spv"));
    if (!shader) {
        return std::nullopt;
    }

    commandBuffer.bindShadersEXT(vk::ShaderStageFlagBits::eCompute, *shader->handle());

    auto inDescriptor = VulkanDescriptor::allocate(m_device, shader->descriptorSetLayouts()[1],
                                                   vk::DescriptorType::eCombinedImageSampler, 1);
    auto outDescriptor = VulkanDescriptor::allocate(m_device, shader->descriptorSetLayouts()[0],
                                                    vk::DescriptorType::eStorageImage, 1);
    if (!inDescriptor || !outDescriptor) {
        return std::nullopt;
    }
    inDescriptor->write(this);
    outDescriptor->write(other);

    commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *shader->pipelineLayout(), 0,
                                     {*outDescriptor->set(), *inDescriptor->set()}, {});
    commandBuffer.dispatch(std::ceil(other->size().width() / 16.0), std::ceil(other->size().height() / 16.0), 1);

    std::vector<VulkanDescriptor> ret;
    ret.push_back(std::move(*inDescriptor));
    ret.push_back(std::move(*outDescriptor));
    return ret;
}

bool VulkanTexture::supportsDownload(QImage &target) const
{
    const auto opt = qImageToVulkanFormat(target.format());
    if (!opt) {
        return false;
    }
    return m_device->storageVkFormats().contains(opt->first);
}

bool VulkanTexture::downloadTo(QImage &target, FileDescriptor &&sync) const
{
    const auto opt = qImageToVulkanFormat(target.format());
    if (!opt) {
        return false;
    }
    const auto &[format, swizzle] = *opt;

    const uint32_t bytesPerPixel = target.depth() / 8;
    const vk::DeviceSize bufferSize = m_size.width() * m_size.height() * bytesPerPixel;

    vk::BufferCreateInfo bufferInfo{
        vk::BufferCreateFlags(),
        bufferSize,
        vk::BufferUsageFlagBits::eTransferDst,
    };
    auto stagingMemory = m_device->allocateMemory(bufferInfo, vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);
    if (!*stagingMemory) {
        return false;
    }
    auto [bufResult, stagingBuffer] = m_device->logicalDevice().createBuffer(bufferInfo);
    if (bufResult != vk::Result::eSuccess) {
        return false;
    }
    stagingBuffer.bindMemory(stagingMemory, 0);

    auto commandBuffer = m_device->graphicsQueue()->createCommandBuffer();
    commandBuffer.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});

    std::unique_ptr<VulkanTexture> intermediary;
    std::vector<VulkanDescriptor> descriptors;
    if (format != m_format || swizzle != s_identitySwizzle) {
        // TODO cache this intermediary texture for repeated downloads?
        intermediary = VulkanTexture::allocate(m_device, format, m_size,
                                               vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eStorage,
                                               s_identitySwizzle);
        if (!intermediary) {
            return false;
        }
        auto opt = copyTo(intermediary.get(), commandBuffer);
        if (!opt) {
            return false;
        }
        descriptors = std::move(*opt);

        vk::ImageMemoryBarrier toTransferSrc{
            vk::AccessFlags{},
            vk::AccessFlagBits::eTransferRead,
            vk::ImageLayout::eGeneral,
            vk::ImageLayout::eGeneral,
            vk::QueueFamilyIgnored,
            vk::QueueFamilyIgnored,
            *intermediary->m_image,
            vk::ImageSubresourceRange{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        commandBuffer.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader, vk::PipelineStageFlagBits::eTransfer, {}, {}, {}, toTransferSrc);
    }

    vk::BufferImageCopy2 copyRegion{
        0,
        uint32_t(m_size.width()),
        uint32_t(m_size.height()),
        vk::ImageSubresourceLayers{
            vk::ImageAspectFlagBits::eColor,
            0,
            0,
            1,
        },
        vk::Offset3D(0, 0, 0),
        vk::Extent3D(m_size.width(), m_size.height(), 1),
    };
    commandBuffer.copyImageToBuffer2(vk::CopyImageToBufferInfo2{
        intermediary ? *intermediary->handle() : *m_image,
        vk::ImageLayout::eGeneral,
        *stagingBuffer,
        copyRegion,
    });
    commandBuffer.end();

    m_device->graphicsQueue()->submitBlocking(std::move(commandBuffer), std::move(sync));

    // use mapMemory/unmapMemory (Vulkan 1.0) instead of mapMemory2/unmapMemory2 (Vulkan 1.4)
    // for compatibility with lavapipe and other drivers that don't support 1.4
    auto [mapResult, dataPtr] = stagingMemory.mapMemory(0, bufferSize);
    if (mapResult != vk::Result::eSuccess) {
        return false;
    }

    std::memcpy(target.bits(), dataPtr, bufferSize);
    stagingMemory.unmapMemory();

    return true;
}

QImage VulkanTexture::download() const
{
    const auto qFormat = vulkanToQImageFormat(m_format);
    if (!qFormat) {
        qCWarning(KWIN_VULKAN) << "Unsupported format for download:" << vk::to_string(m_format);
        return {};
    }
    m_device->waitIdle();
    QImage result(m_size, *qFormat);
    if (!downloadTo(result, FileDescriptor{})) {
        return QImage{};
    }
    return result;
}

bool VulkanTexture::update(const QImage &img, const Region &region, const QPoint &offset)
{
    if (img.size() != m_size) {
        return false;
    }
    const auto opt = qImageToVulkanFormat(img.format());
    if (!opt || opt->first != m_format) {
        return false;
    }

    // FIXME this is terrible. Instead, pass the command buffer in as
    // an argument, and leave synchronization up to the caller?
    m_device->waitIdle();

    vk::BufferCreateInfo bufferInfo{
        vk::BufferCreateFlags(),
        vk::DeviceSize(img.sizeInBytes()),
        vk::BufferUsageFlagBits::eTransferSrc,
    };
    auto stagingMemory = m_device->allocateMemory(bufferInfo, vk::MemoryPropertyFlagBits::eHostVisible);
    if (!*stagingMemory) {
        return false;
    }
    auto [result, stagingBuffer] = m_device->logicalDevice().createBuffer(bufferInfo);
    if (result != vk::Result::eSuccess) {
        return false;
    }
    stagingBuffer.bindMemory(stagingMemory, 0);
    auto [mapResult, dataPtr] = stagingMemory.mapMemory(0, vk::DeviceSize(img.sizeInBytes()));
    if (mapResult != vk::Result::eSuccess) {
        return false;
    }
    std::memcpy(dataPtr, img.constBits(), img.sizeInBytes());
    stagingMemory.unmapMemory();

    auto commandBuffer = m_device->graphicsQueue()->createCommandBuffer();
    commandBuffer.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
    const uint32_t bytesPerPixel = img.depth() / 8;
    const auto regions = region.rects() | std::views::transform([&img, &offset, bytesPerPixel](const Rect &rect) {
        return vk::BufferImageCopy2{
            vk::DeviceSize(rect.y() * img.bytesPerLine() + rect.x() * bytesPerPixel), // offset in bytes
            uint32_t(img.width()), // row length
            uint32_t(img.height()), // image height
            vk::ImageSubresourceLayers{
                vk::ImageAspectFlagBits::eColor,
                0, // mip map level
                0, // base array layer
                1, // layer count
            },
            vk::Offset3D(rect.x() + offset.x(), rect.y() + offset.y(), 0),
            vk::Extent3D(rect.width(), rect.height(), 1),
        };
    }) | std::ranges::to<std::vector>();
    commandBuffer.copyBufferToImage2(vk::CopyBufferToImageInfo2{
        *stagingBuffer,
        *m_image,
        vk::ImageLayout::eGeneral,
        regions,
    });
    commandBuffer.end();
    m_device->graphicsQueue()->submitBlocking(std::move(commandBuffer), FileDescriptor{});

    return true;
}

bool VulkanTexture::update(const QImage &img)
{
    return update(img, Region(0, 0, img.width(), img.height()));
}

std::unique_ptr<VulkanTexture> VulkanTexture::allocate(VulkanDevice *device, vk::Format format,
                                                       const QSize &size, vk::ImageUsageFlags usage,
                                                       vk::ComponentMapping swizzles)
{
    vk::ImageCreateInfo info{
        vk::ImageCreateFlags(),
        vk::ImageType::e2D,
        format,
        vk::Extent3D(size.width(), size.height(), 1),
        1, // mipmap levels
        1, // array layers
        vk::SampleCountFlagBits::e1,
        vk::ImageTiling::eOptimal,
        usage,
        vk::SharingMode::eExclusive,
        {}, // queue family indices
        vk::ImageLayout::eUndefined,
    };
    auto [result, image] = device->logicalDevice().createImage(info);
    if (result != vk::Result::eSuccess) {
        qCWarning(KWIN_VULKAN) << "creating image failed!" << vk::to_string(result);
        return nullptr;
    }

    auto memory = device->allocateMemory(info, vk::MemoryPropertyFlagBits::eDeviceLocal);
    if (!*memory) {
        return nullptr;
    }
    image.bindMemory(memory, 0);

    // we will only use the general image layout everywhere else,
    // so transition the image here once and then never again.
    auto commandBuffer = device->graphicsQueue()->createCommandBuffer();
    commandBuffer.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
    vk::ImageMemoryBarrier toTransferSrc{
        vk::AccessFlags{},
        vk::AccessFlagBits::eTransferWrite,
        vk::ImageLayout::eUndefined,
        vk::ImageLayout::eGeneral,
        vk::QueueFamilyIgnored,
        vk::QueueFamilyIgnored,
        *image,
        vk::ImageSubresourceRange{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    };
    commandBuffer.pipelineBarrier(vk::PipelineStageFlagBits::eFragmentShader, vk::PipelineStageFlagBits::eTransfer, {}, {}, {}, toTransferSrc);
    commandBuffer.end();

    // FIXME this is terrible. Instead, pass the command buffer in as
    // an argument, and leave synchronization up to the caller.
    device->graphicsQueue()->submitBlocking(std::move(commandBuffer), FileDescriptor{});

    vk::raii::ImageView view{nullptr};
    if (usage & (vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage)) {
        view = createView(device, image, format, swizzles);
        if (!*view) {
            return nullptr;
        }
    }

    vk::raii::Sampler sampler{nullptr};
    if (usage & vk::ImageUsageFlagBits::eSampled) {
        sampler = createSampler(device);
        if (!*sampler) {
            return nullptr;
        }
    }

    std::vector<vk::raii::DeviceMemory> mem;
    mem.push_back(std::move(memory));
    return std::make_unique<VulkanTexture>(device, format, std::move(image), std::move(view), std::move(sampler), std::move(mem), size);
}

std::unique_ptr<VulkanTexture> VulkanTexture::upload(VulkanDevice *device, const QImage &image, vk::ImageUsageFlags usage)
{
    const auto opt = qImageToVulkanFormat(image.format());
    if (!opt) {
        return nullptr;
    }
    const auto &[format, swizzle] = *opt;
    auto ret = allocate(device, format, image.size(), usage);
    if (!ret) {
        return nullptr;
    }
    ret->update(image);
    return ret;
}

vk::raii::Sampler VulkanTexture::createSampler(VulkanDevice *device)
{
    vk::SamplerCreateInfo samplerInfo{
        vk::SamplerCreateFlags{},
        vk::Filter::eLinear, // mag filter
        vk::Filter::eLinear, // min filter
        vk::SamplerMipmapMode::eNearest,
        vk::SamplerAddressMode::eClampToEdge,
        vk::SamplerAddressMode::eClampToEdge,
        vk::SamplerAddressMode::eClampToEdge,
        0,
        false, // enable anisotropy
        0, // maxAnisotropy
        false, // enable compare
        vk::CompareOp::eNever,
        0, // min lod
        0, // max lod
        vk::BorderColor::eFloatTransparentBlack,
        false, // unnormalized coordinates
    };
    auto [samplerResult, sampler] = device->logicalDevice().createSampler(samplerInfo);
    if (samplerResult != vk::Result::eSuccess) {
        return nullptr;
    }
    return std::move(sampler);
}

vk::raii::ImageView VulkanTexture::createView(VulkanDevice *device, vk::Image image, vk::Format format,
                                              vk::ComponentMapping swizzles)
{
    vk::ImageViewCreateInfo viewInfo{
        vk::ImageViewCreateFlags{},
        image,
        vk::ImageViewType::e2D,
        format,
        swizzles,
        vk::ImageSubresourceRange{
            vk::ImageAspectFlagBits::eColor,
            0,
            1,
            0,
            1,
        },
    };
    auto [viewResult, view] = device->logicalDevice().createImageView(viewInfo);
    if (viewResult != vk::Result::eSuccess) {
        return nullptr;
    }
    return std::move(view);
}

}
