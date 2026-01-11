#include "HdrVideoWindow.h"

#ifdef Q_OS_WIN

#include <QCoreApplication>
#include <QDebug>

#include <windows.h>
#include <dwmapi.h>
#pragma comment(lib, "dwmapi.lib")

///////////////////////////////////////////////////////////////////////////////////////////////////
HdrVideoWindow::HdrVideoWindow(QWindow* mainWindow, QObject* parent)
  : QObject(parent), m_mainWindow(mainWindow), m_videoWindow(new QWindow()), m_active(false), m_cloaked(false)
{
  // No taskbar entry, no focus, no input. The main window sits on top and handles everything.
  m_videoWindow->setFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus |
                          Qt::WindowTransparentForInput);
  m_videoWindow->setTitle("Jellyfin Desktop Video");
  m_videoWindow->create();

  connect(mainWindow, &QWindow::xChanged, this, &HdrVideoWindow::sync);
  connect(mainWindow, &QWindow::yChanged, this, &HdrVideoWindow::sync);
  connect(mainWindow, &QWindow::widthChanged, this, &HdrVideoWindow::sync);
  connect(mainWindow, &QWindow::heightChanged, this, &HdrVideoWindow::sync);
  connect(mainWindow, &QWindow::visibilityChanged, this, &HdrVideoWindow::sync);
  connect(mainWindow, &QWindow::screenChanged, this, &HdrVideoWindow::sync);

  // Virtual desktops only manage app windows, so as a tool window we would stay visible
  // on every desktop. There is no notification for desktop switches, but Windows cloaks the
  // main window while it is on another desktop, so poll that and follow it.
  m_cloakTimer.setInterval(100);
  connect(&m_cloakTimer, &QTimer::timeout, this, &HdrVideoWindow::followCloakState);

  QCoreApplication::instance()->installNativeEventFilter(this);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
HdrVideoWindow::~HdrVideoWindow()
{
  QCoreApplication::instance()->removeNativeEventFilter(this);
  delete m_videoWindow;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
qlonglong HdrVideoWindow::wid() const
{
  return static_cast<qlonglong>(m_videoWindow->winId());
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void HdrVideoWindow::setActive(bool active)
{
  if (m_active == active)
    return;

  m_active = active;
  qInfo() << "HDR video window" << (active ? "activated" : "deactivated");

  if (active)
  {
    m_cloakTimer.start();
  }
  else
  {
    m_cloakTimer.stop();
    setCloaked(false);
  }

  sync();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void HdrVideoWindow::followCloakState()
{
  if (!m_mainWindow)
    return;

  DWORD mainCloaked = 0;
  HWND mainHwnd = reinterpret_cast<HWND>(m_mainWindow->winId());
  if (FAILED(DwmGetWindowAttribute(mainHwnd, DWMWA_CLOAKED, &mainCloaked, sizeof(mainCloaked))))
    return;

  setCloaked(mainCloaked != 0);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void HdrVideoWindow::setCloaked(bool cloaked)
{
  if (m_cloaked == cloaked)
    return;

  // Cloaking (unlike hiding) keeps mpv's swapchain alive
  BOOL value = cloaked ? TRUE : FALSE;
  HWND videoHwnd = reinterpret_cast<HWND>(m_videoWindow->winId());
  if (SUCCEEDED(DwmSetWindowAttribute(videoHwnd, DWMWA_CLOAK, &value, sizeof(value))))
    m_cloaked = cloaked;

  if (!cloaked)
    placeBehindMainWindow();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void HdrVideoWindow::sync()
{
  if (!m_mainWindow)
    return;

  bool show = m_active && m_mainWindow->isVisible() &&
              m_mainWindow->visibility() != QWindow::Minimized;
  if (!show)
  {
    m_videoWindow->hide();
    return;
  }

  // QWindow::geometry() is the client area, excluding the window frame
  m_videoWindow->setGeometry(m_mainWindow->geometry());
  if (!m_videoWindow->isVisible())
    m_videoWindow->show();

  placeBehindMainWindow();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void HdrVideoWindow::placeBehindMainWindow()
{
  if (!m_mainWindow)
    return;

  HWND mainHwnd = reinterpret_cast<HWND>(m_mainWindow->winId());
  HWND videoHwnd = reinterpret_cast<HWND>(m_videoWindow->winId());

  // Already directly behind the main window?
  if (GetWindow(mainHwnd, GW_HWNDNEXT) == videoHwnd)
    return;

  SetWindowPos(videoHwnd, mainHwnd, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
bool HdrVideoWindow::nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result)
{
  Q_UNUSED(eventType);
  Q_UNUSED(result);

  if (!m_active || !m_mainWindow || !m_videoWindow->isVisible())
    return false;

  // Keep the video window glued to the main window's z-order (alt-tab, clicks on other
  // windows, etc.)
  MSG* msg = static_cast<MSG*>(message);
  if (msg->message == WM_WINDOWPOSCHANGED && msg->hwnd == reinterpret_cast<HWND>(m_mainWindow->winId()))
  {
    const WINDOWPOS* pos = reinterpret_cast<const WINDOWPOS*>(msg->lParam);
    if (!(pos->flags & SWP_NOZORDER))
      placeBehindMainWindow();
  }

  return false;
}

#endif // Q_OS_WIN
