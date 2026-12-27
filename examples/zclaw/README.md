# ZClaw から CardputerOS のアプリを作る

[アバター7案と文字・音声会話を QEMU で試す](avatar/README.md)

[画面遷移と検査方法](navigation.md)

## スキン

設定の「ホームとZClaw」→「ランチャー」で「公式 (upstream)」と「ZClaw」を選択できる。ホームに戻ると反映される。公式版は Tab で次のアイコンに移動し、ZClaw を有効にしていればアイコンから会話を開ける。ZClaw 版は Tab で会話に切り替える。以前の分割表示の設定 (home.split) を引き継ぎ、初期値は ZClaw 版。

設定の「音量」と「ホームとZClaw」のどちらからも「ZClawの読み上げ」を変更できる。声のモデルがある場合はオフ・mio・yamatoを選択可能。読み上げ中は Esc で停止する。

「できること」→「ZClawの操作」で左右を押すと、会話・作業・ホームの操作を確認できる。通信は発生しない。

設定の「ホームとZClaw」→ スキンで左右キー、または Enter で一覧を開く。次に開いたホームと会話画面に反映する。
スキンを切り替えても会話、作業先、権限は共通。
既定の avatar_sora ソラのほか、avatar_fox キツネ、avatar_jelly ゼリー、avatar_rabbit ウサギ、avatar_denjiro でんじろう、avatar_bon BON、avatar_cat 電脳猫を選べる。
avatar_cat は3D頂点をソフトウェアで投影する。会話画面の時間帯は朝5時、昼10時、夕16時、夜18時に切り替わる。
ホームではスキンに対応するミニキャラがツールの実行状態に反応する。
ファームと `image.py` で作ったSDを一緒に更新する。開発時は[顔と背景の調整記録](avatar/art-direction.md)を参照。

### 起動と設定

カーネルは `zclaw.skin` に対応する `/sd/zclaw/ui/avatar_名前.js` を開く。各起動ファイルが読み込むのは共通の `chat_ui.js` と選択したキャラのモジュール、そこから参照する依存ファイルだけ。SD には全員のソースを配置する。

`examples/zclaw/image.py` は `--emu` と `--release` の両方で、各キャラの `.js.oxc` と `.js.oxb` を起動ファイルの隣に同梱する。初回の生成には QEMU、mtools と対象のカーネルが必要。専用の一時 SD で `node --prepare-bytecode` を実行する。ユーザーの SD や推論先の設定は使わない。更新パッケージ（.czu）単体には UI ファイルは入らない。

生成物はビルド先の `zclaw-bytecode/` に保存する。カーネルや共通 JS が変わると全員、起動ファイルやキャラの JS が変わると該当キャラを再生成する。初回変換の検証や軽い開発用に新規 SD を作るときは `--no-precompile` で省略できる。`--keep` では既存のキャッシュは消えない。SD 上で編集後に作り直す場合は、たとえば `node --prepare-bytecode /sd/zclaw/ui/avatar_denjiro.js` を実行する。

USBで既存のSDを更新するときは、ホームに戻り、先に対象のカーネルと `image.py` の `extras()` にあるUI・共通モジュール・素材を揃える。会話用JSや共通モジュールの更新後は、次のコマンドで実機の7体分を再生成し、両ファイルがあることを確認する。成功時は最後に `PASS` が出る。スキンを追加した場合はバッチにも追加する。

```sh
python tools/czterm.py batch -f examples/zclaw/prepare-ui.batch
```

設定は `zclaw.*` に統一した。既存の SD を使うときは更新前に `/sd/system/settings.ini` をバックアップし、行頭の旧接頭辞 `sora.` を `zclaw.` に一括置換する。新旧両方の行がある場合は新しい行を残す。外部通信と履歴保存は設定なしの場合にオンになるので、オフで運用する場合は `zclaw.online=0` と `zclaw.history=0` を確認する。

## 長い会話

Ctrl+W で作業先を空欄にして、直接推論の設定で普通に会話する。完了した往復は
Tab でホームに戻っても同じ起動中は維持する。`/clear` で文脈をリセットできる。
履歴の削除とは別の操作。保存済みの会話は再起動後に自動で再送しない。

* 通常会話では過去の発言と返信の全文を毎回推論先に送る。SD への履歴保存が
  無効でも、会話中は RAM に保持する。推論先やモデルを切り替えても
  会話は続き、切り替えて最初の発言でそれまでの会話をすべて新しい推論先に送る。
  見せたくないときや、利用者が替わるときは、先に `/clear` を実行する。
* 開発エージェント、コマンド、Webhook はこの文脈を使わない。
  開発タスクと直接推論の通常会話には固定の往復数制限はない。
* 本文と管理レコードに合計4 MiBの上限を設ける。実際の上限はモデルの
  コンテキスト、出力枠、HTTP 受信上限にも依存する。途中の発言を自動で
  捨てない。出力上限で切れた応答や通信失敗は次の文脈に採用しない。
* UTF-8 の本文は1往復ごとに保持。毎回、ネイティブ側で JSON の特殊文字を
  エスケープし、8 KiB の作業領域から再利用する同サイズの ArrayBuffer に渡す。
  fetch が送信を終えた分だけ次を生成する。接続先は chunked POST に対応する必要がある。
  返信側は最大2,048生成トークンの JSON をまとめて読む。

実機試験の手順は [長期会話の計測](longchat.md) を参照。

## 返事を声で聞く

設定の「音量」または「ホームとZClaw」→「ZClawの読み上げ」で `mio` か `yamato` を選ぶ（初期値はオフ）。声と読みのモデルが SD に必要。
計算はすべて端末内で行い、返事を待つ間にモデルを読み込む。

Esc は、話している間は声を止め、考え中は依頼を取り消し、どちらでもなければ画面を離れる。開発エージェントの作業中は確認を出す。
Tab なら依頼を続けたままホームに戻る。次の発言を送っても前の声は止まる。

## 端末で実行する開発エージェント

Ctrl+W で既存の czgit 作業名（例 `radio`）を入力し、Enter で決定する。
ZCode から Ctrl+L で開くと選択中のファイルの作業名を引き継ぐ。空欄で決定すると作業先を解除する。
権限は Shift+Tab で次の順に切り替える。作業先を変更したときと依頼終了時は読取専用に戻る。

| モード | ツールの動作 |
| --- | --- |
| 読取専用 | 一覧・ソース・型情報・差分を自動で参照する。変更・ビルド・実行は禁止。 |
| 毎回承認 | ツールごとに引数を表示する。左右で詳細を読み、y で許可、n で依頼を中止する。Enter は不要。 |
| すべて許可 | 編集・実行を含め、対象の依頼で利用できるツールを自動で実行する。 |

例えば「今の実装の問題点をレビューして」と入力して Enter を押す。
作業先のファイルや差分は読取専用でも推論先に送られる。履歴が有効なら端末に記録する。

### エージェントからの Git 操作

モデルには `git` ツールを公開する。例は `{"command":"git status --short"}`。
先頭の git または czgit は省略可能。ローカルの czgit サービスに直接渡す。
シェル展開、外部 Git、リモート操作は使わない。Ctrl+L は保存済みファイルを
zcode からソラへ渡し、メニューの Build / CZC は別の操作として扱う。

| 権限 | 対応する引数 |
| --- | --- |
| 全モード | status、status --short、diff、diff --cached（--staged）、ls-files、log --oneline（最新16件）、rev-parse HEAD、rev-parse --abbrev-ref HEAD、branch、worktree list |
| 毎回承認・すべて許可 | add FILE、restore --staged FILE、commit -m MESSAGE、branch NAME [BASE]、switch BRANCH、worktree add TREE BRANCH、merge --ff-only BRANCH |

毎回承認では読み取りも含め、作業先とコマンドを確認して y / n で判断する。
ステージ操作は直下の JS / JSX / TS / TSX / C を1ファイルずつ指定する。
コミットはステージ済みの全変更を含む。同じ依頼内で先に diff --cached を
取得する必要があり、ステージ内容・ブランチ・HEAD が変われば再確認が必要。
コミットメッセージにシェル用の引用符は不要。ブランチの起点は HEAD または
既存のローカルブランチ。新しい作業ツリーの作成後も依頼の対象は変わらない。
Ctrl+W で作業先を選び直せる。履歴の書き換えや強制削除は公開しない。
毎回承認では5分間回答がない場合も中止する。承認済みの変更は取り消さない。
長い依頼は `/wt/radio/task.txt` に書き、`@task` で読み込める。
試験の日本語の依頼文は [focus-task.txt](focus-task.txt) にある。
既存の `/wt/radio` の内容や差分をモデルに送り、直接編集して生成コードを実行する。
未保存の作業や秘密情報を含まない専用の作業ツリーと、信頼できる推論先を使うこと。
生成アプリには通常の jsapp と同じ権限がある。隔離用の仮想マシンではない。

### 推論サーバーの設定

端末の Settings → H →「推論サーバー」に、登録したサーバーが並ぶ。使用中のものにチェックが付く。
「サーバーを追加」で選ぶもの:

| 選択肢 | 入れるもの | 通信 | 差分だけの送信（会話が残る期間） |
| --- | --- | --- | --- |
| OpenAI | 鍵、モデル | Responses（Chat Completions も可） | できる（約30日） |
| Anthropic | 鍵、モデル | Messages | できる（ベータ版のスレッド機能。最長1時間） |
| Google Gemini | 鍵、モデル | Interactions | できる（無料枠1日、有料枠55日） |
| OpenRouter | 鍵、モデル | Chat Completions（Responses、Messages も可） | できない |
| その他 | アドレス、名前、鍵（任意）、モデル | Chat Completions、Responses、Messages から選ぶ | サーバーによる |

「その他」は件数の制限なく登録でき、同じ会社を別の鍵で複数登録してもよい。アドレスは `192.168.0.10:8080` のように短く書けば残りを補う。
モデルはサーバーの一覧から選ぶ。40件を超えるときは名前の一部で探せる。一覧がなければ手で入力する。
一覧でサーバーを選んで Enter、「このサーバーを使う」で Enter を押すと切り替わる。
「接続テスト」は短い質問を1回（差分を送れる方式では2回）送り、返事と時間か、失敗の理由を出す。初回は `connect.mjs` のコンパイルを待つ。

HTTPS のサーバー（上の4社はすべて）は、SD の `/system/certs/ca-bundle.pem`（`mkimage.py` が入れる）で確かめる。
別の認証局だけを信頼させるときは `/tools/node/ca.pem` を置く（`image.py --ca ファイル`）。

### PC から USB で登録する

USB で接続し、リポジトリのルートで次を実行する。ファームウェアの更新は不要。

~~~sh
python tools/czterm.py zclaw-server
~~~

接続先を選び、モデル ID と API キーを入力する。キーは非表示で、PC 側に一時ファイルを作らない。
SD には設定アプリと同じ形式で平文保存する。キー付きの接続先には HTTPS が必要。
最初の登録は自動選択し、既存の接続設定がある場合は追加だけを行う。
同じサービスを複数登録すると名前に番号が付く。設定 → Home → 推論サーバーを開き直し、使用するサーバーを選んで接続テストを行う。
新規登録では画像送信は既定でオン。PC からは --no-images で無効にできる。既存の接続設定は維持し、サーバーへの会話保存は既定でオフ。
履歴には依頼ごとの API 報告値を入力（in）と出力（out）に分けて記録。内訳のない API は合計（tok）のみ、使用量が不明なら非表示。再送・キャッシュ入力も含み、料金やコンテキスト占有量とは異なる。旧版の通常会話は入力のみ。

画像を添付すると会話画面に約30秒間プレビューを表示する。Esc で閉じる。閉じた直後の500msは Esc による中断を受け付けない。

待機 HUD の IN / OUT は全モデル・全アバターの履歴を依頼開始時刻で集計する。
24H は直近24時間、1W は直近7日間。K は千、M は百万、G は十億。
内訳のない履歴がある期間には * を付け、内訳が判明した分だけを合算する。
内訳が一件も判明しない期間は --、履歴が空なら 0。履歴記録を無効にすると集計は非表示。
会話の未保存分も集計し、表示のために SD への保存を早めない。

同じ検証失敗が別の変更でも続き、初回失敗までと同量以上を再試行に使った場合、2回目で再確認を促す。使用量が不明なら従来どおり3回目。編集停止は5回目のまま。

~~~sh
python tools/czterm.py zclaw-server openrouter --key-env OPENROUTER_API_KEY
python tools/czterm.py zclaw-server custom --url https://example.org/v1/chat/completions --model example
~~~

指定できるサービスは openai、anthropic、gemini、openrouter、custom。
独自 URL の末尾に API 名がなければ Chat Completions を補う。鍵なしのローカル接続は custom でキーを空のまま Enter。
--key-env は実行環境の変数名を指定する。.env ファイルの自動読み込みは行わない。

設定は1件が SD の `/zclaw/servers/名前.json` の1ファイルで、`/zclaw/inference.json` が使用中のものを指す（`{"server":"openai"}`）。
PC で書いてもよい。名前に使えるのは英数字と `.` `_` `-`。以前のように `inference.json` へ直接書いた設定も使え、設定画面を開くと一覧に移る。
これらのファイルは配布用イメージに含めない。

```json
{"name":"自宅","url":"https://example.org/v1/chat/completions","model":"qwen3.8-flash-next-sync-s"}
```

| 項目 | 意味 |
| --- | --- |
| `url` | 末尾が `/chat/completions` `/responses` `/messages` `/interactions` のどれか。通信の方式も末尾で決まる |
| `key` | そのサーバーだけに送る。SD に平文で残るので、権限と利用額を絞った専用の鍵を使う |
| `privateTest` | `true` なら暗号化されない HTTP でも鍵を送る。設定画面では確認のあとに付く。ほかの人がいるネットワークでは使わない |
| `images` | 画像を読めるモデルで `true` |
| `effort` | 考える量（`none` `low` `medium` `high`）。省略するとサーバーの既定。対応していないモデルではエラーになる |
| `stateless` | `true` なら会話をサーバーに残さず、毎回すべて送る |

差分を送れる方式では、新しい発言とツールの結果だけを送る。
Chat Completions は毎回、会話とツールの結果と画像をすべて送り直すので、長い作業ほど送信量の差が大きい。

* 会話の内容が上の表の期間サーバーに残る。追加のときに確認し、あとから「会話をサーバーに残す」で変えられる。単発の質問は残さない。
* 減るのは送信量。過去の分も入力トークンとして課金される（キャッシュの割引は各社の規定による）。
* 送った画像もサーバー側の会話に残るので、入力トークンは Chat Completions（最新の1枚だけ）より増える。
* サーバーが会話を忘れたとき（400 か 404）と、保存しないサーバーでは、全体を送る方式に自動で戻る。
  Sync Strata の `/v1/responses` は後者で、差分は送れない。
* 出力の上限は思考を含めて Responses が 25000、Messages が 16000 トークン。Chat Completions は、OpenAI・Google・OpenRouter では
  指定せず、ほかでは 2048（断られたら指定なしで送り直す）。

会話、ツール定義、推論ループは端末の QuickJS Oxide で管理する。
開発には `agent.mjs` と同じディレクトリに `progress.mjs`、`observation.mjs`、`sketch.mjs` も必要。
直近32件のツール名・引数・結果を参照し、1〜8手の周期が3周したら
方針転換を促す。警告の次の推論以降も同じ周期が4周以上続けば中断する。
判定は各推論のツール一式が終わった時点で行う。表情変更は対象外。
回答できず有効な操作もない状態（出力上限を含む）が3回連続した場合も中断する。
異なる操作が延々と続く場合や9手以上の長い周期は検出を保証しない。
PC の MCP サーバー、TypeScript、Git、履歴DBのインポートは不要。
通常会話と単一ファイル生成もこの接続先を優先する。従来の Webhook と
`--project` によるPC側の比較試験は別経路。

### 3D のスケッチ（TinyGL）

「回る立方体を描いて」「燃える炎を作って」のような依頼では、作業ツリーに TinyGL の C スケッチ（`cube.c` など）を書き、
場所ごとに色が決まる絵は GLSL のフラグメントシェーダー、立体は三角形で描いて、
端末上で実行して自分で直す。`main()` と GLUT で書いた PC 用の OpenGL 1.x プログラムでもよい。言語と関数は [docs/modules/tgl.md](../../docs/modules/tgl.md)。

| ツール | 動作 | 読取専用 |
| --- | --- | --- |
| `edit_file` | find は必須。新規だけ空文字。変更した .c は一括編集の末尾で試描 | 不可 |
| `gl_api` | 使える関数の宣言。`words` で絞り込む。空の words で作画規則も取得 | 可 |
| `run_sketch` | コンパイルし、画面に出さずに30フレーム描く | 不可 |

`run_sketch` は、コンパイルエラーと実行時エラーなら行と列、描けたら三角形の数、C と V3D の時間、
printf の出力、最後のフレームを返す。空の画像、頂点の欠落、1フレーム33 msを超えるものは FAIL とする。
エラーには該当する行の本文と、似た関数名を付ける。前回合格時からの40×17セルの変化数、以前の内容へ戻しただけの変更、2回目以降の PASS も知らせ、5回 PASS したらそれ以上の微調整は断る。
5回の PASS、変更なしの再実行の2回目、1ファイル14回の試行のどれかに達したら、次の返答はツールなしで求めて作業を終える（完成の報告とツール呼び出しを同時に返し続けるモデルがあるため）。
失敗や未検証でも最終回答を受け付ける。既存のファイルを直したときは `show_diff` で差分も見る。

画像は40x17文字の図として必ず返す（`.` が背景、シェーダーでは黒。文字が最も強い色、行頭の数字が `gl_FragCoord.y`）。画像を読めるモデルなら
`inference.json` に `"images":true` を加えると、320x170 の PNG も送る。1枚で約220 KBになるため、
会話には最新の1枚だけを残す。画像を受け付けないモデルで有効にすると、推論先がエラーを返す。
最後の画像は `/sd/zclaw/sketch.png` に残る。

PC では同じエージェントを端末なしで試せる。`node examples/zclaw/dogfood.mjs 出力先 作業ツリー "依頼"` は、端末の機能を
`tests/host/tgl/sketch.c` などに置き換え、全応答と時間を `log.jsonl` に、試した絵を PNG に残す。

終わったら、入力欄が空のまま Enter を押すと、動くスケッチを全画面に表示する（Esc で戻る）。F5（Fn+5）でも同じで、こちらはホームでも使える。Ctrl+O は ZCode で開く。
ソラに見えているのは最後の1フレームの静止画だけ。QEMU には V3D がなく、同じ三角形の線画になる。

### node --test と Observation

[検証器の選択規則と、人が判断する範囲](OBSERVATION.md) を参照。

Oxide と同じビルドの probe.bin を使う。シェルで `cd /wt/lab` の後に `node --test`、
または `node --test /wt/lab`。SD ディレクトリも指定できる。
直下の test または *.test に .js/.jsx/.ts/.tsx/.mjs が付くファイルを名前順に最大64件読み、
仮想エントリから一つの VM で順次実行する。テストファイル名は英数字と _.- で95バイト以内。
サブディレクトリ探索、ファイルごとの VM 分離、カバレッジは未対応。

```ts
// total.test.ts
import test from "node:test";
import assert from "node:assert/strict";
import {total} from "./total.js";
test("negative count", () => { assert.equal(total(120, -2), 0) });
```

- test、it、同期の describe、beforeEach、afterEach に対応。テスト本体とフックは Promise も待つ。
- エージェントは JS/TS の変更を1回の推論ごとにまとめ、同じコマンドを別プロセスで実行する。switch/merge は HEAD の変更時に実行する。
  読取専用では実行せず、毎回承認ではテスト実行も承認を求める。自動実行を伴う編集には作業先のテストを実行できる権限が必要。
- 直近のツール応答に結果を追記する。r は依頼中の変更番号。GREEN は成功、RED は失敗、EMPTY は0件、SKIPPED は未承認。
  同じ変更に自動で再試行しない。明示的な `node_test` で再実行できる。実行の上限はエージェント経由で30秒。
- 固定の TDD 指針はテストを先に書くよう促す。依頼文の語句によるツール制限は行わない。
  テストの失敗を理由に回答を差し戻さない。履歴の作業完了とテスト合格は別の記録。
- `App.tsx` と同じ階層の TS/TSX が対象。型照会とコンパイルは ZCode と同じ SDK を使う。
- `run_tests` は作業先の `App.tsx` を読み、ZCode のプレビューと同じ経路で
  コンパイルする。生成物は VM に直接渡す。試運転用の SD ディレクトリは作らない。
  `check.json` がなければ起動確認のみ。ある場合は最大10キーを入力し、
  フォーカス、ウィジェット、Canvas 描画命令が最初に一致したフレーム番号を
  `expected.json` と照合する。静止画面の操作向けで動画には非対応。
- 履歴保存が有効なら Ctrl+H で確認する。変更一覧の K は編集時の記録、
  Ctrl+K → Enter は現在の czgit 差分、Ctrl+O は ZCode。自動ステージはしない。

Windows + WSL での再現手順（ビルド後、Windows のリポジトリ直下から実行）。
WSL の python.exe が Windows の Python を指すこと。試験専用の TCP 転送で
QEMU と Windows のループバックを接続し、一時キーを使用する。
前半で Sync Strata が終了した後、後半はオフラインで同じ仮想SDのコピーを再起動する。

```powershell
python examples/zclaw/sync_strata_test.py --sync D:/apps/sync-strata/app/launcher/sync.cmd -B /path/to/build/sora --device-agent
wsl -e timeout -k 3 105 python3 examples/zclaw/history_review.py -B /path/to/build/sora build/sora/sync-YYYYMMDD-HHMMSS
```

## ソラと話すファームウェア

ソラ、チャット、開発ループ、生成アプリはすべて QuickJS Oxide 上で動く。
型検査は tsgo、変換は esbuild が担当する。作業中のソースと依存先は czgitfs の
同一作業ツリーから直接読み、テスト用の出力は単一の App.js にまとめる。
カーネルと同じビルドの probe.bin が必要。A/B 構成の配置先は `/sd/oxide/probe-a.bin` と `/sd/oxide/probe-b.bin`。
旧版の q.crate と SD 上の TypeScript 5.9.3 は不要。


[Oxide のビルド環境](../../lib/oxide/SHELL.md) と TamaGo を準備し、リポジトリ直下で実行する。辞書は手元のものを使い、配布しない。

```sh
export CROSS=aarch64-linux-gnu-
b=build/sora
python3 tools/build.py -B "$b" -j4 --strict -D CZ_ZCODE -D CZ_CZGITFS -D CZ_ZCLAW -D CZ_IME_SKK
python3 apps/zcode/skk_pack.py /path/to/SKK-JISYO.L "$b/zcode.skk"
python3 examples/zclaw/image.py -B "$b" --emu --no-music --no-firmware --dictionary "$b/zcode.skk" -o "$b/sora.img"
timeout -k 3s 210s python3 tests/integration/sora.py -B "$b" --dictionary "$b/zcode.skk"
```

カーネルとSDのJSランタイムは同時に更新する。設定ファイルを同梱しなければオフラインのデモ応答になる。
設定の「H ホームとZClaw」から一覧表示、会話の有効化、返信の表示、動き、日本語入力キーを変更できる。
日本語入力キーはOSの共有設定。辞書と接続先の表示はファイルの有無を示す。

「AI通信」ではソラからの外部通信の可否、チャットの待ち時間、直近の接続情報、下書きと返信の消去を扱う。シェルから直接実行するプログラムの通信設定は独立している。

### 会話から開発へ

作業先が未選択のときは通常の文章をチャットに送る。開発時は `czgit init` と `czgit checkout main radio` でテスト用作業ツリーを準備する。以下は従来の単一ファイル用の例。生成には毎回承認かすべて許可を選ぶ。

- `/jsx radio Orbit --motion` で編集できるJSXを生成。Ctrl+OでZCodeから開き、F5でShapoGFXのCanvasをプレビューする。
- `/hono radio hello --demo` でNode互換QuickJS用のサーバーを生成。イメージ作成前に `python3 tests/integration/hono_stage.py /path/to/hono-4.12.15/package "$b/hono"` で依存モジュールを準備する。`node /wt/radio/hello.js --test` はループバックの一時ポートでJSONを検証して終了する。通常起動は127.0.0.1の8787番で待機する。
- `/git` で選択中のファイルの状態を端末内で確認する。`/git 次はどうする？` は状態と質問をWebhookに送る。パスや本文は自動で付けない。
- `/make` は従来のJavaScript形式。Ctrl+Kで変更を確認できる。

### 単一ファイルの修正案を確認する旧形式

1. ZCodeで作業ツリーのファイルを保存し、Ctrl+Lでソラに切り替える。Shift+Tab で毎回承認を選ぶ。
2. `/edit タイトルをSKY COUNTERに変更` のように依頼する。表示されたパスを確認し、`y` で保存済みファイルの全文と依頼を設定中の推論先に送る。秘密情報を含むファイルは送らない。`n` なら送信しない。
3. 行番号と変更前後を確認する。複数ページの場合は左右キーで移動する。最終ページで `y` を押すと保存、どのページでも `n` で破棄する。元ファイルの内容が送信時と異なる場合は保存を中止する。
4. Ctrl+OでZCodeに戻り、F5で実行、Ctrl+Kでczgitの差分を確認する。自動実行、ステージ、コミットは行わない。

対象は `/wt/` 配下のUTF-8のJS、MJS、JSX、TS、TSX。パスは半角英数字、ハイフン、アンダースコア、ファイル名のピリオドに対応する。送信前と変更後の上限は各16 KiB。Webhookの `response` は `{"old":"LAP COUNTER","new":"SKY COUNTER"}` のようなJSON文字列を返す。各断片は72 UTF-16コード単位以内。元の文字列が1か所だけに一致する提案を保持する。提案はRAMに1件だけで、別ファイルへの移動や会話の消去で破棄される。

### OpenRouterの隔離試験

WindowsからWSLのビルド先を指定する。親ディレクトリの `.env` にある `OPENROUTER_API_KEY` はWindows側でのみ読む。モデルは `z-ai/glm-5.3:free` 固定。ログは `build/sora/openrouter-*` に保存する。

```powershell
python examples/zclaw/openrouter_test.py -B /path/to/build/sora chat
python examples/zclaw/openrouter_test.py -B /path/to/build/sora tools
python examples/zclaw/openrouter_test.py -B /path/to/build/sora fixture
wsl -- pgrep -af qemu-system
```

`chat` はSKK入力をテスト用中継経由で送信する。`tools` はPC側でモデルの関数呼び出しを検証し、新しいSDで状態確認、Hono生成、HTTP試験、生成ファイルのステージ、状態確認の順に実行する。既存のSDやホストのGitは操作しない。`fixture` は同じ操作を固定入力で試し、APIには接続しない。通常の会話画面からの自動ステージには対応していない。

- ホームでTabを押すと会話画面。Ctrl+Jか変換キーでSKKを開始し、Nihongo → Space → Enterで「日本語」を確定する。さらにEnterで送信。未確定文字がないときに小文字のqでひらがなとカタカナを切り替え、lで英数に戻る。Tabで戻っても返信を受け取れる。長い返信は1行ずつ自動スクロールし、末尾で少し待って先頭から繰り返す。上下キーを押すと手動スクロールに切り替わる。`?` で使い方を表示する。
- 下の手順でradioを作成したら、会話欄で `/make radio Lap --demo` を実行。外部連携時には `--demo` の代わりに作りたいアプリの説明を書く。生成成功時も自動で編集やステージは行わない。
- ホームまたは会話画面でCtrl+Oで編集、Ctrl+Kでczgitの確認。zcodeで保存後にCtrl+Lでソラに戻り、`/new Timer --demo` で同じ作業ツリーに追加できる。ファイル名は端末内で保持し、コードを自動送信しない。
- 下書きと最新の返信はRAMに保持する。未確定の変換は画面を離れると取り消す。ホームの「返信を表示」を切っても会話画面からは読める。

ホームの `home.bin` は空4種類（RGB565）と、ちびソラのパーツ（乗算済みBGRA）を持つ。
`bun examples/zclaw/launcher-mock/rig.mjs` で空を維持したまま `Chibi.js` からパーツと
`apps/launcher/mini_data.h` のローカルキーを再生成する。空も作り直す場合は
`CHROME=/path/to/chromium bun examples/zclaw/launcher-mock/build.mjs --bake` を使う。
ファームとSDの `home.bin`、`agent.mjs` は一緒に更新する。古いアトラスの場合、空と吹き出しだけ表示する。
ホームはJS VMを起動せず、ShapoGFX Rigで姿勢を補間する。足元には承認を通ったツールを2行表示する。
新着は下から上に流れる。文字列は直近2件のリングバッファに保持し、上に消える行は描画済みのビットマップだけを使う。
各行はプロンプト記号を含む96pxに収まる文字だけを表示する。英数字6px、日本語12pxの字幅を使い、末尾に省略記号を付けない。
赤い ! は失敗。「返信を表示」をオフにするとファイル名やコマンドも隠す。詳細は Ctrl+H で確認できる。
[QEMUでの移行前後の計測](launcher-mock/rig-benchmark.md)に更新頻度・処理時間・メモリ使用量を記載した。
ソラを選ぶと会話画面では avatar_sora のリグと動的な空を使用する。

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
- `--git` はテスト済みの `hello.js` を用意し、モデルに `git branch --show-current` と `git stage hello.js` を依頼する。両方の失敗、案内に従った再実行、ステージの確認を検査する。引数、端末の出力と終了コードを試験フォルダに保存する。
- `--repair` は [repair](repair) の不具合を含むHonoアプリを使う。モデルはファイルを調べ、QEMUで例外を再現し、部分置換、再テスト、差分確認、ステージを行う。最大18ターン。サンプルの誤りは再現用に残す。
- `--edit` はQEMU内のZCodeからソラへ移動し、サンプルのタイトルを変更する。送信前にWebhookの要求がないこと、保存後のファイルと未ステージ状態を検査し、F5の画面を保存する。
- `--jsx` はソラの入力欄から動くボールとサイズ変更ボタンを依頼する。ファームウェアが仕様を検査し、失敗時はエラーを付けて最大2回再依頼する。ZCodeのプレビューと生成された `Bounce.jsx` を保存する。

### 他のアプリから頼む

`zclaw --say '文'` は会話を送り、`zclaw --ask TREE '文'` は `/wt/TREE` での作業を確認なしの権限で送る。どちらも ZClaw を開く。
アプリ「できること」（`apps/tour`）の定型文が使う。`--say` は直前の作業先を解除するため、絵を描いた後の質問も通常の会話として続けられる。カーネル内からは `cz_zclaw_ask()`。

### 既存のJSをローカルモデルで修正する

Windowsのリポジトリ直下から次のように実行する。WSL側のビルド先は手元の環境に合わせる。作業対象のJSをログとローカルモデルへ渡すので、機密ファイルを含まない専用フォルダを指定する。

```powershell
python examples/zclaw/sync_strata_test.py --sync D:/apps/sync-strata/app/launcher/sync.cmd -B /path/to/build/sora --project examples/zclaw/repair --task 'まずテストで再現し、単価と個数から合計額を求める処理を直して。再テストして差分を確認して。'
```

- 入力は指定フォルダ直下のUTF-8の `.js`、`.mjs`、`.ts`、`.tsx` が合計1〜12個。各16 KiB以下。ファイル名の拡張子より前は英字で始まる英数字と `_`、`-` の32文字以内。サブフォルダは対象外。
- 読み取り専用の `check.mjs` が `/wt/radio/app.js` などを読み込み、実測値をJSON化できる値としてdefault exportする。ホストが `expected.json` と比較する。Honoを使う場合は上記のHono依存モジュールを準備する。
- 元ファイルは変更しない。専用の一時SDに初回だけ元ソースを取り込み、czgitで基準版のコミットを作る。以後は端末の `/wt/radio` が正本。ホストの作業ディレクトリには展開しない。読み取りとLSPは専用セッション内でVFSの応答をキャッシュし、編集は端末で旧内容を照合してから保存する。ステージ済みの変更は `M` になる。
- `git branch feature main`、`git switch feature`、`git worktree add second main`、`git worktree list` が使える。`open_worktree` に `{"tree":"second"}` を渡すと対象が変わる。切替時に読み取りと試験の結果を失効させる。隔離SDの検証は `python examples/zclaw/vfs_test.py -B /path/to/build/sora`。
- QEMUは各操作後に終了する。テスト時だけ仮想ディスクを複製し、生成コードが元の作業ツリーに書き戻さないようにする。終了時にSDを破棄する。直近の編集差分は `changes.diff`、VFS操作は `vfs-*/qemu.log`、試験は `run-*/result.json` と `run-*/qemu.log`、モデルとツールの記録は `model-*.json` と `tool-*.json`。依頼文やコードが含まれ得るので公開しない。

### ZCodeの型情報を見ながらTypeScriptを書く

電池表示の例では、未完成の `battery.ts` の関数本体をモデルに実装させる。ホストにNode.jsとZCode用のTypeScript 5.9.3、QEMUにtsc対応ビルドと同じSDKが必要。リポジトリ直下で実行する。

```powershell
python lib/typescript/pack.py build/ts/ts.tgz build/sora/tools/typescript
python examples/zclaw/lsp_test.py
python examples/zclaw/sync_strata_test.py --sync D:/apps/sync-strata/app/launcher/sync.cmd -B /path/to/build/sora --project examples/zclaw/battery --task 'TypeScriptで電池表示のbadgeを実装して。先に型診断を確認し、ZCodeのLSPでsampleとbadgeの型を調べて既存の型を守り、関数の中身だけ書く。残量不明なら -- と muted を最優先、USBなら USB 12% の形式で charging、電池なら 20% の形式で残量20以下はlow、それ以外はnormal。型診断と実行テストをして、成功したら差分確認後に変更だけステージ、状態確認。コミットしない。'
```

ホストの `zcode_lsp.cjs` はstdioのLSPサーバー。ZCodeと同じ `service.js` と型宣言を使い、問い合わせごとに編集後のソースを開く。モデルのコードはホストで実行しない。`run_tests` はstrictの診断に問題があると実行前に止まる。通過後は隔離SDで端末のtscを実行し、QuickJSで検証する。単独のTSでは `check.mjs` から生成物の `/sd/compiled.js` をimportする。

### TSXとshapogfxでGUIを生成する

上と同じSDKと、`jsapp` が有効なQEMUビルドを使う。水分補給メーターの開始用プロジェクトは [water](water)、ローカルモデルが生成した完成例は [Water.tsx](../node/Water.tsx)。ホストで次のように起動する。

```powershell
python examples/zclaw/sync_strata_test.py --sync D:/apps/sync-strata/app/launcher/sync.cmd -B /path/to/build/sora undefined
```

TSXでは `ui_types` に `{"symbols":["Canvas","UI.Context","UI.Paint","Button","UI.ButtonProps"]}` を渡すと、まだソースにない部品でもSDKの型宣言を参照できる。`Canvas draw` は静的なベクター用の `UI.Context`、`onFrame` は動画用の `CanvasContext` を受け取る。端末の表示は320×170で、外周8pxを除く304×154に収める。

TSXの `run_tests` は `check.mjs` の代わりに読み取り専用の `check.json` を使う。キー列には ENTER、LEFT、RIGHT、UP、DOWN を1〜10個指定する。端末のtscでコンパイルした後にjsappで起動し、初期画面と各操作後のPNGを `run-*/0.png` から順に保存する。最後にESCで終了する。

`expected.json` は各画面と同じPNGが最初に現れた番号の配列。水分補給の例は2杯追加、右に移動、リセット、左に戻る順で `[0,1,2,3,4,0]` となる。静止画の変化と復帰を検証するため、連続アニメーションには適さない。表示文字や見切れは保存画像でも確認する。

### TSとTSXを分ける

[focus](focus) は `logic.ts` に状態型と更新関数、`Meter.tsx` に表示部品、`App.tsx` に操作と状態管理を置く雛形。[完成例](../node/Focus) では25分での頭打ち、リセット、再加算まで10操作を検査する。生成を試すには上記の起動例でプロジェクトと依頼を次のように変更する。

```powershell
python examples/zclaw/sync_strata_test.py --sync D:/apps/sync-strata/app/launcher/sync.cmd -B /path/to/build/sora undefined
```

- ファイルは同じディレクトリに置き、相対importには出力名を使う。例えば `import {advance} from "./logic.js"` は型検査時に `logic.ts` を参照する。同名のTSとTSXは出力が衝突するため使えない。
- TSXが1本ならそのファイル、複数なら `App.tsx` が入口。TSだけが複数なら `main.ts` を使い、`check.mjs` から `/sd/out/main.js` をimportする。
- LSPで利用側の識別子を指定すると、ホバー、定義ジャンプ、参照検索が別ファイルの編集も反映する。`lsp_diagnostics` はプロジェクト全体を検査し、複数ファイルでは診断にファイル名を付ける。
- カーネルとSD上のTypeScript SDKを一緒に更新する。端末の `tsc --project /wt/radio/App.tsx /sd/modules.json` は入口と依存先をメモリ上で型検査し、到達したモジュールをファイル名からESモジュール本文へのJSONとして出力する。テスト用SDの `node /sd/emit.mjs` が新規ディレクトリ `/sd/out` に展開し、`jsapp /sd/out/App.js` で起動する。変換結果は `run-*/modules.json` にも保存する。

### 開発用MCP

Windowsのstdioサーバー。ZeroClawのMCP設定例は以下の通り。パスはそれぞれWindowsのソースとWSLのビルド先に合わせる。既存のエージェントのMCPバンドルに `sora_dev` を追加する。

```toml
[[mcp.servers]]
name = "sora_dev"
command = "python"
args = ["D:/path/to/examples/zclaw/dev_mcp.py", "-B", "/path/to/build/sora"]
```

最初の呼び出しで専用SDを作る。対象は `radio/hello.js` のみ。ツールは `git`、`czgit_status`、`create_hono`、`read_hono`、`test_hono`、`czgit_add`。`git` は `{"args":"status --short"}` のように使う。許可した引数の組み合わせだけをゲストのgitに渡し、ホストのGitは実行しない。ステージには `test_hono` の成功が必要。各操作が終了するとQEMUを停止し、接続終了時にSDを破棄する。生成したソースと試験ログは `build/sora/mcp-*` に残る。通常のSD、任意のコマンド、コミットやpushにはアクセスできない。

既存コードの修正には上の `args` の末尾に `"--project", "D:/path/to/project"` を追加する。ツール一覧は `git`、`open_worktree`、`list_files`、`read_file`、`edit_file`、`run_tests`、`show_diff`、`czgit_add`、`czgit_status` に切り替わる。読み取り済みのファイルで1か所だけ一致する文字列を置換できる。編集のたびに前の合格結果は失効する。ホスト単体試験は `python examples/zclaw/project_test.py`。

### 作業中の実況

開発タスクでは、ツールを呼ぶたびにモデルが `say` に30文字ほどのひとことを書き、ソラが吹き出しで話す。
長いときは2.5秒ごとに自動でページを送る。ホームの吹き出しにも出る（返信の表示がオフなら「考え中…」）。
ホームでは長い文を1行ずつ縦に送り、Fn+L / Fn+M でも上下に動かせる。
`say` がないときは「コードを読書中…」のような定型文になる。`say` は承認画面、反復検出、ツールの記録には含めず、
履歴には「会話」として残す。口調は [inference.mjs](inference.mjs) の `persona` で、会話と開発の両方に使う。
カーネルとスクリプトは同時に更新する。古いカーネルでは実況の代わりに開いているファイルのパスが出ることがある。

### ソラのタスク履歴

分割ホームまたは会話で Ctrl+H。上下でタスクを選び、Enter で時系列、左右で全件・会話・変更・検証に切り替える。Enter で詳細、上下でスクロール、Esc で戻る。編集行の K は記録時の差分。Ctrl+K は現在の czgit メニュー、Ctrl+O は ZCode。編集時と内容が違う場合は現在の版への移動を止める。

「会話履歴をSDに保存」が有効なとき、直接推論の通常会話は16往復または
未保存256 KiBでまとめて `/sd/zclaw/history.db` に追記する。処理中でないときの
Ctrl+H、文脈リセット、正常終了でも保存を試みる。突然の電源断では未保存分を失う。
通常会話の tokens はその回の入力数、開発タスクではタスク内の累積消費数。
ツールの記録は引き続きイベントごとに保存。既存記録は残る。履歴は平文。
機密情報の検出は一部の表記に限られる。

PC上の開発エージェントでは、上の `sync_strata_test.py --project` の例に `--review` を追加すると、完了時にセッションの履歴とczgitを同じ `review.img` に保存する。端末へのリアルタイム同期は行わない。イベントログには公開された会話、ツール引数と結果、編集時の差分、モデル名と使用トークン数を記録する。長いツール結果は省略される場合がある。過去の差分は独立したテキストで、czgitのGCやブランチの移動には依存しない。実行フォルダ、モデルログと仮想SDはソース全文を含み得るので非公開で扱う。

WSLで次のように、保存したSDの複製からUIの動作を確認できる。編集、QEMUテスト、返信まで完了したプロジェクト用。起動中のSDを上書きしない。

```sh
timeout -k 3 105 python3 examples/zclaw/history_review.py -B /path/to/build/sora build/sora/sync-YYYYMMDD-HHMMSS
```

[ブラウザ用の操作モック](history.html) はサンプルデータを使う。

`.ts` または `.tsx` を含む場合は次の5ツールも使える。すべてに `path` を指定する。

- `lsp_hover`、`lsp_definition`、`lsp_references` は `symbol` に指定した識別子の最初の一致位置で型、定義、参照を調べる。位置は0始まりの行とUTF-16列。
- `lsp_completion` は `after` に指定した文字列（例 `sample.`）の直後の補完候補を返す。
- `lsp_diagnostics` は現在のソースの型診断を返す。問題がなければ `[]`。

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
python3 tools/build.py -B "$b" -j4 --strict -D CZ_ZCODE -D CZ_CZGITFS -D CZ_ZCLAW
python3 tests/integration/zclaw.py -B "$b"
python3 tests/integration/vector_ui.py -B "$b"
python3 tools/mkimage.py --emu --no-music --no-firmware -B "$b" -o "$b/fresh.img" \
    --extra lib/node/sd=tools/node \
    --extra examples/zclaw/make.mjs=zclaw/make.mjs --extra examples/zclaw/demo.json=zclaw/demo.json \
    --extra examples/zclaw/studio.json=zclaw/studio.json --extra examples/node/Studio.tsx=Studio.tsx \
    --extra examples/zclaw/motion.json=zclaw/motion.json --extra examples/node/Gauge.tsx=Gauge.tsx \
    --extra "$b/tools/typescript=tools/typescript"
```

統合試験は専用 SD とゲスト内の模擬 Webhook で不正命令、期待値の修正、重複拒否、
Git の状態、F5、インストール、再起動後の数字の描画を確認する。
