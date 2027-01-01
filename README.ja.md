# CardputerOS

[English](README.md) · **日本語**

**M5Stack Cardputer Zero（Raspberry Pi CM0）専用の、軽くて電池が長持ちするベアメタル OS です。**
Linux は使いません。Raspberry Pi の GPU ファームウェアが `kernel8.img` を読み込んだ時点から、
CardputerOS がマシン全体を直接制御します。WiFi・Bluetooth・SSH・音楽再生・Python を備え、
実機の Cardputer Zero と [CardputerZero エミュレータ](https://github.com/CardputerZero/emulator)（QEMU）の両方で動きます。

> [!IMPORTANT]
> **Pull Request は LLM が書いたものだけを受け付けます。** Claude Code や Codex などの AI コーディングエージェントが
> 書いた Pull Request のみを受け付け、人が手で書いた Pull Request は受け付けません。エージェントは
> [AGENTS.md](AGENTS.md) から読み始めてください。不具合の報告や提案は Issue へどうぞ。

> [!NOTE]
> **人間のデザイナーを募集しています。** コードは AI エージェントが書いていますが、見た目には人の手が必要です。
> アプリのアイコン、ランチャー、フォント、配色、画面レイアウトなど、320×170 の小さな画面の UI 全体が対象です。
> モックアップやスケッチ、Figma のリンクを Issue に貼ってもらえれば十分で、コードを書く必要はありません。
> デザインはエージェントがコードにします。

<p align="center">
  <img src="docs/images/launcher.png" width="320" alt="ランチャー">
  <img src="docs/images/music-playing.png" width="320" alt="音楽プレーヤー">
  <img src="docs/images/terminal.png" width="320" alt="ターミナル">
  <img src="docs/images/python.png" width="320" alt="Python">
  <img src="docs/images/settings.png" width="320" alt="設定">
  <img src="docs/images/files.png" width="320" alt="ファイル">
  <img src="docs/images/system.png" width="320" alt="システム情報">
  <img src="docs/images/usb.png" width="320" alt="USB とアップデート">
</p>

*（どの画面も、エミュレータで本物のカーネルを動かして撮影しています）*

## 特長

すべての機能をエミュレータの統合テストで確認しています。「実機」の列は、Cardputer Zero の実機で
確かめた範囲です（記録は [docs/HW_BRINGUP.md](docs/HW_BRINGUP.md) の「実機の記録」）。

| 機能 | 内容 | 実機 |
|---|---|---|
| 高速起動 | カーネルの初期化は QEMU で約 20 ms、実機で約 190 ms。実機ではこの前に GPU ファームウェアの約 2 秒がかかります | ✅ |
| 異常からの復帰 | カーネルが panic すると、ウォッチドッグが自動で再起動し（10 秒後。`kernel.panic_reboot_s`）、次の起動で何が起きたかをログに残します（`panic`）。起動から 2 分以内の panic が 3 回続いたら、panic の画面のまま止まります。10 秒固まったコードも panic と同じ扱いです。SD カードのアプリが固まったり異常終了したりした時は、そのアプリだけを終わらせ、ほかは動き続けます | ✅ |
| ランチャーとアプリ | ホーム画面（時計・日付・WiFi・電池）、設定、ファイル、ミュージック、ターミナル、Python、SSH クライアント、USB、カメラ、水準器、録音、リモコン、システム情報 | ✅ |
| SD カードのアプリ | `/sd/apps` の ELF アプリがランチャーに並び、起動した時に読み込まれます。内蔵アプリの API を使って C で書きます。システムから隔離して動き（EL0、専用のアドレス空間、システムコール）、ネットワーク、ファイル、マイク、カメラ、クリップボード、3D 描画チップを使うには許可が要ります。SDK（リリースごとに付属、または `make sdk`）があれば `make` でビルドでき、`make run` で本体にコピーして起動します（例：`sdk/examples/hello`）。リリースのアプリは設定 > Software update か `pkg` で入れられます | ✅ 例のアプリ、SDK のプロジェクトを SSH 経由の `make run` で、試験用の一覧から `pkg` で（USB コンソール経由は未確認） |
| 音楽再生 | MP3 / FLAC / ALAC / WAV / Ogg Vorbis / Opus / AAC（M4A）。サンプリング周波数が違う曲の間もギャップレスで、ほかのアプリの音も混ぜて鳴らします。`.m3u` プレイリスト、カバーアート（ファイルに埋め込んだもの、またはフォルダーの `cover.jpg`）、シャッフル、リピート、スペクトラム表示。画面を消しても再生を続けます | ✅ WAV・MP3・Opus・AAC とカバーアート（音切れなし、600 MHz で CPU の 1〜4%）。ALAC、周波数をまたぐギャップレス、ミキサーはまだエミュレータのみ |
| WiFi | スキャン、WPA2 / WPA3 接続、DHCP・DNS・NTP・ping、IPv4 と IPv6（SLAAC・RDNSS。IPv6 の着信はローカルネットワークからのみ）。保存したネットワークには起動から約 7〜8 秒で自動接続。`cardputer.local` の名前で見つかります（mDNS） | ✅（IPv6 はアドレス取得、DNS、ping、HTTPS） |
| HTTPS | TLS 1.3 と 1.2。カードにある Mozilla のルート証明書の一覧で証明書を確かめます。`wget`・`curl`（各種メソッド、送信データ、gzip/deflate、接続の使い回し）・`tls` | ✅ TLS 1.2、WiFi で約 700 KiB/s、TLS 1.3 は外部サーバーとの接続を確認 |
| そのほかのアプリ | できることを試せる Tour、czgit（カード上の Git。GitHub との clone・pull・push に対応）、Shader Lab は内蔵、Web（ページ表示、簡単なスクリプトに対応）は[組み込んでビルド](docs/modules/web.md)したカーネルのみ、Bambuddy（3D プリンター）、CHIMERA（しゃべって歌う声のシミュレーション。頭の断面図つき）、V3D 3D Bench はカードの ELF アプリです | V3D 3D Bench と Bambuddy は ELF アプリとしては未確認、CHIMERA は実機で未確認、Web の実機での確認は試験ページと 3 サイトの表示のみ |
| H.264 動画 | `h264 bench|play|info` で Annex-B の H.264 を VideoCore が I420 にデコードして CPU のメモリに直接書き、CPU が RGB565（BT.601）に変換して 320x170 にレターボックスまたはクロップ表示。最大 1920x1080、画面に出さない測定で毎秒約 53 枚 | ✅ 320x176〜1920x1080 を bench で確認 |
| HW 3D（V3D） | VideoCore IV の V3D が三角形を直接描画（タイルビニング、QPU 12 個、HW 24-bit Z バッファ）。`v3d info tri gltest dump` と、TinyGL フロントエンド（`glBegin`/`glEnd`・行列・ライティング）で GPU ラスタ | ✅ 実機で QPU 12 個を認識し三角形・立方体の描画に成功 |
| [TinyGL・WebGL 共通 C API `cz/gl.h`](docs/modules/webgl.md) | カーネルと ELF アプリでシェーダーコンパイラを共有。対応するカーネル描画は QPU、ELF のシェーダー描画は CPU で実行し、ELF の Compute は QPU も利用可能 | QEMU と実機で Compute 後のオフスクリーン描画を確認 |
| [V3D Lab](docs/V3D_LAB_PLAN.md) | `v3dlab list` で独自 QPU シェーダ 5 本を含む GPU 直接描画の実験 26 本を一覧表示 | ホスト試験・QEMU コマンド確認済み、実機未検証 |
| [QPU Lab](docs/modules/qpu-lab.md) | `qpulab list` で CPU 参照値と照合する単体 SIMD 演算の実験 30 本を一覧表示 | ホストシミュレーション・QEMU コマンド確認済み、実機未検証 |
| [V3D Profiler](docs/modules/v3d-profiler.md) | `v3d events` で計測対象 30 項目を一覧表示。両ラボで `profile core` と `profile raster` に対応 | 模擬カウンタ・QEMU コマンド確認済み、実機未検証 |
| [ZClaw構成](examples/zclaw/README.md) | 2ペインのホーム、SKKでソラと日本語会話、zcode・czgit連携。ソラが端末上でTinyGLのスケッチを書き、実行して直す | QEMU |
| [日本語入力](docs/USAGE.md#shared-skk-input) | Terminal・SSH Client・テキスト入力欄での SKK 変換（`-D CZ_IME_SKK` で追加） | QEMU |
| [zcode](docs/USAGE.md#zcode-optional-emulator-build) | Markdown プレビューと TypeScript ソース編集（`-D CZ_ZCODE`）。C の [TinyGL スケッチ](docs/USAGE.md#tinygl-sketches)（OpenGL 1.x・GLUT のプログラム、V3D の QPU で動き、前に描いた絵を読むこともできる GLSL フラグメントシェーダー）を本体だけでコンパイル・実行・プレビューし、V3D の使用率も表示 | QEMU |
| [TypeScript](docs/USAGE.md#typescript) | SD 上のコンパイラで型検査と JS 生成（`-D CZ_TYPESCRIPT`） | QEMU |
| 有線 LAN | RJ45 ポート（USB スイッチを Host に）。内蔵 USB ハブを使う USB ホストモード、USB イーサネット（CDC ECM）を `eth0` として DHCP、WiFi より優先。`lsusb`・`usbhost` | ✅ ダウンロード 11.5 MB/s |
| Bluetooth | 電源 ON/OFF、デバイス検索、ペアリング（クラシックと LE）、A2DP ヘッドホンへの音声出力（AAC・SBC）と自動の再接続、ヘッドホンのボタンと音量の連動（AVRCP）とマイク、キーボードとマウス（US 配列） | ✅ 検索、ペアリング、A2DP（SBC、AAC）、再接続、ボタン、音量の連動、マイク。LE、キーボードとマウスはまだエミュレータのみ |
| 録音 | 内蔵マイク、有線ヘッドセットのマイク、Bluetooth ヘッドホンのマイクを WAV で録音します。`mic` コマンド | ✅ 内蔵マイクとアプリ（有線ヘッドセットのマイクは、試した 1 つでは音が入らず） |
| SSH | SSH サーバー（ed25519 公開鍵・パスワード認証、SFTP・scp）と SSH クライアント（アプリ・`ssh` コマンド） | ✅ サーバー、SFTP・scp |
| Python | Python 3（MicroPython 1.29）の REPL とスクリプト。`/sd` のファイル、`json` `re` `hashlib` `asyncio` など | ✅ |
| シェル | 80 以上のコマンド（`ls cat cp grep sort play wifi bt ping top dmesg set/get ...`）。パイプ、`<` / `>`、ワイルドカード、ジョブコントロール（`&`、Ctrl+Z、`jobs`、`fg`、`bg`、`logs`）。ターミナルのコピーと貼り付け（Fn+Y、Fn+V、マウス）。シリアル・ターミナルアプリ（日本語も表示）・SSH・USB で共通 | ✅（ジョブコントロールとコピー・貼り付けはまだエミュレータのみ） |
| SD カード | FAT32（長いファイル名・日本語ファイル名に対応）、MBR と GPT。設定は `/system/settings.ini` に保存。動かしたままカードを取り出し（ファイル > Tab、`sd eject`。いきなり抜いても可）、挿し直せます | ✅（GPT はまだエミュレータのみ） |
| カメラとモーションセンサー | カメラアプリ（IMX219。自動露出・ホワイトバランスつきのファインダー、写真は `/sd/DCIM` に BMP で保存、写真ビューア）と水準器アプリ（BMI270 / BMM150。水準器、傾き補正つきコンパス、センサー値）。`camera`・`imu` コマンド。どちらも載っていない Cardputer Zero Lite では両アプリを表示しません | ✅（コンパスは平らに置いた状態、カメラは室内の明かりで確認） |
| 赤外線リモコン | リモコンアプリが、テレビ・照明・エアコンなどのリモコンのボタンを学習し、キーを 1 回押すだけで送信します（キーボード中央の 7×4 のキーを画面のグリッドに対応）。キーを押している間はリピートします。エアコンはプリセットがあり（ダイキン、三菱電機、パナソニック、日立、富士通ゼネラル、東芝、シャープ、三菱重工）、学習なしで電源・温度・運転モード・風量を操作できます。NEC、Samsung、家製協（AEHA / Kaseikyo）、Sony SIRC、RC5、RC6 と生の波形に対応。リモコンごとに 1 つのテキストファイルを `/sd/remotes` に保存します（Flipper Zero の `.ir` 形式）。`ir` コマンド | ✅（照明とそのリモコン。テレビとエアコンではまだ試していません） |
| 省電力 | 何もしていない時は 99% 以上 WFI で休止。待機時は 600 MHz で動き、20 秒で減光・60 秒で画面オフ、キーで復帰 | ✅ 待機時の起床は毎秒 0.2 回（消費電流は未測定） |
| アップデート | オンライン（設定 > Software update、`update fetch`。GitHub のリリースから取り、大きさと SHA-256 を確かめます）、または PC から：SD カードが USB ドライブ `CARDPUTER` になり、更新ファイル（`.czu`）をコピーします。A/B の 2 スロットと試し起動（tryboot）を使い、新しい版が起動しなければ自動で元の版に戻ります | ✅ USB シリアル経由と SSH 経由、オンラインは GitHub のリリースから（USB ドライブ方式は未確認） |
| USB シリアルコンソール | PC から `tools/czterm.py` でコマンド実行、ファイル転送、試し起動つきの更新ができます | ✅ |
| HDMI デスクトップ | モニターをつなぐと、アプリごとにウィンドウが開きます。複数のアプリを同時に動かせ、タスクバー（本体の画面と同じステータス表示）、アプリメニュー、キーボードでのウィンドウ操作（Alt+Tab、Alt+Enter など）、自由なウィンドウサイズ（ターミナルと SSH は桁数と行数が増えます）と全画面表示、ページャ付きの 4 つのワークスペース（Alt+1〜4、JWM 風）があります。HiDPI 対応：1080p ではウィンドウを 2 倍の解像度で描き（設定 > Display で 1〜4 倍に変えられます。1.5 倍などの小数倍率も選べます）、文字は TrueType（FreeType、DejaVu）でなめらかに表示します。壁紙はアクセントカラーの光で描きます。本体の画面は操作中のウィンドウを本体用のドットフォントのまま映します。HDMI 出力は使っていない時は止まり、画面オフと一緒に消えます | ✅ 1080p（キャプチャ機器とモニターで確認。起動したあとにつないでも可） |
| マウス | USB マウス・トラックボール・タブレット（USB スイッチを Host に）。HDMI デスクトップではタイトルバーのドラッグとダブルクリック、ウィンドウのボタン、タスクバー、アプリメニュー。本体の画面には小さなカーソルが出て、リスト・メニュー・ホーム画面をクリックでき、ホイールも使えます。フル/ロースピードの機器もハブ経由で動きます（スプリットトランザクション）。`hid`・`mouse` | ✅ 無線マウスのレシーバー（ハブ経由のフルスピード、スプリットトランザクション）：レポートを正しく読み、HDMI デスクトップのカーソルが動く（手でのドラッグ、ロースピードのマウス、タブレットは未確認） |
| USB キーボード | 本体のキーボードと並べて使えるフルサイズの USB キーボード（USB スイッチを Host に）。US 配列と日本語（JIS）配列（自動判別、または設定 > Keyboard）、矢印・Home/End・F キー・テンキー、Caps/Num Lock とそのランプ、メディア・音量キー、キーリピート。Windows キーだけを押すと HOME（HDMI デスクトップではアプリメニュー）。`hid`・`kbd` | ✅ 1 機種、US 配列（JIS 配列と Lock のランプはエミュレータのみ） |

## クイックスタート

### 1. 必要なもの（macOS）

```sh
brew install aarch64-elf-gcc qemu mtools ffmpeg
```
Linux など他の環境は [docs/BUILD.md](docs/BUILD.md) を参照してください。

### 2. ビルド

[QuickJS Oxide](lib/oxide/SHELL.md) を使う場合は、初回取得時と参照先が変わったときに次を実行します。

```sh
git submodule update --init -- third_party/quickjs-oxide
```

```sh
make                 # カーネル → build/default/kernel8.img
make image           # + エミュレータ用 SD イメージ build/default/sd.img（初回はファームウェアを自動ダウンロード）
```

### 3. ヘッドレスで実行（QEMU）

```sh
make run             # 起動ログをシリアルに表示
make console         # シリアルコンソールで対話的にシェルを使う（Ctrl-A X で終了）
python3 tools/emu/czrun.py -k build/default/kernel8.img --sd build/default/sd.img \
    --run "wait boot complete; sleep 2; shot /tmp/screen.png"      # 画面のスクリーンショット
```

### 4. エミュレータで実行（本体スキン・キーボード・音・ネットワーク）

```sh
brew install cmake pkg-config sdl2 freetype libpng libslirp
make emu             # emu/build.sh（エミュレータとブリッジをビルド）→ emu/run.sh
```
エミュレータには模擬 WiFi アクセスポイント `CardputerNet`（パスワード `cardputer`）があります。
設定 > WiFi で接続すると、ホストから `ssh -p 2222 cardputer@127.0.0.1`（パスワード `cardputer`）でログインできます。

### 5. 実機用 SD カードを作る

```sh
make release         # → build/release/（sdcard/ フォルダ・zip・書き込み用 .img）
```
- **方法 A**: `cardputeros-*-sd.img` を Raspberry Pi Imager / balenaEtcher / `dd` で書き込む
- **方法 B**: FAT32 でフォーマットした SD カードに `sdcard/` の中身をコピーする（カードの容量を全部使えます）

自分でビルドしなくても構いません。`main` への push ごとに GitHub Actions が同じファイルを作ります
（Actions > build の実行結果の artifact `cardputeros-<日付>-<コミット>`）。タグ `v*` を push すると
リリースとして公開されます。そこでのイメージは圧縮した `cardputeros-*-sd.img.xz` です。
Raspberry Pi Imager と balenaEtcher はそのまま書き込めます。`dd` で書くときは先に `xz -d` で展開してください。

**日本語フォント（任意）**: ここで作るカードに、なめらかな日本語フォントは入っていません。日本語は内蔵のビットマップフォントで
表示します。Web アプリと HDMI デスクトップの文字をなめらかにするには、日本語の `.ttf` か `.otf`（例:
[BIZ UDGothic](https://fonts.google.com/specimen/BIZ+UDGothic) の `BIZUDGothic-Regular.ttf`）をカードの `system/fonts/` に
コピーしてください。詳しくは [docs/BUILD.md](docs/BUILD.md#japanese-font)。

**日本語入力の辞書（任意）**: `-D CZ_IME_SKK` を付けたカーネルで漢字に変換するには辞書が必要ですが、ここで作るカードには
入っていません。`python3 apps/zcode/skk_pack.py build/skk/zcode.skk` で SKK の L 辞書をダウンロードして変換し、できたファイルを
カードの一番上のフォルダーにコピーしてください。詳しくは [docs/BUILD.md](docs/BUILD.md#skk-dictionary)。

詳しくは [docs/FLASHING.md](docs/FLASHING.md)。SSH のパスワードは最初 `cardputer` なので、
`set ssh.password` か設定 > SSH server で変えてください。

### 6. USB でアップデートする（2 回目以降、カードリーダー不要）

`make release` は更新ファイル `build/release/cardputeros-<版>-update.czu` も作ります。

1. Cardputer Zero の左側面にある USB スイッチを **Slave** にし（緑のランプが消えます。点灯中は USB ハブ側）、
   **右側の USB-C** を PC につなぐ
2. ランチャーで **USB** アプリを開き「Connect to PC」を選ぶ（ターミナルなら `usb drive`）。
   音楽が止まり、SD カードが PC に `CARDPUTER` ドライブとして現れます
3. PC で `python3 tools/usbupdate.py build/release/cardputeros-<版>-update.czu` を実行する
   （ドライブを探して、コピー・検証・取り出しまで自動で行います）。手でコピーして「取り出し」をしてもかまいません
4. 本体がカードをマウントし直し、「Update CardputerOS 0.1 -> 0.2?」と聞いてくるので **Yes** を選ぶ。
   書き込みと検証のあと再起動し、新しい版が約 10 秒正常に動けば確定します（「Updated to …」）

新しい版は、いま動いている版とは別のスロット（A = `kernel8.img`、B = `kernel8b.img`）に書かれ、
1 回だけ試しに起動されます（tryboot）。試し起動中に固まる・落ちる・電源が切れると、次の起動では元の版が立ち上がり、
「Update failed」と表示されます。`update status` で版・ビルド ID・スロットが見られ、`update rollback` で前の版に戻せます。

**PC からの復旧**: SD カードの `os.txt` をテキストエディタで開き、`kernel=kernel8.img`（スロット A）
または `kernel=kernel8b.img`（スロット B）に書き換えます。`os.txt` を消すと `kernel8.img` で起動します。
仕組みは [docs/modules/update.md](docs/modules/update.md) にあります。

**エミュレータで試す**: `emu/run.sh --fw` で起動すると、エミュレータが起動ファームウェアの役もします。
USB アプリで「Connect to PC」を選んだあと、別のターミナルで `python3 tools/usbupdate.py --emu 更新ファイル.czu`
を実行すると、本体に「Update CardputerOS …?」が出ます。詳しい手順は
[docs/modules/emu.md](docs/modules/emu.md) の「Trying an OS update over USB」にあります。

### 7. 実機につないで開発する（USB シリアルコンソール）

カードを差し替えずに、PC から実機を操作できます。本体で `usb console on` を実行し
（または `settings.ini` に `usb.console=1`）、USB スイッチを Slave にして右側の USB-C を PC につなぎます。

```sh
python3 tools/czterm.py ports                          # Cardputer Zero のポートを探す（USB ID 1209:0001）
python3 tools/czterm.py run 'version'                  # コマンドの出力と終了コード
python3 tools/czterm.py shell                          # 対話シェル（Ctrl+] で終了）
python3 tools/czterm.py update build/default/kernel8.img   # 試し起動つきで更新し、確定まで待つ
python3 tools/czterm.py put build/default/elfapps/bambuddy.elf /sd/apps/bambuddy.elf   # アプリをコピーする（カーネルの更新は不要）
python3 tools/czterm.py logs build/hwlogs/run1         # /sd/system/logs を PC にコピー
```

USB コンソールを有効にしている間は USB コントローラに電源が入ったままになるので、電池を少し多めに使います。

## キー操作

| 操作 | キー |
|---|---|
| 矢印キー | **Fn + F**（↑）· **Fn + Z / X / C**（← ↓ →） |
| 文字を入力しない画面での矢印（ランチャー・メニュー・一覧・設定） | **F / Z / X / C** だけで ↑ ← ↓ →。その画面でこれらの文字を打つには **Aa + キー**。入力欄・ターミナル・Python・SSH ではふつうの文字になります。設定 > Keyboard >「Arrows without Fn」でオフにできます |
| 決定 / 戻る | **Enter** / **Esc** |
| ホーム（ランチャーへ戻る） | **Fn + Esc**（または Fn + K）。HDMI モニターではアプリメニューを開きます |
| HDMI モニターのウィンドウ操作 | **Alt + Tab** 次のウィンドウ・**Alt + Enter** 最大化・**Alt + Aa + Enter** 全画面・**Alt + = / -** サイズ変更・**Alt + Q** 閉じる・**Alt + 矢印** 移動 |
| Home / End / PageUp / PageDown | Fn + K / Fn + N / Fn + L / Fn + M |
| 再生・一時停止 / 前の曲 / 次の曲 | Fn + Q / Fn + W / Fn + E |
| ミュート / 音量 − / 音量 + | Fn + A / Fn + S / Fn + D |
| 明るさ − / + | Fn + U / Fn + I |
| 記号 | Sym + キー（`!@#$%^&*()` は Sym + 数字） |
| 大文字 / Caps Lock | Aa を 1 回 / 2 回タップ |
| 画面オフ / 復帰 | 電源ボタン短押し / 任意のキー |
| ランチャーでアプリを選ぶ | ← → か頭文字（F・Z・X・C で始まるアプリは Aa + 頭文字）。Enter で起動 |

Aa・Sym・Fn には 3 通りの使い方があります。1 回タップすると次の 1 文字だけ、2 回タップするとロック、押しながら入力するとそのあいだだけ効きます。
詳しくは [docs/USAGE.md](docs/USAGE.md) と [docs/modules/input.md](docs/modules/input.md) を参照してください。

## バッテリーを長持ちさせる設計

- **tickless + WFI**: 一定間隔のタイマー割り込みはありません。実行するスレッドがなければ、CPU は次のタイマーまで
  WFI で眠ります（アイドル率 99% 以上）。実機での待機時のタイマー起床は毎秒約 0.2 回です。
- **普段は 1 コア**: OS は 4 コアのうち 1 コアだけで動きます。残りの 3 コアは、Web ページの描画とスクリプト、
  カードの ELF アプリの計算、カメラの画像処理のような重い計算の間だけ手伝い、それ以外は眠っています（`cores`、設定 `power.cores`）。
- **CPU クロック制御**: 待機時は 600 MHz、負荷がかかった時だけ 1 GHz にします（ondemand ガバナ、メールボックス経由）。
- **画面**: 20 秒で減光、60 秒でバックライトを消して ST7789 をスリープさせます。画面オフでも音楽は再生を続けます。
- **オーディオ**: 再生していない時はコーデックとアンプの電源を落とし、I2S と DMA も止めます。
- **無線**: WiFi は省電力モード（PM2）で動きます。保存済みのネットワークがなければ、120 秒で無線を止めます。
  Bluetooth は既定で OFF です。
- **HDMI**: モニターがつながっていて、デスクトップが何かを表示している時だけ電源を入れ、画面オフと一緒に切ります。
  デスクトップは変わった部分だけを描き直し、タイマーは使いません。
- **config.txt**: GPU メモリ 64 MB、フル版ファームウェア（`start_x.elf`。H.264 のデコーダーに必要、
  [docs/modules/vc.md](docs/modules/vc.md)）、コンポジット出力なし、
  不要なプローブ（カメラ/DSI/HAT EEPROM）は無効にしています（[config/config.txt](config/config.txt) は全行にコメント付き）。
- **DMA**: 液晶・音声・SD の転送は DMA で行い、そのあいだ CPU は眠ります。SD の完了待ちも割り込みで受けます。
- **小ささ**: `kernel8.img` は Python と FreeType まで含めて約 2.1 MiB です（同じ SoC 向けの Linux は、カーネルとモジュールだけで約 79 MiB）。
  起動直後のヒープ使用量は約 0.5 MiB です。詳細は [docs/BENCHMARK.md](docs/BENCHMARK.md)。

## ドキュメント

| | |
|---|---|
| [docs/USAGE.md](docs/USAGE.md) | 使い方（キー、アプリ、SD カードのアプリ、シェル、Python、設定、WiFi、有線 LAN、マウス、USB キーボード、SSH と SFTP、HTTPS、オンラインアップデート、音楽、カメラ、HDMI デスクトップ） |
| [docs/BUILD.md](docs/BUILD.md) | ビルド・実行・テスト |
| [sdk/README.md](sdk/README.md) | SD カードのアプリを SDK で作る（英語） |
| [docs/FLASHING.md](docs/FLASHING.md) | 実機への書き込み |
| [docs/HW_BRINGUP.md](docs/HW_BRINGUP.md) | 実機で確認する項目と順番、実機の記録 |
| [docs/BENCHMARK.md](docs/BENCHMARK.md) | 軽さ・電池持ちの実測 |
| [docs/STATUS.md](docs/STATUS.md) | モジュールごとの状態とテスト結果（`tools/qa.py` が生成） |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | 設計（スレッド、メモリ、HAL、エミュレータ） |
| [docs/HARDWARE.md](docs/HARDWARE.md) | ハードウェア（ピン、デバイス） |
| [docs/modules/](docs/modules/) | 各モジュールの詳細（API、テスト、実機の注意点） |
| [AGENTS.md](AGENTS.md) | AI エージェント向けのガイド（ルール、ビルド、テスト、実機での作業） |

## テスト

```sh
make test            # 統合テスト（QEMU）: 起動・シェル・SD・設定の保存・全アプリの画面・音声・省電力・WiFi・BT・SSH・USB・アップデート・Python
make test-quick      # 時間のかかるテストを除く
make hosttest        # ホストでの単体テスト（グラフィック、キーボード、暗号、コーデック、SSH、端末、FAT、USB、アップデートなど）
python3 tools/qa.py  # 全部まとめて実行し docs/STATUS.md を更新
```
スクリーンショット・録音・ログは `build/test-artifacts/` に保存されます。

## 開発に参加する

- **Pull Request は LLM が書いたものだけ**を受け付けます（上の注意を参照）。エージェントにはまず [AGENTS.md](AGENTS.md) を
  読ませてください。ビルド、テストの選び方、エミュレータの操作、実機での作業手順、コーディング規約、
  ライセンスのルールをまとめています。Claude Code は `CLAUDE.md` から同じ内容を読み込みます。
- **デザイナーの方**は Issue にデザイン（画像、スケッチ、Figma のリンクなど）を貼ってください。
- 不具合の報告や機能の提案も Issue で受け付けています。
- サードパーティのコードとフォントは [third_party/README.md](third_party/README.md) に一覧があり、
  使えるのは MIT・BSD などの許容型ライセンスのものだけです。ファームウェア（Raspberry Pi の起動ファームウェア、
  WiFi/Bluetooth ファームウェア）と、日本語の読みのモデル chibi-yomi と声のモデル chibi-tts の重み（Apache-2.0）は `tools/fetch_firmware.py` がダウンロードし、このリポジトリには含みません。モデルの重みは配布しているイメージにも含みません。
  それらのライセンスは SD カードにコピーされます。

## ライセンス

CardputerOS は [MIT ライセンス](LICENSE) で公開しています。サードパーティのコードとフォント
（`third_party/` と、[third_party/README.md](third_party/README.md) に挙げた取り込み元のあるファイル）は、
それぞれのライセンスに従います。ダウンロードするファームウェアはこのリポジトリに含みません。
Portions of this software are copyright © 2024 The FreeType Project (https://freetype.org). All rights reserved.
