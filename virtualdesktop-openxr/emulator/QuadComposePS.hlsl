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

// Quad views compositor: draws one eye's outer (context) view with its inner (focus) view on top.
// Each output pixel is a ray in the outer view's tangent space. The ray is rotated into the inner view's space (the
// views share the eye position, so this is exact) and the inner view is used wherever the ray falls inside it.

cbuffer config : register(b0) {
    float4 OuterTan;    // left, right, up, down tangents (left and down negative)
    float4 InnerTan;    // same, for the inner view
    float4 OuterUv;     // view uv -> texture uv: scale.xy, offset.zw
    float4 InnerUv;
    float4 Rotation0;   // outer view space -> inner view space, rows
    float4 Rotation1;
    float4 Rotation2;
    float4 Outline;     // rgb, width in output pixels (0 = off)
    float4 Inspect;     // mode (0 normal, 1 tint, 2 outer view only, 3 difference), difference gain, tint strength
    float4 Tint;        // rgb
    // Texture uv limits of each view's image rect (min.xy, max.zw), half a texel inside it: a view may be part of a
    // larger texture (an atlas, or a rect smaller than the swapchain), and bilinear filtering must not read past it.
    float4 OuterClamp;
    float4 InnerClamp;
};

Texture2D OuterTexture : register(t0);
Texture2D InnerTexture : register(t1);
SamplerState Sampler : register(s0);

float4 sampleOuter(float2 viewUv) {
    return OuterTexture.SampleLevel(Sampler, clamp(viewUv * OuterUv.xy + OuterUv.zw, OuterClamp.xy, OuterClamp.zw), 0);
}

float4 sampleInner(float2 viewUv) {
    return InnerTexture.SampleLevel(Sampler, clamp(viewUv * InnerUv.xy + InnerUv.zw, InnerClamp.xy, InnerClamp.zw), 0);
}

float4 main(in float4 position : SV_POSITION, in float2 uv : TEXCOORD0) : SV_TARGET {
    const float3 ray = float3(lerp(OuterTan.x, OuterTan.y, uv.x), lerp(OuterTan.z, OuterTan.w, uv.y), -1);
    const float3 innerRay = float3(dot(Rotation0.xyz, ray), dot(Rotation1.xyz, ray), dot(Rotation2.xyz, ray));
    const float2 innerTan = innerRay.xy / max(-innerRay.z, 1e-6);
    const float2 innerUv = float2((innerTan.x - InnerTan.x) / (InnerTan.y - InnerTan.x),
                                  (innerTan.y - InnerTan.z) / (InnerTan.w - InnerTan.z));
    // Inner uv change per output pixel, for the outline width and the difference filter (computed outside any branch).
    const float2 innerUvDx = ddx(innerUv);
    const float2 innerUvDy = ddy(innerUv);
    const float2 innerUvPerPixel = max(fwidth(innerUv), 1e-9);
    const float2 outerUvPerPixel = float2(ddx(uv).x, ddy(uv).y);

    const bool inside = innerRay.z < 0 && all(innerUv >= 0) && all(innerUv <= 1);
    // Inspection modes (emulator/inspection.h). This image is only ever displayed in the viewer; the app never sees it.
    const uint mode = (uint)Inspect.x;
    const float4 outer = sampleOuter(uv);
    float4 color = outer;
    if (inside && mode != 2) {
        color = sampleInner(innerUv);
        if (mode == 1) {
            color.rgb = lerp(color.rgb, Tint.rgb, Inspect.z);
        } else if (mode == 3) {
            // Compare at the outer view's resolution, so that the inner view's extra detail alone doesn't show as a
            // difference: the inner view is averaged over the footprint of each of the 4 outer view pixels around
            // this point, and those averages are interpolated with the same weights as the outer view's sample.
            float2 outerSize;
            OuterTexture.GetDimensions(outerSize.x, outerSize.y);
            const float2 texel = (uv * OuterUv.xy + OuterUv.zw) * outerSize - 0.5;
            const float2 base = floor(texel);
            const float2 weight = texel - base;
            // Outer view uv per outer pixel, and inner view uv per outer view uv (from the per-output-pixel changes).
            const float2 outerUvPerTexel = 1 / (outerSize * OuterUv.xy);
            const float2 innerPerOuterX = innerUvDx / outerUvPerPixel.x;
            const float2 innerPerOuterY = innerUvDy / outerUvPerPixel.y;
            float3 innerCorner[4];
            [unroll] for (int corner = 0; corner < 4; corner++) {
                const float2 cornerTexel = base + float2(corner & 1, corner >> 1);
                // (Within the outer view's rect.)
                const float3 outerTexel =
                    OuterTexture.Load(int3(clamp(cornerTexel, floor(OuterClamp.xy * outerSize),
                                                 floor(OuterClamp.zw * outerSize)), 0)).rgb;
                // This outer pixel's centre, as an offset from this point in outer view uv.
                const float2 centre = ((cornerTexel + 0.5) / outerSize - OuterUv.zw) / OuterUv.xy - uv;
                float3 sum = 0;
                bool covered = true;
                [unroll] for (int sy = 0; sy < 3; sy++) {
                    [unroll] for (int sx = 0; sx < 3; sx++) {
                        const float2 offset = centre + (float2(sx, sy) - 1) / 3 * outerUvPerTexel;
                        const float2 tap = innerUv + offset.x * innerPerOuterX + offset.y * innerPerOuterY;
                        covered = covered && all(tap >= 0) && all(tap <= 1);
                        sum += sampleInner(tap).rgb;
                    }
                }
                // Outer pixels that are only partly inside the inset aren't compared.
                innerCorner[corner] = covered ? sum / 9 : outerTexel;
            }
            const float3 innerAtOuter = lerp(lerp(innerCorner[0], innerCorner[1], weight.x),
                                             lerp(innerCorner[2], innerCorner[3], weight.x),
                                             weight.y);
            color.rgb = saturate(abs(innerAtOuter - outer.rgb) * Inspect.y);
        }
    } else if (mode == 3) {
        // Outside the inset: the outer view, dimmed, for context.
        color.rgb *= 0.25;
    }

    if (inside && Outline.w > 0) {
        const float2 edgeDistance = min(innerUv, 1 - innerUv) / innerUvPerPixel;
        if (min(edgeDistance.x, edgeDistance.y) < Outline.w) {
            color.rgb = lerp(color.rgb, Outline.rgb, 0.85);
        }
    }

    return color;
}
