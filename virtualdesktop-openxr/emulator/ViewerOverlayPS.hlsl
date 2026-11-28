// MIT License
//
// Copyright(c) 2026 PhantomHMD contributors
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

// Viewer overlays (emulator/inspection.h, perf_hud.h), alpha-blended over the viewer's image: the gaze reticle on each
// eye pane, the magnifier and the performance HUD. All positions are in viewer (client area) pixels.
// The magnifier point-samples its source (Load, no filtering) and writes the raw values, which is what the viewer's
// UNORM swapchain expects (the source holds the same encoding as the viewer image).

cbuffer config : register(b0) {
    float4 Reticle[2];  // centre xy, radius, 1 = shown
    float4 Loupe;       // centre xy, half size, zoom (viewer pixels per source pixel)
    float4 LoupeSource; // focus point in source pixels xy, source size
    float4 LoupeMark;   // magnified point in the viewer xy (when it isn't the loupe's centre), 1 = shown, 1 = loupe on
    float4 Scale;       // line width in viewer pixels
    float4 Hud;         // top left xy, size zw (0: off)
    float4 ReticleClip[2]; // the reticle's eye pane: top left xy, size zw
};

Texture2D Source : register(t0);
// The HUD's bitmap: colours over black, alpha = coverage.
Texture2D HudBitmap : register(t1);

float coverage(float distance, float halfWidth) {
    return saturate(halfWidth + 0.5 - abs(distance));
}

float4 main(in float4 position : SV_POSITION, in float2 uv : TEXCOORD0) : SV_TARGET {
    const float2 p = position.xy;
    const float lineWidth = Scale.x;

    // Magnifier: a square loupe with a black and white border, and ticks around its centre.
    if (LoupeMark.w > 0) {
        const float2 d = p - Loupe.xy;
        const float h = Loupe.z;
        const float m = max(abs(d.x), abs(d.y));
        if (m <= h + 2 * lineWidth) {
            if (m > h + lineWidth) {
                return float4(0, 0, 0, 1);
            }
            if (m > h) {
                return float4(1, 1, 1, 1);
            }
            const int2 texel = (int2)floor(LoupeSource.xy + d / Loupe.w);
            float3 color = 0;
            if (all(texel >= 0) && all(texel < (int2)LoupeSource.zw)) {
                color = Source.Load(int3(texel, 0)).rgb;
            }
            // Ticks pointing at the magnified point, clear of it.
            const float gap = max(Loupe.w, 6 * lineWidth);
            const float2 a = abs(d);
            if ((a.x < lineWidth * 0.5 && a.y > gap && a.y < gap + 8 * lineWidth) ||
                (a.y < lineWidth * 0.5 && a.x > gap && a.x < gap + 8 * lineWidth)) {
                color = 1 - color;
            }
            return float4(color, 1);
        }
    }

    // Performance HUD: the text over a translucent dark panel.
    if (Hud.z > 0) {
        const float2 d = p - Hud.xy;
        if (all(d >= 0) && all(d < Hud.zw)) {
            const float4 texel = HudBitmap.Load(int3((int2)d, 0));
            const float alpha = 0.7 + 0.3 * texel.a;
            return float4(texel.rgb / alpha, alpha);
        }
    }

    float4 result = 0;

    // The magnified point, when the loupe shows the inset's edge rather than the area under the cursor.
    if (LoupeMark.z > 0) {
        const float2 d = abs(p - LoupeMark.xy);
        const float a = max(coverage(d.x, lineWidth * 0.5) * step(d.y, 6 * lineWidth),
                            coverage(d.y, lineWidth * 0.5) * step(d.x, 6 * lineWidth));
        result = max(result, float4(0, 1, 1, a));
    }

    // Gaze reticle: a ring and a centre dot.
    for (uint eye = 0; eye < 2; eye++) {
        const float2 inPane = p - ReticleClip[eye].xy;
        if (Reticle[eye].w > 0 && all(inPane >= 0) && all(inPane < ReticleClip[eye].zw)) {
            const float distance = length(p - Reticle[eye].xy);
            const float ring = coverage(distance - Reticle[eye].z, lineWidth);
            const float outline = coverage(distance - Reticle[eye].z, lineWidth * 2);
            const float centreDot = saturate(1.5 * lineWidth + 0.5 - distance);
            // Dark outline under a yellow ring, so it shows on light and dark scenes.
            const float4 ringColor = lerp(float4(0, 0, 0, outline * 0.6), float4(1, 0.9, 0, 1), max(ring, centreDot));
            if (ringColor.a > result.a) {
                result = ringColor;
            }
        }
    }

    return result;
}
