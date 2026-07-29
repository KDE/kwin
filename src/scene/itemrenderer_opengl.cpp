/*
    SPDX-FileCopyrightText: 2022 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "scene/itemrenderer_opengl.h"
#include "core/backendoutput.h"
#include "core/colorpipeline.h"
#include "core/pixelgrid.h"
#include "core/renderdevice.h"
#include "core/rendertarget.h"
#include "core/renderviewport.h"
#include "core/syncobjtimeline.h"
#include "effect/effect.h"
#include "opengl/egldisplay.h"
#include "opengl/eglnativefence.h"
#include "opengl/glrendertimequery.h"
#include "opengl/icc_shader.h"
#include "scene/decorationitem.h"
#include "scene/imageitem.h"
#include "scene/opengl/atlas.h"
#include "scene/opengl/ninepatch.h"
#include "scene/opengl/texture.h"
#include "scene/outlinedborderitem.h"
#include "scene/scene.h"
#include "scene/shadowitem.h"
#include "scene/surfaceitem.h"
#include "scene/workspacescene.h"
#include "swapchain.h"
#include "utils/common.h"
#include "utils/envvar.h"

namespace KWin
{

static const bool s_forcePresentSync = environmentVariableBoolValue("KWIN_DRM_FORCE_GL_FINISH_PRESENT").value_or(false);

ItemRendererOpenGL::ItemRendererOpenGL(RenderDevice *device)
    : ItemRenderer(device)
{
    const QString visualizeOptionsString = qEnvironmentVariable("KWIN_SCENE_VISUALIZE");
    if (!visualizeOptionsString.isEmpty()) {
        const QStringList visualizeOptions = visualizeOptionsString.split(';');
        m_debug.fractionalEnabled = visualizeOptions.contains(QLatin1StringView("fractional"));
    }
}

ItemRendererOpenGL::~ItemRendererOpenGL()
{
    if (m_context) {
        std::ignore = m_context->makeCurrent();
    }
}

bool ItemRendererOpenGL::init()
{
    m_context = m_renderDevice->eglContext();
    return m_context != nullptr;
}

std::unique_ptr<Texture> ItemRendererOpenGL::createTexture(GraphicsBuffer *buffer, const FileDescriptor &sync,
                                                           const std::shared_ptr<SyncReleasePoint> &releasePoint,
                                                           const std::shared_ptr<ColorDescription> &color)
{
    return BufferTextureOpenGL::create(m_renderDevice, buffer, sync, releasePoint, color);
}

std::unique_ptr<Texture> ItemRendererOpenGL::createTexture(const QImage &image)
{
    return ImageTextureOpenGL::create(m_context, image);
}

std::unique_ptr<NinePatch> ItemRendererOpenGL::createNinePatch(const QImage &image)
{
    return NinePatchOpenGL::create(m_context, image);
}

std::unique_ptr<NinePatch> ItemRendererOpenGL::createNinePatch(const QImage &topLeftPatch,
                                                               const QImage &topPatch,
                                                               const QImage &topRightPatch,
                                                               const QImage &rightPatch,
                                                               const QImage &bottomRightPatch,
                                                               const QImage &bottomPatch,
                                                               const QImage &bottomLeftPatch,
                                                               const QImage &leftPatch)
{
    return NinePatchOpenGL::create(m_context, topLeftPatch, topPatch, topRightPatch, rightPatch, bottomRightPatch, bottomPatch, bottomLeftPatch, leftPatch);
}

std::unique_ptr<Atlas> ItemRendererOpenGL::createAtlas(const QList<QImage> &sprites)
{
    return AtlasOpenGL::create(m_context, sprites);
}

std::optional<OutputLayerBeginFrameInfo> ItemRendererOpenGL::beginFrame(const OutputLayerBeginFrameInfo &beginInfo,
                                                                        RenderView *view,
                                                                        OutputFrame *frame)
{
    if (!m_context || !m_context->makeCurrent()) {
        return std::nullopt;
    }

    OutputTransform transform = beginInfo.renderTarget.transform();
    GLFramebuffer *fbo = beginInfo.renderTarget.framebuffer();
    if (!fbo) {
        fbo = m_context->importDmaBufAsFbo(beginInfo.renderTarget.buffer());
        transform = transform.combine(OutputTransform::FlipY);
    }
    if (!fbo) {
        return std::nullopt;
    }
    fbo->colorAttachment()->setContentTransform(transform);

    if (frame) {
        m_renderTimeQuery = GLRenderTimeQuery::begin(m_context);
    }

    const bool needsShadow = view && view->layer()
        && view->backendOutput() && view->backendOutput()->needsShadowBuffer();
    if (!needsShadow) {
        m_shadowBuffers.erase(view);
        m_context->pushFramebuffer(fbo);
        m_context->streamingVbo()->beginFrame();
        return OutputLayerBeginFrameInfo{
            .renderTarget = RenderTarget(fbo, beginInfo.renderTarget.colorDescription()),
            .repaint = beginInfo.repaint,
        };
    }

    const auto iccProfile = view->backendOutput()->currentIccProfile();

    auto it = m_shadowBuffers.find(view);
    if (it == m_shadowBuffers.end() || it->second.swapchain->size() != beginInfo.renderTarget.size() || bool(it->second.iccShader) != bool(iccProfile)) {
        const auto formats = OutputLayer::filterAndSortFormats(m_renderDevice->eglDisplay()->nonExternalOnlySupportedDrmFormats(),
                                                               view->layer()->requiredAlphaBits(),
                                                               view->backendOutput()->colorPowerTradeoff());
        std::unique_ptr<Swapchain> swapchain;
        for (const auto format : formats) {
            GraphicsBufferOptions options{
                .size = beginInfo.renderTarget.size(),
                .format = format.drmFormat,
                .modifiers = m_renderDevice->eglDisplay()->nonExternalOnlySupportedDrmFormats()[format.drmFormat],
                .software = false,
                .scanout = false,
                .render = true,
            };
            swapchain = Swapchain::create(m_renderDevice->allocator(), options);
            if (swapchain) {
                break;
            }
        }
        if (!swapchain) {
            return std::nullopt;
        }
        std::unique_ptr<IccShader> shader;
        if (iccProfile) {
            shader = IccShader::create();
            if (!shader) {
                return std::nullopt;
            }
        }
        it = m_shadowBuffers.insert_or_assign(it, view, ShadowBuffer{
                                                            .swapchain = std::move(swapchain),
                                                            .iccShader = std::move(shader),
                                                        });
    }

    ShadowBuffer &buffer = it->second;
    if (buffer.color != view->backendOutput()->blendingColor()) {
        buffer.color = view->backendOutput()->blendingColor();
        buffer.journal.clear();
    }

    buffer.currentSlot = buffer.swapchain->acquire();
    if (!buffer.currentSlot) {
        return std::nullopt;
    }
    const auto shadowFbo = m_context->importDmaBufAsFbo(buffer.currentSlot->buffer());
    if (!shadowFbo) {
        return std::nullopt;
    }
    shadowFbo->colorAttachment()->setContentTransform(transform);

    m_context->pushFramebuffer(shadowFbo);
    m_context->streamingVbo()->beginFrame();

    buffer.lastTarget = fbo;
    buffer.lastDeviceRepair = beginInfo.repaint;
    return OutputLayerBeginFrameInfo{
        .renderTarget = RenderTarget{shadowFbo, buffer.color},
        .repaint = buffer.journal.accumulate(buffer.currentSlot->age(), Region::infinite()),
    };
}

FileDescriptor ItemRendererOpenGL::endFrame(const Region &repainted, RenderView *view, OutputFrame *frame)
{
    m_context->popFramebuffer();

    const auto it = m_shadowBuffers.find(view);
    if (it != m_shadowBuffers.end()) {
        ShadowBuffer &buffer = it->second;
        const auto source = m_context->importDmaBufAsTexture(buffer.currentSlot->buffer());

        ShaderBinder binder = buffer.iccShader ? ShaderBinder(buffer.iccShader->shader()) : ShaderBinder(ShaderTrait::MapTexture | ShaderTrait::TransformColorspace);
        if (!binder.shader()) {
            return FileDescriptor{};
        }
        if (buffer.iccShader) {
            buffer.iccShader->setUniforms(view->backendOutput()->currentIccProfile(),
                                          buffer.color,
                                          view->backendOutput()->wireColor(),
                                          view->backendOutput()->wireTransfer(),
                                          RenderingIntent::AbsoluteColorimetricNoAdaptation);
        } else {
            binder.shader()->setColorspaceUniforms(view->backendOutput()->blendingColor(),
                                                   view->backendOutput()->layerBlendingColor(),
                                                   RenderingIntent::AbsoluteColorimetricNoAdaptation);
        }

        QMatrix4x4 mat;
        mat.scale(1, -1);
        mat.ortho(QRectF(QPointF(), source->size()));
        binder.shader()->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, mat);
        glDisable(GL_BLEND);

        const auto mapping = source->contentTransform();
        const QSize rotatedSize = mapping.map(source->size());
        const Region repaint = mapping.map((repainted | buffer.lastDeviceRepair) & Rect(QPoint(), rotatedSize), rotatedSize);

        m_context->pushFramebuffer(buffer.lastTarget);
        m_context->renderRegion(repaint, [&]() {
            source->render(source->size());
        });
        m_context->popFramebuffer();

        EGLNativeFence fence(m_context->displayObject());
        buffer.swapchain->release(buffer.currentSlot.get(), fence.fileDescriptor());
        buffer.currentSlot.reset();

        buffer.journal.add(repainted);
    }

    m_context->streamingVbo()->endOfFrame();

    if (frame) {
        m_renderTimeQuery->end();
        frame->addRenderTimeQuery(std::move(m_renderTimeQuery));
    }

    // older versions of the NVidia proprietary driver support neither implicit sync nor EGL_ANDROID_native_fence_sync
    EGLNativeFence fence(m_renderDevice->eglDisplay());
    if (!fence.isValid() || !m_context->displayObject()->supportsNativeFence() || s_forcePresentSync) {
        glFinish();
    }

    if (fence.isValid()) {
        for (const auto &releasePoint : m_releasePoints) {
            releasePoint->addReleaseFence(fence.fileDescriptor());
        }
    }
    m_releasePoints.clear();

    return fence.takeFileDescriptor();
}

QVector4D ItemRendererOpenGL::modulate(float opacity, float brightness) const
{
    const float a = opacity;
    const float rgb = opacity * brightness;

    return QVector4D(rgb, rgb, rgb, a);
}

void ItemRendererOpenGL::setBlendEnabled(bool enabled)
{
    if (enabled && !m_blendingEnabled) {
        glEnable(GL_BLEND);
    } else if (!enabled && m_blendingEnabled) {
        glDisable(GL_BLEND);
    }

    m_blendingEnabled = enabled;
}

static RenderGeometry createGeometry(ItemRenderer *renderer, const Item *item, const ItemRendererOpenGL::RenderContext *context)
{
    const WindowQuadList quads = item->quads(renderer);

    RenderGeometry geometry;
    geometry.reserve(quads.count() * 6);

    for (const WindowQuad &quad : std::as_const(quads)) {
        geometry.appendWindowQuad(quad, context->renderTargetScale);
    }

    return geometry;
}

bool ItemRendererOpenGL::maybeCreateSingleRenderNode(Item *item, RenderContext *context, bool hole)
{
    const Rect deviceBounds = RectF(context->transformStack.top().mapRect(item->rect().scaled(context->renderTargetScale)))
                                  .translated(context->renderOffset - context->viewportOrigin)
                                  .rounded();
    if (deviceBounds.isEmpty()) {
        return true;
    }
    if (!context->deviceClip.intersects(deviceBounds)) {
        return true;
    }

    // For multi-gpu copies, preprocess may change the active EGL context,
    // and switching back can fail in the case of a GPU reset.
    item->preprocess(this);
    if (!EglContext::currentContext()) {
        return false;
    }

    RenderGeometry geometry = createGeometry(this, item, context);

    if (auto shadowItem = qobject_cast<ShadowItem *>(item)) {
        if (!geometry.isEmpty()) {
            const auto ninePatch = static_cast<NinePatchOpenGL *>(shadowItem->ninePatch(m_renderDevice));
            if (ninePatch && ninePatch->texture()) {
                RenderNode &renderNode = context->renderNodes.emplace_back(RenderNode{
                    .traits = ShaderTrait::MapTexture,
                    .texture = ninePatch->texture(),
                    .geometry = std::move(geometry),
                    .transformMatrix = context->transformStack.top(),
                    .opacity = context->opacityStack.top(),
                    .hasAlpha = true,
                    .colorDescription = item->colorDescription(),
                    .renderingIntent = item->renderingIntent(),
                    .bufferReleasePoint = nullptr,
                    .paintHole = hole,
                });
                renderNode.geometry.postProcessTextureCoordinates(ninePatch->texture()->matrix(UnnormalizedCoordinates));
            }
        }
    } else if (auto decorationItem = qobject_cast<DecorationItem *>(item)) {
        if (!geometry.isEmpty()) {
            auto atlas = static_cast<const AtlasOpenGL *>(decorationItem->atlas(m_renderDevice));
            if (atlas && atlas->texture()) {
                RenderNode &renderNode = context->renderNodes.emplace_back(RenderNode{
                    .traits = ShaderTrait::MapTexture,
                    .texture = atlas->texture(),
                    .geometry = std::move(geometry),
                    .transformMatrix = context->transformStack.top(),
                    .opacity = context->opacityStack.top(),
                    .hasAlpha = true,
                    .colorDescription = item->colorDescription(),
                    .renderingIntent = item->renderingIntent(),
                    .bufferReleasePoint = nullptr,
                    .paintHole = hole,
                });
                renderNode.geometry.postProcessTextureCoordinates(atlas->texture()->matrix(UnnormalizedCoordinates));
            }
        }
    } else if (auto surfaceItem = qobject_cast<SurfaceItem *>(item)) {
        auto texture = static_cast<TextureOpenGL *>(surfaceItem->texture(m_renderDevice));
        if (texture && texture->texture()) {
            if (!geometry.isEmpty()) {
                RenderNode &renderNode = context->renderNodes.emplace_back(RenderNode{
                    .texture = texture->texture(),
                    .geometry = std::move(geometry),
                    .transformMatrix = context->transformStack.top(),
                    .opacity = context->opacityStack.top(),
                    .hasAlpha = surfaceItem->hasAlphaChannel(),
                    .colorDescription = item->colorDescription(),
                    .renderingIntent = item->renderingIntent(),
                    .bufferReleasePoint = texture->releasePoint(),
                    .paintHole = hole,
                    .hasFloatingPointColor = texture->isFloatingPoint(),
                    .layerDebugBox = m_debug.layerEnabled ? std::optional(item->rect()) : std::nullopt,
                });

                if (texture->texture()->target() == GL_TEXTURE_EXTERNAL_OES) {
                    renderNode.traits = ShaderTrait::MapExternalTexture;
                } else {
                    renderNode.traits = ShaderTrait::MapTexture;
                }

                renderNode.geometry.postProcessTextureCoordinates(texture->texture()->matrix(UnnormalizedCoordinates));

                if (!context->cornerStack.isEmpty()) {
                    const auto &top = context->cornerStack.top();

                    renderNode.traits |= ShaderTrait::RoundedCorners;
                    renderNode.hasAlpha = true;
                    renderNode.box = QVector4D(top.box.x() + top.box.width() * 0.5,
                                               top.box.y() + top.box.height() * 0.5,
                                               top.box.width() * 0.5,
                                               top.box.height() * 0.5);
                    renderNode.borderRadius = top.radius.toVector();
                }
            }
        }
    } else if (auto imageItem = qobject_cast<ImageItem *>(item)) {
        if (!geometry.isEmpty()) {
            auto texture = static_cast<TextureOpenGL *>(imageItem->texture(m_renderDevice));
            if (texture && texture->texture()) {
                RenderNode &renderNode = context->renderNodes.emplace_back(RenderNode{
                    .traits = ShaderTrait::MapTexture,
                    .texture = texture->texture(),
                    .geometry = std::move(geometry),
                    .transformMatrix = context->transformStack.top(),
                    .opacity = context->opacityStack.top(),
                    .hasAlpha = imageItem->image().hasAlphaChannel(),
                    .colorDescription = item->colorDescription(),
                    .renderingIntent = item->renderingIntent(),
                    .bufferReleasePoint = texture->releasePoint(),
                    .paintHole = hole,
                });
                renderNode.geometry.postProcessTextureCoordinates(texture->texture()->matrix(UnnormalizedCoordinates));
            }
        }
    } else if (auto borderItem = qobject_cast<OutlinedBorderItem *>(item)) {
        if (!geometry.isEmpty()) {
            const BorderOutline outline = borderItem->outline();
            const int thickness = std::round(outline.thickness() * context->renderTargetScale);
            const RectF outerRect = borderItem->rect().scaled(context->renderTargetScale).rounded();
            const RectF innerRect = outerRect.adjusted(thickness, thickness, -thickness, -thickness);
            context->renderNodes.append(RenderNode{
                .traits = ShaderTrait::Border,
                .geometry = std::move(geometry),
                .transformMatrix = context->transformStack.top(),
                .opacity = context->opacityStack.top(),
                .hasAlpha = true,
                .colorDescription = borderItem->colorDescription(),
                .renderingIntent = borderItem->renderingIntent(),
                .box = QVector4D(innerRect.x() + innerRect.width() * 0.5,
                                 innerRect.y() + innerRect.height() * 0.5,
                                 innerRect.width() * 0.5,
                                 innerRect.height() * 0.5),
                .borderRadius = outline.radius().scaled(context->renderTargetScale).rounded().toVector(),
                .borderThickness = thickness,
                .borderColor = outline.color(),
                .paintHole = hole,
            });
        }
    }
    return true;
}

bool ItemRendererOpenGL::createRenderNode(Item *item, RenderContext *context, const std::function<bool(Item *)> &filter, const std::function<bool(Item *)> &holeFilter)
{
    bool hole = false;
    if (filter && filter(item)) {
        if (!holeFilter || !holeFilter(item)) {
            return true;
        }
        hole = true;
    }
    const QList<Item *> sortedChildItems = item->sortedChildItems();

    const auto logicalPosition = QVector2D(item->position().x(), item->position().y());
    const auto scale = context->renderTargetScale;

    QMatrix4x4 matrix;
    matrix.translate(roundVector(logicalPosition * scale).toVector3D());
    if (context->transformStack.size() == 1) {
        matrix *= context->rootTransform;
    }
    if (!item->transform().isIdentity()) {
        matrix.scale(scale, scale);
        matrix *= item->transform();
        matrix.scale(1 / scale, 1 / scale);
    }
    context->transformStack.push(context->transformStack.top() * matrix);

    context->opacityStack.push(context->opacityStack.top() * item->opacity());

    for (Item *childItem : sortedChildItems) {
        if (childItem->z() >= 0) {
            break;
        }
        if (childItem->explicitVisible()) {
            if (!createRenderNode(childItem, context, filter, holeFilter)) {
                return false;
            }
        }
    }

    if (const BorderRadius radius = item->borderRadius(); !radius.isNull()) {
        const RectF nativeRect = item->rect().scaled(context->renderTargetScale).rounded();
        const BorderRadius nativeRadius = radius.scaled(context->renderTargetScale).rounded();
        context->cornerStack.push({
            .box = nativeRect,
            .radius = nativeRadius,
        });
    } else if (!context->cornerStack.isEmpty()) {
        const auto &top = std::as_const(context->cornerStack).top();
        context->cornerStack.push({
            .box = matrix.inverted().mapRect(top.box),
            .radius = top.radius,
        });
    }

    if (!maybeCreateSingleRenderNode(item, context, hole)) {
        return false;
    }

    for (Item *childItem : sortedChildItems) {
        if (childItem->z() < 0) {
            continue;
        }
        if (childItem->explicitVisible()) {
            if (!createRenderNode(childItem, context, filter, holeFilter)) {
                return false;
            }
        }
    }

    context->transformStack.pop();
    context->opacityStack.pop();
    if (!context->cornerStack.isEmpty()) {
        context->cornerStack.pop();
    }
    return true;
}

void ItemRendererOpenGL::renderBackground(const RenderTarget &renderTarget, const RenderViewport &viewport, const Region &deviceRegion)
{
    const auto clipped = deviceRegion & renderTarget.transformedRect();
    if (clipped.isEmpty()) {
        return;
    }
    const auto bufferRect = viewport.transform().map(clipped, renderTarget.transformedSize());

    glClearColor(0, 0, 0, 0);
    EglContext::currentContext()->renderRegion(bufferRect, [&]() {
        glClear(GL_COLOR_BUFFER_BIT);
    });
}

bool ItemRendererOpenGL::renderItem(const RenderTarget &renderTarget, const RenderViewport &viewport, Item *item, int mask, const Region &deviceRegion, const WindowPaintData &data, const std::function<bool(Item *)> &filter, const std::function<bool(Item *)> &holeFilter)
{
    if (deviceRegion.isEmpty()) {
        return true;
    }

    RenderContext renderContext{
        .projectionMatrix = viewport.projectionMatrix(),
        .rootTransform = data.toMatrix(viewport.scale()), // TODO: unify transforms
        .deviceClip = deviceRegion & renderTarget.transformedRect(),
        .renderTargetScale = viewport.scale(),
        .viewportOrigin = viewport.scaledRenderRect().topLeft(),
        .renderOffset = viewport.renderOffset(),
    };

    renderContext.transformStack.push(QMatrix4x4());
    renderContext.opacityStack.push(data.opacity());

    if (!createRenderNode(item, &renderContext, filter, holeFilter)) {
        return false;
    }

    int totalVertexCount = 0;
    for (const RenderNode &node : std::as_const(renderContext.renderNodes)) {
        totalVertexCount += node.geometry.count();
    }
    if (totalVertexCount == 0) {
        return true;
    }

    GLVertexBuffer *vbo = GLVertexBuffer::streamingBuffer();
    vbo->reset();
    vbo->setAttribLayout(std::span(GLVertexBuffer::GLVertex2DLayout), sizeof(GLVertex2D));

    const auto map = vbo->map<GLVertex2D>(totalVertexCount);
    if (!map) {
        EglContext::currentContext()->setFailed();
        return true;
    }

    for (int i = 0, v = 0; i < renderContext.renderNodes.count(); i++) {
        RenderNode &renderNode = renderContext.renderNodes[i];
        renderNode.firstVertex = v;
        renderNode.vertexCount = renderNode.geometry.count();
        renderNode.geometry.copy(map->subspan(v));
        v += renderNode.geometry.count();
    }

    vbo->unmap();
    vbo->bindArrays();

    // Make sure the blend function is set up correctly in case we will be doing blending
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    // The scissor region must be in the render target local coordinate system.
    const QSize bufferOffset = renderTarget.transform().map(QSize(viewport.renderOffset().x(), viewport.renderOffset().y()));
    const Rect offsetClip = Rect(QPoint(bufferOffset.width(), bufferOffset.height()), renderTarget.size() - 2 * bufferOffset);
    const Region scissorRegion = viewport.transform().map(deviceRegion & renderTarget.transformedRect(), renderTarget.transformedSize()) & offsetClip;

    ShaderTraits lastTraits;
    GLShader *shader = nullptr;
    for (int i = 0; i < renderContext.renderNodes.count(); i++) {
        const RenderNode &renderNode = renderContext.renderNodes[i];

        ShaderTraits traits = renderNode.traits;
        if (renderNode.opacity != 1.0 || data.brightness() != 1.0) {
            traits |= ShaderTrait::Modulate;
        }
        if (data.saturation() != 1.0) {
            traits |= ShaderTrait::AdjustSaturation;
        }
        if (data.brightness() != 1.0 || data.saturation() != 1.0) {
            // make sure that brightness and saturation adjustments are always applied in linear space
            traits |= ShaderTrait::TransformColorspace;
        } else {
            const auto colorTransformation = ColorPipeline::create(renderNode.colorDescription, renderTarget.colorDescription(), renderNode.renderingIntent,
                                                                   renderNode.hasFloatingPointColor ? ColorPipeline::InputType::FloatingPoint : ColorPipeline::InputType::FixedPoint);
            if (!colorTransformation.isIdentity()) {
                traits |= ShaderTrait::TransformColorspace;
            }
        }

        if (renderNode.paintHole) {
            traits = (traits & ShaderTrait::RoundedCorners) | ShaderTrait::UniformColor;
            glBlendFunc(GL_ONE_MINUS_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            setBlendEnabled(true);
        } else {
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            setBlendEnabled(renderNode.hasAlpha || renderNode.opacity < 1.0);
        }

        if (!shader || traits != lastTraits) {
            lastTraits = traits;
            if (shader) {
                ShaderManager::instance()->popShader();
            }
            shader = ShaderManager::instance()->pushShader(traits);
            if (!shader) {
                continue;
            }
            if (traits & ShaderTrait::AdjustSaturation) {
                const auto toXYZ = renderTarget.colorDescription()->containerColorimetry().toXYZ();
                shader->setUniform(GLShader::FloatUniform::Saturation, data.saturation());
                shader->setUniform(GLShader::Vec3Uniform::PrimaryBrightness, QVector3D(toXYZ(1, 0), toXYZ(1, 1), toXYZ(1, 2)));
            }

            if (traits & ShaderTrait::MapTexture) {
                shader->setUniform(GLShader::IntUniform::Sampler, 0);
            } else if (traits & ShaderTrait::MapMultiPlaneTexture) {
                shader->setUniform(GLShader::IntUniform::Sampler, 0);
                shader->setUniform(GLShader::IntUniform::Sampler1, 1);
            }
        }
        shader->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, renderContext.projectionMatrix * renderNode.transformMatrix);
        if (traits & ShaderTrait::Modulate) {
            shader->setUniform(GLShader::Vec4Uniform::ModulationConstant, modulate(renderNode.opacity, data.brightness()));
        }
        if (traits & ShaderTrait::TransformColorspace) {
            shader->setColorspaceUniforms(renderNode.colorDescription, renderTarget.colorDescription(), renderNode.renderingIntent);
        }
        if (traits & ShaderTrait::RoundedCorners) {
            shader->setUniform(GLShader::Vec4Uniform::Box, renderNode.box);
            shader->setUniform(GLShader::Vec4Uniform::CornerRadius, renderNode.borderRadius);
        }
        if (traits & ShaderTrait::Border) {
            shader->setUniform(GLShader::Vec4Uniform::Box, renderNode.box);
            shader->setUniform(GLShader::Vec4Uniform::CornerRadius, renderNode.borderRadius);
            shader->setUniform(GLShader::IntUniform::Thickness, renderNode.borderThickness);
            shader->setUniform(GLShader::ColorUniform::Color, renderNode.borderColor);
        }
        if (renderNode.paintHole) {
            shader->setUniform(GLShader::ColorUniform::Color, QColor(0, 0, 0, 255));
        }

        if (renderNode.texture && !renderNode.paintHole) {
            glActiveTexture(GL_TEXTURE0);
            renderNode.texture->bind();
        }

        vbo->draw(scissorRegion, GL_TRIANGLES, renderNode.firstVertex, renderNode.vertexCount);

        if (renderNode.texture && !renderNode.paintHole) {
            glActiveTexture(GL_TEXTURE0);
            renderNode.texture->unbind();
        }

        if (renderNode.bufferReleasePoint) {
            m_releasePoints.insert(renderNode.bufferReleasePoint);
        }

        if (renderNode.layerDebugBox.has_value()) {
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            setBlendEnabled(true);
            if (shader) {
                ShaderManager::instance()->popShader();
            }
            lastTraits = ShaderTrait::Border;
            shader = ShaderManager::instance()->pushShader(lastTraits);
            if (!shader) {
                continue;
            }
            shader->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, renderContext.projectionMatrix * renderNode.transformMatrix);

            const RectF box = renderNode.layerDebugBox->scaled(viewport.scale()).adjusted(10, 10, -10, -10);
            shader->setUniform(GLShader::Vec4Uniform::Box, QVector4D(box.horizontalCenter(), box.verticalCenter(), box.width() * 0.5, box.height() * 0.5));
            shader->setUniform(GLShader::Vec4Uniform::CornerRadius, QVector4D(0, 0, 0, 0));
            shader->setUniform(GLShader::IntUniform::Thickness, 10);
            if (renderNode.paintHole) {
                shader->setUniform(GLShader::ColorUniform::Color, QColor(0, 255, 0, 50));
            } else {
                shader->setUniform(GLShader::ColorUniform::Color, QColor(255, 0, 0, 50));
            }
            vbo->draw(scissorRegion, GL_TRIANGLES, renderNode.firstVertex, renderNode.vertexCount);
        }
    }
    if (shader) {
        // some other code assumes texture 0 is active
        glActiveTexture(GL_TEXTURE0);
        ShaderManager::instance()->popShader();
    }

    if (m_debug.fractionalEnabled) {
        visualizeFractional(viewport, scissorRegion, renderContext);
    }

    vbo->unbindArrays();

    setBlendEnabled(false);

    return true;
}

void ItemRendererOpenGL::visualizeFractional(const RenderViewport &viewport, const Region &logicalRegion, const RenderContext &renderContext)
{
    if (!m_debug.fractionalShader) {
        m_debug.fractionalShader = ShaderManager::instance()->generateShaderFromFile(
            ShaderTrait::MapTexture,
            QStringLiteral(":/scene/opengl/shaders/debug_fractional.vert"),
            QStringLiteral(":/scene/opengl/shaders/debug_fractional.frag"));
    }

    if (!m_debug.fractionalShader) {
        return;
    }

    ShaderBinder debugShaderBinder(m_debug.fractionalShader.get());
    m_debug.fractionalShader->setUniform("fractionalPrecision", 0.01f);

    auto screenSize = viewport.renderRect().size() * viewport.scale();
    m_debug.fractionalShader->setUniform("screenSize", QVector2D(float(screenSize.width()), float(screenSize.height())));

    GLVertexBuffer *vbo = GLVertexBuffer::streamingBuffer();

    for (int i = 0; i < renderContext.renderNodes.count(); i++) {
        const RenderNode &renderNode = renderContext.renderNodes[i];

        setBlendEnabled(true);

        QVector2D size;
        if (renderNode.texture) {
            size = QVector2D(renderNode.texture->width(), renderNode.texture->height());
        }

        m_debug.fractionalShader->setUniform("geometrySize", size);
        m_debug.fractionalShader->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, renderContext.projectionMatrix * renderNode.transformMatrix);

        vbo->draw(logicalRegion, GL_TRIANGLES, renderNode.firstVertex, renderNode.vertexCount);
    }
}

void ItemRendererOpenGL::setLayerDebugging(bool enable)
{
    m_debug.layerEnabled = enable;
}

EglContext *ItemRendererOpenGL::context() const
{
    return m_context.get();
}

bool ItemRendererOpenGL::testRenderTargetImport(GraphicsBuffer *buffer)
{
    return m_context->makeCurrent()
        && m_context->importDmaBufAsFbo(buffer) != nullptr;
}

void ItemRendererOpenGL::removeView(RenderView *view)
{
    std::ignore = m_context->makeCurrent();
    m_shadowBuffers.erase(view);
}

} // namespace KWin
