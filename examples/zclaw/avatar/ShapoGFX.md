# avatar_sora で読む ShapoGFX 2D

[公式リファレンス](https://shapoco.github.io/shapo-gfx/ref/) と照らし合わせて、[avatar_sora](characters/avatar_sora.js) と [共通の背景](shared/city.js) を追うためのメモ。組み込み版は [1.27.0](../../../third_party/shapo-gfx/include/shapoco/gfx2d/version.hpp)。使える機能は [ビルド設定](../../../third_party/shapo-gfx/cz-shapo-config.h) で確認する。RGB565 のみ有効で、変換・合成・カラーキー・アンチエイリアス・リグを有効化している。

実行例は [StripQueue](reference/strip-queue.md)、[vg](reference/vg.md)、[rig](reference/rig.md) と [QEMU 試験手順](reference/README.md) にまとめた。

rig で決めた姿勢から各パーツを Canvas に合成する処理は [スプライトの補間と実測](reference/sprite.md) を参照。

## 1. 描画先を用意する

[Surface と Texture](https://shapoco.github.io/shapo-gfx/ref/gfx2d/surface.html) の区別から始める。書き込み先が Surface、読み取り側が Texture。makeSurface は渡された画素メモリを参照するので、使用中はその領域を保持する。

[shapo_bridge.cpp](../../../gui/shapo/shapo_bridge.cpp) の shapo_init_slot が Graphics2D の作業領域を初期化する。cz_shapo_wrap は RGB565 のバッファを makeSurface で包み、setTarget で設定する。描画先を変えるとクリップがリセットされるため、必要なクリップはその後に設定する。[Graphics2D の状態と描画先](https://shapoco.github.io/shapo-gfx/ref/gfx2d/graphics2d.html)

## 2. 空を描き、背景を再利用する

[city.js](shared/city.js) の citySky はグラデーションを横1行ずつ描き、太陽と月を重ねる。rect は Canvas の fillRect、dot は fillCircle を呼ぶ。例えば次の1行は描画先 c の座標 (20, 30) から幅40、高さ1の帯を描く。

```js
c.fillRect(20, 30, 40, 1, 0xfffadd);
```

[ui.js](../../../lib/node/sd/ui.js) → [animation.h](../../../lib/node/animation.h) の node_surface → cz_shapo_fill_rect → Graphics2D::fillRect の順で追える。JS の色入力は RGB888。組み込み側で RGB565 に量子化する。任意の曲線やブラシを C++ で試す場合は [ベクター描画](https://shapoco.github.io/shapo-gfx/ref/gfx2d/vg.html) の fillPath と strokePath を参照する。

skyline は時刻区分や高さが変わると静的な空と街を作り直す。各フレームは空をコピーし、光芒、雲、街、反射やハレーション、吹き出しの順で合成する。動かない輪郭の計算は citySky に置く。[性能ガイド](https://shapoco.github.io/shapo-gfx/ref/performance_tuning.html)

## 3. 合成方法を選ぶ

| avatar_sora の処理 | 実装 |
|---|---|
| 昼の光芒 | cz_shapo_fill_triangle_f が setBlend、fillTriangle を呼び、描画後に不透明度を255に戻す |
| 街と吹き出し | CardputerOS の drawKeyed が RGB565 のゼロを透明としてスキップする |
| 雲の光と影 | CardputerOS の drawIndexed が厚みと4×4画素ごとの照明から [LUT](README.md#rgb565-の透過合成) を選ぶ |
| キャラクター画像 | [sprite.h](../../../lib/node/sprite.h) がパーツの画素を変換・合成する |

drawKeyed と drawIndexed はこの Canvas の拡張。ShapoGFX 本体の画像描画では Graphics2D の drawImage、setColorKey、setBlend を参照する。

## 4. 骨格と描画を分けて追う

[公式の 2D Rig](https://shapoco.github.io/shapo-gfx/ref/gfx2d/rig.html) の Instance は、init で骨格と作業領域を受け取り、pose で指定フレームの姿勢を求める。avatar_sora は [motion.js](shared/motion.js) の createRig で用意した隣り合う2キーと補間位置を Canvas の poseRig に渡す。[rig_bridge.cpp](../../../gui/shapo/rig_bridge.cpp) が BoneTimeline を設定し、slotAt と boneTransform で描画順と変換を取り出す。JS 側がパーツの拡縮、髪の遅れ、イヤーカップの見え方を調整する。

顔の支点は `node examples/zclaw/avatar/face-test.mjs`、雲の厚みと遮蔽は `node examples/zclaw/avatar/sky-test.mjs` で確認できる。QEMU 収録と合成の比較手順は [README](README.md) にある。

## 5. 行の変形とバンド描画

夕日の試作は [raster.js](shared/raster.js) の rasterOffset で横一列ずつ位置をずらす。描画先は Canvas 全体。[view.c](../../../lib/node/view.c) は描画完了後に更新範囲を front にコピーし、UI が表示する。avatar_sora は毎フレーム背景全体を復元するため、通常の更新範囲も Canvas 全体になる。

[公式の StripQueue](https://shapoco.github.io/shapo-gfx/ref/gfx2d/strip_queue.html) と [同梱ヘッダ](../../../third_party/shapo-gfx/include/shapoco/gfx2d/strip_queue.hpp) は、帯ごとに Surface を取得し、描画後に commit し、転送完了時に sent で再利用する仕組み。[avatar_sora での比較](reference/strip-queue.md) では、帯ごとに描いた結果が全画素一致した一方、RAM への同期コピーを含む描画時間が全構成で増えた。通常の Companion は全面描画を継続する。
