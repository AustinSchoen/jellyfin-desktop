/* Converted from hdeband.glsl (mpv hook shader) to standard GLSL.
 *
 * Original copyright (c) 2023 an3223 <ethanr2048@gmail.com>
 * Licensed under LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL
 *
 * This is an implementation of a debanding algorithm where homogeneous regions
 * are blurred with neighboring homogeneous regions. RGB path only.
 */

#version 330 core

in vec2 vTexCoord;
out vec4 fragColor;

uniform sampler2D uTexture;
uniform vec2 uTexelSize; // 1.0 / textureSize

// --- Tunable parameters ---

// Lower numbers increase blur over longer distances
#define S 0.0

// Lower numbers blur more when intensity varies more between bands
#define SI 50.0

// Higher numbers reduce penalty for 1px runs, 1.0 fully ignores homogeneity
#define SR 0.0

// Starting weight, lower values give less weight to the input image
#define SW 4.0

// Bigger numbers search further, but slower
#define RADIUS 8

// Bigger numbers search further, but less accurate
#define SPARSITY 2.0

// Number of search directions (max 8). Only 4 and 8 are symmetrical.
#define DIRECTIONS 8

// If 0: Stop blur at POI if a run isn't found
// If 1: Always blur with POI-adjacent pixels
#define RUN_START 1

// A region is considered a run if it varies less than this
// 0.0 = only exact matches (too conservative). 0.005 catches 8-bit banding.
#define TOLERANCE 0.003

// --- Helper macros ---

#define gaussian(x) exp(-1.0 * (x) * (x))

// Boolean logic with vectors
#define NOT(x) (1.0 - (x))

// RGB path types
#define val vec3
#define val_swizz(v) ((v).xyz)
#define unval(v) vec4((v).x, (v).y, (v).z, poi_.a)
#define MAP(f, param) vec3(f((param).x), f((param).y), f((param).z))

// Texture fetch helper (replaces HOOKED_texOff)
#define texOff(offset) texture(uTexture, vTexCoord + (offset) * uTexelSize)

void main()
{
    vec4 poi_ = texOff(vec2(0.0));
    val poi = val_swizz(poi_);

    val sum = poi * SW;
    val total_weight = val(SW);

    for (int dir = 0; dir < DIRECTIONS; dir++) {
        vec2 direction;
        switch (dir) {
        case 0: direction = vec2( 1.0,  0.0); break;
        case 1: direction = vec2(-1.0,  0.0); break;
        case 2: direction = vec2( 0.0,  1.0); break;
        case 3: direction = vec2( 0.0, -1.0); break;
        case 4: direction = vec2( 1.0,  1.0); break;
        case 5: direction = vec2(-1.0, -1.0); break;
        case 6: direction = vec2( 1.0, -1.0); break;
        case 7: direction = vec2(-1.0,  1.0); break;
        }

        val prev_px = poi;
        val prev_is_run = val(RUN_START);
        val prev_weight = val(0.0);
        val not_done = val(1.0);

        for (int i = 1; i <= RADIUS; i++) {
            vec2 coord = (float(i) + floor(float(i) * SPARSITY)) * direction;
            val px = val_swizz(texOff(coord));
            val is_run = step(abs(prev_px - px), val(TOLERANCE));
            val weight = val(gaussian(length(coord) * max(0.0, S)));

            // Reduce blur after discovering 1px runs
            not_done *= max(val(clamp(SR, 0.0, 1.0)),
                        clamp(prev_is_run + is_run, 0.0, 1.0));

            weight *= MAP(gaussian, abs(poi - px) * max(0.0, SI));

            // Compensate for skipping the first pixel of each run
            val prev_weight_compensate = NOT(prev_is_run) * prev_weight;

            // Update previous state
            prev_px = px;
            prev_is_run = is_run;
            prev_weight = weight;

            // Apply compensation
            weight += prev_weight_compensate;
            weight *= is_run;

            sum += px * weight * not_done;
            total_weight += weight * not_done;
        }
    }

    val result = sum / total_weight;
    fragColor = unval(result);
}
