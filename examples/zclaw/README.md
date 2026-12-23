# ZClaw から CardputerOS のアプリを作る

[アバター7案と文字・音声会話を QEMU で試す](avatar/README.md)

QEMU 用の実験構成。ZClaw と同じ ZeroClaw Webhook の要求・応答形式を使う。
エージェント本体は外部で動く。端末に常駐プロセスは追加しない。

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
