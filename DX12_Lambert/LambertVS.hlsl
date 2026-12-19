// LambertVS.hlsl : 頂点シェーダー
#include "Lambert.hlsli"

PSInput VSMain(VSInput input)
{
    PSInput output;

    float4 worldPos = mul(float4(input.position, 1.0f), gWorld);
    output.position = mul(worldPos, gViewProj);

    // 法線はワールド行列の逆転置行列で変換する (非一様スケール対策)
    output.worldNormal = mul(float4(input.normal, 0.0f), gWorldInvTranspose).xyz;

    return output;
}
