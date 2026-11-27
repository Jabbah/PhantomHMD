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
};

Texture2D OuterTexture : register(t0);
Texture2D InnerTexture : register(t1);
SamplerState Sampler : register(s0);

float4 main(in float4 position : SV_POSITION, in float2 uv : TEXCOORD0) : SV_TARGET {
    const float3 ray = float3(lerp(OuterTan.x, OuterTan.y, uv.x), lerp(OuterTan.z, OuterTan.w, uv.y), -1);
    const float3 innerRay = float3(dot(Rotation0.xyz, ray), dot(Rotation1.xyz, ray), dot(Rotation2.xyz, ray));
    const float2 innerTan = innerRay.xy / max(-innerRay.z, 1e-6);
    const float2 innerUv = float2((innerTan.x - InnerTan.x) / (InnerTan.y - InnerTan.x),
                                  (innerTan.y - InnerTan.z) / (InnerTan.w - InnerTan.z));
    // Inner uv change per output pixel, for the outline width (computed outside any branch).
    const float2 innerUvPerPixel = max(fwidth(innerUv), 1e-9);

    const bool inside = innerRay.z < 0 && all(innerUv >= 0) && all(innerUv <= 1);
    float4 color = inside ? InnerTexture.SampleLevel(Sampler, innerUv * InnerUv.xy + InnerUv.zw, 0)
                          : OuterTexture.SampleLevel(Sampler, uv * OuterUv.xy + OuterUv.zw, 0);

    if (inside && Outline.w > 0) {
        const float2 edgeDistance = min(innerUv, 1 - innerUv) / innerUvPerPixel;
        if (min(edgeDistance.x, edgeDistance.y) < Outline.w) {
            color.rgb = lerp(color.rgb, Outline.rgb, 0.85);
        }
    }

    return color;
}
