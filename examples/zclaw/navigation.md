# ZClaw の会話から各画面への往復

[遷移表とQuintモデル](../../formal/zclaw.qnt) の起点は会話画面 `avatar`。設定、ランチャー、エディタ側からの入口も同じグラフに含む。操作名のコロン以降は選択対象または前提条件を表す。たとえば `CtrlK:file` は作業ファイルに紐付いた状態の Ctrl+K。

| 目的 | 会話画面からの経路 | 戻り方・境界 |
|---|---|---|
| 作業先と権限 | Ctrl+W → 作業名 → Enter、Shift+Tab で権限を巡回 | 作業先を確定すると読取専用。Ctrl+W で選択を取り消す |
| 日本語 | Ctrl+J → 読み → Space → 候補 → Enter | 変換中の Enter は確定に使う。送信は確定後の Enter |
| 生成と編集 | 毎回承認 → 作成・編集依頼 → y/n → 修正案 → 最終ページ → y/n | Enter で承認しない。編集の途中ページで y を押しても保存しない |
| バックグラウンド | 依頼 → Tab → ホーム → 会話 | 実行中、承認待ち、完了を分ける。読み上げ中の Esc はまず音声を止める |
| 履歴 | Ctrl+H → タスク → イベント → 本文または K で保存差分 | Esc で一段ずつ戻る。Ctrl+K と Ctrl+O は現在の版が一致するときだけ |
| 編集 | Ctrl+O → zcode → Ctrl+K、F5、メニュー | 会話から起動した場合は Esc で会話へ。単独起動ならホームへ。Ctrl+L は保存済みファイルを会話に渡す |
| Git | 作業ファイル上で Ctrl+K → diff / add / cached / unstage / commit | ファイルメニューは呼出元に戻る。作業ファイルがなければ独立した czgit を起動 |
| 再生 | C スケッチで F5 または空入力の Enter | Esc で呼出元へ。実行中や対象外なら再生しない |
| できること（Tour） | 「AIに絵を頼む」の定型文は tour に保存 → Enter で再生。「AIと話す」の定型文と「自分で書く」は会話に入る | 会話では直前の作業先を外す。処理中や未確定の編集がある状態で自由入力を開いた場合は作業を維持する |
| ブラウザ（Web） | Tab → ホーム → Web。ページで A → 質問 → 送信の確認 → 会話 | Esc で前のページへ、最初のページではホームへ。処理中や未確定の修正案があるときは A を断る。確認で「はい」を選ぶまで本文は送らない。確認の後に Home を押しても質問は送られ、答えはホームに届く |
| 設定 | Tab → 設定 → ホームとZClaw → ランチャー、スキン、描画上限、音声、AI通信、推論サーバー | 公式版の Tab はアイコン移動。会話へは ZClaw アイコンを選ぶ |

## 検査の分担

リポジトリ直下から実行する。QEMU 試験は ZClaw、czgitfs、zcode、SKK を含むビルドを指定する。

```sh
python3 formal/check_navigation.py --paths build/nav-witness.json
quint run formal/zclaw.qnt --main=zclaw --invariant=inv_all --max-steps=64 --max-samples=1000 --backend=typescript
quint run formal/zclaw.qnt --main=zclaw --init=initWeb --invariant=inv_all --max-steps=16 --max-samples=3000 --backend=typescript
timeout -k 5s 200s python3 tests/integration/zclaw_web.py -B build/zclaw keep
timeout -k 5s 200s python3 tests/integration/zclaw_navigation.py -B build/zclaw
timeout -k 5s 1000s python3 tests/integration/sora.py -B build/zclaw
# -D CZ_OXIDE_METRICS を付けたビルドで起動時間を比較
timeout -k 5s 2200s python3 tests/integration/zclaw_bytecode.py -B build/zclaw --compare
```

- `tests/integration/zclaw_tour.py` はゼリーを選択した新規 SD で、絵の依頼、再生、質問、自由入力を確認する。推論のみ端末内の模擬サーバーで代替する。
- 静的検査は遷移表から呼び出し元、ランチャー、権限を含む状態を幅優先探索する。すべての項目へ到達し、強制 Home を使わず会話に戻る経路が少なくとも一つあることを検査する。JSON の各経路は画面名・操作・到着画面の組で、操作を再現する際の最短例になる。
- Quint は Home 割り込みとバックグラウンド完了を混ぜ、復帰先、承認、起動前入力、ランチャーごとの Tab をサンプリング検査する。モデルはファイルの有無、通信結果、メニューの選択を抽象化している。ブラウザの経路は会話画面からの乱択ではほとんど届かないので、`initWeb` で「Web を開いた状態、裏に任意の作業」から始める検査を別に実行する。具体的なキーの取りこぼしや表示時間は QEMU で確認する。
- `zclaw_bytecode.py` は新規 SD で全員を開き、起動時のキャッシュ利用と実際に読んだバイトコードのサイズを検査する。`--compare` を付けると同じ専用 SD から .oxb、続いて .oxc を外し、各条件で起動から初回描画までを測る。
- `zclaw_navigation.py` は事前生成を省いた専用 SD を3回起動し、読み込み中のショートカット、作業先、履歴、ランチャー切り替えと保存を検査する。画像とログはビルド内の `navigation/` に保存する。`sora.py` は端末内のテスト用サーバー、SKK 辞書、作業ツリーを使い、編集の最終結果まで確認する。音声、推論先、スケッチにはそれぞれ `zclaw_voice.py`、`zclaw_infer.py`、`zclaw_sketch.py` がある。

## アバターを追加するとき

ファイルと JS の ID は `avatar_名前`、C は `SKIN_名前` とする。表示名は `include/cz/zclaw.h` の `CZ_ZCLAW_SKINS` で定義する。設定値はこの表の位置なので、新しいキャラは末尾に追加し、ui/ に同名の起動ファイルを置く。初期挨拶、時計、ページ送りは chat_ui.js で全員共通。キャラは homeX と必要に応じて captionRim、clockX を指定する。chatBackdrop には文字や吹き出しを描き込まない。アセット名を変更した場合は SD の ZClaw ファイルとカーネルを対で更新する。
