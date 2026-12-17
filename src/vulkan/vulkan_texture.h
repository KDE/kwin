/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2023-2026 Xaver Hugl <xaver.hugl@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once
#include "core/region.h"
#include "kwin_export.h"
#include "utils/filedescriptor.h"

#include <QImage>
#include <QSize>
#include <vulkan/vulkan_raii.hpp>

namespace KWin
{

class VulkanDevice;
class VulkanDescriptor;

class KWIN_EXPORT VulkanTexture
{
public:
    static constexpr auto s_identitySwizzle = vk::ComponentMapping{};
    static constexpr auto s_opaqueSwizzle = vk::ComponentMapping{
        vk::ComponentSwizzle::eR,
        vk::ComponentSwizzle::eG,
        vk::ComponentSwizzle::eB,
        vk::ComponentSwizzle::eOne,
    };

    static std::optional<std::pair<vk::Format, vk::ComponentMapping>> qImageToVulkanFormat(QImage::Format format);
    static std::optional<QImage::Format> vulkanToQImageFormat(vk::Format format);
    static std::unique_ptr<VulkanTexture> allocate(VulkanDevice *device, vk::Format format, const QSize &size, vk::ImageUsageFlags usage,
                                                   vk::ComponentMapping swizzles = s_identitySwizzle);
    static std::unique_ptr<VulkanTexture> upload(VulkanDevice *device, const QImage &image, vk::ImageUsageFlags usage);
    static vk::raii::Sampler createSampler(VulkanDevice *device);
    static vk::raii::ImageView createView(VulkanDevice *device, vk::Image image, vk::Format format,
                                          vk::ComponentMapping swizzles = s_identitySwizzle);

    explicit VulkanTexture(VulkanDevice *device, vk::Format format, vk::raii::Image &&image,
                           vk::raii::ImageView &&view, vk::raii::Sampler &&sampler,
                           std::vector<vk::raii::DeviceMemory> &&memory, const QSize &size,
                           vk::ComponentMapping swizzles = s_identitySwizzle);
    VulkanTexture(VulkanTexture &&other) = delete;
    VulkanTexture(const VulkanTexture &) = delete;
    ~VulkanTexture();

    VulkanDevice *device() const;

    /**
     * NOTE the format and size have to match in order for the update to work
     */
    bool update(const QImage &img, const Region &region, const QPoint &offset = QPoint());
    /**
     * NOTE the format and size have to match in order for the update to work
     */
    bool update(const QImage &img);

    bool supportsDownload(QImage &target) const;
    bool downloadTo(QImage &target, FileDescriptor &&sync) const;
    QImage download() const;

    const vk::raii::Image &handle() const;
    const vk::raii::ImageView &view() const;
    const vk::raii::Sampler &sampler() const;
    vk::Format format() const;
    QSize size() const;
    const vk::ComponentMapping &swizzles() const;

private:
    std::optional<std::vector<VulkanDescriptor>> copyTo(VulkanTexture *other, vk::raii::CommandBuffer &commandBuffer) const;

    VulkanDevice *m_device;
    vk::Format m_format;
    std::vector<vk::raii::DeviceMemory> m_memory;
    vk::raii::Image m_image;
    vk::raii::ImageView m_view;
    vk::raii::Sampler m_sampler;
    QSize m_size;
    vk::ComponentMapping m_swizzles;
};

}
