#ifndef POSTPROCESSINGPIPELINE_H
#define POSTPROCESSINGPIPELINE_H

#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLFramebufferObject>
#include <QStringList>
#include <QSize>
#include <memory>
#include <map>

// Manages GL resources for post-processing: fullscreen quad, shaders, ping/pong FBOs.
// Supports multiple shader passes: passthrough, deband, and future CAS/nlmeans.
class PostProcessingPipeline : protected QOpenGLFunctions
{
public:
    PostProcessingPipeline();
    ~PostProcessingPipeline();

    // Initialize GL resources. Must be called with a valid GL context.
    // internalFormat should match the display surface (GL_RGB10_A2 for HDR).
    bool initialize(const QSize &size, GLenum internalFormat = GL_RGB10_A2);

    // Run the shader chain: read from sourceTexture, write to targetFbo.
    void process(GLuint sourceTexture, int width, int height,
                 QOpenGLFramebufferObject *targetFbo);

    // Release all GL resources.
    void cleanup();

    // Resize internal FBOs if the viewport changed.
    void resize(const QSize &size);

    // Set which shader passes are active. Names: "deband", "sharpen", etc.
    void setEnabledShaders(const QStringList &shaders);

    bool isInitialized() const { return m_initialized; }

private:
    bool compilePassthroughShader();
    bool compileShaderFromResource(const QString &name, const QString &fragPath);
    void createQuad();
    void renderPass(QOpenGLShaderProgram *shader, GLuint sourceTexture,
                    int width, int height, QOpenGLFramebufferObject *targetFbo);
    void renderTemporalPass(QOpenGLShaderProgram *shader, GLuint sourceTexture,
                            int width, int height, QOpenGLFramebufferObject *targetFbo);
    void copyToPrevFrame(GLuint sourceTexture, int width, int height);

    bool m_initialized = false;
    QSize m_size;
    GLenum m_internalFormat = GL_RGB10_A2;

    // Fullscreen quad
    GLuint m_vao = 0;
    GLuint m_vbo = 0;

    // Ping-pong FBOs for multi-pass rendering (need two to avoid read/write conflicts)
    std::unique_ptr<QOpenGLFramebufferObject> m_pingFbo;
    std::unique_ptr<QOpenGLFramebufferObject> m_pongFbo;
    void ensurePingPongFbos(const QSize &size);

    // Previous frame storage for temporal denoise
    GLuint m_prevFrameTexture = 0;
    GLuint m_prevFrameFbo = 0;
    bool m_hasPrevFrame = false;
    QSize m_prevFrameSize;
    void ensurePrevFrameStorage(int width, int height);

    // Shaders
    std::unique_ptr<QOpenGLShaderProgram> m_passthroughShader;
    std::map<QString, std::unique_ptr<QOpenGLShaderProgram>> m_shaders;
    QStringList m_enabledShaders;
};

#endif // POSTPROCESSINGPIPELINE_H
