# rig で親子の動きを作る

親子変換の次は [応用課題　クラゲと焚き火](rig-flow.md) で、時間差を持つ関節と複数のボーンで動かすメッシュを試せる。

[公式の 2D Rig](https://shapoco.github.io/shapo-gfx/ref/gfx2d/rig.html) ・ [同梱の rig.hpp](../../../../third_party/shapo-gfx/include/shapoco/gfx2d/rig.hpp) ・ [C++ の最小例](examples.cpp) ・ [avatar_sora の JS](../characters/avatar_sora.js)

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

## 共通の顔リグを使う

[createPortrait](../shared/portrait.js) は設定から ShapoGFX のボーンと素材一覧を作る。[avatar_fox](../characters/avatar_fox.js) は耳とキツネの輪郭に画像、目鼻に図形を使う。[avatar_sora](../characters/avatar_sora.js) は目、口、前髪、ゴーグルにも個別の曲面を使う。キャラクターのモジュールで一度だけ生成し、返された parts と draw をシーンに渡す。

```js
import {createPortrait} from "../shared/portrait.js";
const rig=createPortrait({
    motion(p,t){
        p.x=240; p.y=100; p.roll=0;
        p.yaw=.23*Math.sin(t); p.pitch=.10*Math.cos(t);
    },
    contour:{radius:72,depth:30,profile:[.8,1,1,1,.85]},
    layers:[
        {asset:"ear",pair:true,x:31,y:-21,z:-10,w:43,h:56,ay:.86},
        {kind:"skin",asset:"fox",z:24,w:121,h:94},
        {parent:"face",asset:"smile",kind:"mouth",y:23,w:14,h:3,widen:4,open:2}
    ]
});
// 既存のシーンに ...rig を展開する。胴体や前足を別に描く場合は
// avatar_fox のように draw 内で rig.draw(t,m,blink) を呼ぶ。
```

- layers は奥から手前。暗黙の頭1本を含めて24本まで。pair は左、右の順に2本を作り、右側の x と angle を反転して左側にも使う。asset は layers/ 内の拡張子を除いた名前。画像の切り分けは [layers.ps1](../layers.ps1) で行う。
- 親は既定で頭。world は胴体などの独立した部位。face は先に置いた skin の子。顔上の画像は同じ曲面で変形する。paint(side,yaw,pitch,m,blink) で図形を描く場合は支点だけを曲面に投影し、faceFrame 設定済みのローカル座標で描く。
- radius は横半径、depth は曲面の奥行き、skin.z は耳の回転軸から顔中央までの距離。profile は上端から下端まで等間隔の輪郭補正量。1 で手前側を耳まで広げ、0 で元の曲面に従う。顎が細い avatar_sora は下端を .12 に絞る。curve は独立した曲面の [半径, 奥行き, 横分割数]。
- motion は秒単位の時刻から位置と角度（ラジアン）を毎回設定する。2キーと描画時刻で呼ぶので、前回からの加算や乱数の消費は避ける。揺れは p.swing と各層の swing の積。rotate と lift は (p,t,side) から回転と高さの追加量を返す。
- avatar_sora の temple.anchor は先に宣言した左右の耳の name を参照する。首は胴体に neck を指定すると輪郭と塗りで胴体を挟む。根元の色合わせや瞳の位置など原画に依存する補正は各シーンの prepare に残す。

検証は avatar で node face-test.mjs を実行する。QEMU の head_capture.py は既定で avatar_sora、--fox で avatar_fox を180枚撮影する。

## avatar_sora の2キー補間

[shared/motion.js](../shared/motion.js) の createRig と [rig_bridge.cpp](../../../../gui/shapo/rig_bridge.cpp) が JS からの入口。avatar_sora は15本のボーンを使い、60分の1秒間隔の2姿勢を毎フレーム作っている。時間 t は秒、k はキー番号0または1。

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

avatar_sora は顔ボーン7の下に両目8・9と口10を置く。顔の回転を子にもう一度掛けるとパーツがずれる。[face-test.mjs](../face-test.mjs) は1,800姿勢について顔のローカル座標を検証する。ネイティブの動作は [QEMU のテスト](README.md) で別に確認する。

ヘッドバンドは頭ボーン0の子3・4で、耳当て5・6より先に描く。pose が返した位置と角度を faceFrame に設定し、[vg の曲線](vg.md#avatar_sora-で-rig-と-vg-をつなぐ) の3点に同じ変換を掛ける。左右の目や口の座標系は変更しない。

装具の形は [装具別の設定画](../art/avatar_sora-accessories.png) を参照する。[顔の設定画](../art/avatar_sora-turnaround-v1.png) にある一体型の接続は使わない。ゴーグルの橙色のベルトはレンズと同じスプライトで、頭直下のボーン14に載せる。ヘッドホンの紺色のアーチは頭頂側を奥に引き、耳当てで金属色の伸縮部につなぐ。両者の位置を互いから計算しない。

## 耳の間を回転中心にする

頭0の原点を左右の耳当ての中点に置く。正面の顔中心は (0, −3, 32)、ゴーグルは (0, −51, 46)、後ろ髪は (0, −9, −15)。単位は基準高さ154 pxでの画素、Zは手前が正。横向き θ、上下 φ の順で投影し、最後に頭0の傾きを適用する。

```text
X = x cosθ + z sinθ
Y = y cosφ + (x sinθ − z cosθ) sinφ
```

ボーンは曲面の中央の奥行きを担当する。[createCylinder](../shared/motion.js) ではそこからの差分 z = D(√(1 − (x/R)²) − 1) を使う。顔・目・口・閉じたまぶたは共通の R=60、D=36。前髪は R=78、D=37、ゴーグルは R=84、D=68。目は顔の子なので既に含まれる横位置 ±24 を変形後に一度引く。前髪13は顔7の子で、生え際の支点 (0, −52) も上下の回転で投影する。画像の上端から10%を支点に小さな回転を加える。

Canvas の `drawSpriteMesh(data,xy,cols,rows,mirror)` に .spr と頂点の Int16Array.buffer を渡す。座標は画素の16倍で左上から行優先。前髪と口は1行16分割、ゴーグルは1行12分割。肌は6行16分割で高さごとの補正を行う。この4面で計852 Bの頂点領域を再利用する。これは CardputerOS 側の拡張で、カーネルと SD の ui.js を同時に更新する。現行の動作範囲を超えて横を向かせる場合は、面が裏返る前に横顔用の絵や隠面処理が必要になる。

[face-test.mjs](../face-test.mjs) は1,800姿勢について耳を原点とした投影と実際に渡す頂点を比較する。判定は0.05 px未満で、JS 側でボーンを浮動小数点計算した場合の検査。QEMU 昼では68枚で全面と5種類の帯の画素が一致し、先頭4枚を除くネイティブ再生＋同期コピーの中央値は5,690 µs。メッシュの命令は旧補間の比較側でも同じ実装を使う。

### 側面・目・首の補正

顔だけは手前側の外周を耳の位置まで回り込ませる。幅方向には中心からの距離の2乗、高さ方向には7段の重みを掛ける。1行のメッシュでは側頭部と顎に同じ量の変位がかかり、振り向くと輪郭が折れて見えた。元絵の外側を伸ばしており、横顔の新しい模様は生成しない。上下の補正は正面でゼロに戻す。これで左右が切り替わるときに頬が跳ねない。

目は共通の顔面に8×6分割の球面キャップを重ねる。半径14、最大の張り出し4 pxで、外周は顔面と同じ奥行き。まばたきに合わせて張り出しを弱める。頂点504 Bと高さ252 Bを左右で使い回す。目の画像は1枚で、黒目を独立して視線制御する機能はない。首は頭ボーンと上着の位置を使い、上着の後ろに輪郭、手前に肌色を vg で描く。

[側頭部の髪](../art/avatar_sora-temple-root.png) は [layers.ps1](../layers.ps1) で32×88の透過スプライトに変換する。頭の回転と耳の位置に合わせて [drawTemple](../shared/portrait.js) で左右反転し、顔の上、もみあげの下に描く。幅は振り向きに応じて最大25 px。根元では前後のパーツ両方の線が重なるので、読み込み時に手前のもみあげの根元を透過し、奥の毛束は肌を隠すため不透明度を維持する。毛先の輪郭は保持する。

StripQueue と併用する場合も、pose はフレーム全体で1回。各帯の描画では同じ世界行列を読み、帯の開始行だけ Y 座標を補正する。
