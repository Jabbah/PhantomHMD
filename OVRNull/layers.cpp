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

#include "pch.h"

#include "layers.h"
#include "utils.h"

#include "QuadVS.h"
#include "QuadPS.h"

namespace ovrnull::layers {

    using namespace DirectX;
    using namespace ovrnull::utils;

    namespace {

        constexpr float k_NearZ = 0.05f;
        constexpr float k_FarZ = 1000.f;

    } // namespace

    void LayerCompositor::Initialize(ID3D11Device* device) {
        winrt::check_hresult(
            device->CreateVertexShader(k_QuadVS, sizeof(k_QuadVS), nullptr, m_vertexShader.ReleaseAndGetAddressOf()));
        winrt::check_hresult(
            device->CreatePixelShader(k_QuadPS, sizeof(k_QuadPS), nullptr, m_pixelShader.ReleaseAndGetAddressOf()));
        {
            const D3D11_INPUT_ELEMENT_DESC elements[] = {
                {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
            };
            winrt::check_hresult(device->CreateInputLayout(
                elements, ARRAYSIZE(elements), k_QuadVS, sizeof(k_QuadVS), m_inputLayout.ReleaseAndGetAddressOf()));
        }
        {
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = sizeof(Vertex) * k_MaxVertices;
            desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            desc.Usage = D3D11_USAGE_DYNAMIC;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            winrt::check_hresult(device->CreateBuffer(&desc, nullptr, m_vertexBuffer.ReleaseAndGetAddressOf()));
        }
        {
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = sizeof(XMFLOAT4X4);
            desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            desc.Usage = D3D11_USAGE_DYNAMIC;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            winrt::check_hresult(device->CreateBuffer(&desc, nullptr, m_constantsBuffer.ReleaseAndGetAddressOf()));
        }
        {
            // Quads can be seen from either side, and only the inside of a cylinder is meant to be seen. Not culling
            // keeps both simple.
            D3D11_RASTERIZER_DESC desc{};
            desc.FillMode = D3D11_FILL_SOLID;
            desc.CullMode = D3D11_CULL_NONE;
            desc.DepthClipEnable = TRUE;
            winrt::check_hresult(device->CreateRasterizerState(&desc, m_noCullState.ReleaseAndGetAddressOf()));
        }
        m_vertices.reserve(k_MaxVertices);
    }

    void LayerCompositor::Draw(ID3D11DeviceContext* context,
                               const ovrLayer_Union& layer,
                               ID3D11ShaderResourceView* texture,
                               uint32_t textureWidth,
                               uint32_t textureHeight,
                               const ovrPosef& eyePose,
                               const ovrFovPort& fov,
                               const D3D11_VIEWPORT& viewport) {
        if (!m_vertexShader || !texture || !textureWidth || !textureHeight) {
            return;
        }

        const bool isCylinder = layer.Header.Type == ovrLayerType_Cylinder;
        const ovrRecti& rect = isCylinder ? layer.Cylinder.Viewport : layer.Quad.Viewport;
        const ovrPosef& layerPose = isCylinder ? layer.Cylinder.CylinderPoseCenter : layer.Quad.QuadPoseCenter;
        const bool flipY = layer.Header.Flags & ovrLayerFlag_TextureOriginAtBottomLeft;

        // The sub-image, in texture coordinates. With a bottom-left origin, the rect is flipped after mapping (as in
        // the projection path's ApplyImageRect).
        const float u0 = (float)rect.Pos.x / textureWidth;
        const float u1 = (float)(rect.Pos.x + rect.Size.w) / textureWidth;
        float v0 = (float)rect.Pos.y / textureHeight;
        float v1 = (float)(rect.Pos.y + rect.Size.h) / textureHeight;
        if (flipY) {
            v0 = 1.f - v0;
            v1 = 1.f - v1;
        }

        // Build the geometry in the layer's local space. v0 is the top of the image (+Y).
        m_vertices.clear();
        const auto addQuad = [&](const Vertex& topLeft, const Vertex& topRight, const Vertex& bottomLeft,
                                 const Vertex& bottomRight) {
            m_vertices.push_back(topLeft);
            m_vertices.push_back(topRight);
            m_vertices.push_back(bottomLeft);
            m_vertices.push_back(bottomLeft);
            m_vertices.push_back(topRight);
            m_vertices.push_back(bottomRight);
        };
        if (!isCylinder) {
            // A quad centred on its pose, facing +Z.
            const float halfWidth = layer.Quad.QuadSize.x * 0.5f;
            const float halfHeight = layer.Quad.QuadSize.y * 0.5f;
            if (halfWidth <= 0.f || halfHeight <= 0.f) {
                return;
            }
            addQuad({-halfWidth, halfHeight, 0.f, u0, v0},
                    {halfWidth, halfHeight, 0.f, u1, v0},
                    {-halfWidth, -halfHeight, 0.f, u0, v1},
                    {halfWidth, -halfHeight, 0.f, u1, v1});
        } else {
            // The inside of a cylinder around its pose's Y axis, with the arc centred on -Z.
            // height = radius * angle / aspect ratio (OVR_CAPI.h).
            const float radius = layer.Cylinder.CylinderRadius;
            const float angle = std::min(layer.Cylinder.CylinderAngle, 2.f * (float)M_PI);
            const float aspectRatio = layer.Cylinder.CylinderAspectRatio;
            if (radius <= 0.f || angle <= 0.f || aspectRatio <= 0.f) {
                return;
            }
            const float halfHeight = radius * angle / aspectRatio * 0.5f;
            for (uint32_t i = 0; i < k_CylinderSegments; i++) {
                const float t0 = (float)i / k_CylinderSegments;
                const float t1 = (float)(i + 1) / k_CylinderSegments;
                const float a0 = (t0 - 0.5f) * angle;
                const float a1 = (t1 - 0.5f) * angle;
                const float x0 = radius * std::sin(a0), z0 = -radius * std::cos(a0);
                const float x1 = radius * std::sin(a1), z1 = -radius * std::cos(a1);
                const float s0 = u0 + (u1 - u0) * t0;
                const float s1 = u0 + (u1 - u0) * t1;
                addQuad({x0, halfHeight, z0, s0, v0},
                        {x1, halfHeight, z1, s1, v0},
                        {x0, -halfHeight, z0, s0, v1},
                        {x1, -halfHeight, z1, s1, v1});
            }
        }

        // World = layer pose, view = inverse of the eye pose, projection = the mirror's FOV (right-handed, as OVR
        // and OpenXR are).
        const XMMATRIX world = LoadOvrPose(layerPose);
        const XMMATRIX view = LoadInvertedOvrPose(eyePose);
        const XMMATRIX projection = XMMatrixPerspectiveOffCenterRH(-k_NearZ * fov.LeftTan,
                                                                   k_NearZ * fov.RightTan,
                                                                   -k_NearZ * fov.DownTan,
                                                                   k_NearZ * fov.UpTan,
                                                                   k_NearZ,
                                                                   k_FarZ);
        {
            XMFLOAT4X4 worldViewProjection;
            XMStoreFloat4x4(&worldViewProjection, XMMatrixTranspose(world * view * projection));
            D3D11_MAPPED_SUBRESOURCE mapped;
            winrt::check_hresult(context->Map(m_constantsBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
            memcpy(mapped.pData, &worldViewProjection, sizeof(worldViewProjection));
            context->Unmap(m_constantsBuffer.Get(), 0);
        }
        {
            D3D11_MAPPED_SUBRESOURCE mapped;
            winrt::check_hresult(context->Map(m_vertexBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
            memcpy(mapped.pData, m_vertices.data(), m_vertices.size() * sizeof(Vertex));
            context->Unmap(m_vertexBuffer.Get(), 0);
        }

        // Save the state that the projection path doesn't set itself.
        ComPtr<ID3D11RasterizerState> savedRasterizerState;
        context->RSGetState(savedRasterizerState.GetAddressOf());

        const UINT stride = sizeof(Vertex);
        const UINT offset = 0;
        context->IASetInputLayout(m_inputLayout.Get());
        context->IASetVertexBuffers(0, 1, m_vertexBuffer.GetAddressOf(), &stride, &offset);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(m_vertexShader.Get(), nullptr, 0);
        context->VSSetConstantBuffers(0, 1, m_constantsBuffer.GetAddressOf());
        context->PSSetShader(m_pixelShader.Get(), nullptr, 0);
        context->PSSetShaderResources(0, 1, &texture);
        context->RSSetState(m_noCullState.Get());
        context->RSSetViewports(1, &viewport);

        context->Draw((UINT)m_vertices.size(), 0);

        context->RSSetState(savedRasterizerState.Get());
        context->IASetInputLayout(nullptr);
        ID3D11Buffer* nullBuffer = nullptr;
        context->IASetVertexBuffers(0, 1, &nullBuffer, &stride, &offset);
    }

} // namespace ovrnull::layers
