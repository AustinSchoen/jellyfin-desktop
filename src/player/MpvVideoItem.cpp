#include "MpvVideoItem.h"
#include "PlayerComponent.h"
#include "PostProcessingRenderer.h"
#include <MpvController>
#include <QDebug>
#include <QMutexLocker>

MpvVideoItem::MpvVideoItem(QQuickItem *parent)
    : MpvAbstractItem(parent)
{
    qDebug() << "MpvVideoItem constructed";
    // Critical: Set vo=libmpv for Qt integration
    Q_EMIT setProperty("vo", "libmpv");

#ifdef Q_OS_WIN32
    // Force desktop OpenGL and disable advanced features for compatibility with older GPUs
    Q_EMIT setProperty("gpu-api", "opengl");
    Q_EMIT setProperty("opengl-es", "no");
#endif
}

QQuickFramebufferObject::Renderer *MpvVideoItem::createRenderer() const
{
    return new PostProcessingRenderer(const_cast<MpvVideoItem *>(this));
}

void MpvVideoItem::setPlayerComponent(PlayerComponent* player)
{
    qDebug() << "MpvVideoItem::setPlayerComponent called, mpvController():" << mpvController();
    m_player = player;

    // When mpv is ready, give controller to PlayerComponent
    // Note: The ready signal is emitted from MpvRenderer::createFramebufferObject
    // This should only fire once when the FBO is first created
    connect(this, &MpvAbstractItem::ready, this, [this]() {
        qDebug() << "MpvVideoItem ready() signal fired!";
        qInfo() << "[VIDEO_INIT] ready() signal - calling initializeMpv";
        if (m_player && mpvController()) {
            qDebug() << "Setting mpv controller and initializing";
            m_player->setMpvController(mpvController());
            m_player->initializeMpv();
        } else {
            qWarning() << "ready() fired but m_player:" << m_player << "mpvController():" << mpvController();
        }
    });

    // Check if already ready (mpvController set means FBO already created)
    if (mpvController()) {
        qDebug() << "MpvVideoItem already ready, initializing now";
        qInfo() << "[VIDEO_INIT] Already ready - calling initializeMpv";
        m_player->setMpvController(mpvController());
        m_player->initializeMpv();
    } else {
        qDebug() << "MpvVideoItem not ready yet, waiting for ready() signal";
    }
}

void MpvVideoItem::setPostProcessShaders(const QStringList &shaders)
{
    QMutexLocker lock(&m_shaderMutex);
    m_postProcessShaders = shaders;
    // Trigger a re-render so the renderer picks up the new config
    update();
}

QStringList MpvVideoItem::postProcessShaders() const
{
    QMutexLocker lock(&m_shaderMutex);
    return m_postProcessShaders;
}
