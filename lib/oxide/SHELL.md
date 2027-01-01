# Oxide 単独版の検証

TamaGo、tsgo、esbuild の依存アーカイブと Rust の aarch64-unknown-none
ターゲットを用意した環境で専用のビルドディレクトリを使う。

```sh
git submodule update --init -- third_party/quickjs-oxide
python3 tools/build.py --oxide -B build/ox -j2 -D CZ_ZCODE -D CZ_CZGITFS -D CZ_IME_SKK --no-apps
```

この構成では node コマンド、zcode のプレビュー、インストールしたアプリを
Oxide だけで実行する。-D CZ_NODE と -D CZ_TYPESCRIPT も同じ構成を選ぶ。
JS を指定しない基本構成は変更しない。CZ_ZCLAW も同じエンジンを使用する。QuickJS-NG の切替オプションは廃止した。
tools/mkimage.py はカーネル内のハッシュを照合し、一致したコンパイラを自動配置する。
SD に配置するコンパイラは同じビルドの gen/lib_tamago/probe.bin。
実機と QEMU ともに A は /sd/oxide/probe-a.bin、B は /sd/oxide/probe-b.bin を使う。
実行時にカーネルがイメージのダイジェストを照合する。
実機用 SD では同じビルドの licenses と esbuild.LICENSE.md も /sd/oxide/licenses に配置する。

### TamaGo image mismatch の切り分け

`czterm.py update` は `mkupdate.py` でカーネルとコンパイラを同梱する。試験起動中は `os.txt` の切り替え前から試験側のコンパイラを読む。ロールバック時は以前の組に戻る。旧版から初回更新するときは [更新形式の移行手順](../../docs/modules/update.md#oxide) を参照する。

`sdroot` には以前の SD 作成時のコピーが残り得る。次のコマンドでビルド先のファイルを検証できる。

```sh
python3 -c 'import sys; sys.path.insert(0, "tools"); import mkimage; print(mkimage.oxide_tool("build/zclaw/kernel8.img", "build/zclaw"))'
```

パスが出力されたらそのファイルがカーネル内の `CZTOOL2` の SHA-256 と一致する。`None` はタグのない構成。照合エラー時は同じビルド先の生成物を確認する。実機の `lib/tamago/probe.c` はサイズ、読み込み、ハッシュ照合、ファイルを閉じる処理の失敗を同じメッセージで報告する。

2026-12-27 の D3 検証では Go 1.27.5 のまま、試験カーネルが要求したコンパイラは `6f92363d…`、古い `sdroot` は `2e914714…` だった。PC 上で出力先だけ変えて比較した結果を示す。ハッシュは先頭8桁。

| Worker 有効のビルド条件 | 出力先1 | 出力先2 |
| --- | --- | --- |
| 通常 | b084b6ec | eca54278 |
| Go の `-trimpath` を追加 | c9759d88 | e001bfd2 |
| さらに生成先でビルドし、`go.mod` の依存先を `./deps/…` に統一 | e9a8ade1 | e9a8ade1 |

最後の条件では Worker 無効でも両方が `91a6d157…` となり、それぞれの組で全バイト一致した。`-trimpath` だけでは esbuild と typescript-go の `replace` にある絶対パスがビルド情報に残る。現在の Oxide 通常ビルドは最後の条件を採用している。Worker の有無など構成による違いは残るため、配布時には同じビルドの組を使う。

- node -e は SD のコンパイラでメモリ上の ES モジュールを生成。node /sd/file.ts は tsgo と esbuild を使い、
  依存ファイルを検証した CZC1 を実行する。単独版の出力は IIFE で、
  ES モジュール版の .czc と混在しないよう拡張子を .oxc とした。
- tsc は SD の入力（128 KiB まで）を診断し、出力指定時は同じ原稿をバンドルする。
  既存出力は上書きしない。zcode の補完・参照・定義検索は未保存の原稿を直接解析する。
  GUI も node と同じ検証済み .oxc を使う。/sd/apps/ の GUI 起動時は新規キャッシュを
  書き込まず、旧形式の ES モジュールはメモリ上でバンドルする。

## ZClaw の起動準備

`examples/zclaw/image.py` はキャラごとに対象カーネルの `node --prepare-bytecode`
を一時 SD 上で実行し、.oxc と .oxb を同梱する。手動で比較するときは
`--no-precompile` を指定して新規 SD を作る。自動比較は
`python3 tests/integration/zclaw_bytecode.py -B build/zclaw --compare` を使う
（`CZ_OXIDE_METRICS` が必要）。

QEMU で7人の会話画面を同じ順に開いたとき、アプリ起動からキャラの初回描画までの
中央値はソースのみ 10.504 秒、.oxc あり 1.296 秒、.oxc と .oxb あり 1.111 秒。
各条件で専用 SD を再起動し、各キャラ1回。計測ビルド `f625f5204ef688d2`、
ソラの吹き出し共通化前の測定。推論やエージェント起動の時間は含まない。

### 端末でソラを個別に準備する場合

SD にソースと依存ファイルを配置後、端末で `node --prepare /sd/zclaw/ui/avatar_sora.js` を実行すると、
アプリを開かずに avatar_sora.js.oxc を作成できる。作成時は prepared、有効な既存ファイルを
再利用したときは reused と表示する。準備を省いた場合は初回の Tab で生成する。
依存ファイルの変更も起動時に検出する。GUI ではキャッシュを作成できなければ従来の
メモリ内変換を試す。実行開始後の例外でアプリを再実行することはない。
キャッシュはバンドル済み JS とヒントなどを含み、Oxide による JS の解析は起動時に残る。

QEMU raspi3ap で CZ_OXIDE_METRICS と CZ_FRAME_STATS を有効にし、
ソラの VM 起動入口から初回 UI 登録までを測定した。画面転送時間は含まない。
変更前の3回は 8.64、8.47、8.82 秒。変更後の自動生成は 13.86 秒、
続く2回は 1.43、1.41 秒。別途 --prepare した場合は 1.46 秒でキャッシュは 664,031 B。
shared/draw.js にコメントを追加すると 13.89 秒で再生成し、次は 1.51 秒だった。
16 フレームの準備後、120 フレームの所要時間は変更前 8.002 秒、事前準備後 8.000 秒。
この区間の VM 確保回数は両方 5,040 回、GC は 20 回と 19 回。各1区間の参考値。
実機の SD 速度や CPU での所要時間は未確認。

### バイトコードまで事前生成する場合

CardputerOS の端末で `node --prepare-bytecode /sd/zclaw/ui/avatar_sora.js` を実行する。
必要なら通常の .oxc も生成し、アプリの本体を実行せずに .oxb を同じディレクトリに保存する。
有効な .oxb があれば再書き込みしない。通常の node ファイル起動と GUI は自動で参照する。
未保存プレビュー、node -e、CommonJS ローダーは対象外。従来の --prepare は .oxc のみを準備する。

- .oxb は検証済み CZC1 のダイジェスト32バイトと Oxide の OXBC（上限4 MiB）。
  .oxc は依存関係の検証と JIT ヒントの読み込みに必要。バイトコードを使っても、
  組み込み JS の準備やアプリ初期化、実行時の JIT は行う。
- ダイジェスト不一致、破損、非互換時はバンドル済み JS をコンパイルする。
  アプリの実行開始後に例外が出ても二重実行しない。更新後に .oxb を作り直すには
  同じ --prepare-bytecode を再実行する。通常起動では .oxb を書き換えない。
- チェックサムは破損検出用で、発行者を認証しない。ソースと同様に信頼できる SD 上で
  自分で生成したイメージを使う。

比較には CZ_OXIDE_METRICS と CZ_FRAME_STATS を有効にした同一カーネルを使う。
ソラの .oxc だけを用意した SD で起動し、Tab で開閉を3回行う。続いて端末から
--prepare-bytecode を2回実行し、prepared、reused の順に出ることを確認して3回開閉する。
各組の初回は hz=15 frames=120 の出力まで待つ。6回とも cache_hit=1 が前提。
image は読み込みに成功した OXBC のバイト数で、0 は JS コンパイルを表す。
entry_us はアプリ本体のコンパイル、またはイメージ読出し・検証・VM への展開にかかった時間。
mount_us は .oxc の検証、組み込み JS の準備、アプリ初期化も含む。
peak は UI 登録までの VM アロケータの最大値で、OS のファイルバッファ等は含まない。

QEMU raspi3ap、build 476f675be65dcc3d の測定例（両方とも .oxc は生成済み）。

| 指標 | .oxc のみ | .oxc と .oxb |
|---|---:|---:|
| mount_us（起動順） | 1542695 / 1535389 / 1560234 | 1058131 / 1300029 / 1342825 |
| entry_us 中央値 | 779700 | 551184 |
| peak 中央値（B） | 13269792 | 6471264 |
| UI 登録時使用量の中央値（B） | 6717824 | 6463584 |
| 120フレームの所要時間（µs） | 7993709 | 8007704 |
| 同区間の確保回数 / GC | 5040 / 19 | 5400 / 20 |

.oxc は 664031 B、追加の .oxb は 1312092 B。事前生成は読込込みで約1.47秒。
描画は各1区間で、アニメーションの状態は同期していない。実機 SD では未計測。

## 組み込み JS の事前コンパイル

tools/build.py の Oxide 構成では、lib/oxide/build.rs が events、runtime、
task-queues、bytes、web-url、web-events、bindings、ui と起動・終了の短い式を
ビルド時にコンパイルする。命令列をカーネルの読み取り専用領域で共有し、
文字列やプロパティキー、キャッシュは起動した VM ごとに初期化する。
アプリの .oxb と独立して動作し、SD への追加配置は不要。
任意のユーザー JS、動的な eval、SD から遅延ロードするモジュールには適用しない。

比較時は `-D CZ_OXIDE_SOURCE_BUILTINS` で従来の起動時コンパイルを選べる。
`-D CZ_OXIDE_METRICS` の builtins_us は init_events と bindings の合計で、
VM 自体の作成、アプリ本体の読込、起動・終了の短い式は含まない。
init_peak と init_live はこの時点の VM 確保量のピークと現在値。

QEMU raspi3ap、CZ_FRAME_STATS 有効。両構成で同一の avatar_sora.js.oxc と avatar_sora.js.oxb を
用意し、短い node スクリプトを1回実行した後に Tab でソラを3回開閉した。
各組の初回は16フレームの準備後に120フレーム計測。以下は起動3回の中央値。

| 指標 | 起動時コンパイル | 組み込みバイトコード |
|---|---:|---:|
| kernel8.img（B） | 6532592 | 6651376 |
| builtins_us | 234278 | 103364 |
| init_peak（B） | 1746912 | 951520 |
| init_live（B） | 1233152 | 926752 |
| mount_us | 1266238 | 1154325 |
| UI 登録までの VM ピーク（B） | 6471136 | 6220352 |
| UI 登録時の VM 確保量（B） | 6463424 | 6174208 |

120フレームは 8.003 秒と 7.995 秒。確保回数はともに 5400、GC は19回と20回。
描画は各1区間で、実機の時間や消費電力は未計測。

## VM とモジュールの扱い

- VM のスタック下限・メモリ計測・I/O は呼び出し元の OS スレッドが所有する。
  バックグラウンド実行中も別の VM を起動できる。コンパイラのワーカーは同時に1件だけ。
  プロセス停止・入出力の通知とタイマー期限は同じイベントループで待つ。
- SD の静的 import は lib/node/runtime.d.ts にある組み込み名と node: なしの別名を使う。
  パッケージ名と # で始まる参照は esbuild のリゾルバから SD に問い合わせる。
  読んだ package.json も CZC の依存に含める。.cjs と node_modules 内の
  CommonJS パッケージの default import は node:module のキャッシュを共有する。
  SDK の型宣言と組み込み JS の変更は .oxc のポリシー照合で検出する。
- Date.now() はシステムの時刻をミリ秒単位で返す（cz_wallclock_us）。SNTP や手動の時刻合わせで
  前後に飛ぶため、経過時間は performance.now() で測る。テストは oxide.clock。
- VM を動かすスレッドのスタックは 1 MiB 以上（shell.c の OXIDE_STACK、view.c の jsapp、
  Worker は workers.h の OW_STACK、Web ページは lib/web/beside.h の WEB_SIDE_STACK）。
  Rust から JS への再入は 448 KiB で InternalError、構文解析は 512 KiB で SyntaxError になる
  （lib.rs の NATIVE_STACK と PARSER_STACK）。エンジンの既定値 1 MiB はスタックと同じ大きさで、
  上限より先にスタックがあふれる。NATIVE_STACK は PARSER_STACK より小さく保つ。
  構文解析の下限より深い位置で eval を始めると、下限は無視され、さらに 1 MiB 使えるとみなされる。
  再入の種類ごとの確認は tests/oxide/stack.mjs と stack-worker.mjs、ページは web.runaway。
- タイマーは既存の優先度キューを共有し、各コールバック後に process.nextTick と
  Promise ジョブを処理する。AbortSignal と EventTarget も既存の実装を共有する。
  依存先を含むトップレベル await の完了を待って GUI を開始する。
- node:fs/promises は既存の FS ワーカーと非公開の書き込み領域を使用する。
  送信時に書き込み対象の範囲だけをコピーする。ワーカーに JS の参照は渡さず、
  完了時に ID で Promise を引く。読み取り結果は VM にコピーしてからジョブを解放。
  VM ヒープと I/O バッファの上限はそれぞれ起動時の空きヒープの半分と
  --memory-limit-mib の小さい方。合算の上限ではない。
  ファイル全体を読む場合は転送元と転送先が同時に存在する。
- node:net の TCP、node:tls、node:http、node:https は既存のソケットと通知ビットを共有する。
  受信バッファは次の read で再利用するため、受信した範囲を JS にコピーする。
  fetch は圧縮本文と SD へのストリーミング保存に対応する。
  UDP、DNS、同期 FS、Web Streams は tests/oxide/compat.py で検証する。
- 制約として、node -e と .cjs の起動にも SD コンパイラが必要。動的なモジュール解決は
  静的 import と挙動が異なる。メモリ上限は Rust の全確保を対象にしておらず、
  システムのヒープ枯渇時にはカーネルが停止し得る。

## Oxide の更新

正本は [dj-oyu/quickjs-oxide の aarch64-jit](https://github.com/dj-oyu/quickjs-oxide/tree/aarch64-jit)。
CardputerOS は third_party/quickjs-oxide のコミット ID を固定する。
通常の取得・ブランチ切り替え後は上記の submodule update を実行する。
ビルド中の自動取得やブランチ先頭への追従は行わない。

エンジンの変更は先に fork でコミットして公開する。CardputerOS では
サブモジュール内に未保存の変更がないことを確認し、以下の手順で更新する。
REV は公開済みのコミット ID を指定する。検証後に親の変更をコミットする。

```sh
git -C third_party/quickjs-oxide fetch origin aarch64-jit
git -C third_party/quickjs-oxide switch --detach "$REV"
git add third_party/quickjs-oxide
git diff --cached --submodule=short
```

## 検証

```sh
# compat.py と network.py は -D CZ_OXIDE_METRICS を付けたビルドを使う。
python3 tests/oxide/compat.py build/ox path/to/test-sd.img
python3 tests/oxide/shell.py build/ox path/to/test-sd.img
# Python cryptography を使用。証明書はテスト用の SD コピーだけに配置する。
python3 tests/oxide/network.py build/ox path/to/test-sd.img
timeout -k 5 180 python3 tests/integration/zcode_install.py -B build/ox
timeout -k 5 300 python3 tests/integration/zcode_service.py -B build/ox
timeout -k 5 210 python3 tests/integration/typescript.py -B build/ox --editor
timeout -k 5 150 python3 tests/integration/zcode_inlays.py -B build/ox
```

network.py は計測用ビルドが必要。TCP と TLS の各 9,000 バイトの送信、
HTTP の分割 JSON、SD への 32,769 バイトの保存、保存中の旧ファイルの可視性、
中断後の旧ファイル維持、HTTPS での正しい CA と異なる CA の扱いを確認する。
外部ネットワークは使わない。compat.py rotation では SD 上の CA 更新、失効による拒否、
同じ鍵で再発行した証明書での再接続も確認する。

計測時はビルドに `-D CZ_OXIDE_METRICS` を追加する。shell.py の標準出力と
標準エラーを同じファイルに保存し、`python3 tests/oxide/shell_metrics.py ログファイル`
でキャッシュの利用と解放後の残量を確認する。build_us はキャッシュ検索を含む
ビルド、load_us は CZC 読み込みと検証、run_us は VM 初期化から I/O 終了までの経過時間。
peak は Oxide のアロケータだけを対象とし、移動を伴う再確保の一時的な重複を含む。
コンパイラ、CZC 入力、FS ワーカー、スタックの使用量は含まない。
fs_live は終了時の FS バッファの残量。通常構成では計測しない。

タイマー移植前の実機 5a58995f1569db77 では 2 ファイルの TypeScript を実行し、Promise の結果
typed 42 を初回とキャッシュ利用時に確認。PC からのシリアルコマンド往復は
1,578 ms と 203 ms（各 1 回）。初回のワーカー処理は 203,309 µs、
その中のバンドルは 23,705 µs、型検査と位置の対応付けは 125,394 µs。
この差には SD 読み込みやシリアル待機が含まれる。
Wi-Fi の [遅延計測](../../tests/oxide/wifi-latency.md) は別構成で実施した。
