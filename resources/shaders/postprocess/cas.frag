/* Contrast Adaptive Sharpening (CAS)
 *
 * Based on AMD FidelityFX CAS algorithm.
 * Sharpens edges while preserving smooth areas.
 * Adapts strength based on local contrast - low contrast areas get more
 * sharpening, high contrast areas (edges) get less to avoid ringing.
 */

#version 330 core

in vec2 vTexCoord;
out vec4 fragColor;

uniform sampler2D uTexture;
uniform vec2 uTexelSize; // 1.0 / textureSize

// Sharpening strength: 0.0 = no sharpening, 1.0 = maximum
#define SHARPNESS 0.4

void main()
{
    // Sample 3x3 neighborhood
    vec3 a = texture(uTexture, vTexCoord + uTexelSize * vec2(-1.0, -1.0)).rgb;
    vec3 b = texture(uTexture, vTexCoord + uTexelSize * vec2( 0.0, -1.0)).rgb;
    vec3 c = texture(uTexture, vTexCoord + uTexelSize * vec2( 1.0, -1.0)).rgb;
    vec3 d = texture(uTexture, vTexCoord + uTexelSize * vec2(-1.0,  0.0)).rgb;
    vec3 e = texture(uTexture, vTexCoord).rgb; // center
    vec3 f = texture(uTexture, vTexCoord + uTexelSize * vec2( 1.0,  0.0)).rgb;
    vec3 g = texture(uTexture, vTexCoord + uTexelSize * vec2(-1.0,  1.0)).rgb;
    vec3 h = texture(uTexture, vTexCoord + uTexelSize * vec2( 0.0,  1.0)).rgb;
    vec3 i = texture(uTexture, vTexCoord + uTexelSize * vec2( 1.0,  1.0)).rgb;

    // Find min and max of the cross neighborhood (b, d, e, f, h)
    vec3 mnRGB = min(min(min(b, d), e), min(f, h));
    vec3 mxRGB = max(max(max(b, d), e), max(f, h));

    // Expand to include corners
    mnRGB = min(mnRGB, min(min(a, c), min(g, i)));
    mxRGB = max(mxRGB, max(max(a, c), max(g, i)));

    // Reciprocal of the max for normalization
    vec3 rcpMxRGB = 1.0 / max(mxRGB, vec3(1.0 / 65536.0));

    // Compute adaptive weight: peak * (1 - max) / max
    // This reduces sharpening where contrast is already high
    vec3 amp = clamp(min(mnRGB, 2.0 - mxRGB) * rcpMxRGB, 0.0, 1.0);

    // Shape the weight curve and apply sharpness control
    amp = sqrt(amp);
    float peak = -1.0 / mix(8.0, 5.0, SHARPNESS);
    vec3 w = amp * peak;

    // Apply weighted filter: sharpen center relative to neighbors
    vec3 result = clamp(
        (b * w + d * w + f * w + h * w + e) / (4.0 * w + 1.0),
        0.0, 1.0
    );

    fragColor = vec4(result, texture(uTexture, vTexCoord).a);
}
