# Oxide の Worker でクラゲと焚火を動かす

## 試す方法

CardputerOS の Oxide ビルドに `-D CZ_OXIDE_WORKERS` を追加する。カーネルと同じビルドの `probe.bin` が必要。通常版は無効。アバターの比較用には以下を使う。

```sh
python3 tools/build.py --strict -D CZ_ZCODE -D CZ_CZGITFS -D CZ_ZCLAW \
  -D CZ_IME_SKK -D CZ_FRAME_STATS -D CZ_OXIDE_METRICS -D CZ_RIG_JS
```

- `CZ_RIG_JS` は Worker と通知方式の比較を含む。ネイティブ版はこのフラグを `-D CZ_RIG_SHARED -D CZ_RIG_AUTO` に変更する。
- SD の /zclaw/ に chat_ui.js、characters/、shared/ を更新する。ゲストで `node --prepare-bytecode /sd/zclaw/ui/avatar_sora.js` を実行する。JS Worker版ではクラゲ用の `node --prepare-bytecode /sd/zclaw/shared/rig-worker.js` と焚き火用の `node --prepare-bytecode /sd/zclaw/shared/fire-worker.js` も実行してから計測する。
- QEMU の制限時間を設け、`cfg set zclaw.skin 2` → Tab → 約12秒 → Esc、次に 5 で同じ手順を実行する。横画面、モーション有効、通常表情で比較する。設定の「ホームとZClaw → 全スキンの描画上限」か、ゲストの `cfg set zclaw.fps 15` / `cfg set zclaw.fps 30` で次回起動時の上限を変更できる。テスト後は QEMU と子プロセスの終了を確認する。
- 互換性試験には tests/oxide/worker-test.mjs と worker-file.js を SD 直下へコピーし、ゲストで `node /sd/worker-test.mjs` を実行する。2コアの加算、wait/notify、双方向メッセージ、例外、無限ループの中断、ファイル起動とタイマーを通過すると WORKERS_OK が出る。終了時に live=0、fs_live=0 を確認する。

## ファイル起動

```ts
// /sd/main.ts
import { Worker } from "node:worker_threads";
const w = new Worker("/sd/counter.ts", {workerData: 41});
w.on("message", value => console.log(value));
w.on("error", error => console.log(error.message));
```

```ts
// /sd/counter.ts
import { parentPort, workerData } from "node:worker_threads";
parentPort!.postMessage(workerData + 1);
```

- [ファイル起動の仕様と比較](worker-loader.md) にキャッシュ、共有、確認方法を記載。JS、TS、TSXは既存のnodeと同じバンドル処理を使う。相対パスはシェルの作業ディレクトリ基準。
- `eval: true` を明示したときだけ文字列を直接コンパイルする。この経路では require が受け付けるモジュールは worker_threads と node:worker_threads に限られる。ファイル版の静的importはビルド時に解決する。
- 子は独立のOxide VM。ファイル操作、入れ子のWorker、画面への直接表示、実行時の汎用ESMローダーは提供しない。

## 対応範囲

- isMainThread、threadId、workerData、parentPort、postMessage、on/once/off/removeListener、message/error/exit、terminate() を実装。独立の MessageChannel と転送リストは未対応。双方向に各8件、1件は JSON の UTF-8 で4095バイトまで。満杯は例外。循環参照や型付き配列の structured clone は扱わない。
- workerData は JSON と固定長 SharedArrayBuffer 最大8個。バンドル済みJSまたは明示的なevalソースと初期JSONはそれぞれ128 KiBまで。親が共有領域の参照を最後まで保持する。Atomics.wait は子のみ。notify は同じ位置で待つ登録を順に解除し、待機側は最長1msごとに確認する。
- 常駐枠は最大2つ。1つにつき専用ヒープ4 MiB、スタック1 MiBを起動時に予約する。VMヒープ上限は2 MiB。これ以外にキュー、ソース、リグ、親側の共有領域が必要。ネイティブアロケータ枯渇時の障害隔離は未検証なので、信頼できるコードの実験用とする。
- 子の setTimeout/clearTimeout と独自の sleepUntil(ms) は単調時計を使う。子のメッセージ待受中は2ms、親の受信と終了判定は10msごとに確認する。自走中の描画ループは sleepUntil で次の期限を待つ。終了時に親がキャンセルし、両者の退出後に解放する。

## 描画の分担

[rig-worker.js](../shared/rig-worker.js) がJSで乱数列を補間し、クラゲ19本、旧版の焚火4本のボーンのキーとメッシュ頂点を計算する。子専用の OffscreenCanvas は1面、最大320×170で、clear、poseRig、drawSpriteMesh、commit に対応する。姿勢補間とラスタライズには共通の ShapoGFX とメッシュ描画処理を使う。

現在のavatar_bonは[温度場とリグの合成](rig-flow.md)を使う。Workerは1本で熱の更新を担当し、前景が着色とリグ描画を担当する。以下の上下2バンドでの焚火計測は旧方式の記録。

上下の Worker は同じ時刻から設定で選んだ15Hzまたは30Hzの世代を独立に求める。各帯128×54の3面を共有し、Atomics で書き手と読み手を排他する。親は同じ世代の両面と顔の座標が揃った時だけ採用し、背景、表情、火の粉、吹き出しを重ねる。フレームごとの join と起床要求はない。子から共有面への書き出しと親のスプライトへのコピーは残る。表情変更時や初回の面が揃うまでは従来のJS描画を使う。

## 計測方法

各起動で直列、通知方式、自走の順に切り替える。自走の最初の5回を除いた31回の paint 開始から公開までを測り、昇順16番目と30番目を中央値とp95とする。世代の基準時刻から公開までの時間には意図的な先行時間も含む。表示回数と重複回数は自走区間全体。稼働率は初期化を含む各子の run_us / (run_us + wait_us)。実機の消費電力は測っていない。

```sh
node tests/oxide/worker-rig.mjs run1.log run2.log run3.log
node tests/oxide/rig_auto.mjs native1.log native2.log native3.log
```

以下の15 fpsと30 fpsの測定はファイル起動への移行前の記録。移行後は[新しい計測](worker-loader.md)を参照。

## 15 fpsでの比較

[従来のネイティブ版](rig-auto.csv)と[今回のJS版](worker-rig.csv)を各3起動。各列は起動間中央値、時間はµs。負荷が変動するQEMUで別々に測ったため、小さな差から優劣は判断できない。

|対象|方式|paint中央値|paint p95|世代の基準時刻から公開|上 / 下の稼働率|
|---|---|---:|---:|---:|---:|
|クラゲ|ネイティブ|9,896|13,746|14,881|0.66 / 1.00%|
|クラゲ|JS Worker|9,681|12,498|29,936|10.71 / 11.07%|
|焚火|ネイティブ|3,416|4,936|10,413|0.37 / 0.73%|
|焚火|JS Worker|3,977|4,433|27,473|6.65 / 6.62%|

JS版の561フレームで重複、スキップ、明示的な起床要求はすべて0。JS版は30ms先行、ネイティブ版は10ms先行で計算を開始する。[焚火の先行を18msにした試行](worker-early.csv)では、画面更新は15fpsでも重複が0、4、10回とばらつき、新しい世代の表示が13.08fpsまで落ちた。

JS版では専用ヒープの使用ピークが1コアあたりクラゲ431,072 B、焚火431,040 B。2コア分の予約量はスタック込み10 MiB。共有面の画素165,888 Bに加え、表示側のスプライトに55,300 Bを使う。ネイティブ版の自走用構造体は共有面込み217,008 B。どちらも既存のCanvas、リグ本体などを含むシステム全体の使用量ではない。

## 30 fpsでの比較

設定画面で「全スキンの描画上限」を15 fpsから30 fpsに変更した[JS版](worker-30.csv)と、同じ設定の[ネイティブ版](native-30.csv)。各1起動。初期化とバイトコード準備は集計外。起動ごとにホスト負荷は違うため、処理時間は目安。

|対象|方式|paint中央値 / p95 (µs)|世代から公開 (µs)|上 / 下の稼働率|表示数 / 重複|
|---|---|---:|---:|---:|---:|
|クラゲ|ネイティブ|9,179 / 13,034|13,749|1.28 / 1.98%|115 / 0|
|クラゲ|JS Worker|10,881 / 12,242|22,221|25.84 / 26.39%|110 / 0|
|焚火|ネイティブ|4,138 / 5,322|10,118|0.87 / 1.63%|59 / 0|
|焚火|JS Worker|5,484 / 7,002|18,319|19.58 / 19.57%|74 / 0|

JS版は30 fps時に22ms先行する。別の高負荷な起動ではクラゲのpaintが25,143 / 36,850 µsで、自走中の105回中7回が重複、8世代をスキップした。新しい姿勢は約27.7 fps。Esc時に片方が終了コード1を返し、正常終了を要求する集計から外れた。発生原因は未確定。30 fpsは達成を保証する値ではなく上限として扱う。

親のpaintだけでは、2つのVMが行うボーン計算、頂点生成、共有面への書き込みを評価できない。今回のデータではJS版を採用すると両コアの稼働時間が増える。省電力目的では通常の直列JS版を15 fpsで使い、Workerはユーザーアプリで並行実行が必要な処理や実験に限定する。

## 通常版の上限設定

設定アプリの「ホームとZClaw → 全スキンの描画上限」は `zclaw.fps` に保存する。上限は会話画面を開くときに取得し、無設定と不正値は15 fpsとして扱う。設定で30 fpsを選び、別の起動でも30が保持されることを確認した。経過時間を基準に動くため、上限を上げてもモーションの速さは変わらない。ランチャーは各クリップの更新間隔を維持する。

[通常版の7スキンの記録](sora-fps.csv) は実験フラグを外し、`CZ_FRAME_STATS` と `CZ_OXIDE_METRICS` を有効にして計測した。各スキンで先頭16フレームの後に120フレームを測る。paint_pctは経過時間に対する描画区間の累積時間の比で、待ち時間を含む。CPU使用率や電池の消費率は表さない。alloc_bytesは親の累積確保量で、常駐量と区別する。

1. 全スキンの素材を置き、各スキンの起動ファイルごとに bytecode を準備する。avatar_foxには forearm.spr も必要。
2. `node tests/oxide/zclaw-fps.mjs --steps 30` の出力を制限時間付きczrunの --run に渡す。15でも同じ手順を繰り返す。各スキンの設定コマンド以降で120フレームの報告を待つ。
3. `node tests/oxide/zclaw-fps.mjs cap15.log cap30.log` で設定値と7種類の起動、キャッシュ利用、終了を確認してCSVを出力する。

[JS Workerの区間別計測と比較実験](rig-profile.md)
