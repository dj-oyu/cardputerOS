# rig で親子の動きを作る

[公式の 2D Rig](https://shapoco.github.io/shapo-gfx/ref/gfx2d/rig.html) ・ [同梱の rig.hpp](../../../../third_party/shapo-gfx/include/shapoco/gfx2d/rig.hpp) ・ [C++ の最小例](examples.cpp) ・ [B1 の JS](../characters/B1.js)

## 親を動かすと子はどうなるか

作例では親ボーンを (64, 48) に置く。子ボーンは親から右に12px。親に0〜10フレームで右に20px進む平行移動トラックを設定する。10 fps の0.5秒時点では移動量が10pxなので、子の原点は (86, 48)。この位置で [vg の葉](vg.md) を描く。

| 順序 | API とデータ | 注意点 |
|---|---|---|
| 1 | `Bone` → `Slot` → `Armature` | 親を先に置き、根には `NO_PARENT`、等倍には両軸とも `SCALE_ONE` を設定 |
| 2 | `TranslateKey` → `BoneTimeline` → `Animation` | キーはフレーム順、トラックはボーンとチャンネルの順。Armature と Animation の signature を一致させる |
| 3 | `Instance::bytes(arm)`、`init(arm, memory, size)` | 必要サイズを確認。骨格データと作業領域は利用中保持する |
| 4 | `frameAt(clip, seconds, loop)`、`pose(clip, frame)` | 秒をフレームに変換する。端数は補間される。終端を保持するときは loop を false にする |
| 5 | `draw(g)` または `slotAt(i)` と `boneTransform(bone)` | 前者は登録素材を描く。後者は変換を取り出して独自に描く |
| 6 | `deinit()` | 作業領域を返す前に関連付けを解除する |

作例は後者。slot の defaultAttachment を -1 にして、計算した行列を `g.setTransform(world)` に渡す。続けて画面座標で別の図形を描く場合は変換を戻す。init と pose の成否は毎回確認する。対象バージョンで扱えない機能ビットも失敗の原因になる。

## B1 の2キー補間

[shared/motion.js](../shared/motion.js) の createRig と [rig_bridge.cpp](../../../../gui/shapo/rig_bridge.cpp) が JS からの入口。B1 は15本のボーンを使い、60分の1秒間隔の2姿勢を毎フレーム作っている。時間 t は秒、k はキー番号0または1。

```js
import {createRig} from "./shared/motion.js";
const {key,pose}=createRig(2);
function keys(k,t){
    key(k,0,-1,150,60,.12*Math.sin(t));
    key(k,1,0,12,0);
}
// Canvas を描画中に beginPose(ctx,t) で描画先を設定してから呼ぶ。
function childOrigin(t){
    const rows=pose(t,keys);
    // この例ではスロット順とボーン順が一致する。
    return [rows[12+7],rows[12+8]];
}
```

JS の poseRig は1〜24行の Float32Array を使う。1行12要素で、先頭は親番号、次の6要素は2キー分の x・y・回転ラジアン。残りは出力の x、y、cos、sin、スロット番号。出力は次の pose で上書きされる。毎フレームの割り当てを避けるなら上の例の配列を返す代わりに、値をその場で描画に使う。

B1 は顔ボーン7の下に両目8・9と口10を置く。顔の回転を子にもう一度掛けるとパーツがずれる。[face-test.mjs](../face-test.mjs) は1,800姿勢について顔のローカル座標を検証する。ネイティブの動作は [QEMU のテスト](README.md) で別に確認する。

StripQueue と併用する場合も、pose はフレーム全体で1回。各帯の描画では同じ世界行列を読み、帯の開始行だけ Y 座標を補正する。
