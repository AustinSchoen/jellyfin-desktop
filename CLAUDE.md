# Jellyfin Desktop - Development Notes

## Project Overview

Jellyfin Desktop is a Qt-based desktop client for Jellyfin media server, using mpv for video playback via the libmpv render API. The player integrates mpv into Qt's scene graph using `QQuickFramebufferObject`.

### Key Architecture Points

- **Video Output**: Uses `vo=libmpv` (not `vo=gpu` or `vo=gpu-next`)
- **Render API**: mpv renders to a Qt-managed OpenGL framebuffer
- **Implication**: GLSL user shaders (`glsl-shaders` property) do NOT work with this setup - they require mpv's internal GPU pipeline which doesn't exist with libmpv

### Important Files

| File | Purpose |
|------|---------|
| `src/player/PlayerComponent.cpp` | Main player logic, mpv configuration, video filters |
| `src/player/PlayerComponent.h` | Player component header |
| `src/player/MpvVideoItem.cpp` | Qt Quick item that hosts mpv rendering |
| `external/mpvqt/src/mpvrenderer.cpp` | FBO creation and mpv render calls |
| `resources/settings/settings_description.json` | UI settings definitions |
| `src/settings/SettingsSection.cpp` | Settings change signal handling |

### Settings Location

User settings are stored in:
```
C:\Users\<user>\AppData\Local\Jellyfin Desktop\profiles\<profile-id>\jellyfin-desktop.conf
```

### Debug Log

Custom video processing log (cleared on each app start):
```
C:\Users\<user>\AppData\Roaming\Jellyfin Desktop\video_processing.log
```

---

## Progress Made Today (2026-01-11)

### 1. HDR Passthrough Support

**Status**: Working in fullscreen mode

- Added `target-colorspace-hint` property to signal Windows to enable HDR
- HDR properties are now only applied during active playback (not at startup) to prevent display mode switching issues
- OSD stats overlay shows HDR status

**Key code** (`PlayerComponent.cpp:1535-1558`):
```cpp
if (hdrPassthrough.toBool() && m_inPlayback)
{
    m_mpv->setProperty("target-colorspace-hint", "yes");
    // ... other HDR properties
}
```

### 2. Film Grain Reduction Filters

**Status**: Working via CPU-based lavfi filters

Since GLSL shaders don't work with `vo=libmpv`, we implemented denoising via FFmpeg's lavfi filters which process on CPU before GPU rendering.

**Key insight**: Film grain varies frame-to-frame, so **temporal filtering** is especially effective.

**Available filter presets** (`PlayerComponent.cpp:1593-1652`):

| Setting | Filter | Description |
|---------|--------|-------------|
| `temporal_light` | `hqdn3d=1:1:4:4` | Light temporal, fast |
| `temporal_medium` | `hqdn3d=2:2:8:8` | Medium temporal |
| `temporal_heavy` | `hqdn3d=3:3:12:12` | Heavy temporal |
| `nlmeans_light` | `nlmeans=s=4:p=7:r=9` | Light spatial |
| `nlmeans_medium` | `nlmeans=s=8:p=7:r=12` | Medium spatial |
| `nlmeans_strong` | `nlmeans=s=12:p=7:r=15` | Strong spatial |
| `filmgrain` | `hqdn3d=1:1:6:6,nlmeans=s=6:p=7:r=11` | Balanced combo |
| `filmgrain_max` | `hqdn3d=2:2:10:10,nlmeans=s=12:p=7:r=15` | Aggressive combo |

**hqdn3d parameters**: `luma_spatial:chroma_spatial:luma_temporal:chroma_temporal`
**nlmeans parameters**: `s=strength:p=patch_size:r=research_window`

### 3. Video Scalers (Built-in mpv)

**Status**: Working

Replaced non-functional GLSL shader upscalers with mpv's built-in scalers:

- **Upscalers** (`scale`, `cscale`): bilinear, spline36, lanczos, ewa_lanczos, ewa_lanczossharp
- **Downscalers** (`dscale`): bilinear, mitchell, catmull_rom, lanczos
- **Debanding**: mpv's built-in `deband` with tuned parameters
- **Sharpening**: mpv's built-in `sharpen` property

### 4. Dedicated Logging System

**Status**: Working

Added `videoLog()` function that writes to a dedicated log file for tracking video processing changes without sifting through the main app log.

### 5. Settings Update Guards

**Status**: Partially working - black screen issue persists

Added guards to prevent video configuration from being applied when not in playback:

- `updateVideoConfiguration()` checks `m_inPlayback` before applying
- `updateConfiguration()` also checks `m_inPlayback` for video settings
- `initializeMpv()` has a static guard to prevent multiple initializations
- HDR properties only set when `m_inPlayback` is true

---

## Known Issues

### 1. Settings Black Screen (CRITICAL)

**Symptom**: Clicking dropdowns on the video settings page causes the entire window to go black for several seconds, making it impossible to change settings.

**Observations**:
- Happens on ALL dropdowns on the video settings page
- Looks like HDR/SDR mode switching
- Started after implementing shader/filter work
- Happens even when no video is playing
- The guards we added reduced frequency but didn't eliminate the issue

**Suspected causes**:
1. Qt dropdown overlay rendering conflicting with mpv's OpenGL context
2. Something in the settings UI triggering display mode changes
3. The mpv render context affecting Qt's compositor

**Workaround**: Edit `jellyfin-desktop.conf` directly to change settings.

### 2. GLSL Shaders Don't Work

**Root cause**: `vo=libmpv` uses Qt's OpenGL context, not mpv's internal GPU pipeline. GLSL user shaders require `vo=gpu` or `vo=gpu-next`.

**Solution implemented**: Use lavfi CPU filters instead.

**Future solution**: Implement custom Qt OpenGL post-processing shaders (see TODOs).

---

## TODOs for Tomorrow

### Priority 1: Fix Settings Black Screen Issue

The settings UI is unusable. Need to investigate:

1. **Check if it's Qt overlay related**:
   - Does the issue happen with other Qt overlay elements (tooltips, menus)?
   - Try disabling the mpv video item when settings are open

2. **Check if it's OpenGL context related**:
   - The mpv render context might be interfering with Qt's compositor
   - Consider pausing mpv rendering when settings UI is active

3. **Check if it's specific to dropdown widgets**:
   - The dropdown popup might trigger a re-render that causes issues
   - Try using a different widget type (radio buttons, slider)

4. **Potential fixes to try**:
   - Disconnect mpv render callback when settings are open
   - Use a separate window/dialog for video settings
   - Implement a text-based configuration interface

### Priority 2: Custom Qt OpenGL Post-Processing

Since GLSL shaders don't work with libmpv, implement our own post-processing pipeline in Qt:

1. **Architecture**:
   - mpv renders to FBO (current behavior)
   - Add second pass: apply custom shaders to the FBO texture
   - Render final result to screen

2. **Shaders to implement**:
   - **Smart upscaling**: FSRCNNX, RAVU, or similar neural network upscalers
   - **Film grain reduction**: More sophisticated than nlmeans
   - **Adaptive sharpening**: CAS (Contrast Adaptive Sharpening)
   - **HDR tone mapping**: For SDR displays

3. **Implementation approach**:
   - Modify `MpvRenderer::render()` to add post-processing pass
   - Create shader management system
   - Add UI controls for shader parameters

4. **Research needed**:
   - Look into existing Qt OpenGL shader examples
   - Find optimized GLSL implementations of upscaling algorithms
   - Consider using compute shaders for better performance

### Priority 3: Smart Video Pipeline

Investigate "smart" models for video enhancement:

1. **Machine learning upscalers**:
   - Real-ESRGAN (may be too slow for real-time)
   - Anime4K (designed for real-time)
   - FSR (AMD FidelityFX)

2. **Content-aware processing**:
   - Detect film grain vs noise vs compression artifacts
   - Apply different filters based on content type
   - Adjust processing based on source resolution

3. **Performance considerations**:
   - GPU compute shaders vs CPU processing
   - Frame timing and latency
   - Quality vs performance tradeoffs

---

## Code Reference

### Adding a New Video Filter

1. Add option to `resources/settings/settings_description.json`:
```json
{
  "value": "video_denoising",
  "possible_values": [
    [ "new_option", "Display Name" ]
  ]
}
```

2. Add filter logic to `PlayerComponent::setVideoConfiguration()`:
```cpp
else if (denoising == "new_option")
    vfFilter = "lavfi=[filter=params]";
```

### Manual MPV Configuration

Users can add custom mpv options via the "Manual MPV Configuration" field in settings, or by editing `jellyfin-desktop.conf`:
```json
"other": {
    "other_conf": "vf=lavfi=[nlmeans=s=10:p=7:r=15]"
}
```

### Testing Filter Changes

1. Build the app
2. Start video playback
3. Press the stats overlay toggle (check `InputComponent` for keybinding)
4. Verify filter shows in "Filters:" line
5. Check `video_processing.log` for configuration details

---

## Build Commands

```bash
# From project root
.\dev\windows\build.bat
```

Executable output: `build\src\Jellyfin Desktop.exe`

---

## Contact

This document maintained for Claude Code AI assistant context.
Last updated: 2026-01-11
