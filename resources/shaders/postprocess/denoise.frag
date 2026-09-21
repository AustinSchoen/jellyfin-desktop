/* Edge-Aware Bilateral Denoise (Aggressive)
 *
 * Designed for removing film grain from 4K HDR cinema content viewed on
 * desktop monitors at close range. Film grain that's invisible at TV
 * viewing distance becomes distracting noise up close.
 *
 * Uses a bilateral filter with adaptive strength: dark areas get stronger
 * denoising since grain is most visible in shadows and dark scenes.
 * Edges are still preserved via luminance-based range weighting.
 */

#version 330 core

in vec2 vTexCoord;
out vec4 fragColor;

uniform sampler2D uTexture;
uniform vec2 uTexelSize; // 1.0 / textureSize

// Spatial sigma: controls blur radius falloff. Higher = wider effective blur.
#define SIGMA_SPATIAL 5.0

// Range sigma: controls edge sensitivity.
// Base value for bright areas - dark areas get this multiplied up.
#define SIGMA_RANGE_BASE 0.08

// How much stronger denoising is in dark areas (1.0 = no boost, 3.0 = 3x stronger in blacks)
#define DARK_BOOST 2.5

// Search radius in pixels. 6 gives a 13x13 kernel.
#define RADIUS 6

// Luminance weights (BT.709)
#define LUMA(c) dot((c), vec3(0.2126, 0.7152, 0.0722))

void main()
{
    vec3 center = texture(uTexture, vTexCoord).rgb;
    float centerLuma = LUMA(center);

    // Adaptive range sigma: stronger denoising in dark areas where grain is most visible
    // At luma=0 (black): sigma = BASE * (1 + DARK_BOOST) = very aggressive
    // At luma=1 (white): sigma = BASE = preserve detail in highlights
    float sigmaRange = SIGMA_RANGE_BASE * (1.0 + DARK_BOOST * (1.0 - centerLuma));

    vec3 sum = vec3(0.0);
    float totalWeight = 0.0;

    float invSpatial2 = -0.5 / (SIGMA_SPATIAL * SIGMA_SPATIAL);
    float invRange2 = -0.5 / (sigmaRange * sigmaRange);

    for (int y = -RADIUS; y <= RADIUS; y++) {
        for (int x = -RADIUS; x <= RADIUS; x++) {
            vec2 offset = vec2(float(x), float(y));
            vec3 s = texture(uTexture, vTexCoord + offset * uTexelSize).rgb;

            // Spatial weight: closer pixels contribute more
            float dist2 = dot(offset, offset);
            float spatialW = exp(dist2 * invSpatial2);

            // Range weight: similar colors contribute more
            float lumaD = LUMA(s) - centerLuma;
            float rangeW = exp(lumaD * lumaD * invRange2);

            float w = spatialW * rangeW;
            sum += s * w;
            totalWeight += w;
        }
    }

    fragColor = vec4(sum / totalWeight, texture(uTexture, vTexCoord).a);
}
