# ShapoGFX の永続 Canvas

[Gauge.tsx](Gauge.tsx) は背景を一度だけ描き、前の針の範囲を戻して次の針と変化した目盛りを描く。
[ZClaw](../zclaw/README.md) 用の motion.img では Gauge と Orbit をインストール済み。
zcode で /sd/Gauge.tsx を開いて F5、またはシェルで次を実行する。

```sh
jsapp /sd/apps/Gauge/main.js
```

## JSX

```tsx
function frame(c: CanvasContext, t: number) {
    c.clear(0x102138);
    c.fillCircle(60 + 40 * Math.sin(t / 500), 32, 8, 0x69dcc9);
}
export default function App() {
    return <Canvas width={120} height={64} fps={30} onFrame={frame}/>;
}
```

- draw は既存の SVG 共用命令列、onFrame は永続 RGB565 描画。両方を一つの要素には指定できない。
  毎フレームの redraw() は不要。サイズを変えずに再描画するとピクセルを保持する。初回や画面切り替え時には背景を描く。
- [CanvasContext](../../lib/typescript/ui.d.ts) の clear、fillRect、fillCircle、drawLine は末尾に数値の RGB 色を取る。
  new OffscreenCanvas(w,h) と getContext("2d") で背景を作る。drawImage(bg,dx,dy,sx,sy,w,h) は等倍の部分コピー。
  元の範囲を省略すると全面コピー。close() したレイヤーは再利用できない。
- 表示用は1個、背景用は2個まで。残りの Shapo ラップ1枠を通常 UI の合成に使う。
  表示用は書込み面と公開面、背景用は各1面。各面の画素領域は幅 × 高さ × 2 バイト。
  Gauge は3面で153,600バイト。別に既存の画面合成バッファ、ウィジェット、VM のメモリを使う。
  消えた要素の表示用領域は同サイズの再表示に備えて保持し、サイズ変更または VM 終了時に解放する。
- fps は15、30、60（既定60）。onFrame の第2引数と requestAnimationFrame の第1引数は単調時計のミリ秒。
  後者は一度だけ呼び、同時に16件まで。cancelAnimationFrame で取り消す。フレーム内の予約は次回に回る。
  消灯時の経過時間も時計に含む。復帰時に未処理フレームをまとめて再生しない。
- [UI](../../lib/node/view.c) が次の期限まで入力を待ち、既存の通知で VM を起こす。
  [VM](../../lib/oxide/shell.rs) が同期コールバックを実行し、[変更領域](../../lib/node/animation.h) の外接矩形だけを公開面にコピーする。
  UI が転送を終えるまで次の依頼を出さない。Stack 内や画面全体の更新では再合成する。
  HOME、Esc はプロセスを停止して終了を待ち、ラップを解除して画素を解放する。
  この経路は Node 互換 QuickJS と ShapoGFX を使用する。Oxide は Orbit のボタン処理を担当する。

## 計測の再現

[準備手順](../zclaw/README.md) に沿って依存ファイルを用意し、Linux または WSL で実行する。
計測用カーネルは QEMU 専用。配布する通常版は CZ_FRAME_STATS を外してビルドする。

```sh
export CROSS=aarch64-linux-gnu-
b=build/anim
python3 tools/build.py -B "$b" -j4 --strict -D CZ_ZCODE -D CZ_CZGITFS -D CZ_NODE -D CZ_TYPESCRIPT -D CZ_ZCLAW -D CZ_FRAME_STATS
python3 lib/typescript/pack.py build/ts/ts.tgz "$b/tools/typescript"
python3 tests/integration/canvas_frames.py -B "$b"
```

[計測スクリプト](../../tests/integration/canvas_frames.py) はゲストで TSX をコンパイルする。
16回目の描画完了から136回目までのゲスト単調時計とカウンタの差を取る。
FPS は cz_gfx_present() 呼び出し後の時刻で計算する。実 LCD の走査回数、ホストの表示更新率、最大描画性能は未測定。
pixels はアプリが転送する矩形の面積で、LCD バスの転送量とは異なる。

alloc は QuickJS の malloc と calloc の成功数、realloc は非 null からの再確保の成功数。
bytes は再確保後の要求サイズも含む累積値。gc は JS_RunGC の呼出し回数で、参照カウントによる解放は含めない。
start と end は VM の実課金バイト数。heap は OS のメインヒープの malloc、memalign 成功数と非 null の拡縮要求数。
vm と ui はそのうち各スレッドの分。これらのカウンタは重複するため合算しない。

## QEMU 実測

計測用ビルド 8aeb46dedf9f7824、各条件1区間。256×100 の Gauge を使い、
全面条件ではキャッシュした背景を毎回全面転送した。

| 更新 | 設定 | FPS | 120回の合計画素 | VM 課金の開始・終了 (B) |
|---|---:|---:|---:|---:|
| 部分 | 15 | 15.001 | 353,710 | 751,008 → 751,008 |
| 部分 | 30 | 29.999 | 244,876 | 750,976 → 750,976 |
| 部分 | 60 | 60.005 | 176,695 | 750,944 → 750,944 |
| 全面 | 60 | 59.982 | 3,072,000 | 750,944 → 750,944 |

4条件すべてで QuickJS の確保・再確保、GC、VM と UI 各スレッドのメインヒープ呼び出しは0回。
15 fps 時のみ他スレッドで2回。60 fps の部分更新は全面比で転送画素数が94.25%減った。
針の位相で矩形の面積は変動する。上限に達しているので速度改善率は判断できない。
毎回2048要素の自己参照配列を作る対照では2.000646秒間に確保480回、再確保2400回、
GC 13回を記録した。別試験で30 fps の途中に約5秒間消灯すると、120回の表示に8.979秒かかった。
