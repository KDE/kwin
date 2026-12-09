/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2023 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "eglcontext.h"
#include "core/drm_formats.h"
#include "core/graphicsbuffer.h"
#include "egldisplay.h"
#include "eglimagetexture.h"
#include "glframebuffer.h"
#include "glplatform.h"
#include "glshader.h"
#include "glshadermanager.h"
#include "glvertexbuffer.h"
#include "glvertexbuffer_p.h"
#include "opengl/egl_context_attribute_builder.h"
#include "opengl/eglutils_p.h"
#include "opengl/glutils.h"
#include "utils/common.h"

#include <QOpenGLContext>
#include <drm_fourcc.h>

namespace KWin
{

EglContext *EglContext::s_currentContext = nullptr;

std::shared_ptr<EglContext> EglContext::create(EglDisplay *display, EGLConfig config, const std::shared_ptr<EglContext> &shareContext)
{
    auto handle = createContext(display, config, shareContext ? shareContext->handle() : EGL_NO_CONTEXT);
    if (!handle) {
        return nullptr;
    }
    if (!eglMakeCurrent(display->handle(), EGL_NO_SURFACE, EGL_NO_SURFACE, handle)) {
        eglDestroyContext(display->handle(), handle);
        return nullptr;
    }
    auto ret = std::make_shared<EglContext>(display, config, handle, shareContext);
    s_currentContext = ret.get();
    if (!ret->checkSupported()) {
        return nullptr;
    }
    return ret;
}

static QSet<QByteArray> getExtensions(EglContext *context)
{
    QSet<QByteArray> ret;
    const QByteArray extensions = (const char *)glGetString(GL_EXTENSIONS);
    QList<QByteArray> extensionsList = extensions.split(' ');
    ret = {extensionsList.constBegin(), extensionsList.constEnd()};
    return ret;
}

static bool checkIndexedQuads(EglContext *context)
{
    const bool haveBaseVertex = context->hasOpenglExtension(QByteArrayLiteral("GL_OES_draw_elements_base_vertex"));
    const bool haveCopyBuffer = context->hasVersion(Version(3, 0));
    return haveBaseVertex && haveCopyBuffer && context->hasMapBufferRange();
}

typedef void (*eglFuncPtr)();
static eglFuncPtr getProcAddress(const char *name)
{
    return eglGetProcAddress(name);
}

EglContext::EglContext(EglDisplay *display, EGLConfig config, ::EGLContext context, const std::shared_ptr<EglContext> &shareContext)
    : m_shareContext(shareContext)
    , m_versionString((const char *)glGetString(GL_VERSION))
    , m_version(Version::parseString(m_versionString))
    , m_glslVersionString((const char *)glGetString(GL_SHADING_LANGUAGE_VERSION))
    , m_glslVersion(Version::parseString(m_glslVersionString))
    , m_vendor((const char *)glGetString(GL_VENDOR))
    , m_renderer((const char *)glGetString(GL_RENDERER))
    , m_extensions(getExtensions(this))
    , m_supportsTimerQueries(checkTimerQuerySupport())
    , m_supportsTextureStorage(hasVersion(Version(3, 0)) || hasOpenglExtension(QByteArrayLiteral("GL_EXT_texture_storage")))
    , m_supportsTextureSwizzle(hasVersion(Version(3, 0)))
    , m_supportsARGB32Textures(hasOpenglExtension(QByteArrayLiteral("GL_EXT_texture_format_BGRA8888")))
    , m_supportsRGTextures(hasVersion(Version(3, 0)) || hasOpenglExtension(QByteArrayLiteral("GL_ARB_texture_rg")) || hasOpenglExtension(QByteArrayLiteral("GL_EXT_texture_rg")))
    , m_supports16BitTextures(hasOpenglExtension(QByteArrayLiteral("GL_EXT_texture_norm16")))
    , m_supportsBlits(hasVersion(Version(3, 0)))
    , m_supportsPackedDepthStencil(hasVersion(Version(3, 0)) || hasOpenglExtension(QByteArrayLiteral("GL_OES_packed_depth_stencil")) || hasOpenglExtension(QByteArrayLiteral("GL_ARB_framebuffer_object")) || hasOpenglExtension(QByteArrayLiteral("GL_EXT_packed_depth_stencil")))
    , m_supportsGLES24BitDepthBuffers(hasVersion(Version(3, 0)) || hasOpenglExtension(QByteArrayLiteral("GL_OES_depth24")))
    , m_hasMapBufferRange(hasVersion(Version(3, 0)) || hasOpenglExtension(QByteArrayLiteral("GL_EXT_map_buffer_range")) || hasOpenglExtension(QByteArrayLiteral("GL_ARB_map_buffer_range")))
    , m_haveBufferStorage(hasOpenglExtension(QByteArrayLiteral("GL_ARB_buffer_storage")) || hasOpenglExtension(QByteArrayLiteral("GL_EXT_buffer_storage")))
    , m_haveSyncFences(hasVersion(Version(3, 0)))
    , m_supportsIndexedQuads(checkIndexedQuads(this))
    , m_supportsPackInvert(hasOpenglExtension(QByteArrayLiteral("GL_MESA_pack_invert")))
    , m_supportsWindowRectangles(hasOpenglExtension(QByteArrayLiteral("GL_EXT_window_rectangles")))
    , m_glPlatform(std::make_unique<GLPlatform>(m_versionString, m_glslVersionString, m_renderer, m_vendor))
    , m_display(display)
    , m_handle(context)
    , m_config(config)
{
    glResolveFunctions(&getProcAddress);
    if (m_supportsWindowRectangles) {
        glGetIntegerv(GL_MAX_WINDOW_RECTANGLES_EXT, &m_maxWindowRectangleCount);
        m_windowRectangles.resizeForOverwrite(4 * m_maxWindowRectangleCount);
    }
    initDebugOutput();
    // we can only create OpenGL resources after the context is set as the current one
    s_currentContext = this;
    m_shaderManager = std::make_unique<ShaderManager>();
    m_streamingBuffer = std::make_unique<GLVertexBuffer>(GLVertexBuffer::Stream);
    m_indexBuffer = std::make_unique<IndexBuffer>();
    if (haveBufferStorage() && haveSyncFences()) {
        if (qgetenv("KWIN_PERSISTENT_VBO") != QByteArrayLiteral("0")) {
            m_streamingBuffer->setPersistent();
        }
    }
}

EglContext::~EglContext()
{
    (void)makeCurrent();
    m_shaderManager.reset();
    m_streamingBuffer.reset();
    m_indexBuffer.reset();
    m_importedFbos.clear();
    m_importedTextures.clear();
    doneCurrent();
    eglDestroyContext(m_display->handle(), m_handle);
}

bool EglContext::makeCurrent()
{
    if (m_failed) {
        return false;
    } else if (QOpenGLContext *context = QOpenGLContext::currentContext()) {
        // Workaround to tell Qt that no QOpenGLContext is current
        context->doneCurrent();
    } else if (s_currentContext == this) {
        // nothing to do
        return !checkGraphicsReset();
    }
    if (eglMakeCurrent(m_display->handle(), EGL_NO_SURFACE, EGL_NO_SURFACE, m_handle) != EGL_TRUE) {
        // QOpenGLContext::doneCurrent unset the context, we need to mirror that here!
        s_currentContext = nullptr;
        qCWarning(KWIN_OPENGL, "Could not make egl context current! %s", qPrintable(getEglErrorString()));
        setFailed();
        return false;
    }

    Q_ASSERT(m_handle != EGL_NO_CONTEXT);
    Q_ASSERT(eglGetCurrentContext() == m_handle);
    s_currentContext = this;

    return !checkGraphicsReset();
}

void EglContext::doneCurrent() const
{
    eglMakeCurrent(m_display->handle(), EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    s_currentContext = nullptr;
}

EglDisplay *EglContext::displayObject() const
{
    return m_display;
}

::EGLContext EglContext::handle() const
{
    return m_handle;
}

EGLConfig EglContext::config() const
{
    return m_config;
}

bool EglContext::isValid() const
{
    return m_display != nullptr && m_handle != EGL_NO_CONTEXT;
}

::EGLContext EglContext::createContext(EglDisplay *display, EGLConfig config, ::EGLContext sharedContext)
{
    // Creating a Vulkan instance can change the current EGL API,
    // so we must always call this explicitly right before creating
    // the context, or the wrong API may be chosen
    if (eglBindAPI(EGL_OPENGL_ES_API) == EGL_FALSE) {
        qCCritical(KWIN_OPENGL, "Couldn't bind EGL API!");
        return nullptr;
    }

    const bool haveRobustness = display->hasExtension(QByteArrayLiteral("EGL_EXT_create_context_robustness"));
    const bool haveCreateContext = display->hasExtension(QByteArrayLiteral("EGL_KHR_create_context"));
    const bool haveContextPriority = display->hasExtension(QByteArrayLiteral("EGL_IMG_context_priority"));
    const bool haveRealtimePriority = display->hasExtension(QByteArrayLiteral("EGL_NV_context_priority_realtime"));
    const bool haveResetOnVideoMemoryPurge = display->hasExtension(QByteArrayLiteral("EGL_NV_robustness_video_memory_purge"));

    std::vector<std::unique_ptr<AbstractOpenGLContextAttributeBuilder>> candidates;
    if (haveCreateContext && haveRobustness && haveContextPriority && haveResetOnVideoMemoryPurge) {
        if (haveRealtimePriority) {
            auto glesRobustPriority = std::make_unique<EglOpenGLESContextAttributeBuilder>();
            glesRobustPriority->setResetOnVideoMemoryPurge(true);
            glesRobustPriority->setVersion(2);
            glesRobustPriority->setRobust(true);
            glesRobustPriority->setRealTimePriority(true);
            candidates.push_back(std::move(glesRobustPriority));
        }
        auto glesRobustPriority = std::make_unique<EglOpenGLESContextAttributeBuilder>();
        glesRobustPriority->setResetOnVideoMemoryPurge(true);
        glesRobustPriority->setVersion(2);
        glesRobustPriority->setRobust(true);
        glesRobustPriority->setHighPriority(true);
        candidates.push_back(std::move(glesRobustPriority));
    }

    if (haveCreateContext && haveRobustness && haveContextPriority) {
        if (haveRealtimePriority) {
            auto glesRobustPriority = std::make_unique<EglOpenGLESContextAttributeBuilder>();
            glesRobustPriority->setVersion(2);
            glesRobustPriority->setRobust(true);
            glesRobustPriority->setRealTimePriority(true);
            candidates.push_back(std::move(glesRobustPriority));
        }
        auto glesRobustPriority = std::make_unique<EglOpenGLESContextAttributeBuilder>();
        glesRobustPriority->setVersion(2);
        glesRobustPriority->setRobust(true);
        glesRobustPriority->setHighPriority(true);
        candidates.push_back(std::move(glesRobustPriority));
    }
    if (haveCreateContext && haveRobustness) {
        auto glesRobust = std::make_unique<EglOpenGLESContextAttributeBuilder>();
        glesRobust->setVersion(2);
        glesRobust->setRobust(true);
        candidates.push_back(std::move(glesRobust));
    }
    if (haveContextPriority) {
        if (haveRealtimePriority) {
            auto glesPriority = std::make_unique<EglOpenGLESContextAttributeBuilder>();
            glesPriority->setVersion(2);
            glesPriority->setRealTimePriority(true);
            candidates.push_back(std::move(glesPriority));
        }
        auto glesPriority = std::make_unique<EglOpenGLESContextAttributeBuilder>();
        glesPriority->setVersion(2);
        glesPriority->setHighPriority(true);
        candidates.push_back(std::move(glesPriority));
    }
    auto gles = std::make_unique<EglOpenGLESContextAttributeBuilder>();
    gles->setVersion(2);
    candidates.push_back(std::move(gles));

    for (const auto &candidate : candidates) {
        const auto attribs = candidate->build();
        ::EGLContext ctx = eglCreateContext(display->handle(), config, sharedContext, attribs.data());
        if (ctx != EGL_NO_CONTEXT) {
            qCDebug(KWIN_OPENGL) << "Created EGL context with attributes:" << candidate.get();
            return ctx;
        }
    }
    qCCritical(KWIN_OPENGL) << "Create Context failed" << getEglErrorString();
    return EGL_NO_CONTEXT;
}

std::shared_ptr<GLTexture> EglContext::importDmaBufAsTexture(const DmaBufAttributes &attributes,
                                                             YUVMatrixCoefficients coefficients,
                                                             EncodingRange range) const
{
    EGLImageKHR image = m_display->importDmaBufAsImage(attributes, coefficients, range);
    if (image != EGL_NO_IMAGE_KHR) {
        const auto info = FormatInfo::get(attributes.format);
        return EGLImageTexture::create(m_display, image, info->openglFormat, QSize(attributes.width, attributes.height), m_display->isExternalOnly(attributes.format, attributes.modifier));
    } else {
        qCWarning(KWIN_OPENGL) << "Error creating EGLImageKHR: " << getEglErrorString();
        return nullptr;
    }
}

bool EglContext::checkTimerQuerySupport() const
{
    if (qEnvironmentVariableIsSet("KWIN_NO_TIMER_QUERY")) {
        return false;
    }
    // 3.0 is required so query functions can be used without "EXT" suffix.
    // Timer queries are still not part of the core OpenGL ES specification.
    return openglVersion() >= Version(3, 0) && hasOpenglExtension("GL_EXT_disjoint_timer_query");
}

bool EglContext::hasVersion(const Version &version) const
{
    return m_version >= version;
}

QByteArrayView EglContext::openglVersionString() const
{
    return m_versionString;
}

Version EglContext::openglVersion() const
{
    return m_version;
}

QByteArrayView EglContext::glslVersionString() const
{
    return m_glslVersionString;
}

Version EglContext::glslVersion() const
{
    return m_glslVersion;
}

QByteArrayView EglContext::vendor() const
{
    return m_vendor;
}

QByteArrayView EglContext::renderer() const
{
    return m_renderer;
}

bool EglContext::hasOpenglExtension(QByteArrayView name) const
{
    return std::any_of(m_extensions.cbegin(), m_extensions.cend(), [name](const auto &string) {
        return string == name;
    });
}

bool EglContext::isSoftwareRenderer() const
{
    return m_renderer.contains("softpipe") || m_renderer.contains("Software Rasterizer") || m_renderer.contains("llvmpipe");
}

bool EglContext::supportsTimerQueries() const
{
    return m_supportsTimerQueries;
}

bool EglContext::supportsTextureStorage() const
{
    return m_supportsTextureStorage;
}

bool EglContext::supportsTextureSwizzle() const
{
    return m_supportsTextureSwizzle;
}

bool EglContext::supportsARGB32Textures() const
{
    return m_supportsARGB32Textures;
}

bool EglContext::supportsRGTextures() const
{
    return m_supportsRGTextures;
}

bool EglContext::supports16BitTextures() const
{
    return m_supports16BitTextures;
}

bool EglContext::supportsBlits() const
{
    return m_supportsBlits;
}

bool EglContext::supportsGLES24BitDepthBuffers() const
{
    return m_supportsGLES24BitDepthBuffers;
}

bool EglContext::haveBufferStorage() const
{
    return m_haveBufferStorage;
}

bool EglContext::hasMapBufferRange() const
{
    return m_hasMapBufferRange;
}

bool EglContext::haveSyncFences() const
{
    return m_haveSyncFences;
}

bool EglContext::supportsPackInvert() const
{
    return m_supportsPackInvert;
}

bool EglContext::supportsWindowRectangles() const
{
    return m_supportsWindowRectangles;
}

int EglContext::maxWindowRectangleCount() const
{
    return m_maxWindowRectangleCount;
}

ShaderManager *EglContext::shaderManager() const
{
    return m_shaderManager.get();
}

GLVertexBuffer *EglContext::streamingVbo() const
{
    return m_streamingBuffer.get();
}

IndexBuffer *EglContext::indexBuffer() const
{
    return m_indexBuffer.get();
}

GLPlatform *EglContext::glPlatform() const
{
    return m_glPlatform.get();
}

bool EglContext::checkSupported() const
{
    const bool supports3DTextures = hasVersion(Version(3, 0)) || hasOpenglExtension("GL_OES_texture_3D");
    const bool supportsUnpack = hasOpenglExtension(QByteArrayLiteral("GL_EXT_unpack_subimage"));
    const bool supportsBGRADownload = hasOpenglExtension(QByteArrayLiteral("GL_EXT_read_format_bgra"));

    if (!supports3DTextures || !supportsUnpack || !supportsBGRADownload) {
        return false;
    }
    // some old hardware only supports very limited shaders. To prevent the shaders KWin uses later on from not working,
    // test a reasonably complex one here and bail out early if it doesn't work
    return m_shaderManager->shader(ShaderTrait::MapTexture | ShaderTrait::TransformColorspace | ShaderTrait::AdjustSaturation | ShaderTrait::Modulate);
}

QSet<QByteArray> EglContext::openglExtensions() const
{
    return m_extensions;
}

EglContext *EglContext::currentContext()
{
    return s_currentContext;
}

void EglContext::glResolveFunctions(const std::function<resolveFuncPtr(const char *)> &resolveFunction)
{
    const bool haveArbRobustness = hasOpenglExtension(QByteArrayLiteral("GL_ARB_robustness"));
    const bool haveExtRobustness = hasOpenglExtension(QByteArrayLiteral("GL_EXT_robustness"));
    bool robustContext = false;
    if (haveExtRobustness) {
        GLint value = 0;
        glGetIntegerv(GL_CONTEXT_ROBUST_ACCESS_EXT, &value);
        robustContext = (value != 0);
    }
    if (robustContext && haveArbRobustness) {
        // See https://www.opengl.org/registry/specs/ARB/robustness.txt
        m_glGetGraphicsResetStatus = (glGetGraphicsResetStatus_func)resolveFunction("glGetGraphicsResetStatusARB");
        m_glReadnPixels = (glReadnPixels_func)resolveFunction("glReadnPixelsARB");
        m_glGetnTexImage = (glGetnTexImage_func)resolveFunction("glGetnTexImageARB");
        m_glGetnUniformfv = (glGetnUniformfv_func)resolveFunction("glGetnUniformfvARB");
    } else if (robustContext && haveExtRobustness) {
        // See https://www.khronos.org/registry/gles/extensions/EXT/EXT_robustness.txt
        m_glGetGraphicsResetStatus = (glGetGraphicsResetStatus_func)resolveFunction("glGetGraphicsResetStatusEXT");
        m_glReadnPixels = (glReadnPixels_func)resolveFunction("glReadnPixelsEXT");
        m_glGetnUniformfv = (glGetnUniformfv_func)resolveFunction("glGetnUniformfvEXT");
    }
}

void EglContext::initDebugOutput()
{
    const bool have_KHR_debug = hasOpenglExtension(QByteArrayLiteral("GL_KHR_debug"));
    const bool have_ARB_debug = hasOpenglExtension(QByteArrayLiteral("GL_ARB_debug_output"));
    if (!have_KHR_debug && !have_ARB_debug) {
        return;
    }

    if (!have_ARB_debug) {
        // if we don't have ARB debug, but only KHR debug we need to verify whether the context is a debug context
        // it should work without as well, but empirical tests show: no it doesn't
        if (!hasVersion(Version(3, 2))) {
            // empirical data shows extension doesn't work
            return;
        }
        // can only be queried with either OpenGL >= 3.0 or OpenGL ES of at least 3.1
        GLint value = 0;
        glGetIntegerv(GL_CONTEXT_FLAGS, &value);
        if (!(value & GL_CONTEXT_FLAG_DEBUG_BIT)) {
            return;
        }
    }

    // Set the callback function
    auto callback = [](GLenum source, GLenum type, GLuint id,
                       GLenum severity, GLsizei length,
                       const GLchar *message,
                       const GLvoid *userParam) {
        while (length && std::isspace(message[length - 1])) {
            --length;
        }

        switch (type) {
        case GL_DEBUG_TYPE_ERROR:
        case GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR:
            qCWarning(KWIN_OPENGL, "%#x: %.*s", id, length, message);
            break;

        case GL_DEBUG_TYPE_OTHER:
        case GL_DEBUG_TYPE_DEPRECATED_BEHAVIOR:
        case GL_DEBUG_TYPE_PORTABILITY:
        case GL_DEBUG_TYPE_PERFORMANCE:
        default:
            qCDebug(KWIN_OPENGL, "%#x: %.*s", id, length, message);
            break;
        }
    };

    glDebugMessageCallback(callback, nullptr);

    // This state exists only in GL_KHR_debug
    if (have_KHR_debug) {
        glEnable(GL_DEBUG_OUTPUT);
    }

    if (qEnvironmentVariableIntValue("KWIN_GL_DEBUG")) {
        // Enable all debug messages
        glDebugMessageControl(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, nullptr, GL_TRUE);
        // Insert a test message
        const QByteArray message = QByteArrayLiteral("OpenGL debug output initialized");
        glDebugMessageInsert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_OTHER, 0,
                             GL_DEBUG_SEVERITY_LOW, message.length(), message.constData());
    } else {
        // Only enable error messages
        glDebugMessageControl(GL_DONT_CARE, GL_DEBUG_TYPE_ERROR, GL_DONT_CARE, 0, nullptr, GL_TRUE);
        glDebugMessageControl(GL_DONT_CARE, GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR, GL_DONT_CARE, 0, nullptr, GL_TRUE);
    }
}

bool EglContext::checkGraphicsReset()
{
    if (!m_glGetGraphicsResetStatus) {
        return false;
    }
    const GLenum status = m_glGetGraphicsResetStatus();
    if (status == GL_NO_ERROR) {
        return false;
    }
    switch (status) {
    case GL_GUILTY_CONTEXT_RESET:
        qCWarning(KWIN_OPENGL) << "A graphics reset attributable to the current GL context occurred.";
        break;
    case GL_INNOCENT_CONTEXT_RESET:
        qCWarning(KWIN_OPENGL) << "A graphics reset not attributable to the current GL context occurred.";
        break;
    case GL_UNKNOWN_CONTEXT_RESET:
        qCWarning(KWIN_OPENGL) << "A graphics reset of an unknown cause occurred.";
        break;
    default:
        qCWarning(KWIN_OPENGL) << "Received unexpected return value" << status << "from glGetGraphicsResetStatus";
        break;
    }
    setFailed();
    return true;
}

void EglContext::glReadnPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, GLsizei bufSize, GLvoid *data)
{
    if (m_glReadnPixels) {
        m_glReadnPixels(x, y, width, height, format, type, bufSize, data);
    } else {
        glReadPixels(x, y, width, height, format, type, data);
    }
}

void EglContext::glGetnTexImage(GLenum target, GLint level, GLenum format, GLenum type, GLsizei bufSize, void *pixels)
{
    if (m_glGetnTexImage) {
        m_glGetnTexImage(target, level, format, type, bufSize, pixels);
    } else {
        glGetTexImage(target, level, format, type, pixels);
    }
}

void EglContext::glGetnUniformfv(GLuint program, GLint location, GLsizei bufSize, GLfloat *params)
{
    if (m_glGetnUniformfv) {
        m_glGetnUniformfv(program, location, bufSize, params);
    } else {
        glGetUniformfv(program, location, params);
    }
}

void EglContext::pushFramebuffer(GLFramebuffer *fbo)
{
    if (fbo != currentFramebuffer()) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo->handle());
        glViewport(0, 0, fbo->size().width(), fbo->size().height());
    }
    m_fbos.push(fbo);
}

GLFramebuffer *EglContext::popFramebuffer()
{
    const auto ret = m_fbos.pop();
    if (const auto fbo = currentFramebuffer(); fbo != ret) {
        if (fbo) {
            glBindFramebuffer(GL_FRAMEBUFFER, fbo->handle());
            glViewport(0, 0, fbo->size().width(), fbo->size().height());
        } else {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }
    }
    return ret;
}

GLFramebuffer *EglContext::currentFramebuffer()
{
    return m_fbos.empty() ? nullptr : m_fbos.top();
}

bool EglContext::isFailed() const
{
    return m_failed;
}

void EglContext::setFailed()
{
    if (m_failed) {
        return;
    }
    m_failed = true;
    Q_EMIT resetDetected();
}

bool EglContext::isCompatibleWith(EglContext *other) const
{
    // technically speaking, context sharing could be done
    // more indirectly, but we don't do that in KWin
    return other == this
        || other->m_shareContext.get() == this
        || other == m_shareContext.get()
        || (m_shareContext && other->m_shareContext == this->m_shareContext);
}

void EglContext::renderRegion(const Region &framebufferRegion, const std::function<void()> &drawCall)
{
    const Rect fullSize = Rect(QPoint(), currentFramebuffer()->size());
    const Region clipped = framebufferRegion & fullSize;
    if (clipped.isEmpty()) {
        return;
    } else if (clipped == fullSize) {
        drawCall();
    } else if (m_supportsWindowRectangles) {
        // Clip using window rectangles
        const auto rects = clipped.rects();

        int rect = 0;
        while (rect < rects.size()) {
            int chunkIndex = 0;
            for (; chunkIndex < m_maxWindowRectangleCount && rect < rects.size(); chunkIndex++, rect++) {
                m_windowRectangles[chunkIndex * 4 + 0] = rects[rect].left();
                m_windowRectangles[chunkIndex * 4 + 1] = fullSize.height() - rects[rect].bottom();
                m_windowRectangles[chunkIndex * 4 + 2] = rects[rect].width();
                m_windowRectangles[chunkIndex * 4 + 3] = rects[rect].height();
            }
            glWindowRectanglesEXT(GL_INCLUSIVE_EXT, chunkIndex, m_windowRectangles.data());
            drawCall();
        }

        glWindowRectanglesEXT(GL_EXCLUSIVE_EXT, 0, m_windowRectangles.data());
    } else {
        // Clip using scissoring
        glEnable(GL_SCISSOR_TEST);
        for (const Rect &r : clipped.rects()) {
            glScissor(r.left(), fullSize.height() - r.bottom(), r.width(), r.height());
            drawCall();
        }
        glDisable(GL_SCISSOR_TEST);
    }
}

GLTexture *EglContext::importDmaBufAsTexture(GraphicsBuffer *buffer)
{
    Q_ASSERT(s_currentContext == this);
    const DmaBufAttributes *attributes = buffer->dmabufAttributes();
    if (!attributes) {
        return nullptr;
    }
    const auto it = m_importedTextures.find(buffer);
    if (it != m_importedTextures.end()) {
        return it->second.get();
    }
    auto &ret = m_importedTextures[buffer];

    connect(buffer, &QObject::destroyed, this, [this, buffer]() {
        auto previousContext = EglContext::currentContext();
        std::ignore = makeCurrent();
        // NOTE this also handles the fbo, since it has to
        // be deleted before the texture it's referencing
        m_importedFbos.erase(buffer);
        m_importedTextures.erase(buffer);
        if (previousContext) {
            std::ignore = previousContext->makeCurrent();
        }
    });

    EGLImageKHR image = m_display->importDmaBufAsImage(*attributes);
    if (image != EGL_NO_IMAGE_KHR) {
        const auto info = FormatInfo::get(attributes->format);
        ret = EGLImageTexture::create(m_display, image, info->openglFormat, QSize(attributes->width, attributes->height), m_display->isExternalOnly(attributes->format, attributes->modifier));
    }
    return ret.get();
}

GLFramebuffer *EglContext::importDmaBufAsFbo(GraphicsBuffer *buffer)
{
    const auto it = m_importedFbos.find(buffer);
    if (it != m_importedFbos.end()) {
        return it->second.get();
    }
    auto &ret = m_importedFbos[buffer];

    GLTexture *texture = importDmaBufAsTexture(buffer);
    if (texture) {
        ret = std::make_unique<GLFramebuffer>(texture);
        if (!ret->valid()) {
            ret.reset();
        }
    }
    return ret.get();
}

}

#include "moc_eglcontext.cpp"
