#include "PlayerComponent.h"
#include <QString>
#include <Qt>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QDebug>
#include "display/DisplayComponent.h"
#include "ui/WindowManager.h"
#include "settings/SettingsComponent.h"
#include "system/SystemComponent.h"
#include "utils/Utils.h"
#include "utils/Log.h"
#include "ComponentManager.h"
#include "settings/SettingsSection.h"

#include "MpvVideoItem.h"
#include "AlbumArtProvider.h"
#include "input/InputComponent.h"
#include <MpvController>

#include <math.h>
#include <string.h>
#include <shared/Paths.h>
#include <QRegularExpression>

#if !defined(Q_OS_WIN)
#include <unistd.h>
#endif

#ifdef TARGET_RPI
#include <bcm_host.h>
#include <interface/vmcs_host/vcgencmd.h>
#endif

#include <QStandardPaths>
#include <QDateTime>

// Video processing log - shared via VideoLog.h
#include "VideoLog.h"

///////////////////////////////////////////////////////////////////////////////////////////////////
static void wakeup_cb(void *context)
{
  auto *player = static_cast<PlayerComponent*>(context);

  emit player->onMpvEvents();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
PlayerComponent::PlayerComponent(QObject* parent)
  : ComponentBase(parent), m_state(State::finished), m_paused(false), m_playbackActive(false),
  m_windowVisible(false), m_videoPlaybackActive(false), m_inPlayback(false), m_playbackCanceled(false),
  m_bufferingPercentage(100), m_lastBufferingPercentage(-1),
  m_lastPositionUpdate(0.0), m_playbackAudioDelay(0),
  m_window(nullptr), m_mediaFrameRate(0),
  m_restoreDisplayTimer(this), m_reloadAudioTimer(this),
  m_streamSwitchImminent(false), m_doAc3Transcoding(false),
  m_videoRectangle(-1, 0, 0, 0),
  m_albumArtProvider(new AlbumArtProvider(this)),
  m_mpvStatsOverlayActive(false),
  m_mpvStatsTimer(new QTimer(this))
{
  m_mpvStatsTimer->setInterval(1000);  // Refresh every second
  connect(m_mpvStatsTimer, &QTimer::timeout, this, &PlayerComponent::refreshMpvStatsOverlay);

  qmlRegisterType<MpvVideoItem>("Konvergo", 1, 0, "MpvVideo"); // deprecated name
  qmlRegisterType<MpvVideoItem>("Konvergo", 1, 0, "KonvergoVideo");
  qmlRegisterType<MpvVideoItem>("Konvergo", 1, 0, "MpvVideoItem");

  m_restoreDisplayTimer.setSingleShot(true);
  connect(&m_restoreDisplayTimer, &QTimer::timeout, this, &PlayerComponent::onRestoreDisplay);

  connect(&DisplayComponent::Get(), &DisplayComponent::refreshRateChanged, this, &PlayerComponent::onRefreshRateChange);

  m_reloadAudioTimer.setSingleShot(true);
  connect(&m_reloadAudioTimer, &QTimer::timeout, this, &PlayerComponent::updateAudioDevice);
}

/////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::componentPostInitialize()
{
  InputComponent::Get().registerHostCommand("player", this, "userCommand");
  InputComponent::Get().registerHostCommand("toggleMpvStats", this, "toggleMpvStatsOverlay");
}

///////////////////////////////////////////////////////////////////////////////////////////////////
PlayerComponent::~PlayerComponent()
{
  // m_mpv is owned by MpvVideoItem, don't access it here as it may be destroyed
}

///////////////////////////////////////////////////////////////////////////////////////////////////
bool PlayerComponent::componentInitialize()
{
  // Defer mpv creation until setQtQuickWindow() where we get MpvQt's handle
  // m_mpv will be set via setMpvHandle() called from MpvVideoItem::initMpv()
  return true;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::initializeMpv()
{
  // Guard against multiple initialization calls
  static bool initialized = false;
  if (initialized)
  {
    videoLog("initializeMpv() called but already initialized - skipping");
    return;
  }
  initialized = true;
  videoLog("initializeMpv() - first time initialization");

  if (!m_mpv)
    throw FatalException(tr("Failed to load mpv."));

  // MpvQt already called mpv_initialize(), so mpv is ready
  // Properties that needed to be set before init were set in MpvVideoItem constructor

  mpv_request_log_messages(m_mpv->mpv(), "v");
  // Enable verbose logging, especially for GPU/shader debugging
  m_mpv->setProperty("msg-level", "all=v,vo/gpu=debug,vo/libmpv=debug");

  mpv_set_wakeup_callback(m_mpv->mpv(), wakeup_cb, this);

  // Keep window open even when idle (no file loaded)
  m_mpv->setProperty("force-window", true);

  // Disable native OSD if mpv_command_string() is used.
  m_mpv->setProperty("osd-level", "0");

  // This forces the player not to rebase playback time to 0 with mkv. We
  // require this, because mkv transcoding lets files start at times other
  // than 0, and web-client expects that we return these times unchanged.
  m_mpv->setProperty( "demuxer-mkv-probe-start-time", false);

  // Upstream mpv sets this to "auto", which disables probing for HLS (at least),
  // in order to speed up playback start. The situation is more complex in PMP
  // due to us wanting to use system codecs, so always enable this.
  m_mpv->setProperty( "demuxer-lavf-probe-info", true);

  // Just discard audio output if no audio device could be opened. This gives
  // us better flexibility how to react to such errors (instead of just
  // aborting playback immediately).
  m_mpv->setProperty( "audio-fallback-to-null", "yes");

  // Do not let the decoder downmix (better customization for us).
  m_mpv->setProperty( "ad-lavc-downmix", false);

  // User-visible application name used by some audio APIs (at least PulseAudio).
  m_mpv->setProperty( "audio-client-name", QCoreApplication::applicationName());

  // User-visible stream title used by some audio APIs (at least PulseAudio and wasapi).
  m_mpv->setProperty( "title", QCoreApplication::applicationName());

  // See: https://github.com/plexinc/plex-media-player/issues/736
  m_mpv->setProperty( "cache-seek-min", 5000);

  // Disable ytdl
  m_mpv->setProperty( "ytdl", false);

  if (SettingsComponent::Get().ignoreSSLErrors()) {
    m_mpv->setProperty( "tls-ca-file", "");
    m_mpv->setProperty( "tls-verify", "no");
  } else {
#if !defined(Q_OS_WIN) && !defined(Q_OS_MAC)
    if (SettingsComponent::Get().autodetectCertBundle()) {
      QString certPath = SettingsComponent::Get().detectCertBundlePath();
      if (!certPath.isEmpty()) {
        m_mpv->setProperty("tls-ca-file", certPath);
        m_mpv->setProperty("tls-verify", QString("yes"));
      } else {
        throw FatalException(tr("Failed to locate CA bundle."));
      }
    } else {
      m_mpv->setProperty( "tls-verify", "yes");
    }
#else
    // We need to not use Shinchiro's personal CA file...
    m_mpv->setProperty( "tls-ca-file", "");
#endif
  }

  // Apply some low-memory settings on RPI, which is relatively memory-constrained.
#ifdef TARGET_RPI
  // The backbuffer makes seeking back faster (without having to do a HTTP-level seek)
  m_mpv->setProperty( "cache-backbuffer", 10 * 1024); // KB
  // The demuxer queue is used for the readahead, and also for dealing with badly
  // interlaved audio/video. Setting it too low increases sensitivity to network
  // issues, and could cause playback failure with "bad" files.
  m_mpv->setProperty( "demuxer-max-bytes", 50 * 1024 * 1024); // bytes
  // Specifically for enabling mpeg4.
  m_mpv->setProperty( "hwdec-codecs", "all");
  // Do not use exact seeks by default. (This affects the start position in the "loadfile"
  // command in particular. We override the seek mode for normal "seek" commands.)
  m_mpv->setProperty( "hr-seek", "no");
  // Force vo_rpi to fullscreen.
  m_mpv->setProperty( "fullscreen", true);
#endif

  // MpvQt already called mpv_initialize() - don't call it again
  // if (mpv_initialize(m_mpv) < 0)
  //   throw FatalException(tr("Failed to initialize mpv."));

  mpv_observe_property(m_mpv->mpv(), 0, "pause", MPV_FORMAT_FLAG);
  mpv_observe_property(m_mpv->mpv(), 0, "core-idle", MPV_FORMAT_FLAG);
  mpv_observe_property(m_mpv->mpv(), 0, "cache-buffering-state", MPV_FORMAT_INT64);
  mpv_observe_property(m_mpv->mpv(), 0, "playback-time", MPV_FORMAT_DOUBLE);
  mpv_observe_property(m_mpv->mpv(), 0, "vo-configured", MPV_FORMAT_FLAG);
  mpv_observe_property(m_mpv->mpv(), 0, "duration", MPV_FORMAT_DOUBLE);
  mpv_observe_property(m_mpv->mpv(), 0, "audio-device-list", MPV_FORMAT_NODE);
  mpv_observe_property(m_mpv->mpv(), 0, "video-dec-params", MPV_FORMAT_NODE);

  // Setup a hook with the ID 1, which is run during the file is loaded.
  // Used to delay playback start for display framerate switching.
  // (See handler in handleMpvEvent() for details.)
  // Setup a hook with the ID 2, which is run at a certain stage during loading.
  // We use it to initialize stream selections and to probe the codecs.
#if MPV_CLIENT_API_VERSION < MPV_MAKE_VERSION(1, 100)
  m_mpv->command( QStringList() << "hook-add" << "on_load" << "1" << "0");
  m_mpv->command( QStringList() << "hook-add" << "on_preloaded" << "2" << "0");
#else
  mpv_hook_add(m_mpv->mpv(), 1, "on_load", 0);
  mpv_hook_add(m_mpv->mpv(), 2, "on_preloaded", 0);
#endif

  updateAudioDeviceList();
  setAudioConfiguration();
  setVideoConfiguration();
  setSubtitleConfiguration();
  setOtherConfiguration();

  if (auto* s = SettingsComponent::Get().getSection(SETTINGS_SECTION_AUDIO))
    connect(s, &SettingsSection::valuesUpdated, this, &PlayerComponent::updateAudioConfiguration);

  if (auto* s = SettingsComponent::Get().getSection(SETTINGS_SECTION_VIDEO))
    connect(s, &SettingsSection::valuesUpdated, this, &PlayerComponent::updateVideoConfiguration);

  if (auto* s = SettingsComponent::Get().getSection(SETTINGS_SECTION_SUBTITLES))
    connect(s, &SettingsSection::valuesUpdated, this, &PlayerComponent::updateSubtitleConfiguration);

  if (auto* s = SettingsComponent::Get().getSection(SETTINGS_SECTION_OTHER))
    connect(s, &SettingsSection::valuesUpdated, this, &PlayerComponent::updateConfiguration);

  connect(this, &PlayerComponent::onMpvEvents, this, &PlayerComponent::handleMpvEvents, Qt::QueuedConnection);
  emit onMpvEvents();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::setVideoRectangle(int x, int y, int w, int h)
{
  QRect rc(x, y, w, h);
  if (rc != m_videoRectangle)
  {
    m_videoRectangle = rc;
    emit onVideoRecangleChanged();
  }
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::setQtQuickWindow(QQuickWindow* window)
{
  qDebug() << "PlayerComponent::setQtQuickWindow called";
  MpvVideoItem* video = window->findChild<MpvVideoItem*>("video");
  if (!video) {
    qCritical() << "Failed to find MpvVideoItem with objectName 'video'";
    throw FatalException(tr("Failed to load video element."));
  }

  qDebug() << "Found MpvVideoItem, calling setPlayerComponent";
  m_videoItem = video;
  video->setPlayerComponent(this);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::setWindow(QQuickWindow* window)
{
  QString vo = "libmpv";

#ifdef TARGET_RPI
  window->setFlags(Qt::FramelessWindowHint);
  vo = "rpi";
#endif

  m_window = window;
  if (!window)
    return;

  QString forceVo = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "debug.force_vo").toString();
  if (forceVo.size())
    vo = forceVo;

  // MpvQt sets vo=libmpv in MpvVideoItem constructor
  // Don't set it here since m_mpv may be null (MpvQt not ready yet)

  if (vo == "libmpv")
    setQtQuickWindow(window);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
bool PlayerComponent::load(const QString& url, const QVariantMap& options, const QVariantMap &metadata, const QVariant& audioStream , const QVariant& subtitleStream)
{
  stop();
  queueMedia(url, options, metadata, audioStream, subtitleStream);
  return true;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::queueMedia(const QString& url, const QVariantMap& options, const QVariantMap &metadata, const QVariant& audioStream, const QVariant& subtitleStream)
{
  if (!m_mpv) {
    qWarning() << "PlayerComponent::queueMedia: mpv not initialized yet";
    return;
  }

  InputComponent::Get().cancelAutoRepeat();

  m_mediaFrameRate = metadata["frameRate"].toFloat(); // returns 0 on failure
  m_serverMediaInfo = metadata["media"].toMap();

  updateVideoConfiguration();

  QUrl qurl = url;
  QString host = qurl.host();

  QVariantList command;
  command << "loadfile" << qurl.toString(QUrl::FullyEncoded);
  command << "append-play"; // if nothing is playing, play it now, otherwise just enqueue it

#if MPV_CLIENT_API_VERSION >= MPV_MAKE_VERSION(2, 3)
  command << -1; // insert_at_idx
#endif

  QVariantMap extraArgs;

  quint64 startMilliseconds = options["startMilliseconds"].toLongLong();
  if (startMilliseconds != 0)
    extraArgs.insert("start", "+" + QString::number(startMilliseconds / 1000.0));

  // we're going to select these streams later, in the preloaded hook
  extraArgs.insert("aid", "no");
  extraArgs.insert("sid", "no");

  m_currentSubtitleStream = subtitleStream;
  m_currentAudioStream = audioStream;

  if (metadata["type"] == "music")
    extraArgs.insert("vid", "no");

  extraArgs.insert("pause", options["autoplay"].toBool() ? "no" : "yes");

  QString userAgent = metadata["headers"].toMap()["User-Agent"].toString();
  if (userAgent.size())
    extraArgs.insert("user-agent", userAgent);

  // Make sure the list of requested codecs is reset.
  extraArgs.insert("ad", "");
  extraArgs.insert("vd", "");

  command << extraArgs;

  m_mpv->command( command);

  QVariantMap jellyfinMetadata = metadata["metadata"].toMap();
  QUrl jellyfinBaseUrl = qurl.adjusted(QUrl::RemovePath | QUrl::RemoveQuery);
  emit onMetaData(jellyfinMetadata, jellyfinBaseUrl);

  // Request album art from the provider
  if (m_albumArtProvider)
    m_albumArtProvider->requestArtwork(jellyfinMetadata, jellyfinBaseUrl);
}

/////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::streamSwitch()
{
  m_streamSwitchImminent = true;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
bool PlayerComponent::switchDisplayFrameRate()
{
  qDebug() << "Video framerate:" << m_mediaFrameRate << "fps";

  if (!SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "refreshrate.auto_switch").toBool())
  {
    qDebug() << "Not switching refresh-rate (disabled by settings).";
    return false;
  }

  bool fs = SettingsComponent::Get().value(SETTINGS_SECTION_MAIN, "fullscreen").toBool();
#ifdef KONVERGO_OPENELEC
  fs = true;
#endif
  if (!fs)
  {
    qDebug() << "Not switching refresh-rate (not in fullscreen mode).";
    return false;
  }

  if (m_mediaFrameRate < 1)
  {
    qDebug() << "Not switching refresh-rate (no known video framerate).";
    return false;
  }

  // Make sure a timer started by the previous file ending isn't accidentally
  // still in-flight. It could switch the display back after we've switched.
  m_restoreDisplayTimer.stop();

  DisplayComponent* display = &DisplayComponent::Get();
  if (!display->switchToBestVideoMode(m_mediaFrameRate))
  {
    qDebug() << "Switching refresh-rate failed or unnecessary.";
    return false;
  }

  // Make sure settings dependent on the display refresh rate are updated properly.
  updateVideoConfiguration();
  return true;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::onRestoreDisplay()
{
  // If the player will in fact start another file (or is playing one), don't restore.
  if (m_mpv->getProperty( "idle-active").toBool())
    DisplayComponent::Get().restorePreviousVideoMode();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::onRefreshRateChange()
{
  // Make sure settings dependent on the display refresh rate are updated properly.
  updateVideoConfiguration();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::updatePlaybackState()
{
  State newState = m_state;

  if (m_inPlayback) {
    if (m_paused)
    {
      newState = State::paused;
    }
    else if (m_playbackActive)
    {
      newState = State::playing;
    }
    else
    {
      // Playback not active, but also not buffering means we're in some "other"
      // waiting state. Pretend to web-client that we're buffering.
      if (m_bufferingPercentage == 100)
        m_bufferingPercentage = 0;
      newState = State::buffering;
    }
  }
  else
  {
    if (!m_playbackError.isEmpty())
      newState = State::error;
    else if (m_playbackCanceled)
      newState = State::canceled;
    else
      newState = State::finished;
  }

  if (newState != m_state)
  {
    switch (newState) {
    case State::paused:
      qInfo() << "Entering state: paused";
      emit paused();
      break;
    case State::playing:
      qInfo() << "Entering state: playing";
      emit playing();
      break;
    case State::buffering:
      qInfo() << "Entering state: buffering";
      m_lastBufferingPercentage = -1; /* force update below */
      break;
    case State::finished:
      qInfo() << "Entering state: finished";
      emit finished();
      emit stopped();
      break;
    case State::canceled:
      qInfo() << "Entering state: canceled";
      emit canceled();
      emit stopped();
      break;
    case State::error:
      qInfo() << ("Entering state: error (" + m_playbackError + ")");
      emit error(m_playbackError);
      break;
    }
    emit stateChanged(newState, m_state);
    m_state = newState;
  }

  if (m_state == State::buffering && m_lastBufferingPercentage != m_bufferingPercentage)
    emit buffering(m_bufferingPercentage);
  m_lastBufferingPercentage = m_bufferingPercentage;

  bool is_videoPlaybackActive = m_state == State::playing && m_windowVisible;
  if (m_videoPlaybackActive != is_videoPlaybackActive)
  {
    m_videoPlaybackActive = is_videoPlaybackActive;
    emit videoPlaybackActive(m_videoPlaybackActive);
  }
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::handleMpvEvent(mpv_event *event)
{
  switch (event->event_id)
  {
    case MPV_EVENT_START_FILE:
    {
      videoLog("MPV_EVENT_START_FILE received - setting m_inPlayback=true");
      m_inPlayback = true;
      // Apply video configuration when playback starts
      // This ensures settings changed in the menu are applied
      videoLog("Calling setVideoConfiguration from MPV_EVENT_START_FILE");
      setVideoConfiguration();
      break;
    }
    case MPV_EVENT_END_FILE:
    {
      auto *endFile = static_cast<mpv_event_end_file*>(event->data);

      m_inPlayback = false;
      m_playbackCanceled = false;
      m_playbackError = "";

      switch (endFile->reason)
      {
        case MPV_END_FILE_REASON_ERROR:
        {
          m_playbackError = mpv_error_string(endFile->error);
          break;
        }
        case MPV_END_FILE_REASON_STOP:
        {
          m_playbackCanceled = true;
          break;
        }
        case MPV_END_FILE_REASON_EOF:
        case MPV_END_FILE_REASON_QUIT:
        case MPV_END_FILE_REASON_REDIRECT:
          break;
      }

      if (!m_streamSwitchImminent)
        m_restoreDisplayTimer.start(0);
      m_streamSwitchImminent = false;
      break;
    }
    case MPV_EVENT_PROPERTY_CHANGE:
    {
      auto *prop = static_cast<mpv_event_property*>(event->data);
      if (strcmp(prop->name, "pause") == 0 && prop->format == MPV_FORMAT_FLAG)
      {
        m_paused = !!*static_cast<int*>(prop->data);
      }
      else if (strcmp(prop->name, "core-idle") == 0 && prop->format == MPV_FORMAT_FLAG)
      {
        m_playbackActive = !*static_cast<int*>(prop->data);
      }
      else if (strcmp(prop->name, "cache-buffering-state") == 0)
      {
        m_bufferingPercentage = prop->format == MPV_FORMAT_INT64 ? static_cast<int>(*static_cast<int64_t*>(prop->data)) : 100;
      }
      else if (strcmp(prop->name, "playback-time") == 0 && prop->format == MPV_FORMAT_DOUBLE)
      {
        double pos = *static_cast<double*>(prop->data);
        if (fabs(pos - m_lastPositionUpdate) > 0.015)
        {
          quint64 ms = static_cast<quint64>(qMax(pos * 1000.0, 0.0));
          emit positionUpdate(ms);
          m_lastPositionUpdate = pos;
        }
      }
      else if (strcmp(prop->name, "vo-configured") == 0)
      {
        int state = prop->format == MPV_FORMAT_FLAG ? *static_cast<int*>(prop->data) : 0;
        m_windowVisible = state;
        emit windowVisible(m_windowVisible);
      }
      else if (strcmp(prop->name, "duration") == 0)
      {
        if (prop->format == MPV_FORMAT_DOUBLE)
          emit updateDuration(*static_cast<double*>(prop->data) * 1000.0);
      }
      else if (strcmp(prop->name, "audio-device-list") == 0)
      {
        updateAudioDeviceList();
      }
      else if (strcmp(prop->name, "video-dec-params") == 0)
      {
        // Aspect might be known now (or it changed during playback), so update settings
        // dependent on the aspect ratio.
        updateVideoAspectSettings();
      }
      break;
    }
    case MPV_EVENT_LOG_MESSAGE:
    {
      auto *msg = static_cast<mpv_event_log_message*>(event->data);
      // Strip the trailing '\n'
      size_t len = strlen(msg->text);
      if (len > 0 && msg->text[len - 1] == '\n')
        len -= 1;
      QString logline = QString::fromUtf8(msg->prefix) + ": " + QString::fromUtf8(msg->text, static_cast<int>(len));
      if (msg->log_level >= MPV_LOG_LEVEL_V)
        qDebug() << qPrintable(logline);
      else if (msg->log_level >= MPV_LOG_LEVEL_INFO)
        qInfo() << qPrintable(logline);
      else if (msg->log_level >= MPV_LOG_LEVEL_WARN)
        qWarning() << qPrintable(logline);
      else
        qCritical() << qPrintable(logline);
      break;
    }
    case MPV_EVENT_CLIENT_MESSAGE:
    {
      auto *msg = static_cast<mpv_event_client_message*>(event->data);
      if (msg->num_args < 3 || strcmp(msg->args[0], "hook_run") != 0)
        break;
      QString resumeId = QString::fromUtf8(msg->args[2]);
      // Start "on_load" hook.
      // This happens when the player is about to load the file, but no actual loading has taken part yet.
      // We use this to block loading until we explicitly tell it to continue.
      if (!strcmp(msg->args[1], "1"))
      {
        // Calling this lambda will instruct mpv to continue loading the file.
        auto resume = [=] {
          qInfo() << "resuming loading";
          m_mpv->command( QStringList() << "hook-ack" << resumeId);
        };
        if (switchDisplayFrameRate())
        {
          // Now wait for some time for mode change - this is needed because mode changing can take some
          // time, during which the screen is black, and initializing hardware decoding could fail due
          // to various strange OS-related reasons.
          // (Better hope the user doesn't try to exit Konvergo during mode change.)
          int pause = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "refreshrate.delay").toInt() * 1000;
          qInfo() << "waiting" << pause << "msec after rate switch before loading";
          QTimer::singleShot(pause, resume);
        }
        else
        {
          resume();
        }
        break;
      }
      // Start "on_preloaded" hook.
      // Used to initialize stream selections.
      if (!strcmp(msg->args[1], "2"))
      {
        reselectStream(m_currentSubtitleStream, MediaType::Subtitle);
        reselectStream(m_currentAudioStream, MediaType::Audio);
        m_mpv->command( QStringList() << "hook-ack" << resumeId);
        break;
      }
      break;
    }
#if MPV_CLIENT_API_VERSION >= MPV_MAKE_VERSION(1, 100)
    case MPV_EVENT_HOOK:
    {
      auto *hook = static_cast<mpv_event_hook*>(event->data);
      uint64_t id = hook->id;

      if (!strcmp(hook->name, "on_load"))
      {
        // Calling this lambda will instruct mpv to continue loading the file.
        auto resume = [=] {
          qInfo() << "resuming loading";
          mpv_hook_continue(m_mpv->mpv(), id);
        };
        if (switchDisplayFrameRate())
        {
          // Now wait for some time for mode change - this is needed because mode changing can take some
          // time, during which the screen is black, and initializing hardware decoding could fail due
          // to various strange OS-related reasons.
          // (Better hope the user doesn't try to exit Konvergo during mode change.)
          int pause = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "refreshrate.delay").toInt() * 1000;
          qInfo() << "waiting" << pause << "msec after rate switch before loading";
          QTimer::singleShot(pause, resume);
        }
        else
        {
          resume();
        }
        break;
      }
      if (!strcmp(hook->name, "on_preloaded"))
      {
        reselectStream(m_currentSubtitleStream, MediaType::Subtitle);
        reselectStream(m_currentAudioStream, MediaType::Audio);
        mpv_hook_continue(m_mpv->mpv(), id);
        break;
      }
      break;
    }
#endif

    default:; /* ignore */
  }
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::handleMpvEvents()
{
  // Process all events, until the event queue is empty.
  while (1)
  {
    mpv_event *event = mpv_wait_event(m_mpv->mpv(), 0);
    if (event->event_id == MPV_EVENT_NONE)
      break;
    handleMpvEvent(event);
  }
  // Once we got all status updates, determine the new canonical state.
  updatePlaybackState();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::setVideoOnlyMode(bool enable)
{
  if (m_window)
  {
    QQuickItem *web = m_window->findChild<QQuickItem *>("web");
    if (web)
      web->setVisible(!enable);
  }
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::play()
{
  if (!m_mpv) {
    qWarning() << "PlayerComponent::play: mpv not initialized yet";
    return;
  }
  QStringList args = (QStringList() << "set" << "pause" << "no");
  m_mpv->command( args);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::notifyShuffleChange(bool enabled)
{
  emit shuffleChanged(enabled);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::notifyRepeatChange(const QString& mode)
{
  emit repeatChanged(mode);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::notifyFullscreenChange(bool isFullscreen)
{
  emit fullscreenChanged(isFullscreen);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::notifyRateChange(double rate)
{
  emit rateChanged(rate);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::notifyQueueChange(bool canNext, bool canPrevious)
{
  emit queueChanged(canNext, canPrevious);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::notifyPlaybackStop(bool isNavigating)
{
  emit playbackStopped(isNavigating);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::notifyDurationChange(qint64 durationMs)
{
  emit durationChanged(durationMs);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::notifyPlaybackState(const QString& state)
{
  emit playbackStateChanged(state);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::notifyPosition(qint64 positionMs)
{
  emit positionChanged(positionMs);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::notifySeek(qint64 positionMs)
{
  emit seekPerformed(positionMs);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::notifyMetadata(const QVariantMap& metadata)
{
  emit metadataChanged(metadata);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::notifyVolumeChange(double volume)
{
  emit volumeChanged(volume);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::stop()
{
  if (!m_mpv) {
    qWarning() << "PlayerComponent::stop: mpv not initialized yet";
    return;
  }
  QStringList args("stop");
  m_mpv->command( args);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::clearQueue()
{
  if (!m_mpv) {
    qWarning() << "PlayerComponent::clearQueue: mpv not initialized yet";
    return;
  }
  QStringList args("playlist_clear");
  m_mpv->command( args);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::pause()
{
  if (!m_mpv) {
    qWarning() << "PlayerComponent::pause: mpv not initialized yet";
    return;
  }
  QStringList args = (QStringList() << "set" << "pause" << "yes");
  m_mpv->command( args);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::seekTo(qint64 ms)
{
  if (!m_mpv) {
    qWarning() << "PlayerComponent::seekTo: mpv not initialized yet";
    return;
  }
  double timeSecs = ms / 1000.0;
  QVariantList args = (QVariantList() << "seek" << timeSecs << "absolute+exact");
  m_mpv->command( args);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
QVariant PlayerComponent::getAudioDeviceList()
{
  if (!m_mpv) {
    qWarning() << "PlayerComponent::getAudioDeviceList: mpv not initialized yet";
    return QVariant();
  }
  return m_mpv->getProperty( "audio-device-list");
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::setAudioDevice(const QString& name)
{
  if (!m_mpv) {
    qWarning() << "PlayerComponent::setAudioDevice: mpv not initialized yet";
    return;
  }
  m_mpv->setProperty( "audio-device", name);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::setVolume(int volume)
{
  if (!m_mpv) {
    qWarning() << "PlayerComponent::setVolume: mpv not initialized yet";
    return;
  }
  // Will fail if no audio output opened (i.e. no file playing)
  m_mpv->setProperty( "volume", volume);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
int PlayerComponent::volume()
{
  if (!m_mpv) {
    qWarning() << "PlayerComponent::volume: mpv not initialized yet";
    return 0;
  }
  QVariant volume = m_mpv->getProperty( "volume");
  if (volume.isValid())
    return volume.toInt();
  return 0;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::setMuted(bool muted)
{
  if (!m_mpv) {
    qWarning() << "PlayerComponent::setMuted: mpv not initialized yet";
    return;
  }
  // Will fail if no audio output opened (i.e. no file playing)
  m_mpv->setProperty( "mute", muted);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
bool PlayerComponent::muted()
{
  if (!m_mpv) {
    qWarning() << "PlayerComponent::muted: mpv not initialized yet";
    return false;
  }
  QVariant mute = m_mpv->getProperty( "mute");
  if (mute.isValid())
    return mute.toBool();
  return false;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
QVariantList PlayerComponent::findStreamsForURL(const QString &url)
{
  if (!m_mpv) {
    qWarning() << "PlayerComponent::findStreamsForURL: mpv not initialized yet";
    return QVariantList();
  }
  bool isExternal = !url.isEmpty();
  QVariantList res;

  auto tracks = m_mpv->getProperty( "track-list");
  for (auto track : tracks.toList())
  {
    QVariantMap map = track.toMap();

    if (map["external"].toBool() != isExternal)
      continue;

    if (!isExternal || map["external-filename"].toString() == url)
      res += map;
  }

  return res;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::reselectStream(const QVariant &streamSelection, MediaType target)
{
  if (!m_mpv) {
    qWarning() << "PlayerComponent::reselectStream: mpv not initialized yet";
    return;
  }

  QString streamIdPropertyName;
  QString streamAddCommandName;
  QString mpvStreamTypeName;

  switch (target)
  {
  case MediaType::Subtitle:
    mpvStreamTypeName = "sub";
    streamIdPropertyName = "sid";
    streamAddCommandName = "sub-add";
    break;
  case MediaType::Audio:
    mpvStreamTypeName = "audio";
    streamIdPropertyName = "aid";
    streamAddCommandName = "audio-add";
    break;
  }

  // Check for string format first (handles "#,URL" and "#index")
  QString streamSelectionStr = streamSelection.toString();
  bool isStringFormat = streamSelectionStr.startsWith("#") || !streamSelection.canConvert<int>();

  // Handle integer Jellyfin stream index (new format)
  if (!isStringFormat && streamSelection.canConvert<int>()) {
    int index = streamSelection.toInt();
    if (index < 0) {
      m_mpv->setProperty(streamIdPropertyName, "no");
    } else {
      // Jellyfin stream index is the MPV track ID (already 1-based)
      m_mpv->setProperty(streamIdPropertyName, index);
    }
    return;
  }

  // Handle legacy string format "#1" or "#,http://..."
  QString streamName;
  QString streamID;

  if (streamSelectionStr.startsWith("#"))
  {
    qsizetype splitPos = streamSelectionStr.indexOf(",");
    if (splitPos < 0)
    {
      // Stream from the main file
      streamID = streamSelectionStr.mid(1);
      streamName = "";
    }
    else
    {
      // Stream from an external file
      streamID = streamSelectionStr.mid(1, splitPos - 1);
      streamName = streamSelectionStr.mid(splitPos + 1);
    }
  }
  else if (streamSelectionStr.isEmpty() || !streamSelection.isValid())
  {
    m_mpv->setProperty( streamIdPropertyName, "no");
    return;
  }

  if (!streamName.isEmpty())
  {
    auto streams = findStreamsForURL(streamName);
    if (streams.isEmpty())
    {
      QStringList args = (QStringList() << streamAddCommandName << streamName);
      m_mpv->command( args);
    }
  }

  QString selection = "no";

  if (!streamID.isEmpty())
  {
    selection = streamID;
  } else {
    for (auto stream : findStreamsForURL(streamName))
    {
      auto map = stream.toMap();

      if (map["type"].toString() != mpvStreamTypeName)
      {
        continue;
      } else if (map["external-filename"].toString() == streamName) {
        selection = map["id"].toString();
        break;
      }
    }
  }

  // Fallback to the first stream if none could be found.
  // Useful if web-client uses wrong stream IDs when e.g. transcoding.
  if ((target == MediaType::Audio || !streamID.isEmpty()) && selection == "no")
    selection = "1";

  m_mpv->setProperty( streamIdPropertyName, selection);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::setSubtitleStream(const QVariant &subtitleStream)
{
  m_currentSubtitleStream = subtitleStream;
  reselectStream(m_currentSubtitleStream, MediaType::Subtitle);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::setAudioStream(const QVariant &audioStream)
{
  m_currentAudioStream = audioStream;
  reselectStream(m_currentAudioStream, MediaType::Audio);
}

/////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::setAudioDelay(qint64 milliseconds)
{
  m_playbackAudioDelay = milliseconds;

  double displayFps = DisplayComponent::Get().currentRefreshRate();
  const char *audioDelaySetting = "audio_delay.normal";
  if (fabs(displayFps - 24) < 0.5) // cover 24Hz, 23.976Hz, and values very close
    audioDelaySetting = "audio_delay.24hz";
  else if (fabs(displayFps - 25) < 0.5)
    audioDelaySetting = "audio_delay.25hz";
  else if (fabs(displayFps - 50) < 0.5)
    audioDelaySetting = "audio_delay.50hz";

  double fixedDelay = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, audioDelaySetting).toFloat();
  m_mpv->setProperty( "audio-delay", (fixedDelay + m_playbackAudioDelay) / 1000.0);
}

/////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::setSubtitleDelay(qint64 milliseconds)
{
  if (!m_mpv) {
    qWarning() << "PlayerComponent::setSubtitleDelay: mpv not initialized yet";
    return;
  }
  m_mpv->setProperty( "sub-delay", milliseconds / 1000.0);
}

/////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::setPlaybackRate(int rate)
{
  if (!m_mpv) {
    qWarning() << "PlayerComponent::setPlaybackRate: mpv not initialized yet";
    return;
  }
  double speed = rate / 1000.0;
  m_mpv->setProperty( "speed", speed);
  emit playbackRateChanged(speed);
}

/////////////////////////////////////////////////////////////////////////////////////////
qint64 PlayerComponent::getPosition()
{
  if (!m_mpv) {
    qWarning() << "PlayerComponent::getPosition: mpv not initialized yet";
    return 0;
  }
  QVariant time = m_mpv->getProperty( "playback-time");
  if (time.canConvert<double>())
    return time.toDouble();
  return 0;
}

/////////////////////////////////////////////////////////////////////////////////////////
qint64 PlayerComponent::getDuration()
{
  if (!m_mpv) {
    qWarning() << "PlayerComponent::getDuration: mpv not initialized yet";
    return 0;
  }
  QVariant time = m_mpv->getProperty( "duration");
  if (time.canConvert<double>())
    return time.toDouble();
  return 0;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// This is called with the set of previous audio devices that were detected, and the set of current
// audio devices. From this we guess whether we should reopen the audio device. If the user-selected
// device went away previously, and now comes back, reinitializing the player's audio output will
// force the player and/or the OS to move audio output back to the user-selected device.
void PlayerComponent::checkCurrentAudioDevice(const QSet<QString>& old_devs, const QSet<QString>& new_devs)
{
  QString userDevice = SettingsComponent::Get().value(SETTINGS_SECTION_AUDIO, "device").toString();

  QSet<QString> removed = old_devs - new_devs;
  QSet<QString> added = new_devs - old_devs;

  qDebug() << "Audio devices removed:" << removed;
  qDebug() << "Audio devices added:" << added;
  qDebug() << "Audio device selected:" << userDevice;

  if (userDevice.length())
  {
    if (added.contains(userDevice) || removed.contains(userDevice))
    {
      // The timer is for debouncing the reload. Several change notifications could
      // come in quick succession. Also, it's possible that trying to open the
      // reappeared audio device immediately can fail.
      m_reloadAudioTimer.start(500);
    }
  }
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::updateAudioDeviceList()
{
  QString userDevice = SettingsComponent::Get().value(SETTINGS_SECTION_AUDIO, "device").toString();
  bool userDeviceFound = false;

  QVariantList settingList;
  QVariant list = getAudioDeviceList();
  QSet<QString> devices;
  for(const QVariant& d : list.toList())
  {
    Q_ASSERT(d.typeId() == QMetaType::QVariantMap);
    QVariantMap dmap = d.toMap();

    QString device = dmap["name"].toString();
    QString description = dmap["description"].toString();

    devices.insert(device);

    if (userDevice == device)
      userDeviceFound = true;

    QVariantMap entry;
    entry["value"] = device;
    entry["title"] = description;

    settingList << entry;
  }

  if (!userDeviceFound)
  {
    QVariantMap entry;
    entry["value"] = userDevice;
    entry["title"] = "[Disconnected device: " + userDevice + "]";

    settingList << entry;
  }

  SettingsComponent::Get().updatePossibleValues(SETTINGS_SECTION_AUDIO, "device", settingList);

  checkCurrentAudioDevice(m_audioDevices, devices);
  m_audioDevices = devices;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::updateAudioDevice()
{
  QString device = SettingsComponent::Get().value(SETTINGS_SECTION_AUDIO, "device").toString();

  if (!m_audioDevices.contains(device))
  {
    qWarning() << "Not using audio device" << device << "because it's not present.";
    device = "auto";
  }

  m_mpv->setProperty( "audio-device", device);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::updateAudioConfiguration()
{
  setAudioConfiguration();
  setOtherConfiguration();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::setAudioConfiguration()
{
  QString deviceType = SettingsComponent::Get().value(SETTINGS_SECTION_AUDIO, "devicetype").toString();

  m_mpv->setProperty( "audio-exclusive", SettingsComponent::Get().value(SETTINGS_SECTION_AUDIO, "exclusive").toBool());

  updateAudioDevice();

  bool normalize = SettingsComponent::Get().value(SETTINGS_SECTION_AUDIO, "normalize").toBool();
  m_mpv->setProperty( "audio-normalize-downmix", normalize ? "yes" : "no");

  // Make downmix more similar to PHT.
  m_mpv->setProperty( "audio-swresample-o", "surround_mix_level=1");

  m_passthroughCodecs.clear();

  // passthrough doesn't make sense with basic type
  if (deviceType != AUDIO_DEVICE_TYPE_BASIC)
  {
    SettingsSection* audioSection = SettingsComponent::Get().getSection(SETTINGS_SECTION_AUDIO);

    QStringList codecs;
    if (deviceType == AUDIO_DEVICE_TYPE_SPDIF)
      codecs = AudioCodecsSPDIF();
    else if (deviceType == AUDIO_DEVICE_TYPE_HDMI)
      codecs = AudioCodecsAll();

    for(const QString& key : codecs)
    {
      if (audioSection->value("passthrough." + key).toBool())
        m_passthroughCodecs << key;
    }

    // dts-hd includes dts, but listing dts before dts-hd may disable dts-hd.
    if (m_passthroughCodecs.indexOf("dts-hd") != -1)
      m_passthroughCodecs.removeAll("dts");
  }

  QString passthroughCodecs = m_passthroughCodecs.join(",");
  m_mpv->setProperty( "audio-spdif", passthroughCodecs);

  // set the channel layout
  QVariant layout = SettingsComponent::Get().value(SETTINGS_SECTION_AUDIO, "channels");

  // always force either stereo or transcoding
  if (deviceType == AUDIO_DEVICE_TYPE_SPDIF)
    layout = "2.0";

  m_mpv->setProperty( "audio-channels", layout);

  // if the user has indicated that PCM only works for stereo, and that
  // the receiver supports AC3, set this extra option that allows us to transcode
  // 5.1 audio into a usable format, note that we only support AC3
  // here for now. We might need to add support for DTS transcoding
  // if we see user requests for it.
  //
  bool wasAc3Transcoding = m_doAc3Transcoding;
  m_doAc3Transcoding =
  (deviceType == AUDIO_DEVICE_TYPE_SPDIF &&
   SettingsComponent::Get().value(SETTINGS_SECTION_AUDIO, "passthrough.ac3").toBool());
  if (m_doAc3Transcoding && !wasAc3Transcoding)
  {
    m_mpv->command( QStringList() << "af" << "add" << "@ac3:lavcac3enc");
  }
  else if (!m_doAc3Transcoding && wasAc3Transcoding)
  {
    m_mpv->command( QStringList() << "af" << "remove" << "@ac3");
  }

  QVariant device = SettingsComponent::Get().value(SETTINGS_SECTION_AUDIO, "device");

  // Make a informational log message.
  QString audioConfig = QString(QString("Audio Config - device: %1, ") +
                                        "channel layout: %2, " +
                                        "passthrough codecs: %3, " +
                                        "ac3 transcoding: %4").arg(device.toString(),
                                                                   layout.toString(),
                                                                   passthroughCodecs.isEmpty() ? "none" : passthroughCodecs,
                                                                   m_doAc3Transcoding ? "yes" : "no");
  qInfo() << qPrintable(audioConfig);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::updateSubtitleConfiguration()
{
  setSubtitleConfiguration();
  setOtherConfiguration();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::setSubtitleConfiguration()
{
  bool assScaleBorderAndShadow = SettingsComponent::Get().value(SETTINGS_SECTION_SUBTITLES, "ass_scale_border_and_shadow").toBool();
  m_mpv->setProperty( "sub-ass-style-overrides", assScaleBorderAndShadow ? "ScaledBorderAndShadow=yes" : "ScaledBorderAndShadow=no");

  QString assStyleOverride = SettingsComponent::Get().value(SETTINGS_SECTION_SUBTITLES, "ass_style_override").toString();
  if (!assStyleOverride.isEmpty())
  {
    m_mpv->setProperty( "sub-ass-override", assStyleOverride);
  }

  QVariant size = SettingsComponent::Get().value(SETTINGS_SECTION_SUBTITLES, "size");
  if (size != -1)
  {
    m_mpv->setProperty( "sub-scale", size.toInt() / 32.0);
  }

  QString font = SettingsComponent::Get().value(SETTINGS_SECTION_SUBTITLES, "font").toString();
  if (!font.isEmpty())
  {
    m_mpv->setProperty( "sub-font", font);
  }

  QString color = SettingsComponent::Get().value(SETTINGS_SECTION_SUBTITLES, "color").toString();
  if (!color.isEmpty())
  {
    m_mpv->setProperty( "sub-color", color);
  }

  QString borderColor = SettingsComponent::Get().value(SETTINGS_SECTION_SUBTITLES, "border_color").toString();
  if (!borderColor.isEmpty())
  {
    m_mpv->setProperty( "sub-border-color", borderColor);
  }

  QVariant borderSize = SettingsComponent::Get().value(SETTINGS_SECTION_SUBTITLES, "border_size");
  if (borderSize != -1)
  {
    m_mpv->setProperty( "sub-border-size", borderSize.toInt());
  }

  QString backgroundColor = SettingsComponent::Get().value(SETTINGS_SECTION_SUBTITLES, "background_color").toString();
  QString backgroundTransparency = SettingsComponent::Get().value(SETTINGS_SECTION_SUBTITLES, "background_transparency").toString();
  if (!backgroundColor.isEmpty() && !backgroundTransparency.isEmpty())
  {
    // Color is #RRGGBB or #AARRGGBB, insert Alpha after # (at position 1)
    backgroundColor.insert(1, backgroundTransparency);
    m_mpv->setProperty( "sub-back-color", backgroundColor);
  }

  QVariant subposString = SettingsComponent::Get().value(SETTINGS_SECTION_SUBTITLES, "placement");
  auto subpos = subposString.toString().split(",");
  if (subpos.length() == 2)
  {
    m_mpv->setProperty( "sub-align-x", subpos[0]);
    m_mpv->setProperty( "sub-pos", subpos[1] == "bottom" ? 100 : 10);
  }
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::updateVideoAspectSettings()
{
  QVariant mode = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "aspect").toString();
  bool disableScaling = false;
  bool keepAspect = true;
  QString forceAspect = "no";
  double panScan = 0.0;
  if (mode == "custom")
  {
    // in particular, do not restore anything - the intention is not to touch the user's mpv.conf settings, or whatever
    return;
  }
  else if (mode == "zoom")
  {
    panScan = 1.0;
  }
  else if (mode == "crop_letterbox")
  {
    // Detect baked-in letterbox bars by comparing coded aspect to decoded aspect.
    // UHD remuxes are typically 16:9 (3840x2160) with 2.39:1 content inside.
    // Use lavfi cropdetect to remove the black bars, then panscan fills the screen.
    auto params = m_mpv->getProperty("video-params").toMap();
    int w = params["w"].toInt();
    int h = params["h"].toInt();
    if (w > 0 && h > 0)
    {
      double videoAspect = (double)w / (double)h;
      // If video is 16:9 (1.77) or narrower, apply panscan to crop letterbox bars
      if (videoAspect < 2.0)
        panScan = 1.0;
    }
    else
    {
      // Fallback: just apply panscan
      panScan = 1.0;
    }
  }
  else if (mode == "force_4_3")
  {
    forceAspect = "4:3";
  }
  else if (mode == "force_16_9")
  {
    forceAspect = "16:9";
  }
  else if (mode == "force_16_9_if_4_3")
  {
    auto params = m_mpv->getProperty( "video-dec-params").toMap();
    auto aspect = params["aspect"].toFloat();
    if (fabs(aspect - 4.0/3.0) < 0.1)
      forceAspect = "16:9";
  }
  else if (mode == "stretch")
  {
    keepAspect = false;
  }
  else if (mode == "noscaling")
  {
    disableScaling = true;
  }

  m_mpv->setProperty( "video-unscaled", disableScaling);
  m_mpv->setProperty( "video-aspect-override", forceAspect);
  m_mpv->setProperty( "keepaspect", keepAspect);
  m_mpv->setProperty( "panscan", panScan);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// ============================================================================
// UPDATE VIDEO CONFIGURATION
// ============================================================================
// Called when video settings change via the UI (connected to valuesUpdated signal).
//
// IMPORTANT: We only apply video configuration during active playback (m_inPlayback).
// This prevents the black screen / display mode switching issue that occurs when
// mpv properties are changed while the Windows compositor is managing the display.
//
// When HDR passthrough is enabled, changing mpv's colorspace properties can trigger
// Windows to switch display modes, causing the entire window to go black briefly.
// By deferring configuration changes until playback starts, we avoid this issue.
//
// Settings are applied:
//   1. At app startup via initializeMpv()
//   2. When a new file starts playing (MPV_EVENT_START_FILE)
//   3. During active playback when settings change
// ============================================================================
void PlayerComponent::updateVideoConfiguration()
{
  videoLog(QString("updateVideoConfiguration() called - m_inPlayback: %1").arg(m_inPlayback ? "true" : "false"));

  // Only apply full video configuration during active playback
  // This prevents UI freezes/black screens when changing settings in the menu
  if (m_inPlayback)
  {
    videoLog("Applying video configuration during playback");
    setVideoConfiguration();
    setOtherConfiguration();
  }
  else
  {
    videoLog("Deferring video configuration - no active playback");
  }
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::setVideoConfiguration()
{
  if (!m_mpv)
    return;

  // Log with playback state for debugging
  videoLog(QString("=== setVideoConfiguration() called === (m_inPlayback: %1)")
           .arg(m_inPlayback ? "true" : "false"));

  QVariant syncMode = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "sync_mode");
  m_mpv->setProperty( "video-sync", syncMode);

  QString hardwareDecodingMode = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "hardwareDecoding").toString();
  QString hwdecMode = "no";
  QString hwdecVTFormat = "no";
  if (hardwareDecodingMode == "enabled")
    hwdecMode = "auto";
  else if (hardwareDecodingMode == "osx_compat")
  {
    hwdecMode = "auto";
    hwdecVTFormat = "uyvy422";
  }
  else if (hardwareDecodingMode == "copy")
  {
    hwdecMode = "auto-copy";
  }
  m_mpv->setProperty( "hwdec", hwdecMode);
  m_mpv->setProperty( "hwdec-image-format", hwdecVTFormat);
  videoLog(QString("Hardware decoding: %1 (mode: %2)").arg(hardwareDecodingMode, hwdecMode));

  QVariant deinterlace = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "deinterlace");
  m_mpv->setProperty( "deinterlace", deinterlace.toBool() ? "yes" : "no");

#ifdef Q_OS_WIN
  // HDR passthrough configuration for Windows
  // IMPORTANT: Only set HDR properties during active playback!
  // Setting these at startup (when m_inPlayback is false) can cause
  // display mode switching issues and black screens in the UI.
  QVariant hdrPassthrough = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "hdr_passthrough");
  if (hdrPassthrough.toBool() && m_inPlayback)
  {
    // target-colorspace-hint tells Windows to enable HDR mode when playing HDR content
    m_mpv->setProperty("target-colorspace-hint", "yes");
    m_mpv->setProperty("target-prim", "auto");
    m_mpv->setProperty("target-trc", "auto");
    m_mpv->setProperty("hdr-compute-peak", "auto");
    videoLog("HDR passthrough: ENABLED (playback active)");
  }
  else if (hdrPassthrough.toBool())
  {
    videoLog("HDR passthrough: enabled but DEFERRED (not in playback)");
  }
  else
  {
    videoLog("HDR passthrough: disabled");
  }
#endif

  // Video upscaler - these work with libmpv
  QString upscaler = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "video_upscaler").toString();
  m_mpv->setProperty("scale", upscaler);
  m_mpv->setProperty("cscale", upscaler);  // Chroma upscaler
  videoLog(QString("Upscaler: %1 (scale + cscale)").arg(upscaler));

  // Video downscaler
  QString downscaler = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "video_downscaler").toString();
  m_mpv->setProperty("dscale", downscaler);
  videoLog(QString("Downscaler: %1").arg(downscaler));

  // Debanding (mpv built-in GPU filter)
  // Parameters: iterations (passes), threshold (sensitivity), range (search radius), grain (added grain to mask banding)
  // Higher threshold = more aggressive smoothing of banding/dithering
  // Higher range = searches wider area for banding patterns
  // Grain adds subtle noise to mask any remaining banding (counteracts the smoothing)
  QString debandLevel = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "video_deband").toString();
  // Handle legacy boolean values from old configs
  if (debandLevel == "true") debandLevel = "medium";
  else if (debandLevel == "false") debandLevel = "off";

  if (debandLevel != "off" && !debandLevel.isEmpty())
  {
    m_mpv->setProperty("deband", "yes");
    if (debandLevel == "light") {
      m_mpv->setProperty("deband-iterations", 2);
      m_mpv->setProperty("deband-threshold", 32);
      m_mpv->setProperty("deband-range", 16);
      m_mpv->setProperty("deband-grain", 16);
      videoLog("Debanding: LIGHT (iterations=2, threshold=32, range=16, grain=16)");
    } else if (debandLevel == "medium") {
      m_mpv->setProperty("deband-iterations", 4);
      m_mpv->setProperty("deband-threshold", 48);
      m_mpv->setProperty("deband-range", 16);
      m_mpv->setProperty("deband-grain", 24);
      videoLog("Debanding: MEDIUM (iterations=4, threshold=48, range=16, grain=24)");
    } else if (debandLevel == "strong") {
      m_mpv->setProperty("deband-iterations", 4);
      m_mpv->setProperty("deband-threshold", 64);
      m_mpv->setProperty("deband-range", 24);
      m_mpv->setProperty("deband-grain", 32);
      videoLog("Debanding: STRONG (iterations=4, threshold=64, range=24, grain=32)");
    } else if (debandLevel == "max") {
      m_mpv->setProperty("deband-iterations", 6);
      m_mpv->setProperty("deband-threshold", 96);
      m_mpv->setProperty("deband-range", 32);
      m_mpv->setProperty("deband-grain", 48);
      videoLog("Debanding: MAXIMUM (iterations=6, threshold=96, range=32, grain=48)");
    }
  }
  else
  {
    m_mpv->setProperty("deband", "no");
    videoLog("Debanding: disabled");
  }

  // Video sharpening (mpv built-in - works with libmpv)
  QString sharpening = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "video_sharpening").toString();
  double sharpenValue = 0.0;
  if (sharpening == "light")
    sharpenValue = 0.25;
  else if (sharpening == "medium")
    sharpenValue = 0.5;
  else if (sharpening == "strong")
    sharpenValue = 0.75;
  m_mpv->setProperty("sharpen", sharpenValue);
  videoLog(QString("Sharpening: %1 (value: %2)").arg(sharpening).arg(sharpenValue));

  // ============================================================================
  // FILM GRAIN REDUCTION FILTERS
  // ============================================================================
  // These filters run via FFmpeg's lavfi (libavfilter) which works with libmpv.
  // Unlike GLSL shaders (which require vo=gpu), lavfi filters process on CPU
  // before the video reaches the GPU renderer.
  //
  // Film grain is intentionally added by filmmakers but can look distracting
  // on large monitors viewed up close. Key insight: film grain varies
  // frame-to-frame, so TEMPORAL filtering is especially effective.
  //
  // Available filters:
  //   hqdn3d - High Quality DeNoise 3D
  //     - Parameters: luma_spatial:chroma_spatial:luma_temporal:chroma_temporal
  //     - Temporal params (3rd, 4th) are key for film grain - they detect
  //       frame-to-frame variations that real image detail doesn't have
  //     - Fast, low CPU usage
  //
  //   nlmeans - Non-Local Means
  //     - Parameters: s=strength, p=patch size, r=research window
  //     - Spatial analysis - finds similar patches and averages them
  //     - Higher quality but more CPU intensive
  //
  //   Combined approach (filmgrain modes):
  //     - First apply temporal filtering (hqdn3d with high temporal values)
  //     - Then apply spatial filtering (nlmeans) for remaining grain
  //     - This combo is very effective for cinema film grain
  //
  // Note: Filters are applied during playback only via mpv's "vf" property.
  // ============================================================================
  QString denoising = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "video_denoising").toString();
  QString vfFilter = "";

  // Temporal-only options (hqdn3d) - fast, good for film grain and digital noise
  // Format: luma_spatial:chroma_spatial:luma_temporal:chroma_temporal
  // Temporal params (3rd, 4th) detect frame-to-frame variations.
  // Spatial params (1st, 2nd) are kept low to avoid smudging detail.
  if (denoising == "temporal_light")
    vfFilter = "lavfi=[hqdn3d=1:1:4:4]";        // Light temporal
  else if (denoising == "temporal_medium")
    vfFilter = "lavfi=[hqdn3d=2:2:8:8]";        // Medium temporal
  else if (denoising == "temporal_heavy")
    vfFilter = "lavfi=[hqdn3d=3:3:12:12]";      // Heavy temporal

  // NLMeans spatial options - higher quality, more CPU
  else if (denoising == "nlmeans_light")
    vfFilter = "lavfi=[nlmeans=s=4:p=7:r=9]";
  else if (denoising == "nlmeans_medium")
    vfFilter = "lavfi=[nlmeans=s=8:p=7:r=12]";
  else if (denoising == "nlmeans_strong")
    vfFilter = "lavfi=[nlmeans=s=12:p=7:r=15]";

  // Temporal + sharpening combo: grain reduction without softening
  else if (denoising == "temporal_sharp")
    vfFilter = "lavfi=[hqdn3d=3:3:12:12,unsharp=5:5:0.5:5:5:0.0]"; // Heavy temporal + sharpen

  // Film grain combo: temporal first, then spatial
  else if (denoising == "filmgrain")
    vfFilter = "lavfi=[hqdn3d=1:1:6:6,nlmeans=s=6:p=7:r=11]";   // Balanced combo
  else if (denoising == "filmgrain_max")
    vfFilter = "lavfi=[hqdn3d=2:2:10:10,nlmeans=s=12:p=7:r=15]"; // Aggressive combo

  // GPU post-processing pipeline
  QString gpuPostprocess = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "gpu_postprocess").toString();
  QStringList gpuShaders;

  if (gpuPostprocess == "denoise")
    gpuShaders = {"denoise"};
  else if (gpuPostprocess == "sharpen")
    gpuShaders = {"sharpen"};
  else if (gpuPostprocess == "denoise_sharpen")
    gpuShaders = {"denoise", "sharpen"};
  else if (gpuPostprocess == "temporal")
    gpuShaders = {"temporal"};
  else if (gpuPostprocess == "temporal_sharpen")
    gpuShaders = {"temporal", "sharpen"};
  else if (gpuPostprocess == "full")
    gpuShaders = {"temporal", "denoise", "sharpen"};

  if (m_videoItem) {
    m_videoItem->setPostProcessShaders(gpuShaders);
    videoLog(QString("GPU post-processing: %1 | Shaders: %2")
             .arg(gpuPostprocess, gpuShaders.isEmpty() ? "none" : gpuShaders.join(", ")));
  }

  // When GPU shaders are active for denoising, skip CPU lavfi filters (redundant)
  if (!gpuShaders.isEmpty() && (gpuShaders.contains("denoise") || gpuShaders.contains("temporal"))) {
    vfFilter = "";
    videoLog("CPU denoising skipped (GPU post-processing active)");
  }

  m_mpv->setProperty("vf", vfFilter);
  videoLog(QString("Denoising: %1 | Filter: %2").arg(denoising, vfFilter.isEmpty() ? "none" : vfFilter));

#ifndef TARGET_RPI
  double displayFps = DisplayComponent::Get().currentRefreshRate();
  m_mpv->setProperty( "display-fps-override", displayFps);
#endif

  setAudioDelay(m_playbackAudioDelay);

  QVariant cache = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "cache");
  m_mpv->setProperty( "demuxer-max-bytes", cache.toInt() * 1024 * 1024);

  updateVideoAspectSettings();
  setOtherConfiguration();
}


///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::setOtherConfiguration()
{
  if (!m_mpv) return;

  QString otherConfiguration = SettingsComponent::Get().value(SETTINGS_SECTION_OTHER, "other_conf").toString();
  qDebug() << "Parsing other configuration: "+otherConfiguration;
  QStringList configurationList = otherConfiguration.split(QRegularExpression("[\r\n]"), Qt::SkipEmptyParts);

  for(const QString& configuration : configurationList)
  {
    qsizetype splitIndex = configuration.indexOf("=");
    qsizetype configurationLength = configuration.length();
    if (splitIndex > 0 && splitIndex < configurationLength - 1)
    {
      QString configurationKey = configuration.left(splitIndex).remove(QRegularExpression("^([\"]+)")).remove(QRegularExpression("([\"]+)$"));
      QString configurationValue = configuration.right(configurationLength - splitIndex - 1).remove(QRegularExpression("^([\"]+)")).remove(QRegularExpression("([\"]+)$"));
      m_mpv->setProperty( configurationKey, configurationValue);
    }
  }
}

// ============================================================================
// UPDATE CONFIGURATION (ALL SECTIONS)
// ============================================================================
// Called when the "Other" settings section changes (Manual MPV Configuration).
// This function updates all configuration sections, but video configuration
// is only applied during active playback to prevent display mode issues.
// ============================================================================
void PlayerComponent::updateConfiguration()
{
  videoLog(QString("updateConfiguration() called - m_inPlayback: %1").arg(m_inPlayback ? "true" : "false"));

  // Audio and subtitle configuration can be applied anytime
  setAudioConfiguration();
  setSubtitleConfiguration();
  setOtherConfiguration();

  // Video configuration only during playback (see updateVideoConfiguration for details)
  if (m_inPlayback)
  {
    videoLog("Applying video configuration in updateConfiguration()");
    setVideoConfiguration();
  }
  else
  {
    videoLog("Skipping video configuration in updateConfiguration() - no active playback");
  }
}

/////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::userCommand(QString command)
{
  QByteArray cmdUtf8 = command.toUtf8();
  mpv_command_string(m_mpv->mpv(), cmdUtf8.data());
}

/////////////////////////////////////////////////////////////////////////////////////////
static QString get_mpv_osd(mpv_handle *ctx, const QString& property)
{
  char *s = mpv_get_property_osd_string(ctx, property.toUtf8().data());
  if (!s)
    return "-";
  QString r = QString::fromUtf8(s);
  mpv_free(s);
  if (r.size() > 400)
    r = r.mid(0, 400) + "...";
  Log::CensorAuthTokens(r);
  return r;
}

#define MPV_PROPERTY(p) get_mpv_osd(m_mpv->mpv(), p)
#define MPV_PROPERTY_BOOL(p) (m_mpv->getProperty(p).toBool())

/////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::appendAudioFormat(QTextStream& info, const QString& property) const
{
  // Guess if it's a passthrough format. Don't show the channel layout in this
  // case, because it's confusing.
  QString audioFormat = MPV_PROPERTY(property + "/format");
  if (audioFormat.startsWith("spdif-"))
  {
    info << "passthrough (" << audioFormat.mid(6) << ")";
  }
  else
  {
    QString hr = MPV_PROPERTY(property + "/hr-channels");
    QString full = MPV_PROPERTY(property + "/channels");
    info << hr;
    if (hr != full)
      info << " (" << full << ")";
  }
}

/////////////////////////////////////////////////////////////////////////////////////////
QString PlayerComponent::videoInformation() const
{
  QString infoStr;
  QTextStream info(&infoStr);

  // check if video is playing
  if (m_mpv->getProperty( "idle-active").toBool())
    return "";

  info << "File:\n";
  info << "URL: " << MPV_PROPERTY("path") << "\n";
  info << "Container: " << MPV_PROPERTY("file-format") << "\n";
  info << "Native seeking: " << ((MPV_PROPERTY_BOOL("seekable") &&
                                  !MPV_PROPERTY_BOOL("partially-seekable"))
                                 ? "yes" : "no") << "\n";
  info << "\n";
  info << "Video:\n";
  info << "Codec: " << MPV_PROPERTY("video-codec") << "\n";
  info << "Size: " << MPV_PROPERTY("video-params/dw") << "x"
                   << MPV_PROPERTY("video-params/dh") << "\n";
  info << "FPS (container): " << MPV_PROPERTY("container-fps") << "\n";
  info << "FPS (filters): " << MPV_PROPERTY("estimated-vf-fps") << "\n";
  info << "Aspect: " << MPV_PROPERTY("video-params/aspect") << "\n";
  info << "Bitrate: " << MPV_PROPERTY("video-bitrate") << "\n";
  double displayFps = DisplayComponent::Get().currentRefreshRate();
  info << "Display FPS: " << MPV_PROPERTY("override-display-fps")
                          << " (" << displayFps << ")" << "\n";
  info << "Hardware Decoding: " << MPV_PROPERTY("hwdec-current")
                                << " (" << MPV_PROPERTY("hwdec-interop") << ")\n";
  info << "\n";
  info << "HDR/Color:\n";
  info << "Primaries: " << MPV_PROPERTY("video-params/primaries")
                        << " -> " << MPV_PROPERTY("video-out-params/primaries") << "\n";
  info << "Transfer: " << MPV_PROPERTY("video-params/gamma")
                       << " -> " << MPV_PROPERTY("video-out-params/gamma") << "\n";
  info << "Color Matrix: " << MPV_PROPERTY("video-params/colormatrix") << "\n";
  info << "Color Range: " << MPV_PROPERTY("video-params/colorlevels") << "\n";
  QString sigPeak = MPV_PROPERTY("video-params/sig-peak");
  if (!sigPeak.isEmpty() && sigPeak != "-")
    info << "Signal Peak: " << sigPeak << " (HDR)\n";
  QString hdrHint = MPV_PROPERTY("target-colorspace-hint");
  info << "HDR Passthrough: " << (hdrHint == "yes" ? "enabled" : "disabled") << "\n";
  info << "Target Primaries: " << MPV_PROPERTY("target-prim") << "\n";
  info << "Target Transfer: " << MPV_PROPERTY("target-trc") << "\n";
  info << "\n";
  info << "Renderer:\n";
  info << "Video Output: " << MPV_PROPERTY("current-vo") << "\n";
  info << "GPU API: " << MPV_PROPERTY("gpu-api") << "\n";
  info << "GPU Context: " << MPV_PROPERTY("gpu-context") << "\n";
  info << "OpenGL Version: " << MPV_PROPERTY("opengl-version") << "\n";
  info << "\n";
  info << "Audio:\n";
  info << "Codec: " << MPV_PROPERTY("audio-codec") << "\n";
  info << "Bitrate: " << MPV_PROPERTY("audio-bitrate") << "\n";
  info << "Channels: ";
  appendAudioFormat(info, "audio-params");
  info << " -> ";
  appendAudioFormat(info, "audio-out-params");
  info << "\n";
  info << "Output driver: " << MPV_PROPERTY("current-ao") << "\n";
  info << "\n";
  info << "Performance:\n";
  info << "A/V: " << MPV_PROPERTY("avsync") << "\n";
  info << "Dropped frames: " << MPV_PROPERTY("vo-drop-frame-count") << "\n";
  bool dispSync = MPV_PROPERTY_BOOL("display-sync-active");
  info << "Display Sync: ";
  if (!dispSync)
  {
     info << "no\n";
  }
  else
  {
    info << "yes (ratio " << MPV_PROPERTY("vsync-ratio") << ")\n";
    info << "Mistimed frames: " << MPV_PROPERTY("mistimed-frame-count")
                                << "/" << MPV_PROPERTY("vo-delayed-frame-count") << "\n";
    info << "Measured FPS: " << MPV_PROPERTY("estimated-display-fps")
                             << " (" << MPV_PROPERTY("vsync-jitter") << ")\n";
    info << "V. speed corr.: " << MPV_PROPERTY("video-speed-correction") << "\n";
    info << "A. speed corr.: " << MPV_PROPERTY("audio-speed-correction") << "\n";
  }
  info << "\n";
  info << "Cache:\n";
  info << "Seconds: " << MPV_PROPERTY("demuxer-cache-duration") << "\n";
  info << "Extra readahead: " << MPV_PROPERTY("cache-used") << "\n";
  info << "Buffering: " << MPV_PROPERTY("cache-buffering-state") << "\n";
  info << "Speed: " << MPV_PROPERTY("cache-speed") << "\n";
  info << "\n";
  info << "Misc:\n";
  info << "Time: " << MPV_PROPERTY("playback-time") << " / "
                   << MPV_PROPERTY("duration")
                   << " (" << MPV_PROPERTY("percent-pos") << "%)\n";
  info << "State: " << (MPV_PROPERTY_BOOL("pause") ? "paused " : "")
                    << (MPV_PROPERTY_BOOL("paused-for-cache") ? "buffering " : "")
                    << (MPV_PROPERTY_BOOL("core-idle") ? "waiting " : "playing ")
                    << (MPV_PROPERTY_BOOL("seeking") ? "seeking " : "")
                    << "\n";

  info.flush();
  return infoStr;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
bool PlayerComponent::isVideoPlaying() const
{
  if (!m_mpv)
    return false;

  // Check if mpv is idle (no video loaded)
  if (m_mpv->getProperty("idle-active").toBool())
    return false;

  // Check if there's an active video track
  QString videoCodec = m_mpv->getProperty("video-codec").toString();
  return !videoCodec.isEmpty();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
bool PlayerComponent::isHdrActive() const
{
  if (!m_mpv)
    return false;

  // Check if HDR passthrough is enabled
  QString hdrHint = m_mpv->getProperty("target-colorspace-hint").toString();
  if (hdrHint != "yes")
    return false;

  // Check if output transfer function is HDR (PQ or HLG)
  QString outputGamma = m_mpv->getProperty("video-out-params/gamma").toString();
  return (outputGamma == "pq" || outputGamma == "hlg");
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::toggleMpvStatsOverlay()
{
  if (!m_mpv)
    return;

  m_mpvStatsOverlayActive = !m_mpvStatsOverlayActive;

  if (m_mpvStatsOverlayActive)
  {
    // Enable OSD and configure appearance - small, bottom left, bright green
    m_mpv->setProperty("osd-level", 1);
    m_mpv->setProperty("osd-font-size", 14);
    m_mpv->setProperty("osd-color", "#00FF00");  // Bright green
    m_mpv->setProperty("osd-border-color", "#000000");
    m_mpv->setProperty("osd-border-size", 1);
    m_mpv->setProperty("osd-margin-x", 10);
    m_mpv->setProperty("osd-margin-y", 10);
    m_mpv->setProperty("osd-align-x", "left");
    m_mpv->setProperty("osd-align-y", "bottom");

    // Initial refresh and start timer
    refreshMpvStatsOverlay();
    m_mpvStatsTimer->start();

    qInfo() << "mpv stats overlay enabled";
  }
  else
  {
    // Stop timer and disable OSD
    m_mpvStatsTimer->stop();
    m_mpv->command(QVariantList() << "show-text" << "" << "1");
    m_mpv->setProperty("osd-level", 0);

    qInfo() << "mpv stats overlay disabled";
  }
}

///////////////////////////////////////////////////////////////////////////////////////////////////
bool PlayerComponent::isMpvStatsOverlayActive() const
{
  return m_mpvStatsOverlayActive;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::refreshMpvStatsOverlay()
{
  if (!m_mpv || !m_mpvStatsOverlayActive)
    return;

  // Build the OSD text from actual property values
  QString gamma = m_mpv->getProperty("video-out-params/gamma").toString();
  QString primaries = m_mpv->getProperty("video-out-params/primaries").toString();
  QString inGamma = m_mpv->getProperty("video-params/gamma").toString();
  QString width = m_mpv->getProperty("video-params/w").toString();
  QString height = m_mpv->getProperty("video-params/h").toString();
  double fpsVal = m_mpv->getProperty("container-fps").toDouble();
  QString hwdec = m_mpv->getProperty("hwdec-current").toString();
  int drops = m_mpv->getProperty("vo-drop-frame-count").toInt();
  double cacheSpeedVal = m_mpv->getProperty("cache-speed").toDouble();
  double cacheDurationVal = m_mpv->getProperty("demuxer-cache-duration").toDouble();
  double avsyncVal = m_mpv->getProperty("avsync").toDouble();
  double positionVal = m_mpv->getProperty("playback-time").toDouble();

  // Determine HDR status
  // - inGamma: what the source content is (video-params/gamma)
  // - gamma: what mpv is outputting (video-out-params/gamma)
  // - displayHdrEnabled: Windows compositor HDR mode (DXGI)
  // - isFullScreen: whether we're in fullscreen mode
  //
  // Key insight: When in exclusive fullscreen with HDR passthrough,
  // mpv bypasses the Windows compositor entirely. DXGI will report SDR
  // because the compositor isn't in control - but mpv is sending HDR
  // directly to the display. This is actually the BEST case for HDR.

  bool windowsHdrMode = DisplayComponent::Get().isDisplayHdrEnabled();
  bool isFullScreen = WindowManager::Get().isFullScreen();
  bool contentIsHdr = (inGamma == "pq" || inGamma == "hlg");
  bool outputIsHdr = (gamma == "pq" || gamma == "hlg");

  QString hdrStatus;
  if (outputIsHdr && isFullScreen && !windowsHdrMode)
  {
    // Best case: exclusive fullscreen HDR passthrough
    // mpv has direct control, bypassing compositor
    hdrStatus = "HDR PASSTHROUGH";
  }
  else if (outputIsHdr && windowsHdrMode)
  {
    // HDR through Windows compositor
    hdrStatus = "HDR (compositor)";
  }
  else if (contentIsHdr && !outputIsHdr)
  {
    // HDR content being tone-mapped to SDR
    hdrStatus = "Tone-mapping to SDR";
  }
  else if (!contentIsHdr && windowsHdrMode)
  {
    // SDR content with Windows HDR mode on
    hdrStatus = "SDR (display HDR)";
  }
  else
  {
    hdrStatus = "SDR";
  }

  // Format cache speed to human readable
  QString speedStr;
  if (cacheSpeedVal > 1024*1024)
    speedStr = QString::number(cacheSpeedVal / (1024*1024), 'f', 1) + " MB/s";
  else if (cacheSpeedVal > 1024)
    speedStr = QString::number(cacheSpeedVal / 1024, 'f', 0) + " KB/s";
  else
    speedStr = QString::number(cacheSpeedVal, 'f', 0) + " B/s";

  // Format position as mm:ss
  int posMinutes = static_cast<int>(positionVal) / 60;
  int posSeconds = static_cast<int>(positionVal) % 60;

  // Get scaler and filter info
  QString upscaler = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "video_upscaler").toString();
  QString downscaler = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "video_downscaler").toString();
  bool deband = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "video_deband").toBool();
  QString sharpening = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "video_sharpening").toString();
  QString denoising = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "video_denoising").toString();

  QString gpuPostprocess = SettingsComponent::Get().value(SETTINGS_SECTION_VIDEO, "gpu_postprocess").toString();

  // Build filters string
  QStringList activeFilters;
  if (deband) activeFilters << "deband";
  if (sharpening != "off" && !sharpening.isEmpty()) activeFilters << QString("sharpen:%1").arg(sharpening);
  if (denoising != "off" && !denoising.isEmpty()) activeFilters << QString("denoise:%1").arg(denoising);
  if (gpuPostprocess != "off" && !gpuPostprocess.isEmpty()) activeFilters << QString("gpu:%1").arg(gpuPostprocess);
  QString filtersStr = activeFilters.isEmpty() ? "none" : activeFilters.join(", ");

  // Each stat on its own line with reduced precision
  QStringList lines;
  lines << QString("Status: %1").arg(hdrStatus);
  lines << QString("Transfer: %1 -> %2").arg(inGamma, gamma);
  lines << QString("Primaries: %1").arg(primaries);
  lines << QString("Resolution: %1x%2 @ %3 fps").arg(width, height, QString::number(fpsVal, 'f', 2));
  lines << QString("HW Decode: %1").arg(hwdec.isEmpty() ? "no" : hwdec);
  lines << QString("Scale: %1 | %2").arg(upscaler, downscaler);
  lines << QString("Filters: %1").arg(filtersStr);
  lines << QString("Cache: %1s | %2").arg(QString::number(cacheDurationVal, 'f', 0), speedStr);
  lines << QString("A/V Sync: %1ms | Drops: %2").arg(QString::number(avsyncVal * 1000, 'f', 0), QString::number(drops));
  lines << QString("Position: %1:%2").arg(posMinutes, 2, 10, QChar('0')).arg(posSeconds, 2, 10, QChar('0'));

  QString osdText = lines.join("\n");

  // show-text with duration slightly longer than refresh interval
  m_mpv->command(QVariantList() << "show-text" << osdText << "1500");
}

/////////////////////////////////////////////////////////////////////////////////////////
void PlayerComponent::setWebPlaylist(const QVariantList& playlist, const QString& currentItemId)
{
  m_webPlaylist = playlist;
  m_currentWebPlaylistItemId = currentItemId;
  emit webPlaylistChanged(playlist, currentItemId);
}

/////////////////////////////////////////////////////////////////////////////////////////
QVariantList PlayerComponent::getWebPlaylist() const
{
  return m_webPlaylist;
}

/////////////////////////////////////////////////////////////////////////////////////////
QString PlayerComponent::getCurrentWebPlaylistItemId() const
{
  return m_currentWebPlaylistItemId;
}
