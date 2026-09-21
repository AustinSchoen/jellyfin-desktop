#ifndef POSTPROCESSINGRENDERER_H
#define POSTPROCESSINGRENDERER_H

#include "mpvrenderer.h"
#include "PostProcessingPipeline.h"
#include <QOpenGLFramebufferObject>
#include <QStringList>
#include <memory>

class MpvAbstractItem;

// Subclass of MpvRenderer that adds a post-processing pass between
// mpv's render output and Qt's display FBO.
//
// When the pipeline is enabled:
//   mpv -> intermediate FBO -> [shader passes] -> Qt display FBO
//
// When disabled, falls through to MpvRenderer::render() (zero overhead).
class PostProcessingRenderer : public MpvRenderer
{
public:
    explicit PostProcessingRenderer(MpvAbstractItem *item);
    ~PostProcessingRenderer() override;

    void render() override;
    QOpenGLFramebufferObject *createFramebufferObject(const QSize &size) override;

    // Called by Qt's scene graph on the render thread before render().
    // Reads shader config from MpvVideoItem (GUI thread safe via mutex).
    void synchronize(QQuickFramebufferObject *item) override;

private:
    void ensureIntermediateFbo(const QSize &size);

    bool m_enabled = false; // Disabled until shaders are configured
    PostProcessingPipeline m_pipeline;
    std::unique_ptr<QOpenGLFramebufferObject> m_intermediateFbo;
    QSize m_currentSize;
    QStringList m_activeShaders;
};

#endif // POSTPROCESSINGRENDERER_H
