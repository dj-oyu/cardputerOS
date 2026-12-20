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

- [ ] シリアルにバナーが出て `platform: Cardputer Zero (hardware)`、RAM 約 496 MiB と表示される。
      何も出ない場合は SD の `start_cd.elf` / `fixup_cd.dat` / `kernel8.img` と `config.txt` の
      `kernel_address=0x80000` を確認。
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

### run 22（2026-12-19）有線 LAN（USB ホストモード、GL852G + SR9900A）

USB ホストモード（`drivers/usb/dwc2_host.c`、`drivers/usb/usbh/`）を入れ、USB スイッチを Host にして RJ45 の有線 LAN を使った。
`czterm.py update` で 13 回入れ替えた。最後は build 1757ebaaa47c2289（slot A、確定。もう一方の slot B は 3d12682d93093d81）。
ログと各版の ELF は `build/hwlogs/run22/`。詳しくは [modules/usb-host.md](modules/usb-host.md)。

| 項目 | 結果 |
|---|---|
| ID ピンは使えない | 最初の版（4ac3f672）は `GOTGCTL.ConIDSts` でスイッチを読んだ。Host で起動しても電源投入 30 ms 後は high（Slave）と読め、デバイスモードのまま 233 秒動いた（デバイスモードを強制している間は、Host でも ID は high のまま変化の割り込みも来ない）。次の版（95e70c79）は 150 ms まで low を待ったが、今度は **Slave** で 50 ms 後に low と読めてホストモードに入り、USB コンソールが出なかった（USB アプリの「Previous version」で戻した）。Slave では毎回「0 ms で high、50 ms 以降 low」だった |
| スイッチの読み方 | ハブを探すことにした。ホストモードを強制してポート電源を入れ、300 ms 以内に接続が来れば Host。GL852G は常に給電されていて数 ms で接続が見える。Slave の先の PC もホストなので何もつながらない。Slave では毎回正しく「no hub」と判断した |
| Slave → Host | コンソール使用中にスイッチを Host にすると、デバイス側に suspend が来る（ID は high のまま）。1 秒待ってもアイドルならハブを探す。ハブ `05e3:0610`（4 ポート、multi TT、high speed）、SR9900A `0fe6:9900`（構成 2 = CDC ECM、high speed）を認識し、`eth0` ができた |
| リンク通知 | SR9900A は割り込みエンドポイントを **毎回すぐ** 返す（NETWORK_CONNECTION と SPEED_CHANGE を交互に）。最初の 3.5 秒は PHY のネゴシエーション中で link down を繰り返す。初版の「同じ通知の繰り返し＝異常、3 回で監視をやめる」はこれを壊れと見て、リンクが上がったのに down のままだった（受信 418 フレーム、送信 0）。全通知を反映し、すぐ返る相手は 50 ms から倍々で 1 秒間隔まで落とすように直した。直した版では link up（100 Mbit/s）がスイッチを動かしてから 5.5 秒、DHCP が 7.8 秒、既定経路が `eth0` に切り替わった |
| 通信 | Mac から ping 10 回 0 % 損失、平均 1.2 ms。1472 バイト（1500 バイトのフレーム）20 回、4000 バイト（IP フラグメント）5 回もすべて返った。SSH サーバ（22 番）に TCP で接続できた |
| Host → Slave | ハブの割り込みエンドポイントに transaction error が 10 回出たあと、ルートポートの切断でホストモードを止め、既定経路は `wlan0` に戻り、1.1 秒でコンソールが戻った |
| ホーム画面 | 「Wired LAN  」+ アドレスが 6x8 フォントで幅を超え、肝心のアドレスが「..」で切れていた。ラベルを短くする（Wired LAN → Wired、長い SSID は「..」）ようにし、アドレスは切らないようにした。実機の WiFi 表示で長い SSID が縮み、アドレスが全部見えることを確かめた |
| 電源スイッチ | 最初の版で Host に切り替えた瞬間に GPIO6（電源スイッチの検出）が 0.5 秒以上 low になり、POWER FAIL で電源が落ちた。2 回目以降の切り替えでは起きていない。スライドスイッチに触れたときの操作か電源の瞬断かは分からない |
| 速度（受信） | 同じ LAN の Mac の HTTP サーバ（`python3 -m http.server`）から、本体の Terminal で `http` で 32 MiB を 2 回取った。**11.56 MB/s**（2.83 秒、94.7 Mbit/s）で、100BASE-TX の上限に届いた。比較の WiFi（-57 dBm）は 8 MB が 2.5〜2.7 MB/s、32 MB が 1.0〜1.5 MB/s |
| 速度（送受信） | 本体で `tcpecho 7777` を動かし、Mac から 32 MiB を送りながら読み返した。最初は **0.55 MiB/s**（片方向あたり）しか出ず、転送中の ping は 1.0 ms のままだった。原因は送信側の取りこぼし。net スレッドの `tx_drain` はドライバが断った frame を捨てるが、ECM ドライバは 8 個の送信バッファが埋まると待たずに `-EBUSY` を返していた（eth0 で 94,495 frame 中 505 個を捨てた）。TCP は 1 個失うたびに再送を待つ。空きを最大 50 ms 待つようにして **8.0 MiB/s**（両方向同時に 67 Mbit/s、約 14 倍）、捨てた frame は 140,574 個中 0 個、転送中の ping は平均 1.4 ms・損失 0 % になった |
| WiFi の送信 | 同じ echo が WiFi では 0.08 MiB/s だった。CYW43 の `nd_tx` も 8 枠の TX キューが埋まると捨てていた（238 個）ので、同じく最大 50 ms 待つようにした（捨てる数は 0 になったが echo は 0.11〜0.13 MiB/s）。`tcpecho` に片方向のモード（`source` = 本体が送るだけ、`discard` = 受けるだけ）を足して測ると、**送信 2.55〜2.62 MiB/s、受信 2.69 MiB/s** で、送信は遅くなかった。省電力（PM2）の on/off でも変わらない。遅いのは両方向に同時に流すときだけで、Mac は本体のデータを順序の乱れとして受け（172 KB）、lwIP は再送タイムアウト 1.0〜1.5 秒（RTT を 500 ms 刻みで測り、RTO が 3 刻みに留まる）まで待っていた。Mac の重複 ACK はデータを載せているので、lwIP は高速再送に数えない（RFC 5681 どおり、SACK もない）。14.9 秒のうち 13.8 秒がこの 10 回の待ちだった |
| WiFi ファームウェアのカウンタ | `wifi counters`（WLC_GET_PKTCNTS と `counters` iovar）を足した。最初は `counters` が 19 秒目にタイムアウトした。1928 バイトの GET 制御フレームにファームウェアが答えない（Infineon WHD も「大きいバッファを送るとファームウェアがエラーになる」として 1500 バイトで切っている）ので、GET のフレームは 1500 バイトで切り、CDC の長さは答え全体のままにした。答えは version 10（`wl_cnt_ver_ten_t`、848 バイト）。ホスト側で渡したフレームを数えて比べると、受信の数は完全に一致したが、送信は本体が送るだけなら 8212 = 8212、受けるだけ（純粋な ACK だけ）だと 3780 に対して 2434 しか送られず、両方向では 2831 に対して 2538 だった。どれも失敗の数（tx bad、`txfail`、`txnoack`、`txnobuf`）は 0。消えたバイト数は受けるだけで 1 個 62 B（ACK と同じ大きさ）、両方向で 1 個 90 B で、ACK のほかにデータを載せたフレームが 5〜8 個消えていた。`wifi iovar` を足して探すと `ack_ratio = 2`（TCP ACK を間引く機能）があり、0 にすると両方向の echo が **1.65〜1.71 MiB/s**（停止 0、消えるフレーム 0、Mac の順序の乱れ 0）になった。ドライバは WLC_UP のあと `ack_ratio` を 0 にする。再起動後、省電力 on で送信 2.43 MiB/s、受信 2.57 MiB/s、echo 1.70〜1.72 MiB/s（8 MiB × 3）。`rxnobuf`（受信バッファ不足で捨てた受信フレーム）は echo 8 MiB で約 500 回あるが、Mac の再送は 0 で、AP の 802.11 再送で埋まっている |
| 消費電力（`ack_ratio`） | USB を抜き、本体の Python で電池の電流（BQ27220）を 2 秒ごとに記録した（画面オフ、省電力 on、各段階 90 秒のうち中の約 70 秒）。Mac から決まった時刻表で流し、`ack_ratio` 0 と 2 を交互に 2 回ずつ測った。WiFi 接続中の待機は 141 mA（約 0.58 W）。受信のみ（2.6 MiB/s）は 0 が 184.4 / 185.2 mA、2 が 183.9 / 183.9 mA で、差の +0.9 mA はゲージのばらつきの範囲。両方向の echo は 0 が 229 mA（1.49 + 1.44 MiB/s）、2 が 156 mA（0.16 + 0.16 MiB/s）で、1 MiB あたりの電荷は 0 が 2 の約 1/6。ACK を間引かなくても電力は増えない。76 秒の echo では 1 秒ほどの落ち込みが数回あった（8 MiB の計測では 0 回）。計測用の `/sd/pwr.py` などは終わってから消した |
| USB コンソールの出力停止 | 上の計測の途中で 1 回、USB コンソールの出力だけが止まった。セッション 47 以降、コマンドは届いて実行される（`tcpecho stop` が効いた）が出力が 1 バイトも返らず、エラーのログもない。ケーブルの挿し直し（リセット）で直った。bulk IN の要求が完了しないまま残ったと考えている。ログは `build/hwlogs/run22/console-hang/`。再現していない |
| 消費電力（画面・WiFi） | 同じやり方（USB を抜き、本体の Python で 2 秒ごと、各段階 90 秒のうち後ろの約 74 秒、4.12〜4.15 V、CPU 600 MHz）で画面と WiFi を切り替えた。WiFi 接続中（省電力 on）は、画面オフ 140.2 mA、パネルだけオン（バックライト 0）146.1 mA、明るさ 20 %（減光と同じ）149.2 mA、60 %（既定、PWM 281/1000）160.6 mA、100 % 194.5 mA。WiFi オフでは、画面オフ 108.0 mA、画面 60 % 129.0 mA。WiFi の接続を保つのに約 32 mA（画面の状態によらない）、パネルに約 6 mA、バックライトは 100 % で約 48 mA。`wifi on` で接続し直したあとの 76 秒は 146.1 mA で、`wifi-io` が 3.6 回/秒起きていた（その前は 0.1 回/秒）。ゲージの 1300 mAh × 3.7 V（4.8 Wh）で割ると、画面オフ・WiFi オフ 10.8 時間、画面オフ・WiFi 接続中 8.3 時間、画面 60 %・WiFi 接続中 7.2 時間、画面 100 % 6.0 時間。計測用の `/sd/pwr2.py` などは終わってから消した。結果は `build/hwlogs/run22-pwr2/` |
| `usbh-role` の起床 | 上の計測の最初の `wakeups` は前回の計測からの約 3 時間（ほとんど USB 接続中）の窓で、`usbh-role` が 10596 回（0.9 回/秒）起きていた。その後の 90 秒の窓 8 回と、USB 接続中の 60 秒の窓では 0 回。ログにも役割の切り替えは抜き差しの 2 回しかなく、原因は分かっていない |

速度の計測には、Mac 側で一時的な HTTP サーバと echo のスクリプト（どちらも scratchpad）を使い、本体側の `/sd/t.sh` と結果のファイルは終わってから消した。

まだ確かめていないこと: 有線の片方向の速度（`tcpecho` の source/discard）、USB コンソールの出力が止まった原因、ホストモード中の消費電流、USB-A につないだ他の ECM アダプタ、USB コンソールが off のときの Slave → Host（電源を切っているので気づかない。`usbhost check` が要る）、Slave で PC がスリープしたとき（再列挙が 1 回起きるはず）。

### run 23（2026-12-20）TCP の損失回復、USB コンソールの開き直し、ホストモードの消費電流

run 22 で確かめられなかった点を直し、測った。`czterm.py update` で 2 回入れ替えた。
* d5bfb533268c3e45：SACK と NewReno。
* fdc23236fb45e4b0：上に加えて USB コンソールの開き直しと `wakeups` の `last`。slot A に入れて確定した。

ログと ELF は `build/hwlogs/run23/`。

| 項目 | 結果 |
|---|---|
| WiFi の echo の 1 秒の途切れ | 原因は、本体から Mac へのフレームが 802.11 の再送を使い切って失われること（1 回途切れた 90 秒の実行で、`wifi counters` の tx bad が 22 万個中 1 個）。Mac の重複 ACK はデータ付きなので、lwIP は fast retransmit せず、再送タイマー（1.0〜1.5 秒）を待っていた。lwIP に手を入れた（`third_party/lwip/PATCHES.md` の 2〜4）。SACK を有効にし、確認番号より上の新しいブロックを SACK した ACK を、データ付きでも重複 ACK と数える（RFC 6675）。部分 ACK では次の穴をすぐ再送する（NewReno、RFC 6582）。`netstat -s` に再送の数を出した |
| A/B（同じ電波、90 秒の echo を 3 回ずつ） | 1757ebaa（run 22 の版）は片方向 0.63 / 1.01 / 1.23 MiB/s、1 回の実行に 10 回以上途切れた。SACK だけの版は 1.63 / 1.55 / 1.48 MiB/s、1〜4 回。SACK + NewReno（d5bfb533）は 1.72 / 1.67 / 1.65 MiB/s、270 秒で 1 回（1.17 秒）、fast retransmit 41 回、タイムアウト 3 回。この日は電波が悪く、Mac 側も 1 回の実行で最大 34 回再送していた |
| 失敗した版 | 最初の版は SACK 付きの ACK をすべて重複 ACK と数えた。回復中に輻輳ウィンドウが膨らんで損失が増え、fast retransmit 112 回、0.93 MiB/s。まだ SACK されていないデータを含むブロックがあるときだけ数えるように直した |
| USB コンソールの開き直し | run 22 の出力停止の対策。DTR on で、前のセッションが読み残した出力を捨て、その IN 要求を取り消す。出力を読まずに閉じて開き直すのを 3 回繰り返し、新しいセッションが正常に動くことを確かめた。Mac は閉じる前に全部読んでしまうため、捨てる経路そのものは実機では起きなかった（ホストのテストで確かめた）。停止は再現していない |
| `wakeups` の `last` | タイマーで起こされたスレッドごとに、最後に眠っていた場所を出す。実機では timer_thread / net_thread_fn / cz_ui_get_event / sdio_cardirq_wait と出た。run 22 の `usbh-role` の起床は、コードからは説明がつかなかった。次に起きたら場所が分かる。今回は Slave でも Host でも 0 回 |
| 消費電流（Slave、USB を抜いて） | 画面オフ、2 秒ごと、各段階 90 秒、4.12〜4.16 V。起動直後の WiFi 接続中は 140.2 mA（run 22 と同じ）。`wifi off` → `wifi on` のあとは 145.2 mA（0〜90 秒）と 145.9 mA（120〜210 秒）で、一時的ではない。CPU の起床（2.1 回/秒）も、ファームウェアの省電力の iovar とビーコンの受信数（9.76 個/秒）も、起動直後と同じだった。原因は分かっていない。CPU ポリシー `performance` は 154.8 mA。MP3 再生 188.3 mA、WAV 再生 189.6 mA（スピーカー、音量 75 %）。再生には約 43 mA かかり、画面オフでの再生は 6.2 時間 |
| WiFi の入れ直し直後の接続 | `wifi off` のあと数秒で `wifi on` すると、最初の接続が「authentication failed」（-201）になり、5 秒後の再試行で成功した（3 回中 2 回）。ファームウェアは切断を確認している（`DISASSOC` status 0）が、AP が 802.11 の認証に答えない（`AUTH` status 2）。90 秒空けたときは 1 回目で接続した |
| コンソール off で Slave → Host | 本体のスクリプトで `usb console off` にしてからスイッチを Host にした。15 秒後もホストモードは off（ドキュメントどおり気づかない）。`usbhost check` でハブを見つけ、8 秒後に `eth0` がリンクとアドレスを得た |
| ホストモードの消費電流 | 有線 LAN がつながって待機中は 282.8 mA（WiFi オフで 245.7 mA）。Slave より約 137 mA 多く、ほとんどがハブ（GL852G）と SR9900A。電池では約 4.2 時間。待機中の起床は、タイマー 5.3 回/秒と USB 割り込み 5.5 回/秒 |
| 有線の片方向の速度 | Mac から 55 秒ずつ流した。本体の受信（`tcpecho 7778 discard`）は 11.32 MiB/s（94.9 Mbit/s）、送信（`tcpecho 7777 source`）は 10.61 MiB/s（89.0 Mbit/s）。どちらも 20 ms を超える途切れ 0 回、Mac の再送 0。電流は 306〜314 mA。USB 割り込みは受信で 11,100 回/秒、送信で 14,600 回/秒 |
| Python の入力待ち | `input()` で待っている間（画面オン、25 分）、`python` スレッドが 8.1 回/秒起きていた。`mp_hal_stdin_rx_chr` が 200 ms ごとに入力を見に行くため。REPL のプロンプトでも同じはずで、まだ直していない |

本体側のスクリプト（`/sd/pwr3.py` など）は、終わってから消した。電源設定、CPU ポリシー、リピート、`usb.console` は元に戻ったことを確かめた。

まだ確かめていないこと: `wifi on` のあとの +6 mA の原因（チップを入れ直したことか、最初の接続の失敗か）、USB コンソールの出力が止まった原因（対策は入れた）、USB-A につないだ他の ECM アダプタ、Slave で PC がスリープしたとき、電源オフ中の電流。

### run 24（2026-12-20）Python の入力待ち、WiFi の入れ直し

run 23 で見つかった問題を直した。`czterm.py update` で e2c8439813d5d8b7 を入れた。ログと ELF は `build/hwlogs/run24/`。

| 項目 | 結果 |
|---|---|
| Python の入力待ち | REPL のプロンプト、`input()`、`sys.stdin` は、入力が来るか端末が閉じるまで眠るようにした（200 ms ごとの確認をやめた）。`time.sleep` も端末の入力を待ちながら眠る。Python アプリの REPL で待っている間、`python` スレッドの起床は 20 秒と 30 秒の窓でどちらも 0 回だった（run 23 の `input()` では 8.1 回/秒）。画面スリープ中の窓では、タイマー割り込みは全体で 0.8 回/秒 |
| WiFi の入れ直し直後の接続 | 最初の接続の失敗は、4 回とも起きた（切ってから入れるまで 0.4 秒、10 秒、40 秒、0.4 秒）。どれも AP が 802.11 の認証に答えない（`AUTH` status 2）。この日の前の試験では、15 秒空けると失敗し、30 秒空けると成功した。何秒空ければよいかは決まっていない。WPA2 の認証の段階はオープン認証でパスワードを使わないので、「the access point did not answer」（-113）と出すようにした（WPA3 の SAE はパスワードを使うので、-201 のまま）。この失敗のときだけ、マネージャーは 1 回だけ 1 秒後に再試行する。4 回とも再試行で接続し、`wifi on` から接続までは 7.6 秒（run 23 は 11.7 秒） |
| `wifi on` のあとの電流 | USB を抜き、画面オフで、2 秒ごとに測った。入れ直しを 2 回したあとの状態は 140.2 mA。40 秒空けて入れ直したあとと、すぐ入れ直したあとも、どちらも 15〜30 秒で 140.0〜140.9 mA に戻った。接続と DHCP の最初の 15 秒の平均は 147 mA。run 23 の +6 mA（5 分続いた）は再現せず、原因は分からないまま。40 秒の段階の途中で一度キーが押されて画面が 60 秒点いたので、その区間は除いた |

本体側のファイル（`/sd/pwr4.py` など）は消した。電源設定、`wifi.debug`、`usb.console` は元のまま。

まだ確かめていないこと: run 23 の +6 mA の原因、AP が認証に答えない理由（AP 側の挙動か）、USB-A につないだ他の ECM アダプタ、Slave で PC がスリープしたとき、電源オフ中の電流。
