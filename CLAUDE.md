# Jellyfin Desktop

Cross-platform desktop client for Jellyfin media server, built with Qt 6 + QML + mpv.

## Build System

- **CMake + Ninja** build system
- Qt 6.10.1, mpv (libmpv), SDL2
- Submodule: `external/mpvqt` (MpvQt - Qt bindings for mpv)

### macOS Dev Workflow

```bash
dev/macos/setup.sh   # Install dependencies (Qt, mpv, cmake, ninja via aqt/brew)
dev/macos/build.sh   # Build (output: build/src/Jellyfin Desktop.app)
dev/macos/run.sh     # Run dev build (sets DYLD_FRAMEWORK_PATH, QT_PLUGIN_PATH, QML_IMPORT_PATH)
dev/macos/bundle.sh  # Bundle Qt frameworks + create DMG for distribution
```

**Important:** Dev builds MUST be launched via `run.sh` — copying the .app to /Applications without bundling causes a qFatal crash (missing Qt platform plugins). Use `bundle.sh` to create a standalone installable DMG.

## Architecture

- `src/main.cpp` — Entry point, QApplication setup, settings init
- `src/player/` — mpv integration (PlayerComponent, MpvVideoItem, OpenGLDetect)
- `src/settings/` — Settings management (SettingsComponent, SettingsSection)
- `src/display/` — Display detection and management
- `src/utils/osx/` — macOS-specific utilities (OSXUtils)
- `native/nativeshell.js` — Client capabilities, codec profiles, server communication
- `resources/settings/settings_description.json` — UI settings definitions

### Key Patterns

- **Settings before QApplication:** Use `SettingsComponent::readPreinitValue()` for settings needed before QApplication init (e.g., OpenGLDetect). Normal runtime settings use `SettingsComponent::Get().value()`.
- **Config file:** `~/Library/Application Support/Jellyfin Desktop/profiles/<id>/jellyfin-desktop.conf` (JSON)
- **Logs:** `~/Library/Logs/Jellyfin Desktop/profiles/<id>/Jellyfin Desktop.log`
- **mpv integration:** MpvVideoItem sets `vo=libmpv` for Qt embedding. PlayerComponent::initializeMpv() configures mpv properties.
- **Codec profiles:** `native/nativeshell.js` builds DeviceProfile with force_transcode_* settings

### mpvqt Submodule

Changes to `external/mpvqt` are committed in detached HEAD within the submodule. The parent repo references the specific commit. If modifying mpvqt, commit inside the submodule first, then commit the parent repo's submodule reference.

## Platform Notes

### macOS
- CMake config: `CMakeModules/AppleConfiguration.cmake` (frameworks: Cocoa, IOKit, QuartzCore, etc.)
- Deprecation pragmas needed for NSOpenGLView APIs (Qt 6 still uses them internally)
- Qt 6 on macOS uses QNSView (layer-backed NSView with CALayer), not NSOpenGLView

### Windows
- Uses `gpu-api=opengl` with desktop OpenGL
- See `src/player/MpvVideoItem.cpp` for Windows-specific mpv config
