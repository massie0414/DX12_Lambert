# DX12_Lambert

DirectX 12 で **拡散反射（Lambert 反射）** によるライティングを行うサンプルプログラムです。
平行光源に照らされた球と立方体を、ピクセルシェーダーで Lambert の余弦則を使って陰影付けします。

![スクリーンショット](docs/screenshot.png)

## Lambert 反射とは

Lambert 反射は、光があらゆる方向へ均等に散乱する理想的なつや消し面（完全拡散反射面）のモデルです。
面の明るさは、**面の法線と光源方向のなす角の余弦（cos）** に比例します。

```
Diffuse = Albedo × LightColor × max(dot(N, L), 0)
```

| 記号 | 意味 |
| --- | --- |
| `N` | 表面の法線ベクトル（正規化済み） |
| `L` | 表面から光源へ向かうベクトル（正規化済み） |
| `Albedo` | 物体の拡散反射色 |
| `LightColor` | 光の色・強さ |

- 光が正面から当たる（`N` と `L` が同じ向き）ほど明るくなります。
- 斜めになるほど暗くなり、裏側（`dot(N, L) < 0`）では 0 になります。
- 視点の位置には依存しないため、どこから見ても同じ明るさに見えます。

このサンプルでは、影側が真っ黒にならないよう、わずかな環境光（Ambient）を加えています。

```hlsl
float3 N = normalize(input.worldNormal);
float3 L = normalize(-gLightDir.xyz);
float  NdotL   = saturate(dot(N, L));
float3 diffuse = gAlbedo.rgb * gLightColor.rgb * NdotL;
float3 ambient = gAlbedo.rgb * gAmbient.rgb;
return float4(diffuse + ambient, 1.0f);
```

## 動作環境

- Windows 10 / 11（64bit）
- DirectX 12 対応 GPU（見つからない場合は WARP ソフトウェアレンダラーで動作します）
- Visual Studio 2026
  - ワークロード「**C++ によるデスクトップ開発**」
  - Windows 10/11 SDK（10.0 系の最新版）
  - プラットフォームツールセット **v145**

## ビルド方法

### Visual Studio から

1. `DX12_Lambert.sln` を Visual Studio 2026 で開きます。
2. 構成を `Debug` または `Release`、プラットフォームを `x64` にします。
3. `F5`（デバッグ実行）または `Ctrl+F5`（デバッグなしで実行）を押します。

### コマンドラインから

「Developer PowerShell for VS 2026」などで次を実行します。

```powershell
msbuild DX12_Lambert.sln /p:Configuration=Release /p:Platform=x64
```

実行ファイルは `bin\x64\<構成>\DX12_Lambert.exe` に出力されます。

シェーダー（`.hlsl`）はビルド時に Visual Studio の HLSL コンパイラ（FXC, Shader Model 5.1）で
バイトコードのヘッダーファイルに変換され、実行ファイルに埋め込まれます。
そのため、実行時にシェーダーファイルを配置する必要はありません。

## 操作方法

| キー | 動作 |
| --- | --- |
| `←` / `→` | 光源の方向を水平方向に回転 |
| `↑` / `↓` | 光源の高さを変更 |
| `Space` | 物体の自動回転の ON / OFF |
| `Esc` | 終了 |

光源の向きを変えると、明るい面・暗い面が変化する様子を確認できます。

## ファイル構成

```
DX12_Lambert/
├── DX12_Lambert.sln               ソリューションファイル
├── README.md
├── docs/
│   └── screenshot.png
└── DX12_Lambert/
    ├── DX12_Lambert.vcxproj       プロジェクトファイル
    ├── DX12_Lambert.vcxproj.filters
    ├── main.cpp                   ウィンドウ作成・D3D12 初期化・描画ループ
    ├── Lambert.hlsli              シェーダー共通定義（定数バッファ・入出力構造体）
    ├── LambertVS.hlsl             頂点シェーダー（座標変換・法線のワールド変換）
    └── LambertPS.hlsl             ピクセルシェーダー（Lambert 拡散反射の計算）
```

## 実装のポイント

- **法線の変換**: 法線はワールド行列の逆転置行列で変換しています（非一様スケールでも正しい向きを保つため）。
- **ピクセル単位のライティング**: 補間された法線をピクセルシェーダーで再正規化してから `dot(N, L)` を計算しています。
- **定数バッファ**: ルート CBV を 1 つ使用し、フレーム数 × オブジェクト数ぶんの領域（256 バイト境界）を
  アップロードヒープ上に確保して、永続的にマップしています。
- **フレーム同期**: ダブルバッファリングとフェンスで、GPU が使用中のリソースを上書きしないようにしています。
- **ウィンドウのリサイズ**: スワップチェーンと深度バッファを作り直して対応しています。
- **デバッグレイヤー**: Debug ビルドでは D3D12 デバッグレイヤーを有効にします
  （「グラフィックス ツール」がインストールされている場合）。
