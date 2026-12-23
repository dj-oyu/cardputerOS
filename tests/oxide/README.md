# Oxide と CZC の診断用ビルド

通常の node は QuickJS のまま。専用カーネルで QuickJS の Node 互換層が HTTP とテストを担当し、Oxide が Hono の同期ルートを実行する。Reply はテスト用の簡易 Response。Node 互換層全体の移植や zcode UI の変更は含まない。

この構成は信頼済みの試験入力専用。単一 VM を前提に、カーネルのヒープに生成した機械語を実行する。メモリ分離や W^X の保証はなく、Rust の panic は停止する。CZC のチェックサムに認証機能はない。通常の起動イメージや外部コードの実行には使わない。

## zcode の生成物から HTTP までの試験

[CZC 版のビルド](../../docs/modules/apps.md#czc-in-the-editor-optional-qemu-and-hardware) 後に
次のコマンドで診断専用イメージと試験ファイルを作る。通常版の F5 は変更しない。

```sh
bash tests/oxide/zcode-link.sh
python3 tests/oxide/zcode-fixture.py "$HONO" build/oxcheck/sd
```

公式宣言を検証するときは空の出力先を使い、最後のコマンドに `--typed` を付ける。
Hono の dist/types を JS と同じ階層に置き、アプリの Bindings.n を number と指定する。
Request と Response はこの同期試験用の最小の型。tsgo は解決した .d.ts を SD
から読み、依存マニフェストに加える。以前なかった宣言ファイルを新規に追加する
場合は古い CZC を除いて再生成する。型付きのアプリ側の編集索引を確認する試験で、
この npm 版では Hono 本体の型付き実装は含まれない。

内部の最適化を検証する場合は Hono v4.12.15 の公式ソースアーカイブを使う。
zcode-fixture.py は SHA-256 を照合し、tiny が使う TS と型専用の依存先を展開する。

```sh
TRACE_HINTS=1 bash tests/oxide/zcode-link.sh
python3 tests/oxide/zcode-fixture.py "$HONO_TAR_GZ" build/oxtrace/sd
```

下記手順の oxcheck を oxtrace に置き換える。QEMU のログと SD から取り出した
生成物を `python3 tests/oxide/check-hints.py XHono.ts.czc qemu.log` で照合する。
第3引数に同じ入力から生成した旧 CZC を指定すると JS のバイト一致も検査する。
計測版は build 以下のコピーだけを変更する。UNIT は生成した関数ごとの演算、フィールド、
メソッド、TypedArray 引数の照合結果。SITE は GetField の命令位置、GUARD は
slot_fast の試行数と成功数。検査結果はプロパティごとに成功数/試行数を表示する。
数値なしはこの経路での試行記録なし、? は命令位置から名前を特定できない箇所。
graph-v3 は field.<行>:<列>.<名前>.<型> を出力する。実行 JS の行・列は1始まりで、
通常はドットの位置を指す。関数と命令位置の両方が一致した GetField のみ JIT で
ガードを生成する。古い位置情報なしのフィールドは通常のインラインキャッシュに戻る。
文字列・配列・タプルの組み込み length は除外し、自前の length は対象に残す。

GUARD の cold は未学習、epoch は ABI 世代不一致、shape は同世代の構造不一致。
非オブジェクトはこの内訳に入らない。icmiss は低速経路で通常キャッシュを利用できなかった回数。
gc / arena / values は前回学習後の無効化要因で、同一アクセスへの重複を含む。
arena は ObjectHeader の格納領域、values は値の格納領域に限る。
この2つの再確保は FIELD_EPOCH を更新する。バッファの変更は BUFFER_EPOCH に限り、
メソッドが比較する関数 ID の世代は ID_EPOCH で追跡する。GC は回収前に3世代とも更新する。
relocated は世代不一致時にオブジェクトか値のベースアドレスが異なった回数。
アドレスが同じ場合でも再利用の可能性があるため、無効化を省く根拠にはできない。
ガード成功数には別の最適化や通常の IC は含まれない。
Context は class の位置で照合し、代入先を除く5つの読み出しを検証する。
PatternRouter では ES2018 の標準宣言から取得する groups も確認する。
計測によって生成コードが変わるので速度比較には使わない。
CZC は実行用 JS と TS の識別子の開始位置をソースマップで照合し、関数が一意な場合だけ
ヒントを出す。型診断と編集索引はエントリーが対象。依存先全体の型検査は行わない。
旧版のキャッシュは次回の Build / CZC で再生成する。

QEMU では build/oxcheck/kernel8.img を使い、試験用 SD に sd 以下の内容、
lib/node/sd を tools/node、build/czc/gen/lib_tamago/probe.bin を probe.bin として置く。
zcode で XHono.ts の先頭の 6 を 67 に変えて保存し、Build / CZC を選ぶ。
エディタを閉じてシェルで `node /sd/zox.mjs` を実行する。
診断用ブリッジは XHono.ts.czc の依存関係を検証して Oxide に渡す。
読み込み失敗時の再コンパイルは行わない。
HTTP は Node 互換層、同期ルートは Oxide の Hono が担当する。
127.0.0.1:8123 の全10経路を各6回確認し、全件一致時は hono-oxide-ok 60 を出す。
同じ SD に zcode-epochs.mjs を置き、シェルで `node /sd/zcode-epochs.mjs` を実行すると、
入力値を変えながら TypedArray 操作、メソッド呼び出し、Context 参照を交互に行う。
2回の開閉で `epochs-ok 2336` と各終了時の `live=0` を確認する。

実機での記録は [run 52](../../docs/HW_BRINGUP.md) を参照。

## 構成

- [Rust 移植部](../../lib/oxide) と [Oxide フォーク](../../third_party/quickjs-oxide/PORT.md) がフロントエンドと AArch64 コード生成を提供する。レジスタ VM の命令から基本ブロックを生成し、命令ごとのヘルパーも併用する。型、shape、関数の同一性などが条件を満たす箇所で直接呼び出しや特殊化を行う。
- [TamaGo](../../lib/tamago/README.md) の専用構成では tsgo と esbuild が同じ Go ランタイムと入力スナップショットを使う。Source Map で対応を取り、[CZC v1](../../lib/oxide/CZC.md) に圧縮 JS、ヒント、編集索引と依存情報をまとめる。96 MiB は Go 用予約枠で、実使用量とは異なる。
- probe.c と bridge.c は試験用。通常ビルドのライブラリを再リンクして専用の入口を追加する。エディタ用の照会は hover と definition を直接検査する。

## 再現手順

Linux または WSL の Linux ファイルシステム上でリポジトリ直下から実行する。
通常の QEMU 開発環境と mtools、AArch64 GNU binutils / GCC、Rust 2024 対応のツールチェーンと aarch64-unknown-none ターゲットが必要。
[Node の依存アーカイブ](../../docs/modules/apps.md) を build/ts に置き、[TamaGo の手順](../../lib/tamago/README.md) に従って TAMAGO を設定し tsgo-deps と esdeps を準備する。
Cargo は lib/oxide/Cargo.lock の依存を事前にキャッシュし、ビルド時はオフラインにする。
Hono 4.12.15 の展開済み npm パッケージを用意し、HONO を package.json、LICENSE、dist のあるディレクトリに設定する。ホスト上で Hono のコードは実行しない。

```sh
export CROSS=aarch64-linux-gnu-
python3 tools/build.py -B build/go-es -j4 --strict -D CZ_SELFTEST_TAMAGO -D CZ_POOL_RESIDENT -D CZ_SELFTEST_ESBUILD -D CZ_NODE
bash tests/oxide/run.sh
bash tests/oxide/run.sh pmu
python3 tests/oxide/pmu-report.py
```

成果物は build/oxide 以下。test.log の cache-done はルートの返り値、HTTP、編集索引、依存変更と破損後の再生成を確認する。reopen.log の reopen-ok は別の SD イメージに CZC を移し、probe.bin なしで再起動して検証する。guards.log の guards-ok はオブジェクト、ループ、関数間解析、コンストラクタ、フレーム復帰の回帰試験。各テストは専用の SD イメージに書き込む。

移植時の Hono 試験で生成した CZC は 49,813 バイト、SHA-256 は `e302883e8c7645807fd355800fbaa4e997729985117eb0a67d7269eec8886d0f`。入力の改行などが変わると依存ハッシュも変わる。ログの `hono=` は旧試験のファイル名 hono.js を数えるため、app.js にまとめるこの構成では Hono 内部のネイティブ化率を示さない。

pmu は直前の typed.ts.czc を埋め込み、同じページ内オフセットに置いた3種類の初期化を切り替える。kernel8.img は再リンクで置き換わる。QEMU の pmu-ok は返り値と試験経路の確認用。PMU カウンタの実測には実機が必要で、この手順は実機へ書き込まない。

[最適化の採否](decisions.md) と [実機での測定条件と結果](pmu.md) は移植元の記録。集計スクリプトは既定で収録済みの計測行を読む。新しい実機計測を集計する場合は pmu.mjs の rotation を 0, 1, 2, 3, 3, 2, 1, 0 の順に指定し、各回の cal、pmu、pmu-ok の行を hw0.txt から hw7.txt に保存したディレクトリを引数に渡す。
