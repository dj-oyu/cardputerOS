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
実機は /sd/oxide/probe.bin、QEMU は /sd/probe.bin を使う。
実行時にカーネルがイメージのダイジェストを照合する。
実機用 SD では同じビルドの licenses と esbuild.LICENSE.md も /sd/oxide/licenses に配置する。

- node -e は SD のコンパイラでメモリ上の ES モジュールを生成。node /sd/file.ts は tsgo と esbuild を使い、
  依存ファイルを検証した CZC1 を実行する。単独版の出力は IIFE で、
  ES モジュール版の .czc と混在しないよう拡張子を .oxc とした。
- tsc は SD の入力（128 KiB まで）を診断し、出力指定時は同じ原稿をバンドルする。
  既存出力は上書きしない。zcode の補完・参照・定義検索は未保存の原稿を直接解析する。
  旧形式のインストール済み ES モジュールは起動時にメモリ上でバンドルする。
- VM のスタック下限・メモリ計測・I/O は呼び出し元の OS スレッドが所有する。
  バックグラウンド実行中も別の VM を起動できる。コンパイラのワーカーは同時に1件だけ。
  プロセス停止・入出力の通知とタイマー期限は同じイベントループで待つ。
- SD の静的 import は lib/node/runtime.d.ts にある組み込み名と node: なしの別名を使う。
  パッケージ名と # で始まる参照は esbuild のリゾルバから SD に問い合わせる。
  読んだ package.json も CZC の依存に含める。.cjs と node_modules 内の
  CommonJS パッケージの default import は node:module のキャッシュを共有する。
  SDK の型宣言と組み込み JS の変更は .oxc のポリシー照合で検出する。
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
