/* Temporal Denoise Shader
 *
 * Blends the current frame with the previous frame to eliminate temporal noise
 * (film grain, encoder dithering). Grain varies randomly frame-to-frame while
 * real detail stays consistent, so averaging over time removes noise.
 *
 * Features:
 * - Per-pixel luminance difference check (only blend where change is small)
 * - Adaptive threshold: darker areas get more aggressive blending since
 *   grain/dithering is most visible in shadows
 * - Motion detection: large changes pass through unchanged (scene cuts, motion)
 * - First frame passthrough when no previous frame is available
 *
 * Uniforms:
 *   uTexture   - Current frame (texture unit 0)
 *   uPrevFrame - Previous frame (texture unit 1)
 *   uTexelSize - 1.0 / textureSize
 *   uHasPrevFrame - 1.0 if previous frame is available, 0.0 otherwise
 */

#version 330 core

in vec2 vTexCoord;
out vec4 fragColor;

uniform sampler2D uTexture;
uniform sampler2D uPrevFrame;
uniform vec2 uTexelSize;
uniform float uHasPrevFrame;

// BT.709 luminance weights
#define LUMA(c) dot((c), vec3(0.2126, 0.7152, 0.0722))

// Base threshold for determining if a pixel changed due to noise vs motion.
// Pixels differing by less than this (in luminance) are blended.
#define THRESHOLD_BASE 0.04

// How much stronger blending is in dark areas (grain is most visible in shadows).
// At luma=0: threshold = BASE * (1 + DARK_BOOST)
// At luma=1: threshold = BASE
#define DARK_BOOST 1.5

// Blend factor: how much of the previous frame to keep.
// 0.0 = current frame only, 1.0 = previous frame only.
// 0.3 is a good balance: reduces noise by ~30% per frame, accumulates over time.
#define BLEND_STRENGTH 0.3

// Spatial consistency check radius (in pixels).
// Checks neighbors to avoid blending isolated motion pixels with static background.
#define CHECK_RADIUS 1

void main()
{
    vec4 current = texture(uTexture, vTexCoord);

    // If no previous frame, pass through
    if (uHasPrevFrame < 0.5) {
        fragColor = current;
        return;
    }

    vec4 previous = texture(uPrevFrame, vTexCoord);

    float curLuma = LUMA(current.rgb);
    float prevLuma = LUMA(previous.rgb);
    float lumaDiff = abs(curLuma - prevLuma);

    // Adaptive threshold: more aggressive in dark areas
    float threshold = THRESHOLD_BASE * (1.0 + DARK_BOOST * (1.0 - curLuma));

    // Smooth blend factor based on how close the pixels are
    // When lumaDiff < threshold: blend is strong (close to BLEND_STRENGTH)
    // When lumaDiff > threshold: blend falls to 0 (motion detected)
    float t = smoothstep(threshold, threshold * 2.0, lumaDiff);
    float blend = BLEND_STRENGTH * (1.0 - t);

    // Spatial consistency: check if neighbors also changed similarly.
    // If this pixel changed but neighbors didn't, it's likely noise.
    // If all pixels changed, it's likely motion - reduce blending.
    float neighborMotion = 0.0;
    float neighborCount = 0.0;
    for (int y = -CHECK_RADIUS; y <= CHECK_RADIUS; y++) {
        for (int x = -CHECK_RADIUS; x <= CHECK_RADIUS; x++) {
            if (x == 0 && y == 0) continue;
            vec2 offset = vec2(float(x), float(y)) * uTexelSize;
            float nCur = LUMA(texture(uTexture, vTexCoord + offset).rgb);
            float nPrev = LUMA(texture(uPrevFrame, vTexCoord + offset).rgb);
            float nDiff = abs(nCur - nPrev);
            neighborMotion += step(threshold, nDiff);
            neighborCount += 1.0;
        }
    }

    // If most neighbors also show motion, this is real motion - reduce blending
    float motionRatio = neighborMotion / neighborCount;
    blend *= (1.0 - motionRatio * 0.7);

    // Blend current with previous
    fragColor = vec4(mix(current.rgb, previous.rgb, blend), current.a);
}
