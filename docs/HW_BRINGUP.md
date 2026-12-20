# 実機での立ち上げ手順（Hardware bring-up）

CardputerOS は実機（Cardputer Zero）ではまだ一度も動かしていません。ドライバはデータシート・
ベンダーの Linux ドライバ・デバイスツリーと突き合わせ、QEMU 上で「実機モード」
（`-D CZ_FORCE_PLATFORM_HW`、`tests/hwmode/run.py`）でも動かしていますが、チップ自体の応答は
実機でしか確かめられません。このページは実機で最初に確認する順番をまとめたものです。
上から順に進め、つまずいたらその節のモジュール文書（末尾の「Hardware bring-up checklist」）を見てください。

## 0. 準備

1. `python3 tools/build.py -j8 && python3 tools/mkimage.py --release` で
   `build/release/cardputeros-*-sd.img` を作り、SD カードに書き込む（[FLASHING.md](FLASHING.md)）。
2. USB シリアル変換器（3.3 V）を GPIO14（TX）/ GPIO15（RX）/ GND につなぎ、115200 bps で開く。
   起動ログとシェルはここに出ます。液晶が映らなくても、まずここで状況が分かります。
3. シリアル変換器がなくても大丈夫です。SD に `system/hwcheck.sh` を入れておくと
   （`mkimage.py --release --extra config/hwcheck.sh=system/hwcheck.sh`）、起動後に自動でチェックが走り、
   `system/logs/boot.log`（カーネルログ）と `system/logs/hwcheck.txt`（各コマンドの結果）が SD に残ります。
   キーに触らず 4 分ほど放置してから電源を切り、SD を PC で読めば状況が分かります（[diag.md](modules/diag.md)）。
   途中で止まるステップがあっても、制限時間（既定 30 秒、無線は 60 秒）で TIMEOUT と記録して次へ進みます。

## 1. 起動（[kernel.md](modules/kernel.md), [soc.md](modules/soc.md)）

- [ ] シリアルにバナーが出て `platform: Cardputer Zero (hardware)`、RAM 約 448 MiB と表示される。
      何も出ない場合は SD の `start_x.elf` / `fixup_x.dat` / `kernel8.img` と `config.txt` の
      `kernel_address=0x80000`・`start_x=1` を確認。
- [ ] `hwinfo` で `Pi CM0 (type 0x1b)`、core 250 MHz、uart 48 MHz。
- [ ] `power` で idle が 95% 以上（コンソール RX の割り込み嵐がない）。`reboot` でバナーに戻る。

## 2. 液晶・キーボード・IO エキスパンダ（[display.md](modules/display.md), [input.md](modules/input.md)）

- [ ] `power ioe`: m5ioe1 が応答し、PWM 20000 Hz、ch3 ON（バックライト）。
- [ ] `lcd test`: カラーバーの順番、赤枠が 4 辺とも見える（35 行オフセット）、反転・鏡像なし。
- [ ] `lcd`: `errors 0`、DMA チャンク数 > 0。ログに "SPI DMA ... resending polled" が出たら SPI DMA に問題。
- [ ] `kbd`: 1 回の押下でイベントが 2 つ増え、`i2c errors 0`。Aa / Sym / Fn で全キーを打つ。
- [ ] 起動ログに "found only with the reset line ..." の警告がない（あればキーボードのリセット極性が逆）。

## 3. 電源・電池・時計・SD（[power.md](modules/power.md), [storage.md](modules/storage.md)）

- [ ] 初回起動で `configured for 1750 mAh`、2 回目以降は再設定されない。`battery` で design 1750、電圧・残量が妥当。
- [ ] 時刻を合わせてスライドスイッチを OFF → ON しても時刻が保たれる（ログに "control1 00 -> 10" が 1 回だけ）。
- [ ] 動作中にスイッチ OFF で "POWER FAIL" → "System halted" が出る。
- [ ] `power policy 2` で 1000 MHz、スロットリングなし。
- [ ] SD: 大きなファイルの読み書きでチェックサムが一致し、`sdinfo` で errors 0。

## 4. 音声（[audio.md](modules/audio.md)）

- [ ] 起動ログに `es8389 ready`。`audio codec` で待機時 0x07、トーン再生中 0x0d。
- [ ] `audio tone 440 1000` がスピーカーから聞こえる。ヘッドホンを挿すとスピーカーが止まる（GPIO17 が 0→1）。
- [ ] コーデックが normal にならない時は `audio bclk 64` を試す。ヘッドホンの音が小さい時は `audio reg 0x69 0xa3`。
- [ ] `play /sd/music` で MP3 / FLAC / WAV が再生される。

## 5. WiFi（[wifi.md](modules/wifi.md)）

- [ ] `wifi debug 2` → `wifi on`: ログに "chip 43430 rev 1"（または 43439）、"SOCRAM 512 KiB"、
      `brcmfmac43436s-sdio.bin + brcmfmac43436s-sdio.nolpo.txt`（43439 なら `brcmfmac43439-sdio.*`）。
- [ ] HT クロックが立ち上がる。だめなら "fw:" 行や "firmware never started" を確認。
- [ ] MAC アドレスが 00:90:4c:... ではない。
- [ ] `wifi scan` 後、`wifi info` の card irqs が増える → `wifi connect "<SSID>" "<パスワード>"` → DHCP → `ping`。
- [ ] GPIO41〜43 / GPCLK2 は WiFi ドライバ以外が触らないこと（CM0 の GPIO43 は eMMC 用の信号）。

## 6. Bluetooth（[bt.md](modules/bt.md)）

- [ ] `bt on`: "lmp subversion 2209"（または 2310）、"patch BCM43430A1: N records @3M"、"controller up"。
      3 Mbaud でのダウンロードが失敗する場合は UART クロック（48 MHz）を確認。
- [ ] `bt scan` で周囲の機器が見え、A2DP ヘッドホンに接続して音楽を再生できる（WiFi 接続中も）。

## 7. SSH・電池持ち

- [ ] WiFi 接続後、PC から `ssh cardputer@<IP>`（パスワード `cardputer`、`set ssh.password` で変更推奨）でログインできる。
- [ ] 画面オフで放置して `power` の wakeups が毎秒 1 回未満（QEMU での実測は 0.17 回/秒、[BENCHMARK.md](BENCHMARK.md)）。
- [ ] 待機電流をテスターで測り、Linux 版イメージと比べる（実機でしかできない一番大事な比較）。

## 8. USB アップデート（[usb-dwc2.md](modules/usb-dwc2.md), [usb.md](modules/usb.md), [update.md](modules/update.md)）

- [ ] USB 切替スイッチを Slave にし、右の USB-C を PC につなぐ。USB アプリ →「Connect to PC」で
      PC に `CARDPUTER` ドライブが現れる（`dwc2` で speed high、`usb` で connected）。
- [ ] 大きなファイルをコピーしてチェックサムが一致する。取り出し（イジェクト）後に `/sd` に戻る。
- [ ] `.czu` をコピー → 取り出し → 更新の確認画面 → 再起動 → 試し起動（tryboot）→ 約 10 秒後に確定し、
      `version` の build が新しいものになる。
- [ ] tryboot がこのファームウェアで効くか（効かない場合 `update status` に理由が出て、旧版のまま）。
- [ ] 試し起動中に電源スイッチを切って入れ直すと旧版が起動し、`update status` が failed になる。
- [ ] USB シリアルコンソール：`usb console on`（または settings.ini に `usb.console=1`）。Mac で
      `python3 tools/czterm.py ports` にポートが出て、`czterm.py run version` が答える。
      以後は SD を抜かずに `czterm.py logs DIR`（ログ取得）、`czterm.py run '...'`（コマンド）、
      `czterm.py update build/x/kernel8.img`（試し起動つき更新）ができる（[usb.md](modules/usb.md)）。

## 実機の記録

### run 1（2026-12-19, build 53bc07913e110c3e, Kioxia 32 GB SD）

ログ: `build/hwlogs/run1/`。起動・表示・キーボード操作はユーザー確認済み。

| 項目 | 結果 |
|---|---|
| 起動 | OK、boot complete 185 ms、スプラッシュ 33 ms |
| ボード | `rev 0x9021b0: Pi CM0 (type 0x1b)`、ARM 496 MiB、温度 24.6 °C、throttled なし |
| LCD (ST7789, SPI DMA) | OK、エラー 0 |
| キーボード (TCA8418, INT GPIO27) | OK、IRQ 駆動、I2C エラー 0 |
| IO エキスパンダ m5ioe1 | rev 5a / hw 06 / fw 01、I2C 233 回 nack 0 |
| RTC RX8130 | 時刻有効 |
| 電池 BQ27220 | 98 %、3993 mV、-147 mA（画面点灯時）、FCC 1300 mAh |
| SD (sdhost) | 4-bit 50 MHz high-speed DMA、エラー 0 |
| オーディオ ES8389 | chip id 83 89、standby、ヘッドホン検出 IRQ |
| USB DWC2 | core 2.80a、device EP 8、FIFO 4080 words（probe のみ） |
| アップデート | tryboot: available |
| hwrng | 起動直後は warm-up 中（以後の reseed で使用）→ 表示を修正 |
| **WiFi** | `wifi on` で hwcheck が止まり以後の記録なし（原因不明: ログ保存が同じスレッドだったため）→ run 2 で再測定 |
| **省電力** | タイマー割り込み 248 回/秒（QEMU 4.7 回/秒）→ `wakeups` で発生源を特定する |
| 注意 | `wifi on` が `wifi.enabled=1` を保存するため、hwcheck は `wifi test`（保存しない）に変更 |

### run 3〜5（2026-12-19, USB シリアルコンソール経由）

カード差し替えは run 3 の 1 回だけ。以後は `tools/czterm.py` で USB 越しにログ取得・コマンド実行・
試し起動つき更新（`czterm.py update`、1.7 MB/s 転送 → tryboot → 確定）。ログ: `build/hwlogs/run3`〜`run5`
（各 `kernel8.elf` で `tools/symbolize.py`）。USB は右側の「USB-C2」ポート（Slave）、High Speed で列挙。

| 項目 | 結果 |
|---|---|
| USB シリアル (CDC ACM) | macOS 標準ドライバで `/dev/cu.usbmodemCZ…`（シリアル番号つき）、High Speed、`czterm.py` で常用可 |
| USB 経由の更新 | run 3→4→5 を USB だけで入れ替え、tryboot + 確定 OK（A/B 交互） |
| Bluetooth | `bt on` 2.6 s（BCM4343A2.hcd パッチ 30 レコード）、LE スキャンで 9 台検出、`bt off` OK |
| **WiFi** | CYW43439 rev 5（CM0 版）、FW 7.95.75 + CM0 用 NVRAM。**原因 1**: Arasan が自分の CMD53 転送中の DAT1 をカード割り込みとして記録し、その状態ビットは W1C で消えない → 割り込みの嵐（3.8 万回/1.4 s、CPU 100 %）で WLC_UP が時間切れ。Linux と同じく処理中は状態有効ビット（IRPT_MASK）も落とす形に修正 → 起動 380 ms、カード割り込み 15 回、空振り 0、スキャン 10 件 |
| WiFi 診断 | 43439 は RAM 上端 64 KiB が save/restore 領域で、sdpcm_shared のポインタはその下（`ramsize-64K-4`）。「firmware never started」は誤診だった → 修正し FW コンソールを読めるように |
| **省電力（平常時）** | タイマー起床 **0.2 回/秒**（gov_timer のみ）。run 1 の 248 回/秒は WiFi のハングと診断処理によるもの |
| SD 書き込み | sdhost は完了待ちを 50 µs スリープでポーリング（IRQ 56 未使用）: 書き込み中は起床が多い → 割り込み化は今後 |
| diag | ログ保存スレッドのスタック 8 KiB 中 6 KiB 使用 → 16 KiB に |

### run 5〜7（2026-12-19, USB コンソール + WiFi 経由）

| 項目 | 結果 |
|---|---|
| **WiFi 接続** | RPi-Distro の 43439 ファームウェア (7.95.75) は in-chip supplicant (`idsup`) なし → `sup_wpa` が BCME_UNSUPPORTED、WPA2 接続が "I/O error -5"。Infineon WHD の `43439A0.bin` 7.95.88（`idsup` + `sae`）と CLM に差し替え → 自宅の 2.4 GHz AP（WPA2, ch 8, -56 dBm）に接続、DHCP でアドレス取得、SNTP で時刻設定 |
| ネットワーク | Mac から ping 0 % loss（PM2 省電力中で 18〜116 ms）、SSH（ED25519 ホスト鍵、パスワード認証）でログインからコマンド結果まで約 0.6 s |
| 再起動後の自動接続 | 切断せずに再起動すると 1 回目の 4-way handshake が時間切れ（AP 側に古い接続）→ 再起動・電源断の前に WLC_DISASSOC するフックを追加: リンク 13 s → 4.2 s、IP 15 s → 7.9 s |
| 音楽再生 | WAV / MP3 再生 OK、音切れ 0。デコーダ入力に 64 KiB 先読み + 補充のヒステリシス: 再生中のタイマー起床 128.7 → 23.7 回/秒（MP3）、デコード負荷 4.6 → 1.1〜1.3 % |
| 起動時チェック | `diag.hwcheck=0` に（WiFi の入切が自動接続を邪魔するため。必要なら `diag hwcheck` で手動実行） |

### run 8〜9（2026-12-19）SD 割り込み化、WPA3

| 項目 | 結果 |
|---|---|
| SDHOST 割り込み (IRQ 56) | 実機で発生を確認（嵐 0）。計測で、R1b コマンドのビジーは NEW_FLAG のクリア待ちに含まれると判明 → BUSY_IRPT で眠ってから NEW_FLAG を見る順に。書き込み完了待ち（1 ブロック ~1.5 ms、GC 時 15 ms）は BLOCK_IRPT で起こす |
| 効果（4 MiB コピー、1550 書き込み要求） | タイマー起床: ポーリングのみ 24,260 回 → BUSY だけ割り込み 8,731 回 → BUSY + ブロック完了 87 回（+ 割り込み 2,516 回）。所要時間 1956 → 1877 ms |
| WPA3 | WHD ファームウェアのチップ内 SAE で接続する経路を追加（WPA3 専用ネットワーク向け）。WPA2 の自動接続は変化なし（起動後 4.2 s）。WPA3 の AP での実機確認はまだ |

### run 10〜16（2026-12-19）WPA3 専用 AP での実機確認

ユーザーの 2.4 GHz ルーターを WPA3 専用に設定して確認した。AP の RSN 要素は CCMP/CCMP、AKM 8（SAE）、MFPR+MFPC、RSNXE なし（`wifi debug 2` のスキャンログで読んだ）。

| 項目 | 結果 |
|---|---|
| 1 回目（run 9） | `mfp 2` が BCME_NOTDOWN (-5) で拒否された（リンク断の直後）。→ 切断してから再設定、だめならインターフェースを down/up して設定する `set_mfp` を追加 |
| 2 回目（run 10） | `mfp` は通ったが、フレームを出す前に PRUNE（reason 8 = RSN 不一致）→ SET_SSID status 1 |
| 原因と修正（run 12） | `mfp` を `wsec` より前に送っていた。ファームによっては `wsec` が `mfp` を上書きする（WHD の `whd_wifi_prepare_join` のコメント）。WHD と同じく wsec → 鍵 → auth → mfp → wpa_auth の順に変更 |
| 結果 | WPA3 で接続。SAE と 4-way ハンドシェイクの完了まで 1.4 s（WPA2 は 2.7 s）、起動から IP 取得まで 6.8 s。Mac から ping（損失 0 %）と SSH ログインを確認 |
| 再接続（run 12〜16） | 接続中に `wifi connect` すると、切断の直後から一部の要求（sup_wpa、escan など）に応答が返らず、次のフレームを書いた時点でまとめて返ってきた。クロック（CHIPCLKCSR d2）と KSO（SLEEPCSR 03）は正常で、mpc 0 や省電力 off でも同じだった。応答が 30 ms 来ないときに無害な GET_VERSION を 1 つ書くようにして解消。再接続、切断後のスキャン、再接続がいずれも 0.5〜0.6 s。ダミー送信はブート後の最初の再接続で 3 回だけ |

### run 17（2026-12-19）時計の秒表示、SNTP の秒未満、画面のスクリーンショット

build 72da3a62bd69d652 を `czterm.py update` で slot B に試し起動し、確定した（前の版は slot A の 32910ceb387c7852）。
ELF は `build/hwlogs/run17/`。

| 項目 | 結果 |
|---|---|
| SNTP の精度 | `ntp` の直後に、Mac との時刻差を `date +%s` の往復 60〜80 回から推定した（往復は 1 ms 未満）。旧版は秒に丸めて設定するため -54 / -188 / +179 / +478 ms とばらついた。新版は `cz_wallclock_set_us` で秒未満まで設定し、-7 / -8 / +2 / +2 ms |
| 秒表示 | `set time.seconds 1` のあと、Mac の秒の 0.03 / 0.1 / 0.3 / 0.6 / 0.9 s の時点で `screenshot` を撮った。ホームの時計の秒もステータスバーの秒も、5 回とも Mac の秒と一致した（切り替わってから 30 ms 以内に描き替わっている） |
| 起床回数 | 画面点灯中のホーム画面（秒表示なし）でタイマー割り込みは 4.4 回/秒。秒表示ありでもステータスバーのポーリング（`status_timer_cb`）は 0.9 回/秒のままで、秒の頭に合わせても増えない。ホーム画面で秒を表示したときの値は、ユーザーが音楽アプリを使っていたため測っていない（設計上は画面点灯中だけ +1 回/秒） |
| 音楽再生中 | 秒表示ありで WAV を再生し、underruns 0 |
| スクリーンショット | シェルの `screenshot` と `czterm.py shot` を追加した。320x170 を約 0.9 s で取得できる。ホーム画面には WiFi 名と IP アドレスが写るので、撮った画像はリポジトリに入れない |
| 気づいた点 | 音楽アプリで、曲名の一部の漢字が □ で表示される。ユーザーの判断でこのままにする |

### run 18（2026-12-19）ファイラで長い名前をスクロールする

build cb81e5f3e99385ca を `czterm.py update` で slot B に試し起動し、確定した（前の版は slot A の 23b214fcf21b0821。こちらはパスバーの修正前の版）。
ELF は `build/hwlogs/run18/`。

| 項目 | 結果 |
|---|---|
| 長い名前 | `kbd matrix` で Files を操作し、`/sd/music` の中のフォルダ（曲名は英語と日本語が混在）で確認した。選択中の名前は 1 秒止まってから流れ、日本語の部分もそのまま流れる。選択を移すと、元の行は「..」の表示に戻る |
| 起床回数 | 長い名前が流れている間は app:files が 16 回/秒（止まっている時間を含めた平均。タイマー割り込みは全体で 20.5 回/秒）。短い名前を選んでいるときは 0 回で、タイマー割り込みは全体で 3.3 回/秒 |
| パスバー | 旧版では、日本語を含む長いパスが右側の「10 items」に重なり、「ms」しか見えなかった。パスを文字数（1 文字 8 px と仮定）で切っていたが、全角文字は 16 px あるため。描いた幅で詰めるように直し、実機で「10 items」が見えることを確認した |

### run 19（2026-12-19）UI フォントを ProggyClean に変更

build fcdbd8a7ad602e44 を `czterm.py update` で slot A に試し起動し、確定した（前の版は slot B の cb81e5f3e99385ca）。
ELF は `build/hwlogs/run19/`。

| 項目 | 結果 |
|---|---|
| 表示 | ホーム、設定、ミュージック、ファイル、システム、USB を `czterm.py shot` で確認した。ProggyClean（7 px 幅、16 px の行）で表示され、日本語の混じった曲名とフォルダ名（12x13ja へのフォールバック）も並びが崩れない |
| 気づいた点 | システムの Battery のメーターは、99 %（充電中）で赤になる。メーターは 90 % 以上を警告色にするが、電池では多いほうが良い。フォントの変更とは関係なく、前からある |

### run 20（2026-12-19）ステータスバーに WiFi の dBm と電池の電圧を表示

build 1ce06ac47671191c を `czterm.py update` で slot B に試し起動し、確定した（前の版は slot A の fcdbd8a7ad602e44）。
ELF は `build/hwlogs/run20/`。`ui.status_rssi=1` と `ui.status_volts=1` に設定したままにしている。

| 項目 | 結果 |
|---|---|
| 表示 | 5 秒おきに 4 回、`czterm.py shot` でステータスバーを撮り、同じ時点の `wifi status` / `battery` と比べた。dBm は -57（3 本）、-51、-51、-53 で一致した。電圧は 4186 mV が「4.19V」と表示された（10 mV 単位に丸めている） |
| 起床回数 | 画面点灯中のホーム画面で、ステータスバーのポーリング（status_timer_cb）は表示なし・ありのどちらも 0.9 回/秒。RSSI はバー表示のために前から 5 秒おきに読んでおり、電圧も残量と同じ `cz_battery_get` で取れるので、起床は増えない。`set` の直後だけ settings スレッドが設定ファイルを保存するために 14 回起きた |

### run 21（2026-12-19）電池のメーターの色

build f17659e730d2f61a を `czterm.py update` で slot A に試し起動し、確定した（前の版は slot B の 1ce06ac47671191c）。
ELF は `build/hwlogs/run21/`。run 19 で見つけた「満充電でメーターが赤い」を直した版。

| 項目 | 結果 |
|---|---|
| メーター | 電池の行は、15 % 以下で警告色、充電中は ok 色（ステータスバーの電池と同じ）になるようにした。CPU、メモリ、ストレージは今までどおり 90 % 以上で警告色。実機は 100 %（USB、満充電、充電中ではない）で、システムの Battery のメーターがアクセント色、設定の Power & battery の Charge（選択行）が白になった。充電中の色は、満充電のため実機では確かめていない。10 % と 95 % は QEMU（`battery 10` / `battery 95`）で確かめた |

### run 22（2026-12-20）M0/M1: `start_x.elf` と VCHIQ 転送 layer を実機で接続

build 3f327d7a494f1209 を bridge の `update` で slot B に試し起動し、確定した（前の版は slot A の 36cf11ed377a176e）。ELF は `build/default/kernel8.elf`。
SD には `start_x.elf`（3706248 B）と `fixup_x.dat`（10205 B）を SHA-256 付きで再配置し、`config.txt` を `gpu_mem=64` + `start_x=1` に更新した（`/sd/config.txt.bak` は旧 gpu_mem=16 のまま保持）。

| 項目 | 結果 |
|---|---|
| 起動 | バナー後の `hwinfo` が `memory ARM 0x00000000-0x1c000000 (448 MiB), GPU 0x1c000000 (64 MiB)`。パニック・警告なし。DMA pool 0x1A000000 は GPU 領域より下に残り、スロットメモリは非キャッシュ DMA プールから確保（bus 0xda024000） |
| VCHIQ | dmesg: `VCHIQ_INIT answered (value 0x00000000)` → `transport up` → `peer CONNECT (version 8)`。`vchiq status` は `connected`（tx/rx 0x8、basic bit 2 の doorbell 1 回）。`vchiq peek` で master.initialised=1、firmware 自身の seed（queue_recycle 31、q[0..3]=2 3 4 5、debug[0]=11）を確認 |
| 前ラウンドの原因修正 | スロットゼロのレイアウトが firmware の ABI とずれていた（shared state 376→**372**、slot zero 1296→**1288**、DEBUG_MAX 12→**11**、max_slots/per_side 65/32→**128/64**、tools/cache/ref/vchiq の BSD-3 ヘッダ基準）。これで 0xffffffff 拒答が消えた |
| 割り込み嵐 | 保険で付けていた bank 1 line 2 が idle 中に stuck pending で毎秒 150〜200 回再ディスパッチされていた（AGENTS rule 9 違反）ので外し、BCM2835 basic block bit 2（irq.c の番号で 66）だけにした。削除後は vchiq 由来の起床 0 回/秒（idle 10 秒で doorbell カウンタ 0 のまま） |
| MMAL | `vchiq open MMAL` は OPEN（payload 12 B）を正しく送信できたが、firmware の応答は CLOSE（msgid 0x04000000）— この firmware 状態では MMAL を待ち受けるサービスが無い（fail_open）。M2 で調査。失敗後も idle は静かなまま |
| その他の観察 | USB コンソール接続中の idle sleep で dwc2（irq 9）が約 140 回/秒起きていた。VCHIQ とは無関係（同じ窓で vchiq 由来の起床は 0）。変更前の比較計測は取っていない（今回の diff は usb を触っていないため既存の挙動とみている） |

### run 23（2026-12-20）M2: 汎用 MMAL クライアントを実機で確かめた

build c0d83800a1158030 から順に update を繰り返し、最終的に ae193da248b5543e（slot A/B どちらでも起動、tryboot のフォールバックは発動せず）。ELF は `build/default/kernel8.elf`。MMAL サービスは小文字 fourcc `'mmal'`(0x6d6d616c)、version 15 / minimum 10 で開いた。

| 項目 | 結果 |
|---|---|
| サービス OPEN | dmesg `service 6d6d616c open (port -> 85/87, peer version 16)` → `mmal: service open: handle 1 peer version 16`。大文字 `'MMAL'`(0x4d4d414c) は `mmal svc` で測って -CZ_ENOENT（登録なし） |
| GET_VERSION | `mmal version` = `major=16 minor=1 minimum=10`。繰り返しも同じ |
| コンポーネント登録名 | BSD-3 の参照ヘッダどおりの `vc.ril.*` は全て status 4（-CZ_ENOSYS）。**素の名前**なら登録あり: video_decode(0x40, in1/out1/clock1, input es='H264', output I420 320x240), opaque_copy(in1/out1, OPQV 128B), null_sink(in1), clock(in0/out0/clock5), video_render(in1, I420 160x64 2x115200), scheduler(in1/out1/clock1), splitter(in1/out4), video_encode(in1/out1)。isp / resize / image_fx / camera 系は未登録（camera だけ -CZ_ENOMEM）。probe は isp が無いことを正直に出し、使える宛先（opaque_copy）に切り替える |
| Verb の応答 | PORT_INFO_GET / _SET、COMPONENT_ENABLE / DISABLE、PORT_ACTION(with-port) の ENABLE(1)・FLUSH(3)・SET_REQUIREMENTS(6) は status success。with-port の INVALID(0)/CONNECT(4) は EINVAL。DISCONNECT(5) は「接続なし」で success |
| GPU トンネル | **handle 版 PORT_ACTION を実 peer に向けても応答が一切ない**（decode→splitter, decode→render, opaque→null_sink, clock→clock, 自己接続, action番号 0〜6 全て; 3秒で -CZ_ETIMEDOUT。サービスとコンポーネントは無傷で、 destroy/close は成功）。peer handles がゼロの DISCONNECT だけが success を返す。よってこの firmware ビルドでは MMAL の GPU 内部トンネルは使えない。probe は `tunnel connect FAILED` と正直に出す（見せかけの "connected" は出さない） |
| 原因切り分けに使った診断 | `mmal try NAME`（名前の登録状況）、`mmal pair A B [ena/both/raw/post/dst/src/noset/reqs/rep]`（接続前の条件を振る）、`mmal act NAME DIR IDX enable|disable|set|get`、`mmal dbgact NAME DIR IDX ACT` / `mmal dbgtun A DIR IDX B DIR IDX ACT`（wire の枠と action 番号を直接振る）、`mmal svc HEX|default`（サービス名の切替）。すべて作成物は destruction、close まで実施 |
| 電源・idle | コマンド実行前後で idle の起床回数は同じ水準（timer IRQ 約 107/s、doorbell はメッセージ送信時だけ増加）。ブート時に開かず、使い方だけで開いて close する lazy のまま。AGENTS rule 9 に触れる変更なし |
| 反復性 | `mmal probe` を 2 回連続実行 → 同じ結果（video_decode ok, isp 未登録, tunnel FAILED, destroy/close ok）。実行後の `mmal status` は组件ゼロ、service closed |

### run 24（2026-12-20）M2 追い込み: バッファ送信とプロトコル版の仮説を実機で潰した

build af5fd16995c67cbb を update で slot B に試し、確定（フォールバックなし）。host test は 1008 チェック 0 失敗（UBSan きれい）、refactor gate は duplication 0%。QEMU では `mmal version` が protocol 行を出して exit 0。

| 項目 | 結果 |
|---|---|
| 仮説「あて先ポートにデータが来るまで接続ハンドラが待っている」 | `mmal post NAME DIR IDX LEN` と `mmal pair A B buf` で短いバッファ（payload をメッセージに載せる short-data）を両側に送った。`post out0 64: 0; post in0 64: 0` と受理されるのに、トンネル挙動は変わらなかった（形式が噛み合わない decode→opaque_copy はただちに -22、噛み合う組合せは無応答のまま）。つまりバッファ待ちではない |
| 仮説「別のプロトコル版なら応答する」 | `mmal req VER MIN` で 14/10 と 12/10 を要求しても、GET_VERSION はどの版でも `major=16 minor=1 minimum=10`、作成できる组件も同じで、tunnel 試行は -22 または無応答のままだった。古い版に隠れた機能は無い |
| 診断として残した API/コマンド | `cz_mmal_port_post_short()`（short-data の BUFFER_FROM_HOST）、`mmal post NAME DIR IDX [LEN]`、`mmal req VER MIN|default`（要求 version を変けて開き直し、何を答えるか出す）。いずれも作成物は destruction、サービスは close まで行う |
| probe の正直さ | video_decode ok / isp 未登録 / tunnel FAILED をそのまま出し、FAIL と exit 1 を保った（"connected" を見せかける出力は作っていない）。2 回連続で同じ結果、後片付けは destroy → close まで完了、`mmal status` は空 |
| idle | コマンド実行の前後で timer IRQ 約 107/s と水準変わらず。ブート時に開かず、使ったときだけ開いて閉める lazy のまま |
| 仮説「scheduler を噛ませる」 | この build は scheduler を登録している（`mmal try scheduler` で handle と port 1/1/1）。video_decode out → scheduler in は無応答（-110）、scheduler out → opaque_copy in は reqs/buf を先に送ってもただち -22。調停役を挟んでもトンネルは結ばれなかった |
| firmware 版の差し替え余地 | tools/cache/firmware/boot にあるのは bootcode.bin / fixup*.dat / start_x.elf（+start.elf, start_cd.elf）の 1 組だけで、MMAL を変えた別ビルドは手元に無い。gpu_mem は設計制約（ARM RAM が 0x1B000000 に届く必要）で 64 より上げられない |

### run 25（2026-12-20）M3: video_decode が実際にフレームを出した瞬間と、CSC の 3 段最適化

最後の実機 build は 64f7215a70b75543（slot B）。その前の Trial 連鎖で b4cb786e24d671ad → 09e3fda68849d247 → 895212e3da737a57 → 7ced844e280ba918 → e2708f66297ae394 を update で順に試し、すべてフォールバック なく 起動した。

| 項目 | 結果 |
|---|---|
| デコード成立 | `/sd/test_320x176.h264`（63185 B, NAL 63 = SPS1/PPS1/SEI1/IDR1/Pスライス59）で **frames=60**、coded/visible 320x176。初成功は b4cb786e（FORMAT_CHANGED を受けて OUTPUT に PORT_INFO_SET をもう一度push → enable → 全バッファ再queue、が効いた） |
| はまった点 | 当初は出力ポートが 0 バッファのままだった（create 時の I420 320x240 を zero 塗りつぶしで SET すると受理はされるが映像が出ない）。報告された es を保持し、buffer_num だけ上げる/Set 前に enable しない、の 2 つが必須 |
| EOS | length 0 のダミー bulk（8 B）はこの firmware でタイムアウトしていた（`W vchiq: bulk tx timeout on port 0 (8 bytes)`）。メッセージだけの送信に変えて解消 |
| CSC 実測（us/frame・同 one kernel を複数回 bench） | scalar 約 27610 → chroma LUT + ペア染色サンプル 約 19118（-30.8%）→ 2行で染色共有 約 13653（-28.6%）→ NEON 高速行を両経路に配線 約 4418（-67.7%）。全体 e2e は 60736 → 37553 us/frame、bench fps は約 9 → **約 26**（実行間のゆらぎ ±15% あり） |
| host test | `tests/host/video/run.sh` 481 チェック 0 失敗（ASan/pass、UBSan/pass の 2 本立て。この toolchain は -O1 で ASan+UBSan 同時リンクだと sanitizer runtime が DEADLYSIGNAL を連発するため分割、単独ではどちらも clean、同時でも -O0 なら通る）。vc suite も 1008 チェック 0 失敗のまま |
| formal / gates | `node .pi/bridge.mjs formal` PASS、refactor gate OK（duplication 0.89%、complexity/length 超過なし — `vc_bulk_transfer` と `cz_video_next` をヘルパー分割して解消）、perf gate は .pi/perf-log.json の 3 段がすべて ≥5% |
| idle / power | 今回のラウンドでは消費電流・起床回数を実測していない（タイマー追加なし、待ちは VCHIQ のドアベル上で寝ているだけ） |
| 未確認 | NEON 行の出力をスクリーンショットで scalar と画素単位比較していない（算術は scalar と同じ手順、host suite は scalar 系のみ）。`h264 play` の見た目もこの環境からは未確認。A2DP・USB ドライブ・待ち受け電流は引き続き未実施 |

### run 26（2026-12-20）M4: Tailscale クライアント（MicroLink ポート）を実機で起動

| 項目 | 実測 |
|---|---|
| ビルド | `bcbb3a70ccce20d4`（ping 修正後 `35bf8b15269b57a6`）、`node .pi/bridge.mjs build build/default` = `--strict` 警告 0・未解決シンボル 0、modules=49、kernel8.img 1802608 B |
| フラッシュ | `node .pi/bridge.mjs update build/default/kernel8.img` で A/B tryboot（自動ロールバックあり）。slot A → B へ更新後、新ビルドが応答して trial 確認済み |
| `tailscale status` | `state=disabled hostname=cardputer-zero derp_region=20 peers=0 addr=none authkey=<empty>` — auth key の値はどこにも出ない（`<set>`/`<empty>` のみ） |
| `vchiq status` 回帰なし | `platform hw / state connected / versions local 8 (min 3), peer 8 / services 0 open`。M3 の転送 layer と同じ状態のまま |
| `tailscale ping npc-one` | `no peer named npc-one`（tailnet 未接続なので正しく非ゼロ終了）。修正前のバグ: `argv[1]` を peer と誤読し「no peer named ping」と表示していた → `argv[2]` に修正して QEMU と実機で再確認 |
| idle / power | `power`: uptime 70 s, idle 69 s (98%), load 0.1%, wakeups timer IRQ 102.6/s（これは本作動前からの変換基板側の基底であり、Tailscale 由来の増分ではない）。`netstat` は `tcp 0 udp 0`・`net thread wakeups 0` — `tailscale.enabled=0` ではスレッドもソケットもタイマーも生成されない（QEMU でも `net thread wakeups 0` を確認） |
| host suite | `tests/host/tailscale/run.sh` 85 チェック 0 失敗（ASan pass / UBSan pass の 2 本立て）。vc 1008・video 481 チェックも 0 失敗のまま |
| 実機で見つかった上流バグ 2 つ | (1) refc `blake2s_update(ctx, NULL, 0)` が NULL を参照（Noise の鍵導出で必ず通る経路。ASan で検出、早期 return を追加）(2) Noise IK の `se` を `DH(initiator_static, responder_ephemeral)` と計算していて、どれにも再現不能（正しくは initiator 側は `DH(initiator_ephemeral_private, responder_static_public)`）。修正後は spec-order の応答側と鍵が一致（`client tx == responder out1`、`client rx == out2`、suite が hex を出力）。詳細は third_party/microlink/PATCHES.md |
| formal / gates | `node .pi/bridge.mjs formal` 6/6 PASS（Quint 3・CBMC 3）、refactor gate OK（duplication 0.00%、length/complexity 超過なし）、verify_metrics 100/100 |
| まだ未確認 | テールネットへの実際の登録（制御プレーンの HTTP/2 フレーミングと DERP は vendored だが未配線）。`wg0` netif のアタッチ、DERP リレー経由の中継、A2DP・USB ドライブ・待ち受け電流は引き続き未実施 |
