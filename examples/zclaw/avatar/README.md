# ZClaw Companion を QEMU で試す

新しいスキンを作る前に[ソラで詰めた顔・奥行き・時刻演出の記録](art-direction.md)を参照。
「設定 → ホームとZClaw → スキン」で会話画面とホームの7種類を切り替える。
その下の「全スキンの描画上限」で会話画面の上限を15 fps（初期値）と30 fpsから選ぶ。
左右キーまたはEnterで変更し、次に開いた会話画面から反映する。
動きの速さは同じで、15 fpsは描画回数を抑える。動きを止める場合は「ソラの動き」を切る。
ホームのミニキャラは独自の低速な更新間隔を維持する。
姿勢は ShapoGFX Rig、輪郭は図形と VG、ソラの分割画像は同じ描画先で既存のスプライト投影を使う。
背景更新のときだけ `cz_shapo_wrap` で既存の RGB565 バッファを借り、`cz_shapo_raster` のコールバック内で走査線を描き、`cz_shapo_unwrap` で枠を返す。
`cz_shapo_row` は行頭を返すので、書き込みは `clip` の半開区間に限る。インデックス列は `cz_shapo_indexed` で同じ行へ展開できる。画面への合成には `cz_shapo_blit` を使う。
avatar_fox のホーム背景は川と月の一景。ランチャーの `mini_river.h` が既存の 188×130 の空のバッファに空・月・遠岸を描き、ミニキャラの更新時に月光の反射部分（65×28）だけを最大 6.25 Hz で更新する。待機中の短い吹き出しは1行に縮めて川を見せる。ホームでは TinyGL を起動しない。
avatar_jelly は `mini_sea.h` で水中の光の帯、二群の魚影と泡を描く。横一列の光量を深さに応じて引き伸ばし、128色の表から画素を選ぶ。魚群はそれぞれ逆向きに進み、個体ごとに位相をずらす。会話用の Boids は走らせない。通信欄とターミナルの間の72行を、ミニキャラの描画に合わせて最大6.25 Hzで更新する。
avatar_denjiro のホーム背景は `mini_tv.h` で 10 パソコン講座（BASIC 101）、07 お昼の広場、14 ニュース地球儀を約6.4秒ずつザッピングする。横ずれと約0.48秒の砂嵐を挟み、次のチャンネル番号を表示する。既存の ShapoGFX バッファで72行を最大6.25 Hzで更新し、動きオフでは10に固定。会話画面の番組表とは独立。
avatar_bon は `mini_camp.h` で山小屋、雪の峰、杉林、草と火の粉を描く。ホームの現地時刻で朝（5時）、昼（10時）、夕方（16時）、夜（18時）に配色と光源を切り替える。カメラと稜線を固定し、杉の上部を帯ごとにずらす。草と火の粉は同じ時間軸で位相を変える。avatar_jelly と同じ72行と背景バッファを使い、専用の画像ファイルやタイマーは追加しない。

クラゲと焚火の [Worker実装とQEMUでの比較](reference/worker-threads.md) は実験用ビルドで試せる。
以下の比較用ギャラリーとは画面の高さや吹き出しの配置が異なる。

avatar_denjiro の会話画面では、顔の輪郭に沿って琥珀色の光を5段階に重ね、赤銅色とすみれ色を左右に片側0.46画素ずつずらす。動きが有効なときは `shock`・`laugh`・`wink` への切り替えから約0.13秒で発光が最大になり、0.8秒で通常に戻る。発光中は色ずれが最大で片側0.98画素に広がり、外縁に紫や青緑がにじむ。瞳の反射には十字の光条が伸び、笑って目を閉じたときは目頭が短く光る。

avatar_denjiro の走査線は4行おきに `drawIndexed` で描く。RGB565 の各成分を独立に変換し、暗部は従来の走査線色を下限に、中間調は約36%、最大値は約15%減光する。発光ピークでは元の画素値をそのまま通す。128バイトの変換表は発光レベルが変わったときに更新し、インデックス用の1行は既存のステージバッファを借りる。

avatar_denjiro のハムバーは番組と顔を重ねた後に、約16.7秒で下から上へ一巡する。先端から下に35画素の尾を引き、動きをオフにすると消える。その上から44×16のビネットでブラウン管の四隅だけを暗くする。ガラスの反射はさらにその上に固定し、朝昼は左の窓、夕方は右の窓、夜は室内灯を映す。40×36 の反射マスクは時間帯が変わるときに更新する。

avatar_denjiro の会話画面は [CZ放送](shared/cztv.js) を端末の現地時刻で選ぶ。10 は2カット、ほかは各1カット。顔の左寄せは会話画面だけで、番組の描き直しは最大8 Hz。背景は主役の領域で約47%、顔の後ろで約9%の濃度で合成する。既存のステージを使い、走査線用の先頭行は避ける。5分ごとの最後の15秒は CM（19、20、24、25、26、27、30）を順番に流す。動きをオフにすると番組を静止画で表示し、CMは流さない。

|開始|番組|開始|番組|
|---|---|---|---|
|00:30|16 雨の終着駅|02:00|17 針を落として|
|05:00|02 そらもよう|08:30|04 水辺の探鳥記|
|12:00|07 お昼の広場|14:30|09 ひらめきクイズ|
|16:00|10 パソコン講座 BASIC 101|17:00|11 飛べ！ コメット君|
|18:00|12 ターボ街道|19:30|13 海風紀行|
|21:00|14 ニュース地球儀|22:30|15 星の環（翌00:30まで）|

10 は PRINT と CIRCLE の2講座を12秒ずつ放送する。コードと実行結果は演出用。選定前の30案では10は「放課後科学室」。30案の比較用コードは [studies](studies/) に分離し、配布用SDには含めない。選定前の開始時刻は比較用で、放送時刻は上表に従う。

avatar_fox は入室時に両前足を机に置く。
[春江花月夜](sketch/README.md) は会話画面の描画上限に合わせて再生する。単体では30 fps。スケッチがない場合や別のスケッチの実行中は紙色の背景を使う。
avatar_fox の `wink` は片目を閉じながら片方の前足で2回招く。表情が切り替わると途中でも止まる。
机の動きは表情に連動する。`think` は左右交互に4回、`focus` は速く6回叩いて間を置き、表情が続く間は繰り返す。`laugh` は片方で大きく2回、`shock` は両手を一度浮かせる。
耳は表情と別に2.6〜8.3秒間隔で片方が動き、ときどき反対側が応じる。
モーションを無効にすると前足は机に置いたままになる。

招き動作は shapo-gfx の2D rigを2つの座標系で使う。ボーン0は画面上の肘の位置と回転、
ボーン1〜4は横から見た肘・手首・指の付け根・指先で、横軸を手前への奥行き、縦軸を下方向とする。
同じ forearm.spr を読み込み時に指先の影で分け、各フレームでボーン位置から前腕と手のメッシュを投影する。
前腕を先に描くと、手首のピッチに応じて指先が前腕を覆う。角度ごとの素材は不要。

## ちびソラのモーション比較

操作画面の Chibi で [6案](characters/Chibi.js) を同時に再生する。上段は手振り、腰に手を当ててウインク、ドックに腰掛けて足を振る動き。下段はタイピング、うたた寝、大小の通知アイコン。ドックとPCはプレビュー用の小物。実際のランチャーには表示しない。

[分解した素材](art/Sora-parts.png) を layers.ps1 で13枚に分け、[createPuppet](shared/puppet.js) で関節ごとに2キー補間する。表情は頭部スプライトの切り替え。17×14の小アイコンは読み込み時にパレットから作る。単体で描く場合は bindRig と beginPose の後に chibis[0]〜chibis[5] を (中心X, 接地Y, 秒) で呼ぶ。

OS ルートで `python3 examples/zclaw/avatar/demo.py -B build/claw --chibi` を実行すると、各区画の動きを確認し、320×170 RGB565、20 fps、8秒の build/avatars/chibi.rgb を保存する。

## 選択中のアバターの表情をツールから指定する

[表情設定画](art/avatar_sora-expressions.png) の左上から順に次のキーを使う。顔全体の差し替えは行わず、待機中の呼吸と首の動きはそのまま続く。発話中は口パクを優先する。

| 1 | 2 | 3 | 4 |
|---|---|---|---|
| calm 通常 | curious 興味 | think 思案 | puzzled 困り顔 |
| happy 喜び | laugh 笑顔・両目閉じ | smug 得意顔 | wink 片目閉じ |
| focus 集中 | shock 驚き | worry 心配 | deadpan ジト目 |

ソラ（avatar_sora）では表情を指定すると、最初の描画から一度だけ首が動く。wink は閉じた目の側に傾き、worry は左右に小さく振る。curious は逆側に傾き、think は左上を向く。happy はうなずき、laugh は二度弾み、smug は顎を上げて横を向き、shock は短くのけぞる。calm、puzzled、focus、deadpan は通常の待機動作を保つ。表情の表示時間と首の動きは独立しており、同じキーを再指定すると動きも再開する。

1. QEMU ホストで `python3 examples/zclaw/avatar/demo.py -B build/claw` を起動する。既定で avatar_sora を表示する。コンパニオンからも外部へ会話を送る場合のみ `--config /path/to/config.json` を加える。[Webhook の設定](../README.md) は一時 SD 内にコピーされる。URL にはゲストから到達できるアドレスを指定する。
2. 同じホストで動く ZeroClaw の設定に以下を統合する。既存のエージェント名に合わせ、既存のバンドルを維持して companion を追加する。Node.js 23.11.1 で検証。パスは絶対パスに置き換える。

```toml
[[mcp.servers]]
name = "avatar"
command = "node"
args = ["/absolute/path/cardputerOS-zcode/examples/zclaw/avatar/expression-mcp.mjs"]

[mcp_bundles.companion]
servers = ["avatar"]

[agents.assistant]
mcp_bundles = ["companion"]
```

3. エージェントのツール一覧で `avatar__set_expression` を確認し、例として `{"key":"wink","seconds":1.5}` を渡す。seconds は 0.25〜60 秒、省略時は5秒。次の指定で上書きし、calm で即時解除する。avatar_fox、avatar_jelly、avatar_sora、avatar_rabbit、avatar_denjiro、avatar_bon、avatar_cat 共通。ちびソラは対象外。

[stdio MCP サーバー](expression-mcp.mjs) は [ツール定義](shared/expression.js) にあるキーと秒数だけをローカルパネルに送る。パネルは 127.0.0.1:18118 で受け付け、起動時のトークンを使ってゲストに転送する。通常の Webhook の返答本文はツールとして解釈しない。パネルがない --offline や実機単独ではこの経路は使えない。

動作確認には OS ルートで `node examples/zclaw/avatar/face-test.mjs` と `python3 examples/zclaw/avatar/expression-test.py -B build/claw` を実行する。後者は独立した QEMU を使うのでパネルと同時に起動しない。MCP の初期化、一覧、12回の呼び出しと自動復帰を検証し、320×170 RGB565 の動画を build/avatars/faces.rgb に保存する。

全キャラの比較には後者に --all-skins を追加する。7キャラ×12表情を MCP 経由で指定し、各画面を build/avatars/face-キャラID-キー.png に保存する。ちびソラでは表情指定が拒否されることも確認する。外部 AI は不要。

アプリは CardputerOS の jsapp で動く。画面は 320 × 170。操作画面から起動すると、原画表示の Canvas は 304 × 154、返信時は 304 × 134。キーボード操作用の --offline と --record では入力欄を残して 304 × 104 を使う。描画の目標は 30 fps。

### ファイルの分担

[Companion.js](Companion.js) はアプリの入口。キャラクターの登録順、切り替え、会話、音声レベル、QEMU の操作窓口を扱う。SD には main.js と同じ階層に characters/ と shared/ も配置する。demo.py は両ディレクトリを自動で同梱する。

- [characters/](characters/) は1キャラクターにつき1ファイル。例えば [avatar_sora.js](characters/avatar_sora.js) に目の寄せ方、ヘッドホン、ボーンの位置、固有の動き、素材一覧をまとめた。
- [shared/draw.js](shared/draw.js) は描画先の切り替え、図形、文字、色の補間を扱う。
- [shared/portrait.js](shared/portrait.js) は avatar_sora と avatar_fox の骨格、パーツの重ね順、顔の曲面と輪郭補正を扱う。[設定例](reference/rig.md#共通の顔リグを使う) を参照。
- [shared/motion.js](shared/motion.js) は素材の読み込み、顔の座標変換、関節、まばたき、口の開閉、ShapoGFX のキー補間を扱う。
- [shared/clock.js](shared/clock.js) は全員の時刻と時間帯、[shared/city.js](shared/city.js) はソラの都市背景と単独デモ用の吹き出し、[shared/clouds.js](shared/clouds.js) は雲の生成・移動・遮蔽、[shared/raster.js](shared/raster.js) は走査線単位の横揺れを扱う。

キャラクターを追加するときは id、label、background、fallback を定義し、Companion.js の scenes とパネル・収録用の codes に同じ順序で登録する。素材を使う場合は parts と draw を追加する。静止背景には ID と同名の .spr を使う。動く背景を使うキャラクターは backdrop と読み込み確認用の asset を指定する。prepare は素材を読み込んだ時、reset は背景を切り替えた時に呼ばれる。

[StripQueue・vg・rig の C++ 作例と計測手順](reference/README.md) も参照できる。

### パーツと視差

avatar_sora の描画をコードから追うには [avatar_sora で読む ShapoGFX 2D](ShapoGFX.md) を参照。

GPT Image で生成した背景と独立した透過素材を art/ に収録した。PowerShell で examples/zclaw/avatar/layers.ps1 を実行すると layers/ の 23 ファイルを再生成できる。実行時には選択中の背景とパーツだけを読む。カーネルと SD の ui.js を一緒に更新する。

shared/motion.js の bindRig が素材を読み、portrait が背景を一度だけ描いて保持する。各フレームで背景を復元してから奥から手前へ合成する。joint は頭を親とするローカル座標と奥行きから支点の画面位置を求める。sprite の ax と ay は画像内の支点を 0〜1 で表す。Live2D SDK や全画面メッシュは使わない。首振りは正面付近に限定している。avatar_sora の吹き出しは表示と文言を変更でき、会話の返答はその下の別行に表示する。

|案|動作の定義|
|---|---|
|avatar_sora|後ろ髪・服と首・ヘッドバンド・左右のイヤーカップ・顔と表情・横髪・前髪・ゴーグルの順に合成。外板の見える幅はカップの軸と視線の角度で決まる。横髪と前髪は頭の向きに遅れて追従する。|
|avatar_jelly|6本の触手の根元を傘の下に固定し、異なる位相で振る。波形と口は発声音量に反応する。|
|avatar_fox|前足と胴体を地面側に固定し、顔と左右の耳を別の支点で回転する。|
|avatar_rabbit|女性のウサギ。広告キャラクター案C。左右非対称の耳、丸眼鏡、赤い鼻をベクター描画し、指先の動きに合わせて眼鏡を押し上げる。耳を避けて時計は右上。ホームは同じ配色の網点と丸眼鏡。|
|avatar_denjiro|眉・白目・瞳・反射光・頬・口・走査線を個別に描く。|
|avatar_bon|時刻に合わせて空と天体を描き、山・杉林・草地・山小屋・手前の木・薪を合成する。石の輪を固定点にして炎を揺らす。|

顔の輪郭と表情は faceFrame の平行移動・回転・拡縮を共有する。顔の上の支点には独立した奥行きを与えない。avatar_sora の目の中心と口の上側の支点は `node examples/zclaw/avatar/face-test.mjs` で描画前の座標を検査できる。

avatar_bon の [透過原画](art/avatar_bon-parts.png) は PowerShell で `./layers.ps1 -CampOnly` を実行すると6枚の `camp*.spr` に変換できる。チャットでは照明の変更時に杉林だけを左右に2px動かした合成結果も作り、画面外のキャッシュに保持する。毎フレーム高さ10pxの3段で風の強さに応じて混ぜる。手前の草は根元を固定し、左右3株ずつはピントの位置にかかわらずぼかす。

avatar_sora は Canvas の poseRig を介して [ShapoGFX](../../../third_party/shapo-gfx/CARDPUTER.md) の rig::Instance で15本のボーンの移動・回転を補間する。avatar_fox、avatar_jelly、avatar_rabbit、avatar_denjiro、avatar_bon も同じ経路で姿勢を求める。avatar_cat は独自の3D投影を使う。[rig の応用課題　クラゲと焚き火](reference/rig-flow.md) ではボーンの動きを輪郭に伝える。

### ソラの時計と空の演出

夕方に「夕日の揺れ」で試作を比較できる。初期値は「なし」。弱めと強めはグラデーション付きの夕日を横一列ずつ描き、下端に向かうほど左右に大きく動かす。行の幅は変えない。

ソラ（内部 ID は avatar_sora）の左上には CardputerOS のローカル日時を MM/DD と24時間制の HH:MM で表示する。日付と時刻は空のキャッシュに描き、雲や鳥の描画後にその部分を復元する。背景の自動設定も端末の時計に従い、時間帯のプレビューは時計表示に影響しない。5時から朝、10時から昼、16時から夕方、18時から翌5時まで夜。太陽は朝が左下、昼が中央上、夕方がビルの近くに固定される。朝は屋上と太陽側の壁に、直射光に連動したハレーションを重ねる。avatar_sora.spr と phone.spr はデモに同梱しない。空、雲、ビルを別々に保持し、雲の厚さと量を変えたときは雲を作り直す。速度と不透明度はその場で変えられる。

遠景の大きな雲2つ、中景の雲2つ、手前の細長い霧3本を個別に合成する。既定の基準風速は 2 px/s。各層の速度は遠景 0.52〜0.72、中景 1.06〜1.40、霧 2.00〜2.74 px/s。速度0で全層が止まる。初期配置で高さを分散し、雲が右端を抜けると画面外で形、高度、速度、密度を再抽選する。各形状を既存のアトラス内に保持する。

積雲、筋雲、ちぎれ雲、層雲、塔状の雲の5系統に256バイトのノイズ表を異なる縮尺で重ねる。上から積算した濃さで明部から雲底までを5色に分ける。avatar_sora の初回と以後15分経過後の描画で OS の crypto.getRandomValues からシードを得る。通常は xorshift32 の乱数列を 1024 バイトずつ補充する。シード更新時に表示済みの雲は描き直さない。

生成時に2×2画素ごとの密度を、雲は3段階、霧は2段階に分類する。2枚のビットマスクに厚みを記録し、重なった部分の透過率を掛け合わせる。太陽や月との距離と奥の雲の遮蔽で4×4画素ごとに影、通常、光暈、光源付近の4段階のパレットを選ぶ。照明の更新は雲が1px動くか、空や不透明度が変わった時だけ。太陽付近の25点で直射光を推定し、ビル20棟への光路を各24点で調べる。雲の移動または不透明度の変化に応じて光芒と反射の強度を更新する。光の届く窓だけがランダムな間隔で光る。

`node examples/zclaw/avatar/sky-test.mjs` で遮蔽、乱数更新、雲の形を検査する。通常は `python3 examples/zclaw/avatar/demo.py -B build/claw` で起動する。パネルを止めた状態で同じコマンドに `--sky` を付け、続いて `sh examples/zclaw/avatar/encode.sh --sky` を実行すると朝6秒、昼16秒、夕方6秒、夜7秒を収録できる。全時間帯で通常の基準風速を使う。

### RGB565 の透過合成

Canvas の drawIndexed は RGB565 の画素値を1始まりのインデックスとして扱う。0と範囲外は透明。fillRect で番号1〜17を格納する場合は色に `index << 3` を渡す。LUT の ArrayBuffer は1色につき赤32、緑64、青32バイトの順。各チャンネルについて背景の値に対応する合成後の値を格納する。各雲の5色×厚み3段階と霧の2色を、照明4段階で共有する。LUT は 17×4×128 = 8,704 バイト。最後の引数に任意の ArrayBuffer を渡すと、元画像の切り出し位置から4×4画素ごとのインデックス加算値を1バイトずつ行優先で指定できる。7枚の雲の加算値は計1,592バイト。

`python3 examples/zclaw/avatar/blend-test.py -B build/claw --portraits` で固定シード、静止した昼の背景と7枚の雲を使い、照明をテクスチャに焼き込む方法と描画時に加算値を参照する方法を比較する。先頭3フレームを除いて合成時間を測り、各条件で RGB565 画面全体の一致を確認する。色番号が31を超える場合は `((index >> 5) << 10) | ((index & 31) << 3)` を fillRect に渡す。QEMU の不透明度78%で照明焼き込みの中央値355〜357 µs、動的参照374.5〜377 µs。照明マップ更新時間は別で、下記の全体計測に含む。

QEMU の CZ_FRAME_STATS 有効版で昼の定常120フレームを観測した。不透明度 100% と 78% で平均描画時間はそれぞれ 16.66 ms と 16.57 ms、いずれも約30 fps。朝の不透明度55%ではハレーション込みで平均15.55 ms。各区間で QuickJS の確保要求720回、計36,960 B、再確保と GC は0回。切り替えや初期化を含まない。実機の性能は未確認。

CanvasContext.drawSprite は先頭に幅と高さを各 16 ビットのリトルエンディアンで置いた乗算済み BGRA の ArrayBuffer、中心座標、幅、高さ、回転角（ラジアン）を受け取る。負の幅で左右反転する。ネイティブ側でバイリニア補間して RGB565 の描画面に合成する。

```sh
python3 examples/zclaw/avatar/demo.py -B build/claw --portraits
sh examples/zclaw/avatar/encode.sh --portraits
```

build/avatars/portraits.mp4 は avatar_sora、avatar_jelly、avatar_fox、avatar_rabbit、avatar_denjiro、avatar_bon を各 6 秒ずつ毎秒 20 枚で収録する。案ごとに固定領域を決め、120 枚すべてでその領域の画素が一致することを検査する。

|番号|画面|
|---|---|
|avatar_fox|キツネ|
|avatar_jelly|クラゲと音声波形|
|avatar_sora|時間帯で変わる街とパイロット|
|avatar_rabbit|ウサギ|
|avatar_denjiro|モノクロの CRT フェイス|
|avatar_bon|夜のキャンプ|
|avatar_cat|回転するワイヤーフレームの猫|

avatar_cat の会話画面は [TinyGL と V3D](characters/avatar_cat.md) で5種類の面を描く。QEMU では同じ頂点列から奥行き付きのプレビューを作る。単体の Canvas プレビューとモデルが読み込めない場合は従来の線画を使う。

## 起動

WSL または Linux のリポジトリ直下で実行。既存の build/claw と emu/build/czhelper があればビルドを省略できる。

```sh
python3 tools/build.py -B build/claw -j4 --strict -D CZ_ZCODE -D CZ_CZGITFS -D CZ_NODE -D CZ_TYPESCRIPT -D CZ_ZCLAW
python3 examples/zclaw/avatar/models.py
python3 examples/zclaw/avatar/demo.py -B build/claw
```

文字だけで試す場合は models.py を省略できる。音声用には Python 3.12 と curl を使い、chibi-runtime 0.4.0、int4 モデル、読み辞書を build/voice に取得し SHA-256 を照合する。SD には入らない。

[操作画面](http://127.0.0.1:18118/) を開く。ホスト名の検証があるので 127.0.0.1 を使う。Ctrl+C で QEMU と操作画面を終了する。起動ごとに専用の一時 SD と鍵を用意する。ゲストへの転送は 127.0.0.1 の 18117 番に限定する。

- アバターの番号を選んで日本語を入力し、送信する。「こんにちは」「時間」を試せる。ゲストのキーボード操作では右キーで Chat に移り、hi を入力し Enter で送信。左右のボタンで切り替える。
- 音声を試すにはマイクを許可して「録音」を押し、話し終えたら「停止」を押す。8 秒で自動停止する。PC ブラウザの Worker が [chibi-asr](https://nyosegawa.com/posts/chibi-asr/) で 16 kHz モノラル音声を文字にし、ゲストへ送る。[chibi-yomi と chibi-tts](https://nyosegawa.com/posts/chibi-tts-and-chibi-yomi/) で返答を読み上げ、50 ms ごとの音量を口の動きに使う。ゲストへ録音データは送らない。
- デモではゲスト内の定型応答を使う。別途 [ZClaw の設定](../README.md) を /sd/zclaw/config.json に入れた SD では、入力文と認識結果が指定の Webhook へ送られる。今回の検証では外部 AI に接続していない。
- ゲストの LISTENING などはデザイン用の表示。実際の録音状態は操作画面で確認する。実マイク、ブラウザ内の音声処理、実機での動作は未検証。

## 収録の再現

ネットワークなしの 7 案を確認するには `python3 examples/zclaw/avatar/demo.py -B build/claw --offline` を使う。音声を含める場合は models.py を実行し、AArch64 Linux 用 Node と QEMU user mode を用意する。以下のパスは今回の検証環境のもの。

```sh
speech() {
    build/voice/usr/bin/qemu-aarch64-static -L /usr/aarch64-linux-gnu \
        build/voice/node-v22.14.0-linux-arm64/bin/node --disable-wasm-trap-handler \
        examples/zclaw/avatar/speech-test.mjs "$@"
}
speech
python3 examples/zclaw/avatar/demo.py -B build/claw --record
speech "$(cat build/avatars/answer.txt)"
python3 examples/zclaw/avatar/demo.py -B build/claw --record
sh examples/zclaw/avatar/encode.sh
```

build/avatars/gallery.mp4 は QEMU のフレームバッファを各案 3 秒、毎秒 20 枚取得した映像。chat.mp4 は文字入力と合成音声の往復。入力は yamato、出力は mio。最初の収録でゲストの返答文を取得し、再合成した音量で再収録する。音声は ffmpeg で重ねてあり、推論の待ち時間を含まない。操作画面の録音試験や応答速度の測定には使えない。
