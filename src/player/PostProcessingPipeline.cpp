#include "PostProcessingPipeline.h"
#include "VideoLog.h"
#include <QDebug>
#include <QFile>
#include <QOpenGLExtraFunctions>

// Vertex data for a fullscreen quad (position + texcoord)
static const float quadVertices[] = {
    // pos        // uv
    -1.0f,  1.0f, 0.0f, 1.0f,
    -1.0f, -1.0f, 0.0f, 0.0f,
     1.0f, -1.0f, 1.0f, 0.0f,

    -1.0f,  1.0f, 0.0f, 1.0f,
     1.0f, -1.0f, 1.0f, 0.0f,
     1.0f,  1.0f, 1.0f, 1.0f,
};

static const char *passthroughVertSrc = R"(
#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aTexCoord;
out vec2 vTexCoord;
void main() {
    gl_Position = vec4(aPos, 0.0, 1.0);
    vTexCoord = aTexCoord;
}
)";

static const char *passthroughFragSrc = R"(
#version 330 core
in vec2 vTexCoord;
out vec4 fragColor;
uniform sampler2D uTexture;
void main() {
    fragColor = texture(uTexture, vTexCoord);
}
)";

PostProcessingPipeline::PostProcessingPipeline()
{
}

PostProcessingPipeline::~PostProcessingPipeline()
{
    cleanup();
}

bool PostProcessingPipeline::initialize(const QSize &size, GLenum internalFormat)
{
    if (m_initialized)
        return true;

    initializeOpenGLFunctions();

    m_size = size;
    m_internalFormat = internalFormat;

    createQuad();

    if (!compilePassthroughShader()) {
        videoLog("[PostProcess] Failed to compile passthrough shader");
        cleanup();
        return false;
    }

    // Pre-compile available shader passes
    compileShaderFromResource("deband", ":/shaders/postprocess/deband.frag");
    compileShaderFromResource("sharpen", ":/shaders/postprocess/cas.frag");
    compileShaderFromResource("denoise", ":/shaders/postprocess/denoise.frag");
    compileShaderFromResource("temporal", ":/shaders/postprocess/temporal.frag");

    m_initialized = true;
    videoLog(QString("[PostProcess] Pipeline initialized: %1x%2 format: %3").arg(size.width()).arg(size.height()).arg(internalFormat));
    return true;
}

void PostProcessingPipeline::createQuad()
{
    auto *f = QOpenGLContext::currentContext()->extraFunctions();

    f->glGenVertexArrays(1, &m_vao);
    f->glGenBuffers(1, &m_vbo);

    f->glBindVertexArray(m_vao);
    f->glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
    f->glBufferData(GL_ARRAY_BUFFER, sizeof(quadVertices), quadVertices, GL_STATIC_DRAW);

    // position attribute
    f->glEnableVertexAttribArray(0);
    f->glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);

    // texcoord attribute
    f->glEnableVertexAttribArray(1);
    f->glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                             reinterpret_cast<void *>(2 * sizeof(float)));

    f->glBindVertexArray(0);
    f->glBindBuffer(GL_ARRAY_BUFFER, 0);
}

bool PostProcessingPipeline::compilePassthroughShader()
{
    m_passthroughShader = std::make_unique<QOpenGLShaderProgram>();

    if (!m_passthroughShader->addShaderFromSourceCode(QOpenGLShader::Vertex, passthroughVertSrc)) {
        videoLog("[PostProcess] Vertex shader error: " + m_passthroughShader->log());
        return false;
    }

    if (!m_passthroughShader->addShaderFromSourceCode(QOpenGLShader::Fragment, passthroughFragSrc)) {
        videoLog("[PostProcess] Fragment shader error: " + m_passthroughShader->log());
        return false;
    }

    if (!m_passthroughShader->link()) {
        videoLog("[PostProcess] Shader link error: " + m_passthroughShader->log());
        return false;
    }

    return true;
}

bool PostProcessingPipeline::compileShaderFromResource(const QString &name, const QString &fragPath)
{
    QFile fragFile(fragPath);
    if (!fragFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        videoLog("[PostProcess] Cannot open shader resource: " + fragPath);
        return false;
    }
    QString fragSrc = QString::fromUtf8(fragFile.readAll());

    auto shader = std::make_unique<QOpenGLShaderProgram>();

    // Use the same vertex shader for all passes
    if (!shader->addShaderFromSourceCode(QOpenGLShader::Vertex, passthroughVertSrc)) {
        videoLog("[PostProcess] " + name + " vertex error: " + shader->log());
        return false;
    }

    if (!shader->addShaderFromSourceCode(QOpenGLShader::Fragment, fragSrc)) {
        videoLog("[PostProcess] " + name + " fragment error: " + shader->log());
        return false;
    }

    if (!shader->link()) {
        videoLog("[PostProcess] " + name + " link error: " + shader->log());
        return false;
    }

    videoLog("[PostProcess] Compiled shader: " + name);
    m_shaders[name] = std::move(shader);
    return true;
}

void PostProcessingPipeline::setEnabledShaders(const QStringList &shaders)
{
    m_enabledShaders = shaders;
}

void PostProcessingPipeline::renderPass(QOpenGLShaderProgram *shader, GLuint sourceTexture,
                                        int width, int height, QOpenGLFramebufferObject *targetFbo)
{
    auto *f = QOpenGLContext::currentContext()->extraFunctions();

    targetFbo->bind();
    f->glViewport(0, 0, width, height);
    f->glDisable(GL_BLEND);

    shader->bind();
    shader->setUniformValue("uTexture", 0);

    // Set texel size uniform if the shader uses it
    int texelSizeLoc = shader->uniformLocation("uTexelSize");
    if (texelSizeLoc >= 0) {
        shader->setUniformValue(texelSizeLoc, 1.0f / width, 1.0f / height);
    }

    f->glActiveTexture(GL_TEXTURE0);
    f->glBindTexture(GL_TEXTURE_2D, sourceTexture);

    f->glBindVertexArray(m_vao);
    f->glDrawArrays(GL_TRIANGLES, 0, 6);
    f->glBindVertexArray(0);

    shader->release();
}

void PostProcessingPipeline::renderTemporalPass(QOpenGLShaderProgram *shader, GLuint sourceTexture,
                                                 int width, int height, QOpenGLFramebufferObject *targetFbo)
{
    auto *f = QOpenGLContext::currentContext()->extraFunctions();

    ensurePrevFrameStorage(width, height);

    targetFbo->bind();
    f->glViewport(0, 0, width, height);
    f->glDisable(GL_BLEND);

    shader->bind();
    shader->setUniformValue("uTexture", 0);
    shader->setUniformValue("uPrevFrame", 1);
    shader->setUniformValue("uHasPrevFrame", m_hasPrevFrame ? 1.0f : 0.0f);

    int texelSizeLoc = shader->uniformLocation("uTexelSize");
    if (texelSizeLoc >= 0) {
        shader->setUniformValue(texelSizeLoc, 1.0f / width, 1.0f / height);
    }

    // Bind current frame to texture unit 0
    f->glActiveTexture(GL_TEXTURE0);
    f->glBindTexture(GL_TEXTURE_2D, sourceTexture);

    // Bind previous frame to texture unit 1
    f->glActiveTexture(GL_TEXTURE1);
    f->glBindTexture(GL_TEXTURE_2D, m_prevFrameTexture);

    f->glBindVertexArray(m_vao);
    f->glDrawArrays(GL_TRIANGLES, 0, 6);
    f->glBindVertexArray(0);

    // Reset active texture to unit 0
    f->glActiveTexture(GL_TEXTURE0);

    shader->release();
}

void PostProcessingPipeline::ensurePrevFrameStorage(int width, int height)
{
    QSize needed(width, height);
    if (m_prevFrameTexture && m_prevFrameSize == needed)
        return;

    auto *f = QOpenGLContext::currentContext()->extraFunctions();

    // Clean up existing
    if (m_prevFrameTexture) {
        f->glDeleteTextures(1, &m_prevFrameTexture);
        m_prevFrameTexture = 0;
    }
    if (m_prevFrameFbo) {
        f->glDeleteFramebuffers(1, &m_prevFrameFbo);
        m_prevFrameFbo = 0;
    }

    // Create texture
    f->glGenTextures(1, &m_prevFrameTexture);
    f->glBindTexture(GL_TEXTURE_2D, m_prevFrameTexture);
    f->glTexImage2D(GL_TEXTURE_2D, 0, m_internalFormat, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    // Create FBO for copying into the texture
    f->glGenFramebuffers(1, &m_prevFrameFbo);
    f->glBindFramebuffer(GL_FRAMEBUFFER, m_prevFrameFbo);
    f->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_prevFrameTexture, 0);

    GLenum status = f->glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        videoLog(QString("[PostProcess] Previous frame FBO incomplete: 0x%1").arg(status, 0, 16));
        f->glDeleteFramebuffers(1, &m_prevFrameFbo);
        f->glDeleteTextures(1, &m_prevFrameTexture);
        m_prevFrameFbo = 0;
        m_prevFrameTexture = 0;
    } else {
        videoLog(QString("[PostProcess] Previous frame storage created: %1x%2").arg(width).arg(height));
    }

    f->glBindFramebuffer(GL_FRAMEBUFFER, 0);
    m_prevFrameSize = needed;
    m_hasPrevFrame = false; // No valid previous frame until we copy one
}

void PostProcessingPipeline::copyToPrevFrame(GLuint sourceTexture, int width, int height)
{
    if (!m_prevFrameFbo || !m_prevFrameTexture)
        return;

    auto *f = QOpenGLContext::currentContext()->extraFunctions();

    // Use the passthrough shader to copy the processed frame into the prev frame texture
    f->glBindFramebuffer(GL_FRAMEBUFFER, m_prevFrameFbo);
    f->glViewport(0, 0, width, height);
    f->glDisable(GL_BLEND);

    m_passthroughShader->bind();
    m_passthroughShader->setUniformValue("uTexture", 0);

    f->glActiveTexture(GL_TEXTURE0);
    f->glBindTexture(GL_TEXTURE_2D, sourceTexture);

    f->glBindVertexArray(m_vao);
    f->glDrawArrays(GL_TRIANGLES, 0, 6);
    f->glBindVertexArray(0);

    m_passthroughShader->release();
    f->glBindFramebuffer(GL_FRAMEBUFFER, 0);

    m_hasPrevFrame = true;
}

void PostProcessingPipeline::ensurePingPongFbos(const QSize &size)
{
    if (m_pingFbo && m_pingFbo->size() == size && m_pongFbo && m_pongFbo->size() == size)
        return;

    QOpenGLFramebufferObjectFormat fmt;
    fmt.setInternalTextureFormat(m_internalFormat);
    fmt.setMipmap(false);

    m_pingFbo = std::make_unique<QOpenGLFramebufferObject>(size, fmt);
    m_pongFbo = std::make_unique<QOpenGLFramebufferObject>(size, fmt);

    if (!m_pingFbo->isValid() || !m_pongFbo->isValid()) {
        videoLog("[PostProcess] Failed to create ping-pong FBOs");
        m_pingFbo.reset();
        m_pongFbo.reset();
    } else {
        videoLog(QString("[PostProcess] Ping-pong FBOs created: %1x%2").arg(size.width()).arg(size.height()));
    }
}

void PostProcessingPipeline::process(GLuint sourceTexture, int width, int height,
                                     QOpenGLFramebufferObject *targetFbo)
{
    if (!m_initialized)
        return;

    auto *f = QOpenGLContext::currentContext()->extraFunctions();

    // Save GL state that mpv may have set
    GLint prevProgram = 0;
    GLint prevViewport[4];
    GLboolean prevBlend;
    f->glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);
    f->glGetIntegerv(GL_VIEWPORT, prevViewport);
    prevBlend = f->glIsEnabled(GL_BLEND);

    // Collect active shaders in order, tracking which are temporal
    struct PassInfo {
        QOpenGLShaderProgram *shader;
        bool isTemporal;
    };
    QList<PassInfo> passes;
    bool hasTemporal = false;
    for (const QString &name : m_enabledShaders) {
        auto it = m_shaders.find(name);
        if (it != m_shaders.end() && it->second) {
            bool temporal = (name == "temporal");
            passes.append({it->second.get(), temporal});
            if (temporal) hasTemporal = true;
        }
    }

    if (passes.isEmpty()) {
        // No valid shaders - passthrough
        renderPass(m_passthroughShader.get(), sourceTexture, width, height, targetFbo);
    } else if (passes.size() == 1) {
        // Single pass - render directly to target
        if (passes[0].isTemporal)
            renderTemporalPass(passes[0].shader, sourceTexture, width, height, targetFbo);
        else
            renderPass(passes[0].shader, sourceTexture, width, height, targetFbo);
    } else {
        // Multi-pass with ping-pong FBOs to avoid read/write conflicts
        QSize size(width, height);
        ensurePingPongFbos(size);
        if (!m_pingFbo || !m_pongFbo) {
            // Fallback: just run first pass
            if (passes[0].isTemporal)
                renderTemporalPass(passes[0].shader, sourceTexture, width, height, targetFbo);
            else
                renderPass(passes[0].shader, sourceTexture, width, height, targetFbo);
        } else {
            QOpenGLFramebufferObject *fbos[2] = { m_pingFbo.get(), m_pongFbo.get() };
            GLuint currentSource = sourceTexture;
            int fboIndex = 0;
            for (int i = 0; i < passes.size(); ++i) {
                bool isLast = (i == passes.size() - 1);
                QOpenGLFramebufferObject *dst = isLast ? targetFbo : fbos[fboIndex];
                if (passes[i].isTemporal)
                    renderTemporalPass(passes[i].shader, currentSource, width, height, dst);
                else
                    renderPass(passes[i].shader, currentSource, width, height, dst);
                if (!isLast) {
                    currentSource = fbos[fboIndex]->texture();
                    fboIndex = 1 - fboIndex;
                }
            }
        }
    }

    // After processing, copy the final output to previous frame storage for temporal denoise
    if (hasTemporal) {
        copyToPrevFrame(targetFbo->texture(), width, height);
    }

    // Restore GL state
    f->glUseProgram(prevProgram);
    f->glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
    if (prevBlend)
        f->glEnable(GL_BLEND);
}

void PostProcessingPipeline::resize(const QSize &size)
{
    m_size = size;
    // Invalidate ping-pong FBOs so they're recreated at the new size
    m_pingFbo.reset();
    m_pongFbo.reset();
    // Invalidate previous frame (resolution changed)
    m_hasPrevFrame = false;
}

void PostProcessingPipeline::cleanup()
{
    if (!m_initialized)
        return;

    auto *ctx = QOpenGLContext::currentContext();
    if (!ctx)
        return;

    auto *f = ctx->extraFunctions();

    m_passthroughShader.reset();
    m_shaders.clear();
    m_pingFbo.reset();
    m_pongFbo.reset();

    // Clean up previous frame storage
    if (m_prevFrameTexture) {
        f->glDeleteTextures(1, &m_prevFrameTexture);
        m_prevFrameTexture = 0;
    }
    if (m_prevFrameFbo) {
        f->glDeleteFramebuffers(1, &m_prevFrameFbo);
        m_prevFrameFbo = 0;
    }
    m_hasPrevFrame = false;

    if (m_vao) {
        f->glDeleteVertexArrays(1, &m_vao);
        m_vao = 0;
    }
    if (m_vbo) {
        f->glDeleteBuffers(1, &m_vbo);
        m_vbo = 0;
    }

    m_initialized = false;
    videoLog("[PostProcess] Pipeline cleaned up");
}
