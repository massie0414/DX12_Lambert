// =============================================================================
// Lambert.hlsli (VS / PS 共通定義)
//   拡散反射 (Lambert) ライティングのシェーダー
//
//   Lambert の余弦則:
//     Diffuse = Albedo * LightColor * max(dot(N, L), 0)
//       N : 表面の法線ベクトル (正規化済み)
//       L : 表面から光源へ向かうベクトル (正規化済み)
//
//   光が真上から当たる (N と L が同じ向き) ほど明るく、
//   斜めになるほど暗く、裏側 (dot < 0) では 0 になる。
// =============================================================================

cbuffer SceneConstants : register(b0)
{
    float4x4 gWorld;            // ワールド行列
    float4x4 gWorldInvTranspose; // 法線変換用 (ワールド行列の逆転置)
    float4x4 gViewProj;         // ビュー * プロジェクション行列
    float4   gLightDir;         // xyz: 光が「進む」方向 (ワールド空間)
    float4   gLightColor;       // rgb: 光の色 / 強さ
    float4   gAlbedo;           // rgb: 物体の拡散反射色
    float4   gAmbient;          // rgb: 環境光 (影側が真っ黒にならないように)
};

struct VSInput
{
    float3 position : POSITION;
    float3 normal   : NORMAL;
};

struct PSInput
{
    float4 position    : SV_POSITION;
    float3 worldNormal : NORMAL;
};

