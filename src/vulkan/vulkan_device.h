/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2023-2026 Xaver Hugl <xaver.hugl@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once
#include "core/colorspace.h"
#include "core/drm_formats.h"
#include "kwin_export.h"
#include "utils/filedescriptor.h"
#include "vulkan_queue.h"

#include <QHash>
#include <QObject>
#include <QVector>
#include <memory>
#include <optional>

namespace KWin
{

class VulkanTexture;
class GraphicsBuffer;
struct DmaBufAttributes;
class RenderDevice;
class VulkanBuffer;
struct HostMemoryAttributes;

class KWIN_EXPORT VulkanDevice : public QObject
{
    Q_OBJECT

public:
    // Transfer formats should be present in all flag combinations.
    static constexpr auto s_imageSampleFlags = vk::ImageUsageFlagBits::eSampled
        | vk::ImageUsageFlagBits::eTransferSrc
        | vk::ImageUsageFlagBits::eTransferDst;
    static constexpr auto s_imageStorageFlags = s_imageSampleFlags | vk::ImageUsageFlagBits::eStorage;

    explicit VulkanDevice(vk::raii::PhysicalDevice physicalDevice, vk::raii::Device &&logicalDevice,
                          std::vector<vk::QueueFamilyProperties> &&queueProperties, vk::PhysicalDeviceType type,
                          std::optional<VkDeviceSize> minImportedHostPointerAlignment);
    VulkanDevice(VulkanDevice &&other) = delete;
    VulkanDevice(const VulkanDevice &) = delete;
    ~VulkanDevice();

    std::shared_ptr<VulkanTexture> importBuffer(GraphicsBuffer *buffer, vk::ImageUsageFlags usage,
                                                YUVMatrixCoefficients coefficients = YUVMatrixCoefficients::Identity,
                                                EncodingRange range = EncodingRange::Full);
    std::shared_ptr<VulkanBuffer> importBufferAsBuffer(GraphicsBuffer *buffer);

    bool isSoftwareRenderer() const;
    vk::PhysicalDeviceType type() const;
    QString name() const;

    vk::raii::DeviceMemory allocateMemory(const vk::ImageCreateInfo &imageInfo, vk::MemoryPropertyFlags memoryProperties);
    vk::raii::DeviceMemory allocateMemory(const vk::BufferCreateInfo &bufferInfo, vk::MemoryPropertyFlags memoryProperties);

    std::optional<VkDeviceSize> minImportedHostPointerAlignment() const;

    const FormatModifierMap &sampleFormats() const;
    const FormatModifierMap &storageFormats() const;
    const std::unordered_set<vk::Format> &sampleVkFormats() const;
    const std::unordered_set<vk::Format> &storageVkFormats() const;
    uint32_t ycbcrSamplerDescriptorCount(vk::Format format) const;

    const vk::raii::Device &logicalDevice() const;

    VulkanQueue *graphicsQueue() const;
    VulkanQueue *computeQueue() const;
    VulkanQueue *transferQueue() const;

    std::span<const vk::QueueFamilyProperties> queueFamilyProperties() const;
    float nanosecondsPerQueryTick() const;

    std::optional<vk::raii::Semaphore> importSemaphore(FileDescriptor &&syncFd) const;

    /**
     * NOTE avoid using this if at all possible, it's obviously terrible for performance!
     */
    void waitIdle();

    /**
     * Handle the "VK_ERROR_DEVICE_LOST" error by flagging this device as lost and releasing
     * all resources related to it. The render device will later delete this device and
     * (attempt to) create a new one.
     *
     * The error can happen with (swapchain and presentation related commands excluded):
     * - vkCreateDevice
     * - vkQueueSubmit
     * - vkGetFenceStatus
     * - vkWaitForFences
     * - vkGetSemaphoreCounterValue
     * - vkWaitSemaphoresKHR
     * - vkGetEventStatus
     * - vkQueueWaitIdle
     * - vkDeviceWaitIdle
     * - vkGetQueryPoolResults
     * - vkQueueBindSparse
     */
    void handleDeviceLoss();

    /**
     * loads all YUV permutations of the shader
     */
    bool loadYuvShader(const QString &path, std::vector<vk::DescriptorSetLayoutBinding> &&descriptorSetLayouts, vk::Format format);
    VulkanShader *findShader(const QString &path, vk::Format format, YUVMatrixCoefficients coefficients, EncodingRange range);

    bool loadShader(const QString &path, std::vector<vk::DescriptorSetLayoutBinding> &&descriptorSetLayouts);
    VulkanShader *findShader(const QString &path);

Q_SIGNALS:
    /**
     * This signal is emitted when the associated Vulkan device has been
     * lost, and before it is deleted. In response, all Vulkan resources
     * of this device must be released.
     * If creating a new Vulkan device is successful, resources can be
     * re-created at a later time.
     */
    void deviceLost();

private:
    void getQueues();
    void loadShaders();
    void queryFormats(FormatModifierMap &ret, std::unordered_set<vk::Format> &vkRet, vk::ImageUsageFlags flags);
    std::optional<uint32_t> findMemoryType(uint32_t typeBits, vk::MemoryPropertyFlags memoryPropertyFlags) const;
    std::shared_ptr<VulkanTexture> importDmabuf(const DmaBufAttributes *attributes, vk::ImageUsageFlags usage,
                                                YUVMatrixCoefficients coefficients, EncodingRange range);
    std::shared_ptr<VulkanBuffer> importDmabufAsBuffer(const DmaBufAttributes *attributes, vk::BufferUsageFlags usage);
    std::shared_ptr<VulkanBuffer> importHostPointerAsBuffer(const HostMemoryAttributes *attributes, vk::BufferUsageFlags usage);

    struct SamplerKey
    {
        vk::Format format;
        YUVMatrixCoefficients coefficients;
        EncodingRange encodingRange;

        auto operator<=>(const SamplerKey &) const = default;
    };
    const vk::SamplerYcbcrConversion *createYuvConversion(const SamplerKey &key);
    const vk::Sampler *createSampler(const SamplerKey &key);

    vk::PhysicalDeviceType m_type;
    vk::raii::PhysicalDevice m_physical;
    vk::raii::Device m_logical;
    FormatModifierMap m_sampleFormats;
    FormatModifierMap m_storageFormats;
    std::unordered_set<vk::Format> m_sampleVkFormats;
    std::unordered_set<vk::Format> m_storageVkFormats;
    std::unordered_map<vk::Format, uint32_t> m_yuvSamplerCount;
    std::vector<vk::QueueFamilyProperties> m_queueProperties;
    vk::PhysicalDeviceMemoryProperties m_memoryProperties;
    vk::PhysicalDeviceLimits m_deviceLimits;
    std::optional<VkDeviceSize> m_minImportedHostPointerAlignment;
    QString m_name;

    std::unique_ptr<VulkanQueue> m_graphicsQueue;
    std::unique_ptr<VulkanQueue> m_computeQueue;
    std::unique_ptr<VulkanQueue> m_transferQueue;

    QHash<GraphicsBuffer *, std::shared_ptr<VulkanTexture>> m_importedTextures;
    QHash<GraphicsBuffer *, std::shared_ptr<VulkanBuffer>> m_importedBuffers;
    bool m_lost = false;

    struct ShaderKey
    {
        QString path;
        SamplerKey sampler;

        auto operator<=>(const ShaderKey &) const = default;
    };
    std::map<ShaderKey, std::shared_ptr<VulkanShader>> m_shaders;
    std::map<SamplerKey, vk::raii::SamplerYcbcrConversion> m_yuvConversions;
    std::map<SamplerKey, vk::raii::Sampler> m_samplers;
};

}
