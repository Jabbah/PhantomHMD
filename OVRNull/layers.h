// MIT License
//
// Copyright(c) 2025-2026 Matthieu Bucchianeri
// Copyright(c) 2026 PhantomHMD contributors
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files(the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and /or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions :
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#pragma once

#include "pch.h"

namespace ovrnull::layers {

    // Eye visibility flags set by the runtime (see virtualdesktop-openxr/OVR_Ext.h).
    static constexpr int ovrLayerFlag_DisableLeft = 0x100000;
    static constexpr int ovrLayerFlag_DisableRight = 0x200000;

    // PhantomHMD: draws quad and cylinder layers (game menus and HUDs) into the mirror, in 3D, over the projection
    // layers. Ported from Compositor::BlendQuad in OpenXR-Layer-OBSMirror.
    class LayerCompositor {
      public:
        void Initialize(ID3D11Device* device);

        // Draws one eye of a quad or cylinder layer into the render target that is currently bound.
        // - eyePose: the eye in the layer's reference: the tracking origin, or the head for head-locked layers.
        // - fov: the FOV that the mirror is drawn with for this eye.
        // - texture: the layer's image, with its size in texels. The image is expected to be premultiplied (the
        //   runtime premultiplies unpremultiplied layers before submission).
        void Draw(ID3D11DeviceContext* context,
                  const ovrLayer_Union& layer,
                  ID3D11ShaderResourceView* texture,
                  uint32_t textureWidth,
                  uint32_t textureHeight,
                  const ovrPosef& eyePose,
                  const ovrFovPort& fov,
                  const D3D11_VIEWPORT& viewport);

      private:
        struct Vertex {
            float x, y, z;
            float u, v;
        };

        static constexpr uint32_t k_CylinderSegments = 64;
        static constexpr uint32_t k_MaxVertices = k_CylinderSegments * 6;

        ComPtr<ID3D11VertexShader> m_vertexShader;
        ComPtr<ID3D11PixelShader> m_pixelShader;
        ComPtr<ID3D11InputLayout> m_inputLayout;
        ComPtr<ID3D11Buffer> m_vertexBuffer;
        ComPtr<ID3D11Buffer> m_constantsBuffer;
        ComPtr<ID3D11RasterizerState> m_noCullState;
        std::vector<Vertex> m_vertices;
    };

} // namespace ovrnull::layers
