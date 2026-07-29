/*
    SPDX-FileCopyrightText: 2022 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "opengl/glutils.h"
#include "scene/itemrenderer.h"
#include "scene/surfaceitem.h"
#include "utils/damagejournal.h"

#include <unordered_set>

namespace KWin
{

class RenderDevice;
class Swapchain;
class SwapchainSlot;
class IccShader;
class GLRenderTimeQuery;

class KWIN_EXPORT ItemRendererOpenGL : public ItemRenderer
{
public:
    struct RenderNode
    {
        ShaderTraits traits;
        GLTexture *texture;
        RenderGeometry geometry;
        QMatrix4x4 transformMatrix;
        int firstVertex = 0;
        int vertexCount = 0;
        qreal opacity = 1;
        bool hasAlpha = false;
        std::shared_ptr<ColorDescription> colorDescription;
        RenderingIntent renderingIntent;
        std::shared_ptr<SyncReleasePoint> bufferReleasePoint;
        QVector4D box;
        QVector4D borderRadius;
        int borderThickness = 0;
        QColor borderColor;
        bool paintHole = false;
        bool hasFloatingPointColor = false;
        std::optional<RectF> layerDebugBox;
    };

    struct RenderCorner
    {
        RectF box;
        BorderRadius radius;
    };

    struct RenderContext
    {
        QList<RenderNode> renderNodes;
        QStack<QMatrix4x4> transformStack;
        QStack<qreal> opacityStack;
        QStack<RenderCorner> cornerStack;
        const QMatrix4x4 projectionMatrix;
        const QMatrix4x4 rootTransform;
        const Region deviceClip;
        const qreal renderTargetScale;
        const QPointF viewportOrigin;
        const QPoint renderOffset;
    };

    explicit ItemRendererOpenGL(RenderDevice *device);
    ~ItemRendererOpenGL() override;

    bool init() override;

    std::unique_ptr<Texture> createTexture(GraphicsBuffer *buffer, const FileDescriptor &sync,
                                           const std::shared_ptr<SyncReleasePoint> &releasePoint,
                                           const std::shared_ptr<ColorDescription> &color) override;
    std::unique_ptr<Texture> createTexture(const QImage &image) override;

    std::unique_ptr<NinePatch> createNinePatch(const QImage &image) override;
    std::unique_ptr<NinePatch> createNinePatch(const QImage &topLeftPatch,
                                               const QImage &topPatch,
                                               const QImage &topRightPatch,
                                               const QImage &rightPatch,
                                               const QImage &bottomRightPatch,
                                               const QImage &bottomPatch,
                                               const QImage &bottomLeftPatch,
                                               const QImage &leftPatch) override;

    std::unique_ptr<Atlas> createAtlas(const QList<QImage> &sprites) override;

    std::optional<OutputLayerBeginFrameInfo> beginFrame(const OutputLayerBeginFrameInfo &beginInfo,
                                                        RenderView *view,
                                                        OutputFrame *frame) override;
    FileDescriptor endFrame(const Region &repaint, RenderView *view, OutputFrame *frame) override;

    void renderBackground(const RenderTarget &renderTarget, const RenderViewport &viewport, const Region &deviceRegion) override;
    bool renderItem(const RenderTarget &renderTarget, const RenderViewport &viewport, Item *item, int mask, const Region &deviceRegion, const WindowPaintData &data, const std::function<bool(Item *)> &filter, const std::function<bool(Item *)> &holeFilter) override;

    void setLayerDebugging(bool enable) override;
    EglContext *context() const override;
    bool testRenderTargetImport(GraphicsBuffer *buffer) override;
    void removeView(RenderView *view) override;

private:
    QVector4D modulate(float opacity, float brightness) const;
    void setBlendEnabled(bool enabled);
    bool createRenderNode(Item *item, RenderContext *context, const std::function<bool(Item *)> &filter, const std::function<bool(Item *)> &holeFilter);
    bool maybeCreateSingleRenderNode(Item *item, RenderContext *context, bool hole);
    void visualizeFractional(const RenderViewport &viewport, const Region &logicalRegion, const RenderContext &renderContext);

    std::shared_ptr<EglContext> m_context;
    bool m_blendingEnabled = false;
    std::unordered_set<std::shared_ptr<SyncReleasePoint>> m_releasePoints;
    std::unique_ptr<GLRenderTimeQuery> m_renderTimeQuery;

    struct ShadowBuffer
    {
        std::unique_ptr<Swapchain> swapchain;
        DamageJournal journal;
        std::shared_ptr<ColorDescription> color;
        std::unique_ptr<IccShader> iccShader;

        std::shared_ptr<SwapchainSlot> currentSlot;
        GLFramebuffer *lastTarget = nullptr;
        Region lastDeviceRepair;
    };
    std::unordered_map<RenderView *, ShadowBuffer> m_shadowBuffers;

    struct
    {
        bool fractionalEnabled = false;
        std::unique_ptr<GLShader> fractionalShader;
        bool layerEnabled = false;
    } m_debug;
};

} // namespace KWin
