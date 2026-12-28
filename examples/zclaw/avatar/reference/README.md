# ShapoGFX 2D 実践リファレンス

CardputerOS に同梱した ShapoGFX 1.27.0 と avatar_sora の作例。公式仕様は [ShapoGFX Reference Manual](https://shapoco.github.io/shapo-gfx/ref/)、JS 側の入口は [avatar_sora の描画経路](../ShapoGFX.md) にある。

| 目的 | 解説 | 実行したコード |
|---|---|---|
| avatar_sora のパーツ補間と画素一致の検証 | [スプライト描画](sprite.md) | [sprite.h](../../../../lib/node/sprite.h) と [ホスト試験](sprite-test.c) |
| 帯ごとの描画と転送、速度とメモリの比較 | [StripQueue](strip-queue.md) | [strip.cpp](strip.cpp) |
| 曲線のパス、塗り、グラデーション | [vg](vg.md) | [examples.cpp の paintWing](examples.cpp) |
| 親子ボーン、キー補間、座標変換 | [rig](rig.md) | [examples.cpp の reference_examples](examples.cpp) と [avatar_sora.js](../characters/avatar_sora.js) |
| 顔の側面と首の見え方 | [3D ダミーヘッド比較](#3d-ダミーヘッド比較) | [QEMU 収録](head_capture.py) と [重ね合わせ](head_overlay.mjs) |

## QEMU での再現

通常の Companion をビルドできる Linux または WSL 環境で、CardputerOS のルートから実行する。計測用ツリーを build/shapo-reference に作り、そこだけに計測コードを組み込む。作業用コピーとビルド出力の空き容量、ループバックのポート18128が必要。実機用カーネルには使わない。

```sh
python3 examples/zclaw/avatar/reference/prepare.py
cd build/shapo-reference
export CROSS=aarch64-linux-gnu-
python3 tools/build.py -B build/strip -j6 --strict -D CZ_FRAME_STATS -D CZ_ZCODE -D CZ_CZGITFS -D CZ_NODE -D CZ_TYPESCRIPT -D CZ_ZCLAW
python3 examples/zclaw/avatar/reference/measure.py -B build/strip --portraits
```

- [prepare.py](prepare.py) が元の Canvas 実装から描画部分を抜き出す。avatar_sora・304×154 専用。同期した時刻と固定シードを使う。昼が既定で、計測コマンドの先頭に `AVATAR_SORA_LIGHT=morning`、`AVATAR_SORA_LIGHT=evening`、`AVATAR_SORA_LIGHT=night` を付けて切り替える。Canvas の引数や処理を変えたら、抜き出し箇所と [probe.h](probe.h) も見直す。
- `strip: examples=1` なら、親の動きが伝わった子の座標、パスのバッファ容量、塗りの内外と色の差が正常。
- `strip: n=...` の us は左から旧補間の全面、現行の全面、4×4、8×4、16×4、32×4、64×2。各フレームでネイティブ命令の順番を保って再生し、通常の Canvas と同じ画素になったか比較する。全面の変化率は旧補間、帯の変化率は現行の全面を基準にする。表示と比較に使うメモリは分離している。
- [measure.py](measure.py) は欠落したフレーム、リプレイの失敗、画素差を検出すると失敗する。正常なら中央値・95パーセンタイル・対になった時間差・遅かったフレーム数を出力する。通常描画の画面は計測用ツリーの build/avatars/strip.png に保存される。

## 適用範囲

StripQueue は作例と計測ツリーのみ。avatar_sora の通常版は全面描画。vg と rig の作例は C++ のネイティブ API を使う。Companion での利用は、JS から使える [Canvas の型定義](../../../../lib/typescript/ui.d.ts) と [ブリッジ](../../../../gui/shapo/rig_bridge.cpp) も参照する。

## 3D ダミーヘッド比較

通常の QEMU 用カーネルで、OS ルートから以下を実行する。ループバック18132番、Node、drawtext 対応の FFmpeg が必要。収録用の一時コピーで左端にフレーム番号を埋め、通常表示と肌だけの表示を同じ時刻で照合する。20 Hz は収録用の時刻刻みであり性能値ではない。

```sh
python3 examples/zclaw/avatar/reference/head_capture.py -B build/claw
python3 examples/zclaw/avatar/reference/head_capture.py -B build/claw --skin
node examples/zclaw/avatar/reference/head_overlay.mjs
```

出力は build/avatars/avatar_sora-head.mp4 と avatar_sora-head.csv。水色は正射影した比較用の頭部、黄色は QEMU の肌の外周。十字は avatar_sora の目の画像中心、丸は仮定した眼球の前端で、黒目の追跡結果ではない。橙の斜線は画面右側で頭部が肌素材を超える範囲。髪で隠れる領域を含む。赤は上着の画像に含まれる首の不透明部分の上端。

CSV は両耳の中点より画面下に4 pxの走査線で、肌と比較頭部の右端を比較する。首は上端を20点で調べて肌に覆われない点数を記録する。比較形状、ボーンの座標式、素材寸法は avatar_sora の変更時に再確認すること。
