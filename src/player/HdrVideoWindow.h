#ifndef HDRVIDEOWINDOW_H
#define HDRVIDEOWINDOW_H

#include <QtGlobal>

#ifdef Q_OS_WIN

#include <QObject>
#include <QAbstractNativeEventFilter>
#include <QPointer>
#include <QTimer>
#include <QWindow>

// A native window kept directly behind the (transparent) main window, for mpv to render
// into with its own D3D11 swapchain (vo=gpu-next + wid).
//
// The libmpv render API draws into Qt's OpenGL surface, which Windows always composites
// as SDR. HDR output needs a swapchain tagged as HDR10, which only mpv's own D3D11
// context can provide.
class HdrVideoWindow : public QObject, public QAbstractNativeEventFilter
{
  Q_OBJECT
public:
  explicit HdrVideoWindow(QWindow* mainWindow, QObject* parent = nullptr);
  ~HdrVideoWindow() override;

  // Value for mpv's "wid" option
  qlonglong wid() const;

  void setActive(bool active);
  bool isActive() const { return m_active; }

  bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) override;

private slots:
  void sync();
  void followCloakState();

private:
  void placeBehindMainWindow();
  void setCloaked(bool cloaked);

  QPointer<QWindow> m_mainWindow;
  QWindow* m_videoWindow;
  bool m_active;
  bool m_cloaked;
  QTimer m_cloakTimer;
};

#endif // Q_OS_WIN

#endif // HDRVIDEOWINDOW_H
