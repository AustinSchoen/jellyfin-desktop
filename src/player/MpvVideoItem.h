#ifndef MPVVIDEOITEM_H
#define MPVVIDEOITEM_H

#include <MpvAbstractItem>
#include <QStringList>
#include <QMutex>

class PlayerComponent;

class MpvVideoItem : public MpvAbstractItem
{
    Q_OBJECT
    QML_ELEMENT

public:
    explicit MpvVideoItem(QQuickItem *parent = nullptr);
    void setPlayerComponent(PlayerComponent* player);

    Renderer *createRenderer() const override;

    MpvController* controller() { return mpvController(); }

    // Thread-safe post-processing shader configuration.
    // Called from the GUI thread (PlayerComponent), read from the render thread.
    void setPostProcessShaders(const QStringList &shaders);
    QStringList postProcessShaders() const;

private:
    PlayerComponent* m_player = nullptr;
    mutable QMutex m_shaderMutex;
    QStringList m_postProcessShaders;
};

#endif // MPVVIDEOITEM_H
