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

// The viewer's image (emulator/viewer_layout.h): each eye pane is drawn from its part of the mirror texture (both eyes
// side by side), filtered. Used instead of a plain copy when the layout isn't side by side, the viewer is zoomed, or
// the mirror texture isn't the window's size. The source and target views have the same encoding (both sRGB, or both
// UNORM), so filtering happens on linear values for sRGB images.

cbuffer config : register(b0) {
    float4 Pane[2];   // client rect: xy, size zw
    float4 Source[2]; // the part of the mirror shown, in UV: xy, size zw
    float4 Bounds[2]; // the eye's half of the mirror, in UV, inset by half a texel: min xy, max zw
    float4 Count;     // x: number of panes
};

Texture2D Mirror : register(t0);
SamplerState Linear : register(s0);

float4 main(in float4 position : SV_POSITION, in float2 uv : TEXCOORD0) : SV_TARGET {
    const float2 p = position.xy;
    for (uint i = 0; i < (uint)Count.x; i++) {
        const float2 d = p - Pane[i].xy;
        if (all(d >= 0) && all(d < Pane[i].zw)) {
            const float2 sourceUv = clamp(Source[i].xy + d / Pane[i].zw * Source[i].zw, Bounds[i].xy, Bounds[i].zw);
            return float4(Mirror.SampleLevel(Linear, sourceUv, 0).rgb, 1);
        }
    }
    return float4(0, 0, 0, 1);
}
