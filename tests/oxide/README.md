# Oxide と CZC の検証

現行版の [ビルドと回帰試験](../../lib/oxide/SHELL.md) と
[実機の測定結果](hono-board.md) を参照。

## 旧構成の測定記録

以下の診断用ブリッジと node-profile は旧エンジンの内部 API に依存する。
再現時は CardputerOS のコミット c57b637 を使う。現行のビルドには含まれない。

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
graph-v4 は field.<行>:<列>.<名前>.<型> を出力する。実行 JS の行・列は1始まりで、
通常はドットの位置を指す。関数と命令位置の両方が一致した GetField のみ JIT で
ガードを生成する。古い位置情報なしのフィールドは通常のインラインキャッシュに戻る。
文字列・配列・タプルの組み込み length は除外し、自前の length は対象に残す。

GUARD の cold は未学習、epoch は ABI 世代不一致、shape は同世代の構造不一致。
非オブジェクトはこの内訳に入らない。icmiss は低速経路で通常キャッシュを利用できなかった回数。
gc / arena / values は前回学習後の無効化要因で、同一アクセスへの重複を含む。
arena は ObjectHeader の格納領域、values は値の格納領域に限る。
この2つは容量変更の直前と直後で先頭アドレスが変わったときだけ FIELD_EPOCH を更新する。バッファの変更は BUFFER_EPOCH に限り、
メソッドが比較する関数 ID の世代は ID_EPOCH で追跡する。GC は回収前に3世代とも更新する。
relocated は世代不一致時にオブジェクトか値のベースアドレスが異なった回数。
前回学習時と現在の比較だけでは途中の移動を検知できないため、容量変更ごとに比較する。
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

## QEMU での容量縮小の比較

同じ zcode 版 XHono.ts.czc を使う。上記の SD に zcode-capacity.mjs を追加し、
次のいずれかで生成した build/oxcapacity/kernel8.img で起動する。

```sh
CAPACITY_TEST=detail bash tests/oxide/zcode-link.sh
CAPACITY_TEST=timing bash tests/oxide/zcode-link.sh
```

診断版は build/hint-trace 内だけを変更し、同じカーネル内で次の4条件を切り替える。

| 条件 | GCの判定 | ObjectHeader、Valueの縮小 |
| --- | --- | --- |
| A | 通常 | あり |
| B | 通常 | なし |
| C | 通常＋拡張予測時 | あり |
| D | 通常＋拡張予測時 | なし |

C、D はリクエスト処理中の allocation safepoint で既存の growth_for が
ObjectHeader または Value の容量増加を予測したとき、keep を保護して一度だけ回収する。
Value の複数範囲の見積もりは保守的。回収後も足りなければ通常どおり拡張する。
実行時間には予測処理を含む。起動中は追加の回収判定を行わない。

B、D は ObjectHeader と Value の Vec に対する shrink_to とそのための世代更新だけを省略する。
GC、末尾の truncate、空き領域の再利用、VM 終了時の解放は全条件で行う。
起動ごとに独立した VM で10ルートを各6回ずつ、1周と10周で検査する。

- 4条件の比較では detail で `node /sd/zcode-capacity.mjs --four` を1回、
  timing で `node /sd/zcode-capacity.mjs --matrix` を起動ごとに1回実行する。
  後者は ABDC、BCAD、CDBA、DACB の順で各条件の位置と直前の条件を分散する。
  `python3 tests/oxide/capacity-stats.py detail.log timing*.log` で時間・容量の中央値、
  詳細版のGC数、拡張予測数、回収後に拡張予測が消えた件数、実アドレス変更数をCSVに出力する。
- detail では `node /sd/zcode-capacity.mjs --pair` を実行する。A、B 各1回。
- timing では `node /sd/zcode-capacity.mjs` を実行する。ABBA を3組。
  `--reverse` で BAAB に変更できる。HTTP、起動、終了を除く invoke_app の積算時間を測る。
- 各 VM の live=0 と最後の capacity-ok を確認する。CAP 行は条件番号（A〜D が 0〜3）、呼出数、
  合計 µs、30回目・60回目・終了直前・ピークの Oxide 確保量（B）、イベント数。
  詳細版はイベント数が上限の1024に達した場合、以降のイベントが欠落する。

EV 行は呼出番号、種別、4個の値。VM 初期化中のイベントは記録しない。

| 種別 | 値の順序 |
| --- | --- |
| 1 / 5 | ObjectHeader / Value の GC 後使用数、最終使用位置+1、切り詰め前の長さ、元容量 |
| 2 | ObjectHeader の穴を使い切った時の使用数、長さ、容量、0 |
| 3 | ObjectHeader 拡張直前の空き数、長さ、容量、新規分を含む使用数 |
| 4 | Value 拡張直前の空き数、連続要求数、長さ、容量 |
| 6 / 7 | ObjectHeader / Value の旧容量、新容量、旧アドレス、新アドレス |
| 8 | ObjectHeader の回収前の穴、新規回収数、生存数、長さ |
| 9 | 回収前と回収後の拡張予測（1 は ObjectHeader、2 は Value、3 は両方）、通常の回収判定、上限超過判定 |

### graph-v4 の実行ヒントを6条件で比較

QEMU の zcode が生成した Hono tiny TS 版の XHono.ts.czc を使用する。
`SIX_CZC=path/to/XHono.ts.czc bash tests/oxide/zcode-link.sh` はチェックサムと末尾の世代、
主要なヒントを検査し、その1ファイルを build/oxsix/kernel8.img に埋め込む。
通常の SD 読み込みを通らないので、入力は信頼済みのテスト用に限る。
`TRACE_HINTS=1` を併用すると監査版になる。zcode-server.mjs の toggle の第1引数を
"F" にしたテスト用コピーを QEMU で実行し、check-hints.py に CZC とログを渡す。
時間は TRACE_HINTS なしのビルドで測る。

`node /sd/six.mjs 0` の末尾の番号を0〜5で循環させ、1回ごとに別ログに保存する。
A は TS ヒントなし、B は数値演算、C はフィールド、D はメソッド、E は TypedArray、
F は全件。モード15の通常 JIT は全条件共通。ロード時に選別し、実行ループでは判定しない。
各条件が全位置に同じ回数入る6回単位で `python3 tests/oxide/six-stats.py board*.log` を実行する。
時間は µs、メモリは B。直接実行は先頭5経路を16回予熱し128回の平均、配列3経路は3回予熱し8回の平均。
HTTP は先頭5経路の10回から初回を除く中央値。さらに各 VM の値の中央値を取る。
ピークは開始から誤った型と境界値の検証が終了するまでを含む。

### cz_realloc の比較

Oxide の GlobalAlloc はブリッジ経由で主ヒープの cz_realloc を使用する。
同一アドレスなら確保量の差だけを反映し、移動時は旧領域と新領域の同時確保をピークに含める。
失敗時は旧領域とその課金を維持する。世代の更新条件は変更しない。

detail で `node /sd/zcode-capacity.mjs --four --resize`、timing で
`node /sd/zcode-capacity.mjs --matrix --resize` を実行する。
全条件で通常GC。CAP の条件番号は 4/5 が従来の確保・コピー・解放、0/1 が cz_realloc。
偶数は縮小あり、奇数は縮小なし。詳細版の EV 6/7 ではアドレスが変化した場合だけ移動に数える。
実際の移動回数はヒープの配置にも依存する。

```sh
python3 tests/oxide/capacity-stats.py --resize detail.log timing*.log
```

### フィールド参照の世代更新

detail は `node /sd/zcode-capacity.mjs --four --epoch`、timing は
`node /sd/zcode-capacity.mjs --matrix --epoch` で比較する。全条件で cz_realloc と通常GCを使う。
8/9 は容量変更ごとに更新、0/1 は移動時に更新。偶数は縮小あり、奇数は縮小なし。
GC 前の無効化は全条件共通。編集後の XHono の Context（row 564）で5か所の試行・成功・失敗を合計する。
他のビルドで位置が変わる場合は SITE と GUARD を再照合する。

```sh
python3 tests/oxide/capacity-stats.py --epoch detail.log timing*.log
```

### 縮小を止めたときの余裕量の比較

同じ SD と2種類のカーネルを使い、detail で `node /sd/zcode-capacity.mjs --room`、
timing で `node /sd/zcode-capacity.mjs --rotate` を実行する。
timing は1起動につき各条件8回、前後の組合せと実行位置を均等にする。
各 VM に600リクエストを流す。ホストで次のように集計する。

```sh
python3 tests/oxide/capacity-stats.py --room room-detail.log roomtime1.log roomtime2.log
```

起動後の ObjectHeader と Value の配列の追加容量合計が 0〜48 KiB（8 KiB 刻み）
に達した後、次の拡張予測から追加の GC 判定を有効にする。比較対象は B。
一括確保は行わず、通常の GC とヒープ上限は常に有効。段階的な拡張で設定値を超える場合や、
設定値に届かないまま安定する場合もある。管理用ビットマップは追加容量に含めない。
ROOM 行には設定値（KiB）、実際の追加容量（B）、各呼出直後の Oxide 確保量の合計（B）を出す。
平均確保量はその合計を呼出数で割った値。ピークは起動を含む。時間と確保量は timing の中央値、
GC と実アドレス変更は detail の値。最後の移動が 0 の場合は一度も移動していない。

### 大きな一時配列の解放後

Oxide アプリの既定は A。通常 GC の回収後に ObjectHeader と Value の末尾に
十分な空きがあれば配列を縮小する。診断版の B では容量を維持して VM 終了時に解放する。

`CAPACITY_TEST=retention bash tests/oxide/zcode-link.sh` で作成したカーネルで
`node /sd/zcode-retention.mjs` を実行する。同じ CZC に計測用の関数を追加し、
数値262,144個と2プロパティのオブジェクト32,768個を別々の VM で配列に追加する。
各入力は A、B それぞれで2回実行し、配列の長さと末尾の値、Hono の10ルートを検査する。

- `--resize` を追加するとコピー方式も含めて4条件を試す。
- BURST は種類、要素数、上記の条件番号。段階 -1 は通常の120リクエストと明示GC後。
  10/20 は各負荷の直後、11/21 は通常60回後、12/22 は通常600回後。
  -10/-20 はその後に明示GCを追加した結果。負の段階だけ明示的に回収する。
- RES は段階、現在の確保量、累積ピーク、対象配列の累積拡張量（B）。
- HEAP は段階、GC累計、使用量（B）、ObjectHeader 使用数と予約量（B）、
  Value 使用数と予約量（B）。明示GC前は回収待ちのデータを含む。
- AUX は段階、GC作業領域、VMスタック、ルートとジョブ、テーブル、ヒープ全体、
  アリーナ合計（B）。各内訳は重複するため合算しない。
- 負の段階で HEAP の使用量と使用数が元に戻ること、各終了時の live=0 と retention-ok を確認する。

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

### 呼び出し位置キャッシュの撤回とインライン化

graph-v4 のヒントは維持する。呼び出し位置に Weak<Image> を持たせる試作は
12,486回中12,021回ヒットしたが、余白解放のみの版と比べて QEMU の混合経路で
仮想時間の短縮は0.04%未満、常駐RAMは約8 KiB増えたので撤回した。
フレームの準備も省けるか、実機でコード検索の負担が確認できた場合に再検討する。
モード15で呼び出し情報がある場合、生成コードの余剰容量は再配置前に解放する。

次の比較は全条件で同じ graph-v4 を使い、余白を解放する。F は基準、
G は即値の公開フィールドだけを定義する初期化関数のフレームを省略、
H はさらに組み込み charCodeAt の文字列と整数の組み合わせで変換を省略する。
初期化関数の本体と全 shape 遷移を検査し、途中で副作用を起こし得る場合は元の経路に戻る。
Hono の Context は対象外。テストアプリの Reply が対象になる。

```sh
TRACE_FIELDS=1 SIX_CZC=XHono.ts.czc bash tests/oxide/zcode-link.sh
mcopy -o -i calls.img@@1048576 tests/oxide/init.mjs ::
python3 tools/emu/czrun.py -k build/oxsix/kernel8.img --sd calls.img --timeout 180 \
  --run 'wait boot complete;sleep 1;serial node /sd/init.mjs\n;waitnew init-ok;sleep 1' > wall.log 2>&1
python3 tests/oxide/init-stats.py wall.log
```

3条件の全順列を1回ずつ実行。各 VM で40回準備し、ping、edit、method、10ルート混合の
各400回について invoke_app の平均時間を求める。HTTP は含まない。メモリは終了直前と
起動からのピークを測る。通常計測は別起動のログをまとめて渡せる。
`--qemu-arg=-icount --qemu-arg=shift=0,sleep=off` の仮想時間は通常計測と別集計する。

回帰試験は編集済み XHono.ts に init-guards.ts を追記し、zcode で別の CZC を生成する。
`SIX_CZC=guards.czc bash tests/oxide/zcode-link.sh` でビルドし、QEMU の node で
init-guards.mjs を実行する。初期化の副作用、例外、継承、private ブランド、UTF-16、
引数変換、関数の差し替えを検査する。

## JIT の比較

同じ graph-v4 CZC を指定し、TRACE_FIELDS 等を外した SIX_CZC ビルドを比較する。
両方の SD に同じ最新版の init.mjs を入れる。F は各ビルドの全ヒント有効版。
40回の準備後、各経路400回の invoke_app 平均を VM ごとに記録し、1起動で3 VM を測る。

```sh
mcopy -o -i calls.img@@1048576 tests/oxide/init.mjs ::
for v in before after; do
  python3 tools/emu/czrun.py -k "$v.img" --sd calls.img --timeout 180 \
    --qemu-arg=-icount --qemu-arg=shift=0,sleep=off \
    --run 'wait boot complete;sleep 1;serial node /sd/init.mjs\n;waitnew init-ok;sleep 1' > "$v.log" 2>&1
done
python3 tests/oxide/jit-score.py before.log after.log
```

代用指標には QEMU の命令数に基づく仮想時間を使う。GC、組み込み関数、
Rust ヘルパーも含む。ping、edit、method の各中央値について変更前を変更後で割り、
3比率の幾何平均を100倍する。高いほど良い。10経路混合、JIT生成量、常駐量、
ピーク、カーネルサイズは別に確認する。通常計測では上の --qemu-arg を両方外し、
起動順を入れ替え、比較スクリプトに変更前・変更後の組を繰り返し渡す。
仮想時間と通常時間は混ぜない。実機のキャッシュや分岐予測のコストは評価できない。

graph-v4 の同一入力で共通生成関数のインライン抑制を基準に、処理の共有、
全展開、頻度別の展開、命令群単位の展開、数値比較と増減の低速経路の共有、
配列3要素の一括検査、重複するプロパティ検索の削除、分岐命令全体への適用を比較。
最終版は128.96、10経路混合の仮想時間は約31%減。通常QEMUでは新旧各4起動で約21%減。
init-guards.ts は数値変換の副作用、整数境界、後方分岐、配列の穴と短縮も検査する。
