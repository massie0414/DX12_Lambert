// LambertPS.hlsl : ピクセルシェーダー (Lambert 拡散反射)
#include "Lambert.hlsli"

float4 PSMain(PSInput input) : SV_TARGET
{
    // 補間された法線は長さが 1 でなくなるので、ピクセルごとに正規化する
    float3 N = normalize(input.worldNormal);

    // 光源へ向かうベクトル (光の進行方向の逆)
    float3 L = normalize(-gLightDir.xyz);

    // Lambert の余弦則
    float NdotL = saturate(dot(N, L));
    float3 diffuse = gAlbedo.rgb * gLightColor.rgb * NdotL;

    // 環境光
    float3 ambient = gAlbedo.rgb * gAmbient.rgb;

    return float4(diffuse + ambient, 1.0f);
}
