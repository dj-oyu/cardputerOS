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

上の例はネイティブ C++ 用。avatar_sora の [citySky](../shared/city.js) は静的な空を RGB565 にキャッシュし、[raster.js](../shared/raster.js) は夕日の行ごとの位置を更新する。JS の drawIndexed は [CardputerOS の拡張](../README.md#rgb565-の透過合成)。

[動作確認](README.md) では、葉の内側の上下が異なる色になり、外側が背景のまま残ることを確認する。

## avatar_sora で rig と vg をつなぐ

Canvas の `strokeQuad` は始点、制御点、終点、線幅、RGB を取り、両端を丸めた二次ベジェを1本描く。座標は1/16 px、幅は1/4 px刻みで最大63.75 px。幅が0なら描画しない。カーネルと SD 側の ui.js を一緒に更新する。

```js
ctx.strokeQuad(39, 4, 56.37, 25.5, 58, 47, 9, 0x091032);
```

[avatar_sora.js](../characters/avatar_sora.js) はヘッドバンド左右のボーン3・4に対して、奥行き −3 の弧を投影する。従来の正弦曲線と両端・中点が一致するように制御点を決めた。[faceTrim](../shared/motion.js) はボーンの座標変換を適用し、外枠を1本描く。内側は t=0.625 でド・カステリョ法により2分割して橙と青をつなぐ。左右合計6本。髪や耳当てとの前後関係はスロット順で維持する。

[C++ ブリッジ](../../../../gui/shapo/shapo_bridge.cpp) は命令2個と座標6個の固定領域で PathBuilder を作り、strokePath の後に線のブラシとスタイルを戻す。帯に再生するときは3点の Y すべてから帯の先頭行×16を引く。

### 昼の QEMU 比較

[試験手順](README.md) の昼を変更前後で各1回実行。先頭4枚を除く64枚の中央値。変更前はコミット e30d9b6 の avatar_sora に同じ計測を追加した。画面内の円を横線に分解していたため、100個の円を置き換えた効果が命令数に大きく表れた。

| 指標 | 円の重ね描き | vg |
|---|---:|---:|
| 画面への命令数 | 824.5 | 130.5 |
| JS・姿勢計算・命令記録を含む描画時間 | 18,189.5 µs | 11,667 µs |
| 同じ命令を全面に再生して RAM にコピー | 5,152.5 µs | 5,178 µs |

主な短縮は命令を作って渡す段階にある。記録の負荷も減るため、通常版の短縮率はこの値から決められない。新しい輪郭は旧版とわずかに異なる。新しい命令列では68枚とも全面と全5種類の帯で画素が一致した。
