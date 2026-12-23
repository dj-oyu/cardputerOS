# ZClaw から CardputerOS のアプリを作る

[アバター7案と文字・音声会話を QEMU で試す](avatar/README.md)

QEMU 用の実験構成。ZClaw と同じ ZeroClaw Webhook の要求・応答形式を使う。
エージェント本体は外部で動く。端末では送信ごとにプロセスを起動し、処理後に解放する。

## ソラと話すファームウェア

下記の依存アーカイブを準備し、リポジトリ直下で実行する。辞書は手元のものを使い、配布しない。

```sh
export CROSS=aarch64-linux-gnu-
b=build/sora
python3 tools/build.py -B "$b" -j4 --strict -D CZ_ZCODE -D CZ_CZGITFS -D CZ_NODE -D CZ_TYPESCRIPT -D CZ_ZCLAW -D CZ_IME_SKK
python3 apps/zcode/skk_pack.py /path/to/SKK-JISYO.L "$b/zcode.skk"
python3 lib/typescript/pack.py build/ts/ts.tgz "$b/tools/typescript"
python3 examples/zclaw/image.py -B "$b" --emu --no-music --no-firmware --dictionary "$b/zcode.skk" -o "$b/sora.img"
timeout -k 3s 65s python3 tests/integration/sora.py -B "$b" --dictionary "$b/zcode.skk"
```

カーネルとSDのJSランタイムは同時に更新する。設定ファイルを同梱しなければオフラインのデモ応答になる。
設定の「H ホームとZClaw」から一覧表示、会話の有効化、返信の表示、動き、日本語入力キーを変更できる。
日本語入力キーはOSの共有設定。辞書と接続先の表示はファイルの有無を示す。

「AI通信」ではソラからの外部通信の可否、チャットの待ち時間、直近の接続情報、下書きと返信の消去を扱う。シェルから直接実行するプログラムの通信設定は独立している。

### 会話から開発へ

通常の文章はチャットに送る。開発時は `czgit init` と `czgit checkout main radio` でテスト用作業ツリーを準備する。以下の例で最後の引数を日本語の依頼文に置き換えると、設定したWebhookに仕様を問い合わせる。生成先は新規ファイルに限る。

- `/jsx radio Orbit --motion` で編集できるJSXを生成。Ctrl+OでZCodeから開き、F5でShapoGFXのCanvasをプレビューする。
- `/hono radio hello --demo` でNode互換QuickJS用のサーバーを生成。イメージ作成前に `python3 tests/integration/hono_stage.py /path/to/hono-4.12.15/package "$b/hono"` で依存モジュールを準備する。`node /wt/radio/hello.js --test` はループバックの一時ポートでJSONを検証して終了する。通常起動は127.0.0.1の8787番で待機する。
- `/git` で選択中のファイルの状態を端末内で確認する。`/git 次はどうする？` は状態と質問をWebhookに送る。パスや本文は自動で付けない。
- `/make` は従来のJavaScript形式。Ctrl+Kで変更を確認できる。

### OpenRouterの隔離試験

WindowsからWSLのビルド先を指定する。親ディレクトリの `.env` にある `OPENROUTER_API_KEY` はWindows側でのみ読む。モデルは `z-ai/glm-5.3:free` 固定。ログは `build/sora/openrouter-*` に保存する。

```powershell
python examples/zclaw/openrouter_test.py -B /path/to/build/sora chat
python examples/zclaw/openrouter_test.py -B /path/to/build/sora tools
python examples/zclaw/openrouter_test.py -B /path/to/build/sora fixture
wsl -- pgrep -af qemu-system
```

`chat` はSKK入力をテスト用中継経由で送信する。`tools` はPC側でモデルの関数呼び出しを検証し、新しいSDで状態確認、Hono生成、HTTP試験、生成ファイルのステージ、状態確認の順に実行する。既存のSDやホストのGitは操作しない。`fixture` は同じ操作を固定入力で試し、APIには接続しない。通常の会話画面からの自動ステージには対応していない。

- ホームでTabを押すと会話画面。Ctrl+Spaceか変換キーでSKKを開始し、Nihongo → Space → Enterで「日本語」を確定する。さらにEnterで送信。Tabで戻っても返信を受け取れる。長い返信は `/next` と `/prev` で読む。
- 下の手順でradioを作成したら、会話欄で `/make radio Lap --demo` を実行。外部連携時には `--demo` の代わりに作りたいアプリの説明を書く。生成成功時も自動で編集やステージは行わない。
- ホームまたは会話画面でCtrl+Oで編集、Ctrl+Kでczgitの確認。zcodeで保存後にCtrl+Lでソラに戻り、`/new Timer --demo` で同じ作業ツリーに追加できる。ファイル名は端末内で保持し、コードを自動送信しない。
- 下書きと最新の返信はRAMに保持する。未確定の変換は画面を離れると取り消す。ホームの「返信を表示」を切っても会話画面からは読める。

ホームの空4種類とポーズ4種類各2枚は `home.bin` にRGB565で収録した。素材変更時は
`CHROME=/path/to/chromium bun examples/zclaw/launcher-mock/build.mjs --bake` で再生成する。
会話画面ではB1のリグと動的な空を使用する。

### Windows版Sync-Strataで会話を確認する

Sync-Strataのセットアップで作成された `run/cfg/auto.json` とローカルモデルを使用する。
WSL側には同じソース、ビルド済みカーネル、ビルド先の `zcode.skk` が必要。
Windowsのリポジトリ直下で次のように実行する。-BはWSL側の絶対パスで指定する。

```powershell
python examples/zclaw/sync_strata_test.py --sync D:/apps/sync-strata/app/launcher/sync.cmd -B /path/to/cardputerOS/build/sora
wsl -- pgrep -af qemu-system
```

テスト専用に同梱のAPIサーバーを127.0.0.1の18181番で起動する。WSLの一時Webhookは
SKK入力の「日本語であいさつして」だけを受け付ける。API応答を端末に返し、ホームと会話の
画面を保存して終了する。常用ゲートウェイとしては使えない。

同じコマンドに次の引数を付けるとモデルによる開発を試せる。

- `--tools` はモデルに関数一覧を渡し、Honoの作成、HTTP試験、czgitの操作を最大12ターンで試す。呼び出し順はモデルが決める。テスト前のステージは拒否し、理由をモデルに返す。表情は最後の指定を `summary.json` に保存する。この試験ではソラの画面に配信しない。
- `--repair` は [repair](repair) の不具合を含むHonoアプリを使う。モデルはファイルを調べ、QEMUで例外を再現し、部分置換、再テスト、差分確認、ステージを行う。最大18ターン。サンプルの誤りは再現用に残す。
- `--jsx` はソラの入力欄から動くボールとサイズ変更ボタンを依頼する。ファームウェアが仕様を検査し、失敗時はエラーを付けて最大2回再依頼する。ZCodeのプレビューと生成された `Bounce.jsx` を保存する。

### 既存のJSをローカルモデルで修正する

Windowsのリポジトリ直下から次のように実行する。WSL側のビルド先は手元の環境に合わせる。作業対象のJSをログとローカルモデルへ渡すので、機密ファイルを含まない専用フォルダを指定する。

```powershell
python examples/zclaw/sync_strata_test.py --sync D:/apps/sync-strata/app/launcher/sync.cmd -B /path/to/build/sora --project examples/zclaw/repair --task 'まずテストで再現し、単価と個数から合計額を求める処理を直して。再テストして差分を確認して。'
```

- 入力は指定フォルダ直下のUTF-8の `.js` と `.mjs` が1〜12個。各16 KiB以下。ファイル名の拡張子より前は英字で始まる英数字と `_`、`-` の32文字以内。サブフォルダは対象外。
- 読み取り専用の `check.mjs` が `/wt/radio/app.js` などを読み込み、実測値をJSON化できる値としてdefault exportする。ホストが `expected.json` と比較する。Honoを使う場合は上記のHono依存モジュールを準備する。
- 元ファイルは変更しない。修正後のコピーは `build/sora/sync-*/work/`、差分は `changes.diff`、各試験の実測値とシリアルログは `run-*/result.json` と `run-*/qemu.log`。ツールの引数と結果は `model-*.json` と `tool-*.json`。最終回答の有無と試験の合否は別々に確認する。
- 実行ごとに新しい隔離SDでJSを実行する。テストとステージは別起動で、作業ツリーの全ファイルとステージ内容をSQLiteから取り出して照合する。初期コミットに元ソースは含まれないので、変更したファイルは `A`、未変更のファイルは `??` になる。元ソースとの比較には `show_diff` を使う。ステージ後は再編集できない。終了時にSDは破棄される。

### 開発用MCP

Windowsのstdioサーバー。ZeroClawのMCP設定例は以下の通り。パスはそれぞれWindowsのソースとWSLのビルド先に合わせる。既存のエージェントのMCPバンドルに `sora_dev` を追加する。

```toml
[[mcp.servers]]
name = "sora_dev"
command = "python"
args = ["D:/path/to/examples/zclaw/dev_mcp.py", "-B", "/path/to/build/sora"]
```

最初の呼び出しで専用SDを作る。対象は `radio/hello.js` のみ。5つのツールは `czgit_status`、`create_hono`、`read_hono`、`test_hono`、`czgit_add`。各操作が終了するとQEMUを停止し、接続終了時にSDを破棄する。生成したソースと試験ログは `build/sora/mcp-*` に残る。通常のSD、任意のコマンド、コミットやpushにはアクセスできない。

既存コードの修正には上の `args` の末尾に `"--project", "D:/path/to/project"` を追加する。ツール一覧は `list_files`、`read_file`、`edit_file`、`run_tests`、`show_diff`、`czgit_add`、`czgit_status` に切り替わる。読み取り済みのファイルで1か所だけ一致する文字列を置換できる。編集のたびに前の合格結果は失効する。ホスト単体試験は `python examples/zclaw/project_test.py`。

会話用Webhookは `{"response":"できたよ！","expression":{"key":"happy","seconds":4}}` の形式で任意の表情を指定できる。キーと表示時間は[表情用MCP](avatar/README.md)と共通。本文中の命令は実行しない。不正な表情でも返信本文は表示する。
Windowsの `build/sora/sync-日時/` に `server.log`、`strata-auto.log`、`qemu.log`、
`inference.json` と画面が残る。ログにはローカルパスが入るため配布しない。

## 試す

空の試験カードでシェルから次を実行する。既存の checkout があれば最初の2行は不要。

```sh
czgit init
czgit checkout main radio
zclaw radio Lap --demo
zclaw radio Ridge --studio
zclaw radio Orbit --motion
```

デモにはネット接続も設定も不要。生成先は /wt/radio 以下の Lap.js、Ridge.js、Orbit.js。
motion.img には radio、Orbit と Gauge を用意した。追加で生成するときは別名を使う。
配布用の studio.img には radio と Ridge があるため、再生成する場合は別名を使う。
zcode の Ctrl+K で未追跡のファイルを確認し、Esc で戻って F5 で試す。
矢印と Enter で操作し、I と Enter で SD のランチャーにインストールする。
インストール後も編集した内容を反映するには再度インストールする。
ステージとコミットは手動。既存ファイルの上書きは拒否する。
zcode が開いているときや未保存の下書きが残っているときは Ctrl+O で開く。
エディタに切り替えず生成するには node /sd/zclaw/make.mjs radio Lap2 --demo を使う。

## Webhook

ゲストから到達可能なサーバーを用意し、SD の /zclaw/config.json に次の形式で設定する。
実際の設定はリポジトリや配布イメージに含めない。

```json
{"url":"https://gateway.example/webhook","agent":"builder"}
```

任意の secret は HTTPS のみで X-Webhook-Secret に設定する。SD 上では平文で、
他のアプリからも読める。専用の権限を絞ったエージェントを使い、外部ツールを無効にする。
HTTPS はゲスト側の CA と時計の設定も必要。HTTP は隔離された試験用。
ゲストの 127.0.0.1 はゲスト自身を指す。

```sh
zclaw radio Score make a scoreboard with plus two and reset
```

名前は ASCII 英字で始まる英数字、ハイフン、下線の16文字以内。
指示と仕様を POST し、response 内の JSON を解析する。応答は 8 KiB 以下。
初期値でボタンを1回ずつ実行し、期待値と異なれば前回の応答とエラーを返して最大2回修正する。
モデルには既存ファイルや Git 履歴を送らない。期待値もモデルが作るため、意図に合うかはプレビューで確認する。

## 実行範囲

[demo.json](demo.json) が基本仕様。英数字などの表示可能な ASCII のタイトル、
符号付き32ビット整数1個、ボタン1〜3個の画面を生成する。状態は起動時に初期化する。
各操作は空白区切りの逆ポーランド記法で23トークン以内。x は現在値。
演算子は + - * / % < > == と三項演算子 ?。例えば x 0 > x 1 - 0 ? は0を下限に1を引く。
二項演算後に JS の |0 を適用する。ゼロ除算も0になる。

## 描画と操作

[studio.json](studio.json) は SVG の風景、Canvas の数値と折れ線、進捗バーを組み合わせる。
view は [コンポーネント名, プロパティ, 子要素…] の配列で、最大48要素、深さ10。
生成先には TSX と同じ UI.createElement を使う JS を保存する。
モデルから受け取るタグ、属性名、Canvas のメソッドは [make.mjs](make.mjs) の許可リストで制限する。
座標や色、描画量などの実行時制限は F5 でも確認すること。

- Button の action は buttons の添字。文字列 "open" は Modal を開く。
- "$value" は現在の整数値。Progress はこの値を表示し、Slider と Toggle は値を更新する。
  Input の入力内容は "$input" で表示できる。整数、入力欄の文字列、モーダルの開閉はそれぞれ画面全体で共有する。
- Tabs は labels と同数の子要素を持つ。List の items は文字列の配列。
  ScrollView は子要素単位でスクロールする。各リストとタブの位置は個別に保持する。
- Canvas の commands は ["fillStyle","#5be8c1"] や ["fillRect",0,0,80,4] の配列。
  Svg の下に置けるのは G、Rect、Circle、Line、Path、Polygon、SvgText。
  幅260、高さ106に収めると zcode のプレビューでも見える。
- [motion.json](motion.json) のように Canvas に fps を指定すると永続描画になる。
  clear、fillRect、fillCircle、drawLine の末尾に色を指定する。
  座標には ["wave", 中心, 振幅, 周期ミリ秒, 位相ラジアン] も使える。
  数値の描画は通常の QuickJS、ボタンの状態変更は Oxide が担当する。
  [永続 Canvas の使い方と計測](../node/Canvas.md) を参照。

手書きの JSX は [Studio.tsx](../node/Studio.tsx) と [型宣言](../../lib/typescript/ui.d.ts) を参照。
Box は背景色付きの縦配置、Stack は同じ位置に重ねる。Grid は等幅列。
Image はパレット付き文字列配列、Icon は24角のパス。Input は印字可能な ASCII と Backspace に対応する。
Input にフォーカス中は Ctrl+I でインストールする。Slider は左右で調整し、上下で移動する。
手書きの変更コールバックでは状態更新後に redraw() を呼ぶ。

SVG は JSX 専用。パスは M/L/H/V/Q/C/Z と各小文字に対応。サブパスは個別に塗る。
色は RGB 整数か #rrggbb、2色の配列で上下のグラデーション。
変換は6数値の行列、clip は軸に平行な [x,y,幅,高さ]。線幅は画面上の1〜12ピクセル。
文字は左上基準、固定フォントで不透明。Canvas は [ui.js](../../lib/node/sd/ui.js) の描画用 API を使う。
両者とも [共通の C 描画処理](../../lib/node/vector.h) に渡す。1図形128点、座標±2048、
1画面96ウィジェット、描画命令は合計16 KiB まで。外部 SVG の読み込みやブラウザーの DOM は提供しない。

通常の Node 互換 QuickJS が表示と入力を担当する。oxideStep は Rust 側で命令を検査して
整数式を生成し、操作ごとに QuickJS-Oxide でコンパイル・実行して VM を破棄する。
モデルの自由記述コードは実行しない。Oxide のメモリは Node の VM 上限外で、カーネルと分離されず、
panic で停止し得る。信頼できる試験環境に限る。標準カーネルには oxideStep がない。

## 再現

[Node の依存アーカイブ](../../docs/modules/apps.md) を build/ts に準備する。
[Oxide](../../tests/oxide/README.md) のオフライン Cargo キャッシュと AArch64 対応 Rust が必要。
生成済み JS の実行には Go、Hono、TS コンパイラは不要。Studio.tsx のコンパイルには
TypeScript のアーカイブも用意する。カーネル、SD の tools/node、型宣言は一緒に更新する。
Linux または WSL のリポジトリ直下で実行する。

```sh
export CROSS=aarch64-linux-gnu-
b=build/claw
python3 tools/build.py -B "$b" -j4 --strict -D CZ_ZCODE -D CZ_CZGITFS -D CZ_NODE -D CZ_TYPESCRIPT -D CZ_ZCLAW
python3 tests/integration/zclaw.py -B "$b"
python3 lib/typescript/pack.py build/ts/ts.tgz "$b/tools/typescript"
python3 tests/integration/vector_ui.py -B "$b"
python3 tools/mkimage.py --emu --no-music --no-firmware -B "$b" -o "$b/fresh.img" \
    --extra lib/node/sd=tools/node --extra "$b/apps/czgit.app=apps/czgit.app" \
    --extra examples/zclaw/make.mjs=zclaw/make.mjs --extra examples/zclaw/demo.json=zclaw/demo.json \
    --extra examples/zclaw/studio.json=zclaw/studio.json --extra examples/node/Studio.tsx=Studio.tsx \
    --extra examples/zclaw/motion.json=zclaw/motion.json --extra examples/node/Gauge.tsx=Gauge.tsx \
    --extra "$b/tools/typescript=tools/typescript"
```

統合試験は専用 SD とゲスト内の模擬 Webhook で不正命令、期待値の修正、重複拒否、
Git の状態、F5、インストール、再起動後の数字の描画を確認する。
