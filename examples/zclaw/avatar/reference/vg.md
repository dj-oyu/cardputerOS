# vg でグラデーションのある形を描く

[公式の Vector Graphics](https://shapoco.github.io/shapo-gfx/ref/gfx2d/vg.html) ・ [同梱の vg.hpp](../../../../third_party/shapo-gfx/include/shapoco/gfx2d/vg.hpp) ・ [実行例の paintWing](examples.cpp)

## 最小の手順

以下の C++ は描画先を設定済みの Graphics2D を受け取る。名前空間は `shapoco::gfx2d`。原点の上下に二次ベジェ曲線を1本ずつ引き、葉のような形にする。

```cpp
uint8_t ops[4];
float xy[10];
vg::PathBuilder b(ops, 4, xy, 10);
b.moveTo(-24, 0).quadTo(0, -28, 24, 0)
 .quadTo(0, 28, -24, 0).close();
if (b.overflowed()) return false;

const vg::GradientStop stops[] = {
    {0.f, makeColor(255, 240, 142)},
    {1.f, makeColor(243, 63, 116)}
};
const auto grad = vg::linearGradient({0, -14}, {0, 14}, stops, 2);
const auto saved = g.fillBrush();
g.setFillBrush(vg::gradientBrush(&grad));
g.fillPath(b.path());
g.setFillBrush(saved);
```

曲線の制御点は ±28 だが、実際の輪郭の頂点は ±14。色の両端を輪郭に合わせると上から下まで色を使い切れる。

| 操作 | 用途 |
|---|---|
| `moveTo`、`lineTo` | 開始点と直線。各2座標 |
| `quadTo`、`cubicTo` | 制御点1個または2個を使う曲線。各4または6座標 |
| `close`、`path` | 輪郭を閉じてパスを取得。穴を開けるなら塗り規則も確認 |
| `linearGradient`、`radialGradient` | 始点と終点、または中心と半径で色の範囲を決める |
| `setFillBrush`、`setStrokeBrush` | 塗りと輪郭のブラシを別々に設定 |
| `fillPath`、`strokePath`、`drawPath` | 塗り、輪郭、塗りと輪郭の順に両方 |

## バッファと座標

- 命令数と座標の float 数を別々に確保する。容量を超える命令は捨てられるため、描画前に `overflowed()` を調べる。
- Path は命令列と座標列、Brush は Gradient、Gradient は色停止点を参照する。描画を終えるまで保持し、ローカル変数を指したままのブラシを残さない。
- グラデーションは変換前のローカル座標で定義する。[rig](rig.md) の行列を適用すると色も形と一緒に動く。
- バンド描画ではフレーム内の Y をバンドの開始行だけ戻す。グラデーションの始点と終点を各バンドの高さから作り直すと継ぎ目が出る。

## Companion での使い分け

この例はネイティブ C++ の API。B1 の [citySky](../shared/city.js) は静的な空を RGB565 にキャッシュし、[raster.js](../shared/raster.js) は夕日の行ごとの位置を更新する。JS の drawIndexed は [CardputerOS の拡張](../README.md#rgb565-の透過合成)。同じ関数名で VG のパスを JS から直接渡す機能はない。

[動作確認](README.md) では、葉の内側の上下が異なる色になり、外側が背景のまま残ることを確認する。
