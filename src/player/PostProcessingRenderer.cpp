#include "PostProcessingRenderer.h"
#include "MpvVideoItem.h"
#include "VideoLog.h"
#include "mpvabstractitem.h"
#include <QDebug>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>

PostProcessingRenderer::PostProcessingRenderer(MpvAbstractItem *item)
    : MpvRenderer(item)
{
    videoLog("[PostProcess] Renderer created");
}

PostProcessingRenderer::~PostProcessingRenderer()
{
    m_pipeline.cleanup();
    m_intermediateFbo.reset();
}

QOpenGLFramebufferObject *PostProcessingRenderer::createFramebufferObject(const QSize &size)
{
    m_currentSize = size;

    // Let the base class handle mpv GL context init and FBO creation
    auto *fbo = MpvRenderer::createFramebufferObject(size);

    // Recreate intermediate FBO to match new size
    m_intermediateFbo.reset();

    return fbo;
}

void PostProcessingRenderer::synchronize(QQuickFramebufferObject *item)
{
    // Called on the render thread while the GUI thread is blocked.
    // Safe to read from MpvVideoItem without races.
    auto *videoItem = static_cast<MpvVideoItem *>(item);
    QStringList shaders = videoItem->postProcessShaders();

    if (shaders != m_activeShaders) {
        m_activeShaders = shaders;
        m_enabled = !m_activeShaders.isEmpty();
        m_pipeline.setEnabledShaders(m_activeShaders);
        videoLog("[PostProcess] Shaders updated: " + (m_enabled ? m_activeShaders.join(", ") : "off"));
    }

    // Ensure pipeline is initialized when needed
    if (m_enabled && !m_pipeline.isInitialized() && m_currentSize.isValid()) {
        m_pipeline.initialize(m_currentSize, GL_RGB10_A2);
    }
}

void PostProcessingRenderer::ensureIntermediateFbo(const QSize &size)
{
    if (m_intermediateFbo && m_intermediateFbo->size() == size)
        return;

    QOpenGLFramebufferObjectFormat fmt;
    fmt.setInternalTextureFormat(GL_RGB10_A2);
    fmt.setMipmap(false);
    m_intermediateFbo = std::make_unique<QOpenGLFramebufferObject>(size, fmt);

    if (!m_intermediateFbo->isValid()) {
        videoLog("[PostProcess] Failed to create intermediate FBO");
        m_intermediateFbo.reset();
    } else {
        videoLog(QString("[PostProcess] Intermediate FBO created: %1x%2").arg(size.width()).arg(size.height()));
    }
}

void PostProcessingRenderer::render()
{
    if (!m_enabled || !m_pipeline.isInitialized()) {
        // Bypass: render directly to Qt's display FBO
        MpvRenderer::render();
        return;
    }

    QOpenGLFramebufferObject *displayFbo = framebufferObject();
    QSize size = displayFbo->size();

    // Ensure intermediate FBO exists and matches size
    ensureIntermediateFbo(size);
    if (!m_intermediateFbo) {
        // Fallback if FBO creation failed
        MpvRenderer::render();
        return;
    }

    // Step 1: Render mpv into the intermediate FBO
    renderMpvToFbo(m_intermediateFbo.get());

    // Step 2: Run post-processing from intermediate -> display FBO
    m_pipeline.process(m_intermediateFbo->texture(), size.width(), size.height(), displayFbo);
}
