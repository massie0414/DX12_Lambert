// =============================================================================
// DX12_Lambert
//   DirectX 12 で拡散反射 (Lambert) ライティングを行うサンプル
//
//   操作:
//     ← / →   : 光源の方向を水平に回転
//     ↑ / ↓   : 光源の高さを変更
//     Space    : 物体の自動回転 ON / OFF
//     Esc      : 終了
// =============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wrl/client.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <DirectXMath.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

// ビルド時に FXC で生成されるシェーダーバイトコード (プロジェクト設定で出力)
#include "LambertVS.h"
#include "LambertPS.h"

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")

using Microsoft::WRL::ComPtr;
using namespace DirectX;

namespace
{
    // -------------------------------------------------------------------------
    // 定数
    // -------------------------------------------------------------------------
    constexpr UINT        kFrameCount   = 2;     // ダブルバッファリング
    constexpr UINT        kObjectCount  = 2;     // 球と立方体
    constexpr UINT        kInitWidth    = 1280;
    constexpr UINT        kInitHeight   = 720;
    constexpr DXGI_FORMAT kBackBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    constexpr DXGI_FORMAT kDepthFormat      = DXGI_FORMAT_D32_FLOAT;
    constexpr wchar_t     kWindowTitle[]    = L"DX12 Lambert (Diffuse Reflection)";

    // -------------------------------------------------------------------------
    // データ構造
    // -------------------------------------------------------------------------
    struct Vertex
    {
        XMFLOAT3 position;
        XMFLOAT3 normal;
    };

    // HLSL の cbuffer SceneConstants と同じレイアウト
    struct SceneConstants
    {
        XMFLOAT4X4 world;
        XMFLOAT4X4 worldInvTranspose;
        XMFLOAT4X4 viewProj;
        XMFLOAT4   lightDir;
        XMFLOAT4   lightColor;
        XMFLOAT4   albedo;
        XMFLOAT4   ambient;
    };

    // 定数バッファは 256 バイト境界に配置する必要がある
    constexpr UINT AlignTo256(UINT size) { return (size + 255u) & ~255u; }
    constexpr UINT kConstantBufferStride = AlignTo256(sizeof(SceneConstants));

    struct Mesh
    {
        ComPtr<ID3D12Resource>   vertexBuffer;
        ComPtr<ID3D12Resource>   indexBuffer;
        D3D12_VERTEX_BUFFER_VIEW vbv = {};
        D3D12_INDEX_BUFFER_VIEW  ibv = {};
        UINT                     indexCount = 0;
    };

    void ThrowIfFailed(HRESULT hr, const char* what)
    {
        if (FAILED(hr))
        {
            char buf[256];
            sprintf_s(buf, "%s failed (HRESULT = 0x%08X)", what, static_cast<unsigned>(hr));
            throw std::runtime_error(buf);
        }
    }

    // -------------------------------------------------------------------------
    // メッシュ生成
    // -------------------------------------------------------------------------

    // UV 球を生成する (法線 = 中心からの方向)
    void BuildSphere(float radius, UINT slices, UINT stacks,
                     std::vector<Vertex>& vertices, std::vector<uint16_t>& indices)
    {
        vertices.clear();
        indices.clear();

        for (UINT i = 0; i <= stacks; ++i)
        {
            const float phi = XM_PI * static_cast<float>(i) / static_cast<float>(stacks); // 0..π
            for (UINT j = 0; j <= slices; ++j)
            {
                const float theta = XM_2PI * static_cast<float>(j) / static_cast<float>(slices); // 0..2π
                XMFLOAT3 n(std::sin(phi) * std::cos(theta), std::cos(phi), std::sin(phi) * std::sin(theta));
                vertices.push_back({ XMFLOAT3(n.x * radius, n.y * radius, n.z * radius), n });
            }
        }

        const UINT ring = slices + 1;
        for (UINT i = 0; i < stacks; ++i)
        {
            for (UINT j = 0; j < slices; ++j)
            {
                const uint16_t a = static_cast<uint16_t>(i * ring + j);
                const uint16_t b = static_cast<uint16_t>((i + 1) * ring + j);
                const uint16_t c = static_cast<uint16_t>((i + 1) * ring + j + 1);
                const uint16_t d = static_cast<uint16_t>(i * ring + j + 1);
                // 時計回り (D3D の既定の表面)
                indices.insert(indices.end(), { a, d, b, b, d, c });
            }
        }
    }

    // 立方体を生成する (面ごとに法線を持たせるため 24 頂点)
    void BuildCube(float size, std::vector<Vertex>& vertices, std::vector<uint16_t>& indices)
    {
        vertices.clear();
        indices.clear();

        const float h = size * 0.5f;
        struct Face { XMFLOAT3 n, u, v; };
        const Face faces[6] = {
            { { 0, 0,-1}, { 1, 0, 0}, {0, 1, 0} }, // 手前 (-Z)
            { { 0, 0, 1}, {-1, 0, 0}, {0, 1, 0} }, // 奥   (+Z)
            { {-1, 0, 0}, { 0, 0,-1}, {0, 1, 0} }, // 左   (-X)
            { { 1, 0, 0}, { 0, 0, 1}, {0, 1, 0} }, // 右   (+X)
            { { 0, 1, 0}, { 1, 0, 0}, {0, 0, 1} }, // 上   (+Y)
            { { 0,-1, 0}, { 1, 0, 0}, {0, 0,-1} }, // 下   (-Y)
        };

        for (const Face& f : faces)
        {
            const uint16_t base = static_cast<uint16_t>(vertices.size());
            const float corners[4][2] = { {-1,-1}, {-1, 1}, { 1, 1}, { 1,-1} };
            for (const auto& c : corners)
            {
                XMFLOAT3 p(
                    (f.n.x + f.u.x * c[0] + f.v.x * c[1]) * h,
                    (f.n.y + f.u.y * c[0] + f.v.y * c[1]) * h,
                    (f.n.z + f.u.z * c[0] + f.v.z * c[1]) * h);
                vertices.push_back({ p, f.n });
            }
            indices.insert(indices.end(), {
                base, static_cast<uint16_t>(base + 1), static_cast<uint16_t>(base + 2),
                base, static_cast<uint16_t>(base + 2), static_cast<uint16_t>(base + 3) });
        }
    }

    // =========================================================================
    // アプリケーション本体
    // =========================================================================
    class LambertApp
    {
    public:
        void Initialize(HWND hwnd, UINT width, UINT height);
        void Update(float deltaSeconds);
        void Render();
        void Resize(UINT width, UINT height);
        void Shutdown();
        void OnKeyDown(WPARAM key);

        bool IsInitialized() const { return m_device != nullptr; }

    private:
        void CreateDevice();
        void CreateCommandObjects();
        void CreateSwapChain();
        void CreateDescriptorHeaps();
        void CreateSizeDependentResources();
        void CreatePipeline();
        void CreateMeshes();
        void CreateConstantBuffer();

        Mesh CreateMesh(const std::vector<Vertex>& vertices, const std::vector<uint16_t>& indices);
        ComPtr<ID3D12Resource> CreateUploadBuffer(UINT64 size, const void* initData);

        void WaitForGpu();
        void MoveToNextFrame();

        // ウィンドウ
        HWND m_hwnd   = nullptr;
        UINT m_width  = 0;
        UINT m_height = 0;

        // D3D12 基本オブジェクト
        ComPtr<IDXGIFactory4>              m_factory;
        ComPtr<ID3D12Device>               m_device;
        ComPtr<ID3D12CommandQueue>         m_commandQueue;
        ComPtr<IDXGISwapChain3>            m_swapChain;
        ComPtr<ID3D12CommandAllocator>     m_commandAllocators[kFrameCount];
        ComPtr<ID3D12GraphicsCommandList>  m_commandList;

        // レンダーターゲット / 深度
        ComPtr<ID3D12DescriptorHeap> m_rtvHeap;
        ComPtr<ID3D12DescriptorHeap> m_dsvHeap;
        UINT                         m_rtvDescriptorSize = 0;
        ComPtr<ID3D12Resource>       m_renderTargets[kFrameCount];
        ComPtr<ID3D12Resource>       m_depthBuffer;

        // パイプライン
        ComPtr<ID3D12RootSignature>  m_rootSignature;
        ComPtr<ID3D12PipelineState>  m_pipelineState;

        // ジオメトリ
        Mesh m_sphere;
        Mesh m_cube;

        // 定数バッファ (フレーム数 x オブジェクト数 ぶんを 1 つのバッファに確保)
        ComPtr<ID3D12Resource> m_constantBuffer;
        uint8_t*               m_cbMapped = nullptr;

        // 同期
        ComPtr<ID3D12Fence> m_fence;
        UINT64              m_fenceValues[kFrameCount] = {};
        HANDLE              m_fenceEvent = nullptr;
        UINT                m_frameIndex = 0;

        // シーンの状態
        float m_objectAngle   = 0.0f;
        bool  m_autoRotate    = true;
        float m_lightYaw      = XMConvertToRadians(-45.0f);
        float m_lightPitch    = XMConvertToRadians(45.0f);
        bool  m_keyLeft = false, m_keyRight = false, m_keyUp = false, m_keyDown = false;
    };

    // -------------------------------------------------------------------------
    // 初期化
    // -------------------------------------------------------------------------
    void LambertApp::Initialize(HWND hwnd, UINT width, UINT height)
    {
        m_hwnd   = hwnd;
        m_width  = std::max(width, 1u);
        m_height = std::max(height, 1u);

        CreateDevice();
        CreateCommandObjects();
        CreateSwapChain();
        CreateDescriptorHeaps();
        CreateSizeDependentResources();
        CreatePipeline();
        CreateMeshes();
        CreateConstantBuffer();
    }

    void LambertApp::CreateDevice()
    {
        UINT factoryFlags = 0;
#if defined(_DEBUG)
        // デバッグレイヤーを有効化 (Graphics Tools がインストールされていれば)
        {
            ComPtr<ID3D12Debug> debug;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
            {
                debug->EnableDebugLayer();
                factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
            }
        }
#endif
        ThrowIfFailed(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&m_factory)), "CreateDXGIFactory2");

        // ハードウェアアダプターを探す (高性能 GPU を優先)
        ComPtr<IDXGIFactory6> factory6;
        if (SUCCEEDED(m_factory.As(&factory6)))
        {
            ComPtr<IDXGIAdapter1> adapter;
            for (UINT i = 0;
                 factory6->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                      IID_PPV_ARGS(&adapter)) != DXGI_ERROR_NOT_FOUND;
                 ++i)
            {
                DXGI_ADAPTER_DESC1 desc;
                adapter->GetDesc1(&desc);
                if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
                    continue;
                if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device))))
                    break;
            }
        }

        // 見つからなければ WARP (ソフトウェアレンダラー) にフォールバック
        if (!m_device)
        {
            ComPtr<IDXGIAdapter> warp;
            ThrowIfFailed(m_factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)), "EnumWarpAdapter");
            ThrowIfFailed(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device)),
                          "D3D12CreateDevice (WARP)");
        }
    }

    void LambertApp::CreateCommandObjects()
    {
        D3D12_COMMAND_QUEUE_DESC queueDesc = {};
        queueDesc.Type  = D3D12_COMMAND_LIST_TYPE_DIRECT;
        queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
        ThrowIfFailed(m_device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_commandQueue)), "CreateCommandQueue");

        for (UINT i = 0; i < kFrameCount; ++i)
        {
            ThrowIfFailed(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                           IID_PPV_ARGS(&m_commandAllocators[i])),
                          "CreateCommandAllocator");
        }

        ThrowIfFailed(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_commandAllocators[0].Get(),
                                                  nullptr, IID_PPV_ARGS(&m_commandList)),
                      "CreateCommandList");
        ThrowIfFailed(m_commandList->Close(), "CommandList::Close");

        ThrowIfFailed(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)), "CreateFence");
        m_fenceValues[0] = 1;
        m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!m_fenceEvent)
            ThrowIfFailed(HRESULT_FROM_WIN32(GetLastError()), "CreateEvent");
    }

    void LambertApp::CreateSwapChain()
    {
        DXGI_SWAP_CHAIN_DESC1 desc = {};
        desc.Width            = m_width;
        desc.Height           = m_height;
        desc.Format           = kBackBufferFormat;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage      = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount      = kFrameCount;
        desc.SwapEffect       = DXGI_SWAP_EFFECT_FLIP_DISCARD;

        ComPtr<IDXGISwapChain1> swapChain1;
        ThrowIfFailed(m_factory->CreateSwapChainForHwnd(m_commandQueue.Get(), m_hwnd, &desc, nullptr, nullptr,
                                                        &swapChain1),
                      "CreateSwapChainForHwnd");
        // Alt+Enter によるフルスクリーン切り替えは無効化
        m_factory->MakeWindowAssociation(m_hwnd, DXGI_MWA_NO_ALT_ENTER);
        ThrowIfFailed(swapChain1.As(&m_swapChain), "QueryInterface IDXGISwapChain3");
        m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
    }

    void LambertApp::CreateDescriptorHeaps()
    {
        D3D12_DESCRIPTOR_HEAP_DESC rtvDesc = {};
        rtvDesc.NumDescriptors = kFrameCount;
        rtvDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        ThrowIfFailed(m_device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&m_rtvHeap)), "CreateDescriptorHeap RTV");
        m_rtvDescriptorSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

        D3D12_DESCRIPTOR_HEAP_DESC dsvDesc = {};
        dsvDesc.NumDescriptors = 1;
        dsvDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        ThrowIfFailed(m_device->CreateDescriptorHeap(&dsvDesc, IID_PPV_ARGS(&m_dsvHeap)), "CreateDescriptorHeap DSV");
    }

    // バックバッファの RTV と深度バッファを (再) 作成する
    void LambertApp::CreateSizeDependentResources()
    {
        D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
        for (UINT i = 0; i < kFrameCount; ++i)
        {
            ThrowIfFailed(m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_renderTargets[i])), "SwapChain::GetBuffer");
            m_device->CreateRenderTargetView(m_renderTargets[i].Get(), nullptr, rtv);
            rtv.ptr += m_rtvDescriptorSize;
        }

        D3D12_HEAP_PROPERTIES heapProps = {};
        heapProps.Type = D3D12_HEAP_TYPE_DEFAULT;

        D3D12_RESOURCE_DESC depthDesc = {};
        depthDesc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        depthDesc.Width            = m_width;
        depthDesc.Height           = m_height;
        depthDesc.DepthOrArraySize = 1;
        depthDesc.MipLevels        = 1;
        depthDesc.Format           = kDepthFormat;
        depthDesc.SampleDesc.Count = 1;
        depthDesc.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        depthDesc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

        D3D12_CLEAR_VALUE clear = {};
        clear.Format             = kDepthFormat;
        clear.DepthStencil.Depth = 1.0f;

        ThrowIfFailed(m_device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &depthDesc,
                                                        D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear,
                                                        IID_PPV_ARGS(&m_depthBuffer)),
                      "CreateCommittedResource (depth)");

        D3D12_DEPTH_STENCIL_VIEW_DESC dsv = {};
        dsv.Format        = kDepthFormat;
        dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        m_device->CreateDepthStencilView(m_depthBuffer.Get(), &dsv, m_dsvHeap->GetCPUDescriptorHandleForHeapStart());
    }

    void LambertApp::CreatePipeline()
    {
        // ルートシグネチャ: b0 にルート CBV を 1 つ
        D3D12_ROOT_PARAMETER param = {};
        param.ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
        param.Descriptor.ShaderRegister = 0;
        param.Descriptor.RegisterSpace  = 0;
        param.ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC rsDesc = {};
        rsDesc.NumParameters = 1;
        rsDesc.pParameters   = &param;
        rsDesc.Flags         = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

        ComPtr<ID3DBlob> signature;
        ComPtr<ID3DBlob> error;
        HRESULT hr = D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &signature, &error);
        if (FAILED(hr) && error)
            OutputDebugStringA(static_cast<const char*>(error->GetBufferPointer()));
        ThrowIfFailed(hr, "D3D12SerializeRootSignature");
        ThrowIfFailed(m_device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                                    IID_PPV_ARGS(&m_rootSignature)),
                      "CreateRootSignature");

        // 入力レイアウト
        const D3D12_INPUT_ELEMENT_DESC inputLayout[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, position),
              D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, normal),
              D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        };

        // パイプラインステート
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso = {};
        pso.InputLayout    = { inputLayout, _countof(inputLayout) };
        pso.pRootSignature = m_rootSignature.Get();
        pso.VS             = { g_LambertVS, sizeof(g_LambertVS) };
        pso.PS             = { g_LambertPS, sizeof(g_LambertPS) };

        pso.RasterizerState.FillMode              = D3D12_FILL_MODE_SOLID;
        pso.RasterizerState.CullMode              = D3D12_CULL_MODE_BACK;
        pso.RasterizerState.FrontCounterClockwise = FALSE;
        pso.RasterizerState.DepthClipEnable       = TRUE;

        pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

        pso.DepthStencilState.DepthEnable    = TRUE;
        pso.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        pso.DepthStencilState.DepthFunc      = D3D12_COMPARISON_FUNC_LESS;

        pso.SampleMask            = UINT_MAX;
        pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pso.NumRenderTargets      = 1;
        pso.RTVFormats[0]         = kBackBufferFormat;
        pso.DSVFormat             = kDepthFormat;
        pso.SampleDesc.Count      = 1;

        ThrowIfFailed(m_device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&m_pipelineState)),
                      "CreateGraphicsPipelineState");
    }

    ComPtr<ID3D12Resource> LambertApp::CreateUploadBuffer(UINT64 size, const void* initData)
    {
        D3D12_HEAP_PROPERTIES heapProps = {};
        heapProps.Type = D3D12_HEAP_TYPE_UPLOAD;

        D3D12_RESOURCE_DESC desc = {};
        desc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width            = size;
        desc.Height           = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels        = 1;
        desc.Format           = DXGI_FORMAT_UNKNOWN;
        desc.SampleDesc.Count = 1;
        desc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        ComPtr<ID3D12Resource> buffer;
        ThrowIfFailed(m_device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &desc,
                                                        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                        IID_PPV_ARGS(&buffer)),
                      "CreateCommittedResource (upload)");

        if (initData)
        {
            void* mapped = nullptr;
            D3D12_RANGE readRange = { 0, 0 }; // CPU からは読まない
            ThrowIfFailed(buffer->Map(0, &readRange, &mapped), "Map");
            std::memcpy(mapped, initData, static_cast<size_t>(size));
            buffer->Unmap(0, nullptr);
        }
        return buffer;
    }

    // サンプルを簡潔にするため、頂点/インデックスバッファはアップロードヒープに直接置く
    Mesh LambertApp::CreateMesh(const std::vector<Vertex>& vertices, const std::vector<uint16_t>& indices)
    {
        Mesh mesh;
        const UINT vbSize = static_cast<UINT>(vertices.size() * sizeof(Vertex));
        const UINT ibSize = static_cast<UINT>(indices.size() * sizeof(uint16_t));

        mesh.vertexBuffer = CreateUploadBuffer(vbSize, vertices.data());
        mesh.indexBuffer  = CreateUploadBuffer(ibSize, indices.data());

        mesh.vbv.BufferLocation = mesh.vertexBuffer->GetGPUVirtualAddress();
        mesh.vbv.SizeInBytes    = vbSize;
        mesh.vbv.StrideInBytes  = sizeof(Vertex);

        mesh.ibv.BufferLocation = mesh.indexBuffer->GetGPUVirtualAddress();
        mesh.ibv.SizeInBytes    = ibSize;
        mesh.ibv.Format         = DXGI_FORMAT_R16_UINT;

        mesh.indexCount = static_cast<UINT>(indices.size());
        return mesh;
    }

    void LambertApp::CreateMeshes()
    {
        std::vector<Vertex>   vertices;
        std::vector<uint16_t> indices;

        BuildSphere(1.0f, 64, 32, vertices, indices);
        m_sphere = CreateMesh(vertices, indices);

        BuildCube(1.4f, vertices, indices);
        m_cube = CreateMesh(vertices, indices);
    }

    void LambertApp::CreateConstantBuffer()
    {
        const UINT64 size = static_cast<UINT64>(kConstantBufferStride) * kFrameCount * kObjectCount;
        m_constantBuffer = CreateUploadBuffer(size, nullptr);

        // アップロードヒープは永続的にマップしたままで良い
        D3D12_RANGE readRange = { 0, 0 };
        ThrowIfFailed(m_constantBuffer->Map(0, &readRange, reinterpret_cast<void**>(&m_cbMapped)), "Map (CB)");
    }

    // -------------------------------------------------------------------------
    // 更新
    // -------------------------------------------------------------------------
    void LambertApp::OnKeyDown(WPARAM key)
    {
        if (key == VK_SPACE)
            m_autoRotate = !m_autoRotate;
    }

    void LambertApp::Update(float dt)
    {
        m_keyLeft  = (GetAsyncKeyState(VK_LEFT)  & 0x8000) != 0;
        m_keyRight = (GetAsyncKeyState(VK_RIGHT) & 0x8000) != 0;
        m_keyUp    = (GetAsyncKeyState(VK_UP)    & 0x8000) != 0;
        m_keyDown  = (GetAsyncKeyState(VK_DOWN)  & 0x8000) != 0;

        const float lightSpeed = XMConvertToRadians(90.0f); // 90 度/秒
        if (GetForegroundWindow() == m_hwnd)
        {
            if (m_keyLeft)  m_lightYaw   -= lightSpeed * dt;
            if (m_keyRight) m_lightYaw   += lightSpeed * dt;
            if (m_keyUp)    m_lightPitch += lightSpeed * dt;
            if (m_keyDown)  m_lightPitch -= lightSpeed * dt;
        }
        m_lightPitch = std::clamp(m_lightPitch, XMConvertToRadians(-89.0f), XMConvertToRadians(89.0f));

        if (m_autoRotate)
            m_objectAngle += XMConvertToRadians(30.0f) * dt;
    }

    // -------------------------------------------------------------------------
    // 描画
    // -------------------------------------------------------------------------
    void LambertApp::Render()
    {
        // --- 定数バッファの更新 ------------------------------------------------
        const float aspect = static_cast<float>(m_width) / static_cast<float>(m_height);
        const XMMATRIX view = XMMatrixLookAtLH(XMVectorSet(0.0f, 1.5f, -5.0f, 1.0f),
                                               XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f),
                                               XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
        const XMMATRIX proj = XMMatrixPerspectiveFovLH(XMConvertToRadians(45.0f), aspect, 0.1f, 100.0f);
        const XMMATRIX viewProj = view * proj;

        // 光源へ向かう方向 (yaw / pitch) から、光の「進行方向」を求める
        const XMFLOAT3 toLight(std::cos(m_lightPitch) * std::sin(m_lightYaw),
                               std::sin(m_lightPitch),
                               -std::cos(m_lightPitch) * std::cos(m_lightYaw));
        const XMFLOAT4 lightDir(-toLight.x, -toLight.y, -toLight.z, 0.0f);

        const XMMATRIX worlds[kObjectCount] = {
            XMMatrixRotationY(m_objectAngle) * XMMatrixTranslation(-1.3f, 0.0f, 0.0f),
            XMMatrixRotationX(m_objectAngle * 0.7f) * XMMatrixRotationY(m_objectAngle) *
                XMMatrixTranslation(1.3f, 0.0f, 0.0f),
        };
        const XMFLOAT4 albedos[kObjectCount] = {
            XMFLOAT4(0.90f, 0.35f, 0.25f, 1.0f), // 球: 赤系
            XMFLOAT4(0.30f, 0.60f, 0.90f, 1.0f), // 立方体: 青系
        };

        for (UINT obj = 0; obj < kObjectCount; ++obj)
        {
            SceneConstants cb = {};
            // HLSL 側は column_major なので転置して渡す
            XMStoreFloat4x4(&cb.world, XMMatrixTranspose(worlds[obj]));
            const XMMATRIX invTranspose = XMMatrixTranspose(XMMatrixInverse(nullptr, worlds[obj]));
            XMStoreFloat4x4(&cb.worldInvTranspose, XMMatrixTranspose(invTranspose));
            XMStoreFloat4x4(&cb.viewProj, XMMatrixTranspose(viewProj));
            cb.lightDir   = lightDir;
            cb.lightColor = XMFLOAT4(1.0f, 1.0f, 1.0f, 1.0f);
            cb.albedo     = albedos[obj];
            cb.ambient    = XMFLOAT4(0.08f, 0.08f, 0.10f, 1.0f);

            const UINT slot = m_frameIndex * kObjectCount + obj;
            std::memcpy(m_cbMapped + static_cast<size_t>(slot) * kConstantBufferStride, &cb, sizeof(cb));
        }

        // --- コマンドの記録 ----------------------------------------------------
        ThrowIfFailed(m_commandAllocators[m_frameIndex]->Reset(), "CommandAllocator::Reset");
        ThrowIfFailed(m_commandList->Reset(m_commandAllocators[m_frameIndex].Get(), m_pipelineState.Get()),
                      "CommandList::Reset");

        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource   = m_renderTargets[m_frameIndex].Get();
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_RENDER_TARGET;
        m_commandList->ResourceBarrier(1, &barrier);

        D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += static_cast<SIZE_T>(m_frameIndex) * m_rtvDescriptorSize;
        const D3D12_CPU_DESCRIPTOR_HANDLE dsv = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();

        const float clearColor[] = { 0.10f, 0.12f, 0.16f, 1.0f };
        m_commandList->ClearRenderTargetView(rtv, clearColor, 0, nullptr);
        m_commandList->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
        m_commandList->OMSetRenderTargets(1, &rtv, FALSE, &dsv);

        const D3D12_VIEWPORT viewport = { 0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height),
                                          0.0f, 1.0f };
        const D3D12_RECT scissor = { 0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height) };
        m_commandList->RSSetViewports(1, &viewport);
        m_commandList->RSSetScissorRects(1, &scissor);

        m_commandList->SetGraphicsRootSignature(m_rootSignature.Get());
        m_commandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

        const Mesh* meshes[kObjectCount] = { &m_sphere, &m_cube };
        for (UINT obj = 0; obj < kObjectCount; ++obj)
        {
            const UINT slot = m_frameIndex * kObjectCount + obj;
            m_commandList->SetGraphicsRootConstantBufferView(
                0, m_constantBuffer->GetGPUVirtualAddress() + static_cast<UINT64>(slot) * kConstantBufferStride);
            m_commandList->IASetVertexBuffers(0, 1, &meshes[obj]->vbv);
            m_commandList->IASetIndexBuffer(&meshes[obj]->ibv);
            m_commandList->DrawIndexedInstanced(meshes[obj]->indexCount, 1, 0, 0, 0);
        }

        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_PRESENT;
        m_commandList->ResourceBarrier(1, &barrier);

        ThrowIfFailed(m_commandList->Close(), "CommandList::Close");

        // --- 実行と表示 --------------------------------------------------------
        ID3D12CommandList* lists[] = { m_commandList.Get() };
        m_commandQueue->ExecuteCommandLists(1, lists);
        ThrowIfFailed(m_swapChain->Present(1, 0), "SwapChain::Present");

        MoveToNextFrame();
    }

    // -------------------------------------------------------------------------
    // 同期
    // -------------------------------------------------------------------------

    // GPU の処理がすべて完了するまで待つ
    void LambertApp::WaitForGpu()
    {
        ThrowIfFailed(m_commandQueue->Signal(m_fence.Get(), m_fenceValues[m_frameIndex]), "Signal");
        ThrowIfFailed(m_fence->SetEventOnCompletion(m_fenceValues[m_frameIndex], m_fenceEvent), "SetEventOnCompletion");
        WaitForSingleObjectEx(m_fenceEvent, INFINITE, FALSE);
        ++m_fenceValues[m_frameIndex];
    }

    // 次のフレームのバックバッファが使えるようになるまで待つ
    void LambertApp::MoveToNextFrame()
    {
        const UINT64 currentValue = m_fenceValues[m_frameIndex];
        ThrowIfFailed(m_commandQueue->Signal(m_fence.Get(), currentValue), "Signal");

        m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();

        if (m_fence->GetCompletedValue() < m_fenceValues[m_frameIndex])
        {
            ThrowIfFailed(m_fence->SetEventOnCompletion(m_fenceValues[m_frameIndex], m_fenceEvent),
                          "SetEventOnCompletion");
            WaitForSingleObjectEx(m_fenceEvent, INFINITE, FALSE);
        }
        m_fenceValues[m_frameIndex] = currentValue + 1;
    }

    // -------------------------------------------------------------------------
    // リサイズ / 終了
    // -------------------------------------------------------------------------
    void LambertApp::Resize(UINT width, UINT height)
    {
        if (!m_device || width == 0 || height == 0)
            return;
        if (width == m_width && height == m_height)
            return;

        WaitForGpu();

        for (UINT i = 0; i < kFrameCount; ++i)
        {
            m_renderTargets[i].Reset();
            m_fenceValues[i] = m_fenceValues[m_frameIndex];
        }
        m_depthBuffer.Reset();

        DXGI_SWAP_CHAIN_DESC1 desc = {};
        m_swapChain->GetDesc1(&desc);
        ThrowIfFailed(m_swapChain->ResizeBuffers(kFrameCount, width, height, desc.Format, desc.Flags),
                      "ResizeBuffers");

        m_width      = width;
        m_height     = height;
        m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
        CreateSizeDependentResources();
    }

    void LambertApp::Shutdown()
    {
        if (m_device)
            WaitForGpu();
        if (m_constantBuffer && m_cbMapped)
        {
            m_constantBuffer->Unmap(0, nullptr);
            m_cbMapped = nullptr;
        }
        if (m_fenceEvent)
        {
            CloseHandle(m_fenceEvent);
            m_fenceEvent = nullptr;
        }
    }

    // =========================================================================
    // ウィンドウ
    // =========================================================================
    LambertApp g_app;

    LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        switch (msg)
        {
        case WM_SIZE:
            if (g_app.IsInitialized() && wParam != SIZE_MINIMIZED)
                g_app.Resize(LOWORD(lParam), HIWORD(lParam));
            return 0;

        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE)
                DestroyWindow(hwnd);
            else
                g_app.OnKeyDown(wParam);
            return 0;

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
} // namespace

int WINAPI wWinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int nCmdShow)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    WNDCLASSEXW wc = {};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInstance;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"DX12LambertWindowClass";
    RegisterClassExW(&wc);

    RECT rect = { 0, 0, static_cast<LONG>(kInitWidth), static_cast<LONG>(kInitHeight) };
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, kWindowTitle, WS_OVERLAPPEDWINDOW,
                                CW_USEDEFAULT, CW_USEDEFAULT, rect.right - rect.left, rect.bottom - rect.top,
                                nullptr, nullptr, hInstance, nullptr);
    if (!hwnd)
        return 1;

    try
    {
        RECT client;
        GetClientRect(hwnd, &client);
        g_app.Initialize(hwnd, static_cast<UINT>(client.right - client.left),
                         static_cast<UINT>(client.bottom - client.top));
        ShowWindow(hwnd, nCmdShow);

        LARGE_INTEGER freq, prev, now;
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&prev);

        MSG msg = {};
        while (msg.message != WM_QUIT)
        {
            if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                continue;
            }

            QueryPerformanceCounter(&now);
            const float dt = static_cast<float>(now.QuadPart - prev.QuadPart) / static_cast<float>(freq.QuadPart);
            prev = now;

            g_app.Update(std::min(dt, 0.1f));
            g_app.Render();
        }

        g_app.Shutdown();
        return static_cast<int>(msg.wParam);
    }
    catch (const std::exception& e)
    {
        try { g_app.Shutdown(); } catch (...) {}
        MessageBoxA(nullptr, e.what(), "DX12_Lambert - Error", MB_OK | MB_ICONERROR);
        return 1;
    }
}
