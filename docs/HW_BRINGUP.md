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

### D3 頂点と照明の並列化（2026-12-27、aafba8361c1bc54e、587a88b9270cf362）

蒸気獅子を30 fps設定で同じ5秒間ずつ2回再生。各150枚のうち初期10枚と30枚ごとの画素照合を除く各135枚を集計。CPUで投影済みの頂点を8区間に分けてV3DのNV形式で直接投入し、RGB565の合成を12区間に分割した。次に光源の計算と発光画像、グローを3ワーカーに分けた。ドライバとメッシュは変更していない。

| ビルドと順番 | 頂点準備まで | 顔全体 | グロー | 合成 | 全体 | 全体P95 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| aafba836 前半、GL・直列合成 | 2.646 | 5.545 | 1.191 | 2.495 | 11.359 | 11.427 |
| aafba836 後半、NV・並列合成 | 1.015 | 3.199 | 1.190 | 0.636 | 7.160 | 7.200 |
| 587a88b9 前半、NV・並列合成・並列照明 | 1.028 | 3.207 | 0.658 | 0.636 | 5.789 | 5.842 |
| 587a88b9 後半、GL・直列合成・並列照明 | 2.639 | 5.534 | 0.658 | 2.498 | 9.983 | 10.052 |

単位はms、P95以外は中央値。頂点準備は顔全体に含む。後者の初回は135.035 ms。計測後の通常速度でCanvasの120枚は約4秒、paintは約0.98秒。モジュールのfpsとは別に実際の消費電力やLCDの更新周期は未測定。

両ビルドとも比較した5枚のうち4枚はRGB565が一致し、1枚は32,832画素中103画素が異なった。R/Bが3階調、Gが6階調を超える差は1画素。原因未確定。単体で幅と入力を変えたグロー500件は一致した。実機で5面と切り替えを確認。計測CSVは `build/d3/board/{abopt,abfinal}/gpu.csv`、画面は `build/d3/board/masks/`。通常版335ae5c4164dfe4aはQEMUで全5面を確認した。

### D3 蒸気獅子（2026-12-27、試験用 73d40589469a9544）

実機の zclaw で専用の D3hw.js から focus を指定。30 fps 設定で実時間を使い、V3D 2 rev 1（12 QPU）の起動と gpu=1、valid=1、lit=1 を確認。噴射後も天井側に蒸気が残り、ワイヤに近い領域に橙色が乗った。画面とログは `build/d3/board/third`、`live`、`restoretools`、フレーム別の値は `build/d3/board/v3d.csv`。

初回は139.146 ms。11〜170枚目の描画時間は中央値11.294 ms、P95 11.494 ms、最大11.898 ms。各区間の中央値は顔5.504 ms、流体0.176 ms、室内0.562 ms、ぼかし1.190 ms、合成前の待ち0 µs、合成2.413 ms。流体・室内はドライバ呼び出しを含み、CPU作業と並行する。Canvasの120枚は約4秒。LCDの物理更新周期は未計測。

初回は既存の /sd/oxide/probe.bin と試験カーネルの照合が失敗。古い sdroot の同名ファイルでも失敗した。ビルド先の gen/lib_tamago/probe.bin の SHA-256 が試験カーネルの埋め込み値と一致することを確認して転送すると起動。比較した3本とも go1.27.5。元の probe.bin を戻して Oxide の起動を確認し、B 895a6a0e7f909723 にロールバック。A 6952920d5b415cfd も退避した8,957,520バイトと全数照合した。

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

速度の計測には、Mac 側で一時的な HTTP サーバと echo のスクリプト（どちらも scratchpad）を使い、本体側の `/sd/t.sh` と結果のファイルは終わってから消した。

まだ確かめていないこと: 有線の片方向の速度（`tcpecho` の source/discard）、USB コンソールの出力が止まった原因、ホストモード中の消費電流、USB-A につないだ他の ECM アダプタ、USB コンソールが off のときの Slave → Host（電源を切っているので気づかない。`usbhost check` が要る）、Slave で PC がスリープしたとき（再列挙が 1 回起きるはず）。

### run 23（2026-12-20）V3D ハードウェア 3D + TinyGL（VideoCore IV の QPU で描画）

`drivers/vc/v3d.c`（TBDR の 2 パス: BCL でビニング、RCL でレンダリング）、`drivers/vc/v3d_shaders.h`
（QPU フラグメントシェーダ）、`gui/tinygl/`（OpenGL 1.x もどきのフロントエンド。行列・ライト・
頂点は CPU、ラスタは 100 % GPU）を入れ、実機で `v3d info|tri|gltest|dump` を動かした。
最終ビルド 229c498ccf4d1bfa（slot、確定）。途中の版とレジスタログは端末側の出力そのものとして残す。

| 項目 | 結果 |
|---|---|
| 認識 | `IDENT0=0x02443356`（version 2）、`IDENT1=0xc1102431`（slice 3 × QPU 4 = 12、TMU 2、rev 1、VPM 12 KB）。QPU 電源 ON・L2C クリア・スライスケッシュ flush 後にビニングへ渡す手順は Linux の vc4_gem.c と同じ形 |
| ビニング | `vc4_packet.xml` のビットオフセットに沿った控制リストでタイルアロケーションメモリが埋まり、BFC が即座に進む（=リスト解釈は正しい） |
| レンダリング停止 | `WAIT_ON_SEMAPHORE` を入れた RCL はその直後で止まった（CT1CA 固定、CT1CS=0x30 RUN|SUBS、RFC のまま、ERRSTAT=0x1000）。ビニング完了と INCREMENT_SEMAPHORE のあとでも同じ。パケットを外すと同じ RCL で完走 → **このチップでは半端なセマフォ待ちは無視**し、submit_frame がソフトウェア側でビニング完了を待ってからレンダラを起こす既定に変更（実験用に `v3d tri sem` で再び有効化可） |
| シェーダレコード | NV レコードのフラグは bit 0（単一スレッド FS）+ bit 3（shaded clip coords）が必要だった（実測で完走）。`v3d tri fl=<hex>` で上書きできる。Mesa の VC4「Shader Record」布局 + 8 バイトの Attribute Record を使った GL 版（`rec2`）は VS/CS コードなしではビニングが止まる（ERRSTAT に bit 9 が追加）ので NV 経路が正 |
| タイル store | MS 解決 store（code 24、最終タイル 25）でも一般 store（code 28）でも完走。ドキュメントにあった `0x1D` は Store ではなく Load（正しくは 0x1C）だったので修正済み |
| クリップ状態 | Mesa の vc4_emit.c と同じ Clip Window / Viewport Offset / Clipper XY scaling / Clipper Z scale-offset / Z min-max を BCL に追加（停止自体はセマフォが原因で、これらは無関係だった） |
| 描画結果 | `v3d tri: ok=1 px=6142 us=4010 bfc=1 rfc=1 err=0x1000`、`v3d gltest: ok=1 tris=12 px=16128 us=4011`（RGB565 出力に GPU が像素を書いた计数）。`v3d dump` は BCL/RCL の実バイト列とバス範囲、タイルメモリの地図を出す |
| ERRSTAT | 0x00001000（hermanvg のマップでは bit 12=VCDI）は成功フレームでも立ったまま。手元の参照に意味の記載がなく、失敗とは扱わず each frame で表示するだけにした |
| テスト | host suite 178 チェック（ASan/UBSan + TSan）PASS、CBMC 7/7 PASS、QEMU ブート + `v3d info` PASS、strict ビルド PASS。`verify_metrics` 100/100 |
| まだ確かめていないこと | 画面に実際に描かれた色を目で見ての確認（screenshot は取ったがピクセル计数のみ）。待ち受け電流、A2DP、USB ドライブ。ERRSTAT bit 12 の意味。複数フレーム連続での TSDA / タイルアロケーションの再利用（1 枚ずつ描いて完走しただけ） |

### run 27（2026-12-21）マルチタスク第1段階（優先度継承 + `cz_proc` + バックグラウンドジョブ）と V3D ベンチ

V3D ブランチ（726170b）を早送りで取り込んだ上に第1段階を載せ、USB コンソール（Windows、`tools/czterm.py`
に pyserial の経路を追加）から入れ替えて測った。比較のため取り込み直後の HEAD（変更なし、build cb842a4765c9a404）
も同じ手順で入れて測った。最後に元のビルド（a5ee33f9a0a0d843、slot B）へ戻してコミット済みにした。

| 項目 | 内容 |
|---|---|
| ビルド | 変更前 cb842a4765c9a404、第1段階 38902932e2e18cfd → 65dcb5b3bbeaa88a（VM フックで譲る）→ **7bebf6bcc1deb1a1**（プロセス内スレッドの優先度を生成元で頭打ち） |
| ジョブ | `sleep 30 &` / `top -b -n 3 -d 0.5 &` / `jobs` / `kill %1`（killed(130)）/ `logs %2` / `wait %3`（0）/ `false & wait`（1）/ `ps -p` すべて期待どおり。kill 後にプロセスのスレッドは残らない |
| ベンチ（`v3dbench run`、fps） | 変更前 244.4 / 230.0 / 195.2 / 152.9 / 246.3（3 回とも ±0.1）。第1段階・ジョブなしも同値、`sleep 1000 &` 常駐でも同値 |
| 発見した問題 | `python -c "while True: pass" &` を LOW ジョブで回すと全シーン約 11 fps に落ちた。`python` がインタプリタのスレッドを `CZ_PRIO_NORMAL` 固定で作るため、LOW のジョブの中に NORMAL のスレッドができ、ベンチの `cz_yield` ごとに 5 ms 渡していた |
| 修正 | プロセスに属するスレッドが作るスレッドの優先度を生成元の base priority で頭打ちにした（self test 追加）。MicroPython の VM フックは `cz_should_yield()`（上位の優先度が ready か）を見て即座に譲る（これだけでは 13 fps、効いたのは頭打ち）|
| 修正後 | 同じ忙しいジョブを回したままで 246.1 / 237.1 / 213.6 / 180.8 / 247.3 fps。ジョブなしより速いのは CPU が WFI に入らず V3D 待ちの 1 ms スリープが早く明けるため（V3D 完了を割り込みで待つようにすれば差は消えるはず） |
| 待機 | `power` の timer wakeups はジョブなし・待ちジョブありとも毎秒約 2 回（ホスト側の手測り） |
| テスト | strict ビルド、self test PASS（0 failures）、QEMU `-k proc` 4/4・`-k shell` 4/4・`-k ui` 6/6、`-k boot` は update_no_tryboot_fw のみ FAIL（変更前の HEAD でも同じ）、V3D host suite 183/0 |
| まだ確かめていないこと | ソケットで待っているジョブの kill、SSH 切断後もジョブが残ること（QEMU でのみ確認）、待ち受け電流 |

### run 28（2026-12-21）V3D の完了を割り込みに、レイトレースが絵を出さない不具合の修正、実機検証の一括化

| 項目 | 内容 |
|---|---|
| ビルド | 2f8f4a263ea34bb4（割り込み）→ bc387cbba2b81f00（検証ツール）→ **081fca2b8ea74f9d**（深度比較の修正） |
| 4.0 ms の正体 | `v3d_wait_pass` は 1 ms スリープ → 7 回 yield → 1 ms スリープのあとで初めて完了を見ていた。1 パス最低 2 ms、2 パスで全シーンの GPU 時間が 4.0 ms に張り付いていた |
| 割り込み化 | GPU IRQ 10 で V3D の割り込みが ARM に届くことを確認（`INTENA` FLDONE/FRDONE、3 フレームで 6 回）。`v3d tri` 4010 us → 122 us（bin 4 us、render 93 us） |
| 割り込みの副作用 | 割り込みを有効にすると `v3dbench run` 1 回でファームウェアのメールボックスが -110（タイムアウト）になり、再起動まで tryboot が使えなくなった。`v3d irq off`（ポーリング）ならベンチ 3 回の後も正常。同じ割り込み線が VideoCore 側にも届くためと考えている。既定をポーリングに戻し、割り込みは `v3d irq on` で試すときだけにした |
| ポーリングの改良 | 前回の同種のパスの 7/8 を 1 回で眠り、その後は経過時間の 1/32（10〜500 us）ごとに確認。最初の確認で終わっていたら寝過ごしとみなして予測を捨てる |
| ベンチ（fps、最終） | Lit Cube 244 → 5476、3x3 Grid 230 → 2274、Torus 195 → 811、Stress Torus 152.9 → 371、QPU Raytrace 246 → 497（GPU 1.9 ms、25.1 MPix/s。割り込みなら 506）。2 周目以降の Lit Cube はレイトレース直後の 1 フレームを寝過ごして 4249 |
| レイトレースが空 | 画面全体がクリア色 1 色だった。起動後の 1 フレーム目だけは真っ黒で書け、2 フレーム目から何も書かれない。`v3d rtstop` で段ごと・命令ごとに打ち切って調べ、命令ではなく状態の問題と分かった。原因は `depth_test=false` で Configuration Bits の深度比較関数が 0（NEVER）だったこと。シェーダの TLB Z 書き込みで全フラグメントの色が捨てられていた。Mesa の vc4 と同じく ALWAYS（7）にして、球 2 個・影・鏡面反射・市松模様の床が描けた（スクリーンショットで確認） |
| 検証の一括化 | `tools/czterm.py batch` と実機側の `send`（base64 + SHA-256）を追加。`tests/device/v3d.czb` でインストール込み約 50 秒、確認だけなら 8 コマンド約 10 秒。スクリーンショット 1 枚 約 1 秒（hexdump の約 1/3 の転送量） |
| 検証 | `tests/device/v3d.czb`（ベンチ 3 回の後のメールボックス確認を含む）PASS 10/10、8.8 秒。`czterm.py update` は tryboot が使えない状態を見ると先に再起動する |
| テスト | strict ビルド、V3D host suite 183/0 |

### run 29（2026-12-21）重いレイトレース（ガラス・水面の屈折・フォグ・水流と気流）

| 項目 | 内容 |
|---|---|
| ビルド | 025f3b14ced4ff22（ガラス・水・フォグ）→ **e506ceb072341df7**（風で流れるフォグ、水流で動く波紋） |
| 中身 | `CZ_V3D_FS_RAYTRACE_HEAVY`：ループと分岐のある QPU プログラム。球の表を uniform のアドレスを書き換えて何度も読み直す。ガラス（スネル、Schlick のフレネル、全反射、色付き）、波打つ水面（屈折率 1.33、深さで色ごとに吸収）、レイの区間ごとのフォグのレイマーチ（各ステップで全球に光を判定して光芒） |
| 実機 | 6 球・2 spp・6 バウンス・フォグ 8 ステップで 56.1 ms/フレーム（17.6 fps）。動き（風・水流）を入れて 62 ms（16.0 fps）。ホストの QPU モデルの命令数からの見積もり 56.7 ms とほぼ一致 |
| 絵 | スクリーンショットで、ガラス球の倒立した屈折像、水越しに揺れる床、水中で色の抜ける球、空のフォグの濃淡と光芒、角度 0→60 で漂うガラス球を確認。地平線付近は波紋がエイリアスする |
| 検証 | 3 フレームの撮影 + `v3dbench run` + メールボックス確認、PASS 5/5（8.2 秒） |
| 待ち時間の予測 | 重いシーン（62 ms）の直後の軽いシーンが、その予測で 1 フレーム目に 54 ms 寝過ごしていた（2 周目の Lit Cube 499 fps、scene 5 の 1 フレーム 54.8 ms）。予測をフラグメントシェーダごとに分けて、Lit Cube は 2 周目以降も 5483 fps、scene 5 は 1.97 ms。build **0fefa7f551db4292**、`tests/device/v3d.czb` PASS 11/11（15.7 秒） |
| 重い RT の高速化 | Fable の分析（光テストが実行命令の 56%）から、ドライバが太陽座標系の影テーブルを導出し、球ループを球数で展開、フォグ密度を前進差分に。62 → 36.7 ms（build 23373f84c2a5dd97）。汎用の QPU スケジューラ（`v3d_qpu_sched.h`、2 パイプ同時発行と待ち NOP の除去）で 33.0 ms、30.3 fps（build 7cb1d78e0c4299f8）。モデル予測より 17% 遅い（展開でプログラムが大きくなってから。原因未確認） |
| 水流 | 速い水流（流れに沿ったうねりと筋）、水面を貫く岩 2 個、水面を貫く球ごとの後流（渦と泡、ドライバが自動導出）。8 球・後流 5 本で 46 ms、水に当たったレーンが無いバッチは水面計算を飛ばして 40.1 ms、24.8 fps（build 6161b2c1bd819f17）。岩の下流に白い泡の筋が流れるのを撮影で確認 |
| モデルとの差 | V3D の性能カウンタ（`v3d perf`）で原因を確認。scene 6（1581 語）はフラグメント 119.7M サイクルのうち有効命令 89.9M（75%）、命令キャッシュミス 627K（≈ L2 ヒット 627K、1 ミス約 46 サイクル）。TMU・varying・uniform キャッシュの待ちはほぼ 0。scene 5 は 98% が有効命令。バウンスごとに 1 回走るループ（球との交差、後流）を巻いたままにして 1001 語、ミス 347K、40.4 → 37.3 ms（26.8 fps、build e787ae7bb5ebdbba）。まだ 17% がミス：バウンス本体（約 850 語）がキャッシュより大きい |
| 起動直後の無応答 | 再起動直後の `tests/device/v3d.czb` で、スクリーンショットの転送中にコンソールが止まり、電源ボタンでしか戻らなかった（再起動直後は 2/2、時間が経ってからは 0/3）。V3D ではなかった。(1) SD カードと WiFi の SDIO が DMA チャネルと制御ブロックを鍵なしで共有していて、起動直後の WiFi 再試行（カードの `/sd/firmware/` にファームウェアがあるのに、ドライバは `/sd/firmware/brcm` を探して失敗し再試行する）がカード読み出しと衝突していた → `sd_dma_xfer` に mutex。(2) 起動約 10 秒で `initial_turbo` が終わり（ARM 実測 1000 → 600 MHz、SDRAM 450 → 400 MHz）、そのとき飛んでいた USB IN 転送が完了しなくなる（ログ: in flight 1, queued 16384）→ 止まった IN 要求を 1 回取り消して送り直す。コンソールは戻るようになった（build ebebe922710bccea、再起動直後 1/3 PASS、残り 2 回もコンソールは生きていて、その瞬間のスクリーンショットだけが欠ける）。起動直後のシーンが速いのも turbo（scene 6 は 31 ms、定常は 37 ms）。V3D 性能カウンタ: `v3d perf` |
| initial_turbo=0 | `config/config.txt` とカードの `/sd/config.txt` を `initial_turbo=0` に（行を消すと新しいファームウェアは 60 秒にする）。起動 1 秒で ARM 実測 600 MHz。再起動直後の `tests/device/v3d.czb` が 3/3 PASS（14.1〜15.0 秒）、`tx stalled` なし。scene 6 は起動直後から 37.2 ms |
| WiFi ファームウェアの場所 | カードではファームウェアが `/sd/firmware/` 直下にあり、`wifi.fw_dir` 未設定のドライバは `/sd/firmware/brcm` だけを探して毎回失敗していた（起動後 16/37/77 秒…に再試行）。BT のパッチと同じく `/sd/firmware/brcm` → `/sd/firmware` の順に探すようにした（`wifi.fw_dir` を設定したときはそこだけ）。build 1d34674c803d400a: 起動 1.1 秒で `up in 970 ms`、4.4 秒で接続 |
| 重い RT の詰め | scene 6: 37.3 → 34.9 ms（16 画素のバッチに不透明・ガラス/水の面がないときはその処理を飛ばす。命令キャッシュのミス 343K → 318K）→ 30.8 ms・32 fps（影の判定を展開して乗算パイプへ、一時レジスタをアキュムレータに、係数を 1 球遅れで読む、単純コピーを空いているパイプへ: フォグ 1 歩 119 → 99 命令、プログラム 1030 → 949 語、ミス 272K、有効命令 85%）。`QPU_OP_MUL_V8MIN` の値が誤っていた（7 は V8SUBS、正しくは 4）。build f7638ff73cf3acd3、`tests/device/v3d.czb` PASS、画面も確認 |
| 三角形の負荷試験 | `v3dbench stress`（TinyGL の粒子）。頂点の上限 3072 → 65535。約 16K 三角形でビナーがメモリ切れのまま止まり、再起動まで V3D が使えなくなっていた → オーバーフロープール（BPOA/BPOS、1 MiB ずつ最大 4）と、止まったパスの後の V3D 再起動。21845 三角形: CPU 65 ms、ビニング 2.0 ms、描画 2.3 ms（CPU 律速、約 3 us/三角形）。大きな三角形 21845 個は描画 112 ms。重いフレームの直後の軽いフレームが 98 ms 待っていた → 頂点数で待ち時間を縮める（0.45 ms）。build 7fda4dc9901750cd |
| 命令キャッシュ | 重い RT のミスは実行命令あたりほぼ一定（約 290 命令に 1 回）。面の影判定をループに戻す（-23 語）: 変化なし。プログラム全体を 0〜448 語ずらす（`v3d rthpad`）: ±5% でばらつくだけ、時間とも相関なし。キャッシュに丸ごと入るコード（軽い RT 435 語: ミス 165 回）でないと減らない |
| 頂点処理を QPU へ | TinyGL を GL シェーダーモードに（座標シェーダー＋頂点シェーダー、VPM 入出力、ニア面はビナーがクリップ）。初回から実機で描画が一致（立方体・トーラスの画面を CPU 経路と比較）。21845 三角形: glVertex 834 → 121 ns、CPU 66.3 → 19.6 ms（残りの約 12 ms はベンチの粒子生成）、GPU 4.4 → 6.4 ms（描画中に頂点シェーダーがタイルごとに走る）、14 → 38 fps。`tests/device/v3d.czb` PASS。build 8418943a3a0f19ee |
| CPU なしのフレーム（DMA） | DMA の制御ブロックの輪（64 個＋7 個）が V3D の起動（BFC/RFC で完了待ち）、次の姿勢のユニフォームの差し替え、バイト入れ替え（2D DMA）、LCD への RAMWR と画素送出（SPI DONE 待ち）を CPU なしで繰り返す。待ちは状態バイトで次のブロックの読み出し元を書き換える分岐（RP2040 の DMA machine と同じ考え方）、再試行は PWM の FIFO（DREQ 5、20 kHz）で間隔を空ける。回る立方体が 27.8 fps、CPU アイドル 99.9%、IRQ・タイマー割り込みは何もしないとき（dry）と同じ。入れ替えたバイトは全数一致。内訳: バイト入れ替え 15 ms、SPI 約 14 ms、V3D 約 1 ms。途中で分かったこと: 2D DMA の YLENGTH n は n+1 行を転送する（最初の版はこれでバッファを 1 バイト越えてヒープを壊し、実機がハング）。PWM のレジスタは間を空けないと書けない。パネル上の表示は目視未確認（取り出したフレームは正しい）。build f4000509091c6d62 |
| 入れ替えと SPI の重ね合わせ | バイト入れ替えを別チャネルに出し（輪のブロックがそのチャネルの CONBLK_AD と CS を書いて起動）、8 分割して部分ごとに進み具合のバイトを書く。輪は進み具合を見て、入れ替えの済んだ部分から SPI に送る。27.8 → 43.8 fps、CPU アイドル 99.9%、入れ替えたバイトは全数一致。単独なら入れ替え 15 ms + SPI 14 ms だが、重ねると約 23 ms（SPI とバスを分け合うと入れ替えが遅くなる）。空いているフルチャネルは 1 本だけで、入れ替えの 2 チャネル分割は使えなかった。パネルの色: 一度、白黒反転して見えたことがあったが、再起動後は目視で正常で再現していない（`v3d dmaloop bars` で `lcd test` と同じ色帯を送って比べられる）。build 931a295d61f6f8e1 |
| レイトレースの川面とフォグ | シーン 6: 空気中のフォグ 0.07 → 0.16（もやと光が見える）。水面は流れに沿って伸びた筋と、流れより速い斜めの短い波 2 つを足して規則的な模様を崩し、水は濁った緑（水中フォグ 3.2）にして床を深さで消す。31.1 → 31.5 ms。ホストのシミュレータで C 版と全画素一致 |
| ERRSTAT のログでハング | ドライバが ERRSTAT（ビット 12 の VCDI は常時 1、GL 描画で 13・14 の VCM エラーが立ちっぱなし）を毎フレーム警告していた。ベンチで毎秒約 500 行になり、`v3dbench run` の 2 回目と `czterm logs` で 2 度コンソールごと応答しなくなった。新しく立ったビットだけを 1 回書くように変更。その後 `tests/device/v3d.czb` を 3 回連続 PASS、ログの取り出しも数秒。build 931a295d61f6f8e1 |
| ERRSTAT 13・14 の正体 | `v3d reset` → 1 フレーム → `v3d err` で切り分け。単発の小さいフレームでは立たず、1 タイルの頂点が多いと立つ（画面大の三角形約 18 枚、小さい三角形約 41 枚から）。NV パスは 13（レンダラ側）、GL パスは 13・14（座標シェーダがビナー側で動くため）。VPACNTL の設定も PRIMITIVE_LIST_FORMAT パケットも無関係。頂点キャッシュに入りきらず読み直しただけで、`v3d vcmtest 120`（大きい単色三角形を CPU の被覆判定と全画素比較）で誤り 0。ドライバは 12〜14 を状態として扱いログしない |
| V3D がパネルのバイト順で書く | Gouraud シェーダの変種（51 語）が 565 の値をバイト入れ替え済みにして書き、DMA の入れ替えを廃止。ディザなしのタイルストアは切り捨てではなく (X − X/32 + 4)/8・(X − X/64 + 2)/4 で丸めることを `v3d storetest` で実測し、上位ビットを下に繰り返す形で合わせた（`x<<3` だと 248→30 になり、入れ替え後は大きな誤差）。`v3d panelcheck` で通常版との差は通常版のディザ分（1 段）だけ、誤り 0。`v3d dmaloop` 43.8 → 47.4 fps（CPU idle 99.9%）。`tests/device/v3d.czb` PASS（18 コマンド 15.0 s）。build 6f26df39cc5beaa9 |
| テスト | strict ビルド、V3D host suite 190/0（QPU モデル上の絵が C モデルと 3 設定で一致）。`tests/host/v3d/run.sh` がビルド失敗時に古いバイナリを実行していたのを直した |

### run 30（2026-12-21）ワーカープール（コア 1〜3）を実機で初起動

| 項目 | 内容 |
|---|---|
| ビルド | fe30ee174f558fad（初回）→ **b509ad9c201745ed**（無駄な起床の修正） |
| 中身 | カーネルはコア 0 のまま、コア 1〜3 は `cz_pool_run()` の計算ユニットだけを動かす（`docs/modules/kernel.md`）。負荷は `heavy`（mandel / hash / mem / wave / compile） |
| 起動 | ファームウェアのスピンテーブル経由で 3 コアとも一発で起動（10 us）。結果の digest は 5 種とも、1・2・4 コアのどれでも期待値と一致 |
| 4 コアの伸び | hash x3.99、wave x3.91、compile x3.90、mandel 約 x4.0（1211 → 303 ms）。x4 を超える表示は、1 コアの計測が 600 MHz から始まったため |
| メモリ律速 | `mem` は 2 コア x1.07、4 コア x1.01。1 コアで DRAM の帯域（約 1.8 GB/s）を使い切っている。コピーや塗りつぶしの並列化は無意味で、CPU 時間だけが 4 倍になる |
| ユニットの長さ | 最長 2.9 ms（mandel）、compile は 1.8 ms。目安の 5 ms 以内 |
| 無駄な起床 | `heavy -j 2 wave` でコア 2 が 5885 回起こされていた。ワーカーがユニットを終えた瞬間、自分が次を取るのに枠が空いたと数えていた → 自分の枠を除いて数える。同じ手順で 95 回、`-j 2` の wave だけならコア 2・3 は 0 回 |
| 競合と kill | 4 コアの mandel と 3 コアの compile の同時実行、4 コア使用中の kill とその後の再利用に問題なし。仕事がなければ 3 秒間の起床 0 回 |
| 温度 | 全負荷を含む約 1 分のバッチの後で 45〜46 ℃、throttled 0x0。消費電流は外部電源中のため測れていない（ゲージは 0 mA） |
| 検証 | `tests/device/cores.czb` PASS（17 コマンド、43.3 秒） |
| 長いユニットの警告 | 5 ms を超えたユニットを数え、ジョブの終わりにコア 0 が警告を 1 行出す（10 秒に 1 行まで）。わざと 8 ms にしたユニットで表示を確認。`heavy` は最長 2.9 ms、超過 0 回。build **98d6e65f92d9eb72**、`tests/device/cores.czb` PASS |
| コンテキストスイッチ | 一時ビルドで測定（クロックは ondemand のまま、測定中の値は未記録）: 協調スレッド間の `cz_yield()` 1 回 0.83 us（切り替え先なしなら 0.33 us）。両スレッドが別々の 32 KiB を書き換えると 1 回あたり約 3.7 us（書き換え自体の 4.3 us を除く）。差の約 2.9 us は L1 の入れ替え |
| 未確認 | 電池での 4 コア稼働時の電流、長時間の全負荷、実機でのワーカーのパニック表示 |

### run 31（2026-12-21）静かなジョブ（バックグラウンドのワーカー）

| 項目 | 内容 |
|---|---|
| ビルド | **8dc818ce5b5eaa9a** |
| 中身 | `cz_pool_spec_t.quiet`: 呼び出し元は計算せずに眠り、ワーカー（既定 1 コア）だけが消化する。他のジョブに仕事があればワーカーはそちらを先に取る。`heavy -q` で試す |
| compile の比較 | 静か・1 ワーカー: 278 ms/周、600 MHz のまま、コア 0 の負荷 0.1%。静か・3 ワーカー: 94 ms/周、600 MHz、0.1%。全力・4 コア: 43〜46 ms/周、1000 MHz、コア 0 は 98% |
| 温度 | 連続実行で 静か 1（6 秒）+1.6 ℃、静か 3（4 秒）+2.2 ℃、全力（4 秒）+5.3 ℃（1 回目、37.5 ℃ から順に実行したので目安） |
| 手前への影響 | 手前の 1 コア処理（1000 MHz 固定）: 裏が compile なら compile 168 → 169 ms、裏が mem なら compile 168 → 177 ms、mem 約 150〜167 → 282〜291 ms。DRAM の取り合いは静かでも隠せない |
| 通常ジョブへの譲り | 静かな mandel が 3 ワーカーで動いている横で、4 コアの hash は x3.98（単独 x3.99） |
| 測定の落とし穴 | `&` のジョブは低優先度なので、短い周の繰り返しだと、手前がコア 0 を使う間は次の周を始められない。最初の測定はこれで裏が止まっていた → 1 周の長い `-s 8` と `wait` で測り直した |
| 検証 | `tests/device/quiet.czb` PASS（28 コマンド、36.5 秒。その後、比較にならない 2 行を外した） |
| 後続 | 消費電流は run 32 |

### run 32（2026-12-21）ワーカープールの消費電流（電池）

`poolpower` を裏で待たせて USB を抜き、電池の電流（BQ27220）を 2.1 秒ごとに記録した。画面オフ、WiFi 接続中、`compile`、各段階 25 秒、順番を往復して 2 回ずつ（2 回の差は 3% 以内）。build **e9f140f4695b2d6c**。

| 段階 | クロック | 電流 | 電力 | 速度 | 1 周の追加電力量 | 待機分も含めた 1 周 |
|---|---|---|---|---|---|---|
| 待機（コア 1〜3 未起動、1 回だけ） | 600 MHz | 139.9 mA | 578 mW | | | |
| 待機（コア 1〜3 は WFI） | 600 MHz | 140〜144 mA | 583 mW | | | |
| 静か・1 ワーカー | 600 MHz | 206〜212 mA | 856 mW | 3.59 周/s | **75.9 mJ** | 238 mJ |
| 静か・3 ワーカー | 600 MHz | 344〜352 mA | 1421 mW | 10.7 周/s | 78.5 mJ | 133 mJ |
| 4 コア・600 MHz 固定 | 600 MHz | 423 mA | 1720 mW | 14.1 周/s | 80.9 mJ | 122 mJ |
| 全力・4 コア | 1000 MHz | 627〜635 mA | 2548 mW | 23.1 周/s | 85.1 mJ | **110 mJ** |
| 1 コア（コア 0） | 1000 MHz | 268 mA | 1097 mW | 5.94 周/s | 86.4 mJ | 184 mJ |

* 追加電力量 =（電力 − 待機の電力）÷ 速度。端末がどのみち起きているときの、仕事の値段。静か・1 ワーカーは全力より 11% 少ない。
* ただし待機が 583 mW あるので、全体の差は小さい。100 周を 30 秒の枠で済ませると 25.1 J（静か 1）対 26.0 J（全力）で、差は約 4%。
* 仕事が終わったら電源を切れる場合は逆で、全力が一番少ない（110 mJ/周）。
* コア 1〜3 を起動したままにしても、待機の電流は増えない（139.9 → 140.1 mA）。
* この結果から、静かなジョブの既定を 1 ワーカーから 3 ワーカーに変えた（追加電力量は約 3% 増、速度は 3 倍）。メモリを多く読み書きする処理は `cores = 1` を指定する。

### run 33（2026-12-21）名前付きのメッセージ通信（`cz_port`）

| 項目 | 内容 |
|---|---|
| ビルド | **dd8b98c4b382f9a6** |
| 中身 | 常駐サービスと別プロセスの間の呼び出し・一方向送信・状態の購読（`include/cz/port.h`、`docs/modules/kernel.md`） |
| 往復時間 | 16 バイト 3.2 us、256 バイト 3.5 us、4 KiB 7.2 us（同じ優先度のスレッド同士）。静かな `compile` がコア 1〜3 で動いていても同じ |
| 待機 | サービスと購読者を 10 秒放置: CPU 0 ms、タイマー起床 0 回/秒 |
| 終了 | サービスを `kill` すると、購読中の別プロセスも「終了した」と受け取って自分で終わる |
| 検証 | `tests/device/port.czb` PASS（19 コマンド、17.0 秒） |

### run 34-appmod（2026-12-22）ユーザーアプリを SD カードから読み込む（`/sd/apps/*.app`）

| 項目 | 内容 |
|---|---|
| ビルド | **ea050d7f40eedf06**（`kernel8.img` 2,361,912 バイト、Bambuddy と V3D 3D Bench をカーネルから外した） |
| 中身 | ユーザーアプリの読み込み・導入・削除（`services/appmod`、`docs/modules/appmod.md`） |
| 導入 | `tools/czterm.py install` で bambuddy.app（32,056 B）、v3dbench.app（17,840 B）、hello.app（1,824 B）を COM ポート経由で導入。合わせて 1 秒未満、再起動なし |
| 読み込み | 初回起動時に読み込み: bambuddy 355 KiB を 16 ms、v3dbench 15 KiB を 9 ms、hello 1 KiB を 1 ms |
| 動作 | Bambuddy、Hello、V3D 3D Bench の画面を確認。`v3dbench run` は Stress Torus 379 fps、QPU Raytrace 376 fps で、カーネルに組み込んでいたときと同じ程度。シェルコマンド（`hello`、`bambuddy`、`v3dbench`）も動く |
| 削除・失敗 | `app remove hello` で一覧から消える。存在しないファイルの `app install` は終了コード 1 で理由を表示 |
| 既存の `/sd/apps` | JS アプリのディレクトリ（`Counter/`）はそのまま残り、読み込みの対象外 |
| 検証 | 確認用のバッチ PASS（23 コマンド、18.9 秒）、`tests/device/v3d.czb` PASS（18 コマンド、15.6 秒） |
| 気づいた点 | 試験起動の確定時に `cannot write /sd/system/update/state.ini: -16`（EBUSY）が出て、`os.txt` は slot B に切り替わったのに状態は `trial` のまま残った。czterm が `update status` で同じファイルを読んでいる最中と重なった可能性が高い（update サービスは今回変えていない）。次の起動で自動的にもう一度確定する |
| 後片付け | 検証のあと `update rollback` で元のビルド（fa63a3506b23f3b8、slot A）に戻した。`/sd/apps` の `.app` は残してある |

### run 34（2026-12-22）TamaGo ワーカーの起動準備

実行中の A は `fa63a3506b23f3b8`、予備 B は `ea050d7f40eedf06`。
A は `send` 非対応で、USB の `hexdump -C` による一括取得は 1,340,928 バイトで途切れた。
64 KiB ごとにオフセットを照合し、B の全 2,361,912 バイトを取得した。
ローカルの同一ビルドと SHA-256 が一致した
（`d89f85f83684308f738706925b559995aaceea5be8ecedb2ae79b4e6497db976`）。
再読中に USB が応答しなくなった。本体の操作は可能で、USB コンソールの再接続後に復帰した。

試験ビルド `a49a58db5f8d38cb` を B に入れて起動を確定し、A は維持した。
`CZ_SELFTEST_TAMAGO` と `CZ_POOL_RESIDENT` を有効にし、SD に置いた
1,174,336 バイトの `/sd/probe.bin` を毎回ロードした。G4 パーサーは含まない。
`tests/device/tamago.czb` で `goprobe worker` を 2 回実行し、ともに約 0.9 秒
（ホスト側のコマンド全体）。Core 1 で Go 1.27.5 の挨拶を出力し、
チャネル 2,048 件、GC 5 回、IRQ 1 回、一時停止・再開、タイマー、32 回の yield、
解放後の OS ヒープ検査を通過。別の計算は Core 2 と 3 で実行した。
記録は `build/hw-tamago/run/log.txt`、対応 ELF は `build/hw-tamago/kernel8.elf`。

### run 35（2026-12-22）TamaGo 都度起動の内訳

旧 A を退避し、計測版 `8d52d353c2aea800` を A に確定した。B は run 34 のまま。
A は `/sd/go-time.bin`（1,178,432 バイト）を毎回読み込む。
Core 1 で 20 回ずつ 2 セット実行。以下は実機の単調時計での 40 回の集計。
p95 は昇順 38 番目。各行は独立に集計し、内訳には重複がある。

| 区間 | 中央値 ms | p95 ms |
|---|---:|---:|
| 領域確保開始から解放・ヒープ検査まで | 703.929 | 704.717 |
| SD ファイルの read 呼び出し合計 | 538.547 | 538.990 |
| SHA-256 更新合計 | 51.833 | 51.891 |
| アリーナ残りのゼロクリア | 29.064 | 29.127 |
| ワーカー起動から完了通知まで | 82.578 | 82.801 |
| Go 進入から main 冒頭まで | 12.791 | 12.807 |
| チャネル処理と協調停止、自動 GC | 47.026 | 47.225 |
| 明示的な runtime.GC 呼び出し | 2.305 | 2.361 |
| 20 ms タイマー待ち | 20.032 | 20.034 |

SD 読み出しは 2.087 MiB/s。全 5 GC の停止時間合計の中央値は 269 µs。
Go の HeapAlloc は開始時 22,656、明示 GC 後 23,504 バイト。
各セットの前後で OS ヒープ使用量は 810 KiB、最大空き領域 420,343 KiB。
live 件数は 95→97、96→98。対照の 17.2 秒の待機は 99→99、
同じ間隔での echo 20 回は 100→102。計測外の OS 処理も含む。
PC 側の送信直前から応答までの中央値は旧 B 20 回で 710.940 ms、A 40 回で 708.822 ms。
記録は `build/hw-timing/combined.csv` と同じディレクトリのログ・ELF。

### run 36（2026-12-22）FAT と同一セクタの RAW 読み出し

B を退避して `1ed034822272acf5` に更新・確定。A は run 35 のまま。
`CZ_SELFTEST_SDREAD` の `sdread` を 10 回。実機の `/sd/go-time.bin` 先頭
1 MiB は 7 つの連続区間、クラスタは 512 B。SDHOST 4-bit 50 MHz、
エラー・再試行・再初期化なし。全回全バイト一致。各回の read 呼び出し時間の合計と
速度、カード要求数の中央値。要求数は他のタスクも含む。

| 経路と要求上限 | ms | MiB/s | カード要求 |
|---|---:|---:|---:|
| FAT 32 KiB | 480.356 | 2.082 | 2067 |
| RAW 512 B | 474.354 | 2.108 | 2048 |
| RAW 4 KiB | 102.613 | 9.745 | 259 |
| RAW 16 KiB | 63.208 | 15.821 | 68 |
| RAW 32 KiB | 53.976 | 18.527 | 37 |
| RAW 64 KiB | 49.321 | 20.276 | 21 |
| RAW 128 KiB | 47.234 | 21.171 | 14 |

FatFs の f_read はクラスタ境界で分割する。SDHOST の DMA 下限は 2 KiB。
RAW は対応表の構築時間を含まない。通常の読み出し経路は変更していない。
ログ・CSV・ELF は `build/hw-sdread/`。QEMU では 2 KiB クラスタで一致を確認。

### run 37（2026-12-22）FatFs の連続クラスタ読み込み

旧 A の SHA-256 を本体の MicroPython で計算し、退避した同一ビルドと照合。
B（run 36）を残し、A に `49a28e403999d511` を導入。SD の再フォーマットや
ファイルの再配置は行わず、同じ 7 区間を測定した。各列は中央値。

| 指標 | 変更前 | 変更後 |
|---|---:|---:|
| FAT 32 KiB 要求で 1 MiB を読む時間（10 回） | 480.356 ms | 59.446 ms |
| FAT 読み込み速度 | 2.082 MiB/s | 16.822 MiB/s |
| カード要求数（メタデータを含む） | 2,067 | 57 |
| RAW 32 KiB 上限の速度 | 18.527 MiB/s | 18.518 MiB/s |
| Go イメージ 1,178,432 バイトの read 合計（40 回） | 538.547 ms | 60.611 ms |
| Go main 冒頭まで | 634.006 ms | 154.592 ms |
| goprobe worker の領域確保からヒープ検査まで | 703.929 ms | 224.477 ms |

全 10 回 RAW と一致し、SD エラー、再試行、再初期化は 0。Go 試験の変更前は
run 35 の計測値。40 回すべて Core 1 で実行しヒープ検査に成功した。
ホスト 250 項目と fsck、QEMU の sd.mount、sd.write、sdread、G1〜G3.5 が成功。
ログ・CSV・ELF は `build/hw-coalesce/`。
初回の自動確定で os.txt は A に切り替わったが、state.ini の書き込みが
-16（EBUSY）で失敗して trial が残った。通常再起動後、状態照会を遅らせて
A の committed（tries 2）を確認し、sdread と goprobe worker を再度完走した。

### run 38（2026-12-22）G4 TypeScript-Go パーサー

B の退避イメージを実機の SHA-256 と照合し、B を `19d49db59199ffd5` に更新した。
起動後の状態照会を 13 秒遅らせて初回で committed を確認。A は run 37 のまま。
毎回 `/sd/g4probe/probe.bin`（7,683,776 バイト）を RAM に読み、検証して
Core 1 で実行した。32 MiB アリーナを毎回解放。型検査と出力生成は含まない。

入力順を巡回させて各 10 回を 2 セット実行。表は各 20 回の中央値。
総時間はアリーナ確保開始から解放・OS ヒープ検査まで。HeapAlloc は解析直後の値。

| 入力 | バイト | AST ノード | パース ms | 総時間 ms | HeapAlloc バイト |
|---|---:|---:|---:|---:|---:|
| Counter.tsx | 477 | 125 | 1.047 | 799.695 | 147,400 |
| runtime.d.ts | 130,238 | 21,542 | 56.161 | 861.803 | 2,206,848 |
| Large.ts | 118,890 | 40,002 | 124.724 | 930.147 | 3,958,880 |
| Dense.ts | 120,000 | 72,002 | 277.693 | 1,083.681 | 6,544,328 |

80 回の中央値でイメージ read 合計 413.660 ms、SHA-256 更新 338.129 ms、
ゼロクリア 23.236 ms、Go 初期化 19.065 ms、解放・検査 62 µs。
Dense.ts だけ解析中に毎回 GC が 1 回、停止時間中央値 101 µs。
最初の 40 回はシェル履歴ありで OS ヒープ 810→815 KiB、live 96→137。
先頭に空白を付けて履歴を残さない 40 回は 811→811 KiB、live 98→98。
両セットで SD エラー・リトライ・再初期化は 0。

QEMU の G1〜G3.5 と G4、実機の `tests/device/tsgo.czb` 全 12 コマンドが成功。
日本語と絵文字を含む TS1109 の UTF-16 位置とバイト位置、TS17008、UTF-8 不正、
空入力、128 KiB 超過時の拒否、エラー後の再実行を確認した。
集計 CSV は `build/hw-g4/combined.metrics.csv`、同じディレクトリにログと ELF。

### run 39（2026-12-22）G4 イメージの読み込みと SHA-256 計算の並行化

B（run 38）を維持し、旧 A の退避ファイルと実機の SHA-256 を照合してから
A に `b6947b422c6891fa` を導入。初回で committed を確認した。
同じ SD 上の 7,683,776 バイトの Go イメージと同じ入力をそのまま使用。
更新直前に B で各 3 回の再測定を行い、run 38 の結果を再現した。
表は run 38 と今回の各 20 回の中央値。単位は ms、p95 は昇順 19 番目。

| 入力 | 変更前の総時間 | 変更後の総時間 | 変更後 p95 | パースのみ |
|---|---:|---:|---:|---:|
| Counter.tsx | 799.695 | 465.945 | 466.101 | 1.048 |
| runtime.d.ts | 861.803 | 528.067 | 528.348 | 56.136 |
| Large.ts | 930.147 | 596.387 | 596.942 | 124.625 |
| Dense.ts | 1,083.681 | 749.203 | 749.675 | 277.641 |

全 80 回で Core 0 が 32 KiB ずつ最終配置先へ読み、Core 1 が直前の区間を
順番にハッシュ計算した。検証ワーカーの終了とダイジェスト一致を確認後、
Go も全回 Core 1 で起動。read 合計の中央値 417.012 ms、SHA 更新合計
337.997 ms、両者を含む load 実時間 418.243 ms（p95 418.527 ms）。
受け渡し・終了待ちは計 0.918 ms。OS ヒープは前後とも 810 KiB、live 95。
SD エラー・再試行・再初期化は 0。実機 tsgo.czb 12 コマンド成功。
QEMU では破損イメージの拒否と正常イメージへの復帰、ワーカーなしの構成も確認。
記録は `build/hw-pipe/series.metrics.csv`、`comparison.csv` と同じ場所の ELF。

### run 40（2026-12-22）G6 TypeScript-Go 単一ファイル型検査

旧 B（19d49db59199ffd5）の全 3,422,424 バイトの SHA-256 を実機で計算し、
一致する保存済みイメージを退避した。A と /sd/g4probe は維持し、B に
8cfed11bd3bd22ec を導入。初回で committed。/sd/g6probe/probe.bin
（14,649,632 バイト）を毎回ロードして検証し、Core 1 で起動した。

QEMU と同一の数値定数 1,000 宣言で順序を交替し各 3 回。表は各列の中央値。
ES5 は lib.es5.d.ts とデコレーター宣言 2 本、計 233,387 バイトを使用。
両条件で同じ SD イメージを使用し、strict、noEmit、skipLibCheck を有効化。

| 項目 | noLib | ES5 |
|---|---:|---:|
| プログラム生成・構文解析 ms | 20.264 | 49.115 |
| バインド ms | 7.627 | 30.924 |
| 型検査・グローバル診断 ms | 31.951 | 47.451 |
| 解析全体 ms | 60.127 | 127.803 |
| 読込・検証・解放込み ms | 907.745 | 975.411 |
| 構文解析後 HeapAlloc バイト | 1,336,552 | 2,488,392 |
| バインド後 HeapAlloc バイト | 1,606,576 | 3,488,600 |
| 検査後 HeapAlloc バイト | 2,168,648 | 4,041,272 |
| 検査後 Sys バイト | 5,402,624 | 9,924,608 |
| アリーナ先頭からの最大到達位置 MiB | 26 | 32 |

解析時間には中間のメモリ計測と停止確認を含む。6 回のロード時間中央値は
796.099 ms。解析中の GC は全回 0。最大到達位置は runtime.blocMax から求め、
イメージと配置上の隙間を含み、上端の起動スタックを含まない。OS の予約は両方 40 MiB。
noLib は基本型の欠落によりグローバル診断 10 件、ES5 は 0 件。
別途 4 回の確認で、代入エラー TS2322 は両条件、Math 未定義 TS2304 は noLib のみ。
全 10 回の前後で OS ヒープ 810 KiB、live 94 のまま。終了後のジョブ 0、
SD エラー・再試行・再初期化 0。記録は build/hw-g6/device.log、device.csv と同じ場所の ELF。
### run 41（2026-12-22）G6 リテラル型と判別可能なユニオン型

USB 再接続後、B（8cfed11bd3bd22ec）の goprobe check で 4 例を検査。
'foo' | 'bar' への 'foo' の代入と kind による value の型の絞り込みは成功。
'baz' の代入と kind に合わない value はそれぞれ TS2322。全例でグローバル診断 0。
QEMU と一致し、試験用の SD ファイルとディレクトリを削除した。記録は build/hw-g6/literals.log。

### run 42（2026-12-22）Hono の分割 ESM とバンドルの比較

B（8cfed11bd3bd22ec）を維持。既存の Hono 4.12.15 配布 JS を利用。
PC では `python tests/integration/hono_stage.py <展開済みパッケージ> build/g7/hono`
と `python tools/rollup.py -B build/g7` を実行し、生成した hono と bundle の中身を
czterm で /sd/honog7 とその下の tool にそれぞれ転送。実機で
`node /sd/honog7/tool/bundle.mjs /sd/honog7/main.js /sd/honog7/packed.js`
を実行した。25 ファイル 71,609 B → 1 ファイル 60,476 B。node:http は両方外部。
Rollup は request.js と utils/body.js の循環依存を警告した。生成・保存 4.166 s、
ツールの process.uptime() 4.859 s、VM ピーク 14,505,088 B（各値は 1 回）。

予備測定各 10 回の後、`python tests/integration/hono_bench.py --device`
で各 30 回。Windows では従来の czterm_g4 を使用。毎回新規 VM を起動し、各組で
順番を反転。ループバックの動的ポートで GET /ping/42 の HTTP 200 と JSON の id を
全回確認して終了。下表は本測定の中央値。起動は runtime.js 内の時計開始から
listen コールバックまで。VM 作成前後の初期化の一部は含まず、SD キャッシュの
リセットなし。メモリは VM の課金分で、応答時ピークには同一 VM のクライアントも含む。

| 構成 | 起動 ms（最小–最大） | listen 時 B | listen までのピーク B | 応答までのピーク B |
|---|---:|---:|---:|---:|
| 分割 | 223.718（157.790–236.504） | 1,195,648 | 1,195,648 | 1,269,056 |
| バンドル | 185.407（139.523–213.431） | 1,144,448 | 1,148,064 | 1,221,952 |

予備測定の中央値は 214.188 / 192.067 ms。ログは build/g7/honobench.log、
hono30.log。実機での TypeScript 変換や継続的なリクエスト処理性能は対象外。

### run 43（2026-12-22）TamaGo esbuild と QuickJS Rollup で Hono をバンドル

旧 A（b6947b422c6891fa）の全 3,422,424 B を実機で SHA-256 照合して退避。
B（8cfed11bd3bd22ec）を残して A（631fa9ccf5f6e451）を試験起動し、初回で committed。
/sd/esprobe/probe.bin は 7,420,544 B。G6 の SD データは維持。
再現手順は lib/tamago/README.md。QEMU で双方の動作確認後、
tests/integration/hono_bundlers.py --device を実行した。

Hono 4.12.15 の同じ 25 モジュール（71,609 B）を各 6 回、各組で順番を反転。
毎回ツールを新規起動。node:http は外部で、生成した JS は別の QuickJS で毎回起動し、
全 12 回でループバック HTTP 200 と JSON の id を確認。終了時の残存ジョブ 0。
Rollup は前回同様に request.js と utils/body.js の循環依存を警告した。

| 中央値 | esbuild 0.25.12 | Rollup 2.80.0 |
|---|---:|---:|
| コマンド全体 ms（最小–最大） | 763.284（752–804） | 4,299.675（4,234–4,796） |
| 生成と保存 ms | 306.862 | 3,504.718 |
| OS メインヒープのピーク増分 B | 41,949,920 | 15,625,040 |
| 出力 B | 60,728 | 60,476 |

シェル実行の前後を共通の計測区間とし、ヒープはその間の他タスクの増減も含む。
esbuild の生成と保存には別計測のエントリ読み込みを含まない。Core 1 で実行し、
SD イメージ読み込みと検証の重複込みで 407.656 ms、Go 初期化 13.980 ms、
依存読み込み込みの生成 163.424 ms、保存 143.741 ms。各中央値は独立に算出した。
Go の 40 MiB 予約のうちイメージ込みの最大到達位置は全回 24 MiB。
完了時 HeapAlloc は 3,636,984 B、GC 全回 0。Rollup の VM ピーク 14,505,232 B。
記録と対応 ELF、退避イメージは build/hw-es/ に保存。

### run 44（2026-12-22）esbuild の TS 実行と TSX・JSX の ShapoGFX 描画

A 631fa9ccf5f6e451 で goprobe bundle による TS と TSX の動作を確認。
画面復帰で最初の Enter が消費されたため、操作前に割り当てのない Q を送信。
旧 B 8cfed11bd3bd22ec は全 3,430,616 B の SHA-256 を照合し、
build/hw-esjsx/slot-B-8cfed11bd3bd22ec.img に退避。QEMU で JSX を確認後、
A と /sd/esprobe を維持し、B 4e90939042648bca と /sd/esjsx で起動確定。

tests/integration/esbuild_ui.py --device --jsx で各回 Core 1 に新しい Go ランタイムを起動。
初回は BMP の USB 転送が途中で切れたため、不完全な取得だけ再試行可能にした。
再実行は全画面を再取得なしで完走。各入力 1 回。総時間はコマンド内の計測で、
イメージ読み込み・検証、初期化、生成、保存を含み、node と jsapp の時間は含まない。

| 入力 | モジュール数 | 読込・検証 ms | 依存読込込み生成 ms | 総時間 ms |
|---|---:|---:|---:|---:|
| cli.ts | 2 | 410.477 | 24.417 | 496.219 |
| counter.tsx | 2 | 410.305 | 25.167 | 495.104 |
| view.jsx | 1 | 410.628 | 21.869 | 496.396 |

型注釈・未使用の定数が消え、node で Promise を経由して es-ts-ok 42 を出力。
jsapp では UI.createElement からボタンを ShapoGFX で描画。
初期、加算、Reset 選択、リセットの各 320×170 RGB565 画面は TSX と JSX で完全一致。
Esc 後は jsapp プロセスなし、jobs running 0、ホームに復帰。/sd/esui は削除済み。
ログ・生成物・画面は build/hw-esui-b2/、カーネルと ELF は build/hw-esjsx/。

### run 45（2026-12-23）zcode の未保存 TSX からアプリをインストール

実機 A 631fa9ccf5f6e451 を全長と SHA-256 の一致確認後に退避。
B 4e90939042648bca と /sd/esjsx を維持し、QEMU 試験済みの A 257f134f50c947c1
（zcode 連携 cfa7391、別作業の czgit 追加前のビルド）を起動確定。
記録、対応 ELF、旧 A は build/hw-zpreview/ に保存。

USB の kbd matrix から Ctrl+O で XPreview.tsx を選択。F5 で seedxp.ts 由来の
初期値 3 を表示。Esc で閉じて先頭に x を入力し、init() を xinit() に変更。
未保存のまま F5 で 7、Enter で 8 を表示。I で /sd/apps/XPreview/main.js に
インストール。764 B のバンドルに seed と xinit があり import はなし。
SD の入力 2 件が元のバイト列のままであることを確認。Esc、Ctrl+Z で開いた直後の
画面と一致。ホームから起動し 7 → 8 を確認。試験用の入力 2 件を削除後も再起動時の
画面が完全一致した。既存の Counter と新規 XPreview は保持。ホームに戻り jsapp なし、
実行中のジョブ 0。

### run 46（2026-12-23）czgit 0.15 のユーザーアプリと SD 実測

A 257f134f50c947c1 を維持し、B 4e90939042648bca を退避・照合。
origin/main 16ff357 の独立ビルド ed12364efec2b207 を B で起動確定し、
SD から czgit と測定用 gitclock を読み込んだ。作業場所は build/gitbench/。
実 Git の9コミット・72方向の差分（9,818,112 B）でグラフ・本文・比較を、
端末で作成した別 DB で作業中の変更を実機画面で確認した。

端末内のシェル実行から出力破棄までの中央値は branch 18.35 ms、
log 9件 34.53 ms、show 33.25 ms。差分なしの全71件の log は171.93 ms。
事前収録した121,307 Bの差分全件出力は2.41秒。CI定義2版を交互に
直接コミットして182.52 ms。変更は同じ1ファイルで switch は1ファイル構成
166.08 ms、13ファイル構成1.17秒。計28回とも切替後の対象を全バイト照合。
fsck 成功。試験用アプリ・DB・作業ツリーを撤去後、update rollback で A に戻し、
B を元に戻した。A・B とも長さと SHA-256 が開始前と一致。ホーム、ジョブ0。

### run 47（2026-12-23）czgitfs の仮想 worktree

同じ Cardputer Zero と SD。A を維持し、B を SHA-256 照合付きで退避して
a6607f62f5f1b5dc を試した。SD の czgit 0.16-vfs と gitclock を使用。
run 46 と同じ CI 定義2版だけを交互に変更。13件ではさらに shell の実ファイル12件を
両側に置き、切替試験後に13件すべてを PC の元データと全バイト照合した。
100件と1,000件はその DB の両先端に sh_priv.h と内容を共有するパスを
PC で追加した合成試料。総データ量を独立に変えた試験ではない。

各欄は定常30回の中央値 / p95 / 最大（ms）。switch と worktree add は
端末内でシェル実行から全出力破棄までを計時し、先頭2回を除外。
add ごとに別途 remove。status --short は USB 往復込みで先頭1回を除外。
p95 は昇順29番目。別処理での試料照合は計時外。

| ファイル数 | switch | worktree add | clean status |
|---:|---:|---:|---:|
| 1 | 70.23 / 80.00 / 97.18 | 91.45 / 212.96 / 216.47 | 15.16 / 15.22 / 15.23 |
| 13 | 86.27 / 212.05 / 500.86 | 90.63 / 205.16 / 218.41 | 15.49 / 15.64 / 15.65 |
| 100 | 76.34 / 97.93 / 127.21 | 93.21 / 221.07 / 223.23 | 14.96 / 15.55 / 15.55 |
| 1,000 | 72.46 / 166.31 / 184.62 | 90.04 / 201.77 / 216.60 | 15.46 / 15.90 / 15.92 |

全条件で wtstats の payload_read、payload_write、blob_queries が0。
照合のため ci.yml を開くと 1,260 / 1,267 B の読み出しを検出。
SQLite のメタデータ・ジャーナルを含む SD の物理 I/O、同期回数、ピーク RAM は未計測。
各試料で fsck 成功。詳細はローカル build/gitfs/ の results.jsonl、io.log、summary.csv。
試験アプリ、DB、退避用ディレクトリを撤去。A 257f134f50c947c1 に rollback、
B 4e90939042648bca を復元。両イメージのサイズと SHA-256 は開始前と一致。
Home、実行中のジョブ0。更新履歴には今回の rollback が残る。

### run 48（2026-12-23）czgitfs のSD書込量と操作時間

A 257f134f50c947c1 を維持し、B 4e90939042648bca を退避。B で
3f699741595c2219 と db1bee5ce5b06cee を順番に起動した。各ビルドの
czgit.app と同一の gitmeter.app を使用。sdhost 4-bit 50 MHz DMA。
[操作別の実測値と再現条件](modules/czgitfs.md#実機での比較2026-12-23)。

初回作成を除く5試料155回の保存・add・commitで、ドライバがSDに送った
書込は40,338 → 17,167 KiB。各試料の所要時間中央値は53〜62%短縮。
追記試料の gc --dry-run と fsck は各1回の計測で増加。全10試料で
SDエラー・再試行・再初期化は0。端末の fsck に加え、回収した全DBの
integrity_check、各版の全ファイル、SHA-256、Rope参照数をPCで検査した。
試験アプリ・DB・入力ファイルを撤去し、A に rollback、B を復元。
両カーネルのサイズと SHA-256 が開始前と一致。Home、ジョブ0、再生停止。
更新履歴には今回の rollback が残る。ローカル記録は build/gmb26/czgit-sd.zip。

### run 49（2026-12-23）czgitfs のジャーナル再利用と512 Bページ

A 257f134f50c947c1 を維持しBを退避、計測付きの 580dd1d5fb0b1980 と
5f49dcef8c7bf7bf をBで順次試験した。run 48 と同じ5試料。64 B追記から
コミットまでの書込は平均82.78 → 50.74 KiB。同期12回を維持、切り詰めは
3 → 0回。5試料合計で編集時の書込を37.7%削減。fsck は全試料で遅くなった。
内訳は docs/modules/czgitfs.md、ログとDBは build/gmb26/czgit-io.zip。
SDエラー・再試行・再初期化は0。新版の64版DBはUSB転送の照合失敗で
同じDBを再取得しSHA-256を確認。10個のDBで全版の内容、Rope参照数と
SQLite整合性を検査した。試験アプリとデータを撤去しAへrollback、
B 4e90939042648bca を復元、両イメージのサイズとSHA-256が開始前と一致。
Home、ジョブ0、再生停止。更新履歴にはrollbackが残る。

### run 50（2026-12-23）czgitfs WALと永続木の更新削減

A 257f134f50c947c1 を維持し、Bで試験。最終版 7c16fca501a414e9 と
run 49 の 5f49dcef8c7bf7bf を同じ5試料で比較。32 KiBへの64 B追記から
commitまで23回、末尾のチェックポイント込みで平均DB＋ログ37.91 → 18.39 KiB、
SD 50.74 → 20.96 KiB。操作中央値99.05 → 37.24 ms、チェックポイント込みの
平均97.80 → 43.14 ms。全工程SD合計17,218 → 8,431 KiB。読取は全試料で低速化。
詳細は docs/modules/czgitfs.md。実機の電源断試験は未実施。
SDエラー・再試行・再初期化は0。全版の内容、参照数、SQLite整合性を確認。
試験アプリとデータを撤去しAへrollback、B 4e90939042648bca を復元。
両イメージのサイズとSHA-256は開始前と一致。Home、ジョブ0、再生停止。
更新履歴にはrollbackが残る。

### run 51（2026-12-23）zcode の CZC ビルドと編集支援

A 257f134f50c947c1 を維持。旧 B 4e90939042648bca を SHA-256 照合後に退避し、
a4062de にヒープ計測を追加した B 8129cb807a61866b で起動確定。
/sd/czc/probe.bin とライセンスを配備。Xcalc.ts から seed.js を読み込む
2 ファイルで、zcode の Build / CZC を操作した。生成物は毎回同じ 660 B
（JS 72 B、索引 225 B、ヒント 116 B）。本体での処理時間とシステムヒープの
開始時からのピーク増分を記す。入力待ち、画面描画、確保済みスタックや
起動済みサービスの保持分は含まず、他の同時確保の影響は受ける。

| 操作 | 時間 (ms) | 増分 (B) |
| --- | ---: | ---: |
| CZC なしで生成（5 回中央値） | 1352.343 | 100669568 |
| CZC ヒット（5 回中央値） | 0.160 | 5600 |
| 型表示 TS 初回 / 起動済み | 12822.460 / 13.475 | 44074464 / 81344 |
| 型表示 CZC（3 回中央値） | 1.811 | 71360 |
| 定義 TS 初回 / 起動済み | 12791.050 / 23.714 | 44048960 / 191392 |
| 定義 CZC（3 回中央値） | 2.118 | 71328 |

初回生成 1353.740 ms、最初のヒット 2.071 ms、以降のヒット 0.149〜0.168 ms。
生成時は 96 MiB のアリーナを予約し、プログラムブレークの到達位置は
イメージ 19931136 B 込みで 36 MiB。Go の生存オブジェクト量は未計測。
TS は各操作を新規セッションの最初に実行し、起動済みの値は型表示後に計測。
CZC は各組で先頭の square(3) に Ctrl+H、Ctrl+D を順に実行。
戻り値は TS で any、CZC で number。定義は両方とも 3 行 17 列。
試験ファイルとキャッシュを撤去し Home、プロセスなし、ジョブ 0、再生停止。

### run 52（2026-12-23）zcode の編集・CZC・Oxide / Hono

B 8129cb807a61866b を維持。A 257f134f50c947c1（3434712 B）は退避分と
SD の SHA-256 が一致。診断版 A f4232be6db5aba3a を QEMU と実機で試験し、
一時的に B に戻して通常エディタ版 A a638e640860a2f0f へ更新、起動確定。

[診断手順](../tests/oxide/README.md) の Hono 4.12.15 tiny を使用。
zcode で XHono.ts の factor を 6 → 67、Undo、Redo、保存し読み戻し一致。
Build / CZC で生成 1904.125 ms、ヒープ増分 100669600 B、Go の到達位置は
イメージ込み 48 MiB。CZC 50574 B（JS 21015 B、索引 15211 B、ヒント 1679 B）。
実行前後の CZC が一致。通常版へ切替後のヒット 24.268 ms、55552 B。
それぞれ1回の観測。Ctrl+H 22.660 ms、Ctrl+D 22.805 ms はともに CZC。

診断版のシェルから zox.mjs を起動。Node 互換層で HTTP を処理し、Oxide が
保存済み CZC の同期 Hono ルートを実行。F5 からの起動や LAN 経由は未試験。
127.0.0.1:8123 で 3 起動 × 5 経路 × 6 回、全 90 応答が 200 かつ本文一致。
Oxide のオープンは 95.100 / 95.703 / 94.763 ms。各起動で初回を除く5回の
往復中央値を記録（µs、fetch と本文取得込み）。

| 経路 | 本文 | 1 | 2 | 3 |
| --- | ---: | ---: | ---: | ---: |
| /edit | 2814 | 7572 | 7589 | 4778 |
| /ping | 42 | 7327 | 7382 | 4634 |
| /field | 1664 | 7325 | 7443 | 4760 |
| /method | 1664 | 7633 | 7483 | 4896 |
| /verify | 1 | 15605 | 15650 | 9564 |

開始前と終了後は TCP 1、UDP 0。8123 の待受なし。QEMU は Oxide live=0、
実機は USB 出力に該当行がなく内部解放量は未確認。

通常版で Off / Inline / Dotted + card / Line end + card、長い型の展開、
明示型の重複なし、編集時の消去と Undo 後の画面一致を確認。未保存の x9 で
TS2304 の赤い波線と位置表示（初回 13490.628 ms）。診断後の Undo は最初の
キー送信で画面変化なし、再送後に変更前と一致。原因は未特定。
Off に戻し、試験ファイル18件を照合後に撤去。Home、プロセスなし、ジョブ0。

### run 53（2026-12-23）Hono の依存モジュールへの CZC ヒント拡張

bcd0fb2 の試験用 B caeaafa2d2230d56 で Hono 4.12.15 tiny の TS ソースを使用。
QEMU の zcode で作成したエントリー限定版と拡張版を同じカーネルに埋め込んだ。
両版で JS 21092 B、依存マニフェスト、編集索引、位置情報の一致を確認。
ヒント領域は 1679 → 7927 B、CZC は 53837 → 60085 B。
SD 読取・型検査・ビルドは時間に含まない。常用版の F5 は QuickJS のまま。

シェルから3回、各回は旧新新旧を2組実行。各版12起動。
直接呼出はルートごとに16回予熱後、invoke_app の前後を cz_time_us で128回測り、
起動別平均の中央値を示す。HTTP は 127.0.0.1 の Node 互換層から fetch と本文取得まで、
各経路10回の先頭を除く9回の中央値を起動間でさらに中央値にした。単位 µs。

| 経路 | 直接 旧 | 直接 新 | HTTP 旧 | HTTP 新 |
| --- | ---: | ---: | ---: | ---: |
| /ping | 189.52 | 191.18 | 4663 | 4670 |
| /edit | 184.25 | 185.59 | 4641 | 4650.5 |
| /field | 193.65 | 194.90 | 4659 | 4686.5 |
| /method | 247.79 | 249.19 | 4716.5 | 4719.5 |

オープン中央値 42.506 → 42.636 ms。最初の旧版は 67.499 ms と遅く、集計に含めた。
直接呼出 13824 件（予熱込み）と HTTP 960 件の結果一致。全経路で時間短縮は確認できず。
Oxide の take/give で追跡する確保量の中央値は直接呼出後 1011440 → 1027424 B、
ピーク 1062352 → 1078208 B。24回とも終了後 0 B。OS、QuickJS、埋込データは対象外。
この比較だけではヒントの種類別の寄与や小さな時間差の原因は特定できない。

試験後は通常版 A a638e640860a2f0f で起動し、B 8129cb807a61866b を復元。
両イメージの SHA-256 が試験前と一致。試験ファイル撤去、待受 8123 なし、ジョブ0。

### run 54（2026-12-23）Oxide の再確保とフィールド世代更新

951fcb8 の診断版 B 1af2d290feaa61ac に run 53 の拡張版 CZC（60085 B）を1つ埋め込み、
旧方式（確保・コピー・解放、容量変更ごとに世代更新）と新方式（cz_realloc、移動時に世代更新）
を VM ごとに切り替えた。両方とも通常 GC、回収前の世代更新、縮小あり。QEMU で事前確認。
旧新新旧を2組ずつ4回、新旧旧新も同様に4回。各方式32起動。
run 53 と同じ予熱・集計方法で初回も含めた。直接呼出36864件（予熱込み）、HTTP 2560件が一致。

| 経路 | 直接 旧 µs | 直接 新 µs | HTTP 旧 µs | HTTP 新 µs |
| --- | ---: | ---: | ---: | ---: |
| /ping | 191.72 | 189.23 | 4666.5 | 4662.5 |
| /edit | 186.37 | 184.44 | 4654 | 4654 |
| /field | 219.67 | 217.63 | 4712 | 4701.5 |
| /method | 250.20 | 244.64 | 4733 | 4732 |

オープン中央値 42.791 → 42.3615 ms。直接呼出の短縮は0.93〜2.22%、HTTP往復の差は最大0.22%。
Oxide 確保量の中央値は直接呼出後 1012000 → 1014800 B、HTTP 後 1015136 → 1018000 B、
ピーク 1062864 → 1059712 B。移動時の一時的な新旧領域を含み、OS・QuickJS・埋込データを除く。
全64起動で解放後0 B。2変更の個別寄与は未測定。
試験ファイル撤去後に通常版 A a638e640860a2f0f へ復帰し、B 8129cb807a61866b を復元。
両イメージの SHA-256 は開始前と一致。待受8123なし、ジョブ0。

### run 55（2026-12-23）graph-v3 の Hono tiny 6条件

A から予備 B 0f1c85e327b0d522 で試験起動。run 54 の埋込入力は graph-v1 で、
位置情報を要求する現行 JIT は旧フィールドヒントを無視する。run 54 の数値は旧入力同士の比較に限る。
今回の入力は XHono.ts.czc 59187 B、ヒント7029 B、SHA-256
116dd158959257acb33806ebb50a8905c5d72645e57521559b2efc77dab0e634。
QEMU の監査版で43関数と Hono 内の15か所のガード試行を確認した。

実機は計測カウンタなしの同一カーネル内で同じ CZC を使い、通常 JIT を有効にしたまま
型ヒントだけを選別した。tests/oxide/six.mjs で ABFCED を循環シフトして6順を2周。
各12起動の中央値。起動は SD 読取とビルドを除く。各列の数値は直接呼出 µs、末尾は Oxide のピーク B。

| 条件 | ping | edit | num | field | method | f | i | u | ピーク |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| A なし | 185.48 | 180.77 | 180.36 | 257.00 | 338.75 | 264.13 | 280.63 | 199.38 | 1064416 |
| B 数値 | 184.80 | 180.44 | 180.21 | 217.24 | 296.65 | 263.13 | 279.31 | 198.63 | 1068368 |
| C フィールド | 185.45 | 180.50 | 179.98 | 253.63 | 337.05 | 262.38 | 280.69 | 198.50 | 1078064 |
| D メソッド | 185.64 | 180.72 | 180.17 | 257.08 | 338.92 | 263.56 | 280.13 | 199.31 | 1064528 |
| E TypedArray | 185.20 | 180.53 | 180.22 | 257.65 | 337.37 | 236.88 | 273.94 | 191.69 | 1066688 |
| F 全件 | 184.99 | 180.43 | 180.25 | 192.05 | 234.30 | 236.31 | 274.31 | 190.56 | 1082560 |

A → F で起動 41.997 → 42.158 ms、直接呼出後 1036480 → 1053840 B。
HTTP 往復は ping 4626 → 4628、edit 4626.5 → 4637、num 4644 → 4643、
field 4735 → 4663.5、method 4815 → 4712.5 µs。
field と method は各64反復、配列は8195要素の加算。単独条件から組合せの寄与は分離できない。
全72 VM の結果検査と解放後0 Bを確認。試験ファイル撤去、8123待受なし、ジョブ0。
通常版 A a638e640860a2f0f に復帰し、B 8129cb807a61866b を復元。両 SHA-256 は試験前と一致。

### run 56（2026-12-24）TinyGL スケッチの初描画と ZClaw エージェント

build a42fcfe8f3370a1c（ブランチ claude/zclaw-tinygl、スロット A、CZ_ZCLAW 構成）を tryboot で導入。
同じビルドの probe.bin と agent.mjs、progress.mjs、sketch.mjs、gl.mjs、Sora.js も更新した。

`tests/device/tinygl.czb` は全項目 PASS。lib/tgl のスケッチを本物の V3D で描いたのは今回が初めて。
面の塗り、照明、奥行きは画像を目視で確認した。

| スケッチ | 三角形 | C のコード µs | bin + render µs |
| --- | ---: | ---: | ---: |
| cube.c | 12 | 27 | 108 |
| torus.c | 672 | 4834 | 285 |
| waves.c | 800 | 1806 | 201 |

ZClaw は「すべて許可」、推論は PC 上の qwen3.8-flash-next-sync-s（画像入力あり、LAN 内の一時サーバー）。
キー入力は `kbd matrix` で送った。各1回の試行で、成功率は測っていない。

- 新規作成「立方体の周りを球が公転する solar.c」: コンパイルエラーなし。画像を見て視点と軌道を直し、
  4回目の run_sketch で完了。143,666 トークン。
- 修復「2か所の綴りを壊した broken.c」: エラーの行番号から順に直し、立方体が見える状態まで到達。82,406 トークン。
  依頼していないライトと回転速度も変更した。
- Ctrl+O で zcode、F5 で全画面表示。30.6 fps。

修正: run_sketch が返す V3D の時間に待ちを含む `gpu_us` を使っていた。ソラの画面の描画中は約10倍に
増え、モデルは自分の変更で速くなったと誤解した。最後のフレームの bin + render に変更し、実機で 131 µs を確認。

未修正: 10秒後の確定処理と `czterm update` の状態確認が state.ini の読み書きで重なり、
state=committed の保存が -16 で失敗した。os.txt は新しいスロットを選んでおり、次の起動で確定し直す。

試験後は推論設定と試験用スクリプトを撤去。作業ツリー gl24 に solar.c と broken.c を残した。

### run 57（2026-12-24）ソラの実況とホームの差分更新

build 338828eb59124fc5（スロット B、CZ_ZCLAW 構成）を tryboot で導入し、約10秒後に committed を確認。
同じビルドの probe.bin と agent.mjs、chat.mjs、inference.mjs、Sora.js も更新した。
推論は run 56 と同じ PC 上のモデル。

- 「光を当てたドーナツが回る donut.c」: 1回の run_sketch で完了。2,920 三角形、30,436 トークン。
- ツールを呼ぶたびの実況がホームの吹き出しに出て、長い文は1行ずつ縦に送られた。最後の返答は80文字の指示を超えた。
- ホームの転送量: 作業中の約3秒で 28,644〜32,292 画素（画面全体は 54,400 画素）。
  画面が消えている間の3秒は 0。
- 日本語は OS のフォントで描く。ShapoGFX に同梱のフォントは ASCII のみ。

ZClaw 画面での実況（最初の実況の前にホームへ戻った）と、Fn+L / Fn+M の手動スクロールは QEMU だけで確認。
試験後は推論設定を撤去。作業ツリー gl24 に donut.c を追加した。

未解決: 片付けの最後の `version` が「platform」の行まで出て止まり、以後 USB コンソールが無応答になった（17:19 頃。
USB ポートは PC から見えたまま）。本体の操作はできたので、止まったのは USB コンソールだけ。原因は未確定。services/usb/acm.c の送信の復旧は
送信バッファが満杯のときだけ働くので、短い出力で完了通知が失われると止まったままになる疑いがある（未検証）。
同じ流れ（長文のスクロール中に画面が消灯し、復帰後に rm、ls、version）を QEMU で試したが再現しなかった。
run 34 にも USB だけが無応答になった例がある。

### run 58（2026-12-24）V3D→LCD の DMA 連鎖、QPU 詰め込み、スケッチ VM の内訳

9017f01d595179ab で動作中の端末に 13279221017b61ec、修正後の 9279c7d5654790c8（`-D CZ_SELFTEST_TGL`）を
順次入れて計測。手順は tests/device の dmachain、qpupack、earlyz、tinygl、tglparts。コア 250 MHz、V3D 250 MHz。

**DMA 連鎖（立方体、256 フレームの中央値）** SPI 41.67 MHz で 1 フレーム 21,100 µs。内訳はビニング 52、
描画 148、画素の送信 20,881 µs。空の画面の描画は 95 µs。送信中に次を描いても描画は 148 µs のまま、
フレームは 20,900 µs。二重バッファの利得は約 1%。CPU アイドル 99.9%。
`lcd hz 625`（62.5 MHz）では送信 13,923 µs、フレーム 14,100 µs、71.0 fps。このときパネルは真っ黒だった（run 59 で判明、修正）。

**QPU** 詰め込みで三角形 21,845 個の描画 6,677 → 6,580 µs、フラグメントのサイクル −30%。
レイトレース 1,955 → 1,714 µs。Early-Z は手前から描く重なりで 2,841 → 2,338 µs、stress では差なし。
Early-Z の画素比較は誤り 0。

**スケッチの CPU サイクル（1 フレーム、gcc / 機械語 / VM）**
シーン1 4,956 / 10,336 / 32,418、2 40,329 / 67,485 / 219,006、3 273,194 / 404,357 / 1,506,885、
4 633,051 / 943,323 / 3,483,157、7 1,586,234 / 2,621,096 / 12,790,035。シーン7の途中で CPU が 600 MHz から
約 1 GHz に上がったので、時間ではなくサイクルで比べる。シーン4の機械語は 27% が浮動小数点の結果待ち。
頂点 1 個（法線、色つき）は 140 / 211 / 596 サイクル。V3D 用メモリへの書き込みはそのうち 22 サイクルで、
キャッシュ側に溜めて写すと 31。

**直したもの（修正版で確認）**
* 背景色と Z の消去値が 1 フレーム遅れ、電源投入後の最初のフレームは空だった。描画リストで CLEAR_COLORS を
  TILE_RENDERING_MODE_CONFIG の前に移した。
* 先行書き込みの割り込みがほとんど届かず、`tgl show --fast` が 5.4 fps だった。DMA の割り込み線は動作中の
  ブロックの INTEN に従うらしく、短いブロックの直後に消える。PWM 待ちのブロックに INTEN を付けて 48.2 fps。

動作中だったカーネルを 2 回目の更新で上書きした（反対側のスロットだけ退避していた）。PC に残る同じビルドを
SHA-256 で照合して復元。9017f01d595179ab が B で動作、a0caef30811d8b03 が A。開始前とは A/B が逆。
コピーしたスケッチは撤去、Home、SD エラー 0。

### run 59（2026-12-24）62.5 MHz の目視確認と、DMA 連鎖の黒画面の修正

修正版は c390c5ffee5b99d1。計測前に両スロットを退避し、終了後に 9017f01d595179ab（B で動作）と
a0caef30811d8b03（A）へ復元。

**黒画面** DMA 連鎖の立方体は 41.67 MHz でも 62.5 MHz でもパネルに出ていなかった。フレーム数、所要時間、
画素の比較はすべて合格していた。`v3d dmaprobe 7` で CS を読み続けると、DONE は最初のバイトから 1 のまま、
TA は約 3 µs 後（4 バイト、約 9.6 MHz）に 0 になる。DONE を待っていたので RAMWR の送信中に DC が動いていた。
TA が 0 になるのを待つ形に変更。ホストのシミュレータも実測どおりの DONE と TA にし、旧コードでは失敗する。

**目視（人が確認）** 41.67 MHz の立方体、62.5 MHz のカラーバー、62.5 MHz の立方体がすべて正しく表示。
立方体の後に通常表示へ毎回戻る。長時間の連続表示と温度の影響は未確認。

**修正後の速度** 41.67 MHz は 21,150 µs、47.3 fps。62.5 MHz は 14,250 µs、70.3 fps。CPU アイドル 99.9%。
スケッチは 62.5 MHz で cube 70.7 fps、torus 70.1 fps（制限なし）。`tests/device/dmachain.czb` は、
waves.c の終了コード 1（連鎖を使わないときの正しい値）を期待値に書いていなかった 1 件だけ FAIL。スクリプトを修正した。

この結果から、標準の画素クロック `CZ_LCD_SPI_HZ` を 60 MHz（実際は 41.67 MHz）から 62.5 MHz に変更した。
乱れが出たときは `lcd hz 417` で次の再起動まで元の速さに戻せる。新しい標準値のカーネルは、まだ端末で起動していない。

### run 60（2026-12-24）OpenGL 1.x の 32 本を V3D で描き、Mesa の絵と比較

試験カーネルは a67174a551a43345 → 2000156d27f30f2e → b437ca99bfc6c592（最終）。計測前に両スロットを SD に退避し、
終了後に 338828eb59124fc5（B で動作）と a42fcfe8f3370a1c（A）へ復元。4 ファイルの SHA-256 が開始前と一致。
`/sd/system/update/state.ini` の「最後の更新」の記録だけは、試験カーネル b437ca99bfc6c592 のまま。

**結果** `tests/device/gl1.czb` は 34 コマンド 24 秒で PASS。最終版の絵は 32 本とも Mesa との比較に合格。
テクスチャ、半透明、霧、線、点、複数光源、表示リスト、頂点配列を含む。PC の模擬描画（`softgpu.c`）とは
15 本が全画素一致、残りの差は最大 61 画素（54,400 画素中）。examples の 4 本も差は最大 2 画素。
`v3d storetest`、`v3d panelcheck`（1 段より大きい差 0）、`v3d tri` も正常。

**最初の実行で見つけて直したもの（5 本が不合格だった）**
* 面の裏表が逆だった（arrays、t_shapes、t_twoside）。`GL_CULL_FACE` で表の面が消え、裏の面が残る。画面の Y が下向き
  なので Configuration Bits の bit 2（Clockwise Primitives）が必要。以前からの不具合で、閉じた立方体やトーラスでは
  目立たず、三角形数や画素数の検査にも出なかった。Mesa の vc4 も同じ設定。
* 線の位置（chart、t_lines）。頂点シェーダの FTOI は 0 の方向へ切り捨てるので、頂点が最大 1/16 画素だけ中央へ寄る。
  さらに、画素の中心がちょうど縁に重なるとき、このチップは左の縁を塗らず右の縁を塗る（OpenGL の実装の多くと逆）。
  線の頂点を 1/16 画素に丸めてから渡し、端も左へ 1/16 画素ずらした。`softgpu.c` も同じ規則にした。

**時間（12 フレームの平均、µs、スクリプト / bin / render）** teapot 8,071 / 160 / 368、terrain 7,955 / 254 / 618、
particles 5,394 / 1,094 / 2,312、t_lights 11,319 / 116 / 296、bounce 21,756 / 329 / 576、helix 48,944 / 702 / 1,248、
t_shapes 24,133 / 1,229 / 1,596。V3D ではなく CPU 側の頂点計算が上限になる。

**未確認** 絵はメモリに描いた結果の比較で、パネルに出した見た目は確認していない。GLUT プログラムのキー操作は QEMU だけ。

### run 61（2026-12-24）ZClaw・Shader Lab とのマージ後のカーネル

ZClaw 構成（`CZ_ZCLAW` + `CZ_ZCODE` + `CZ_CZGITFS`、マージ 14aad47）。67450b36ddd30dd9 で試験し、下の修正を入れた
d1b92df012be2880 で該当箇所を再確認。両スロットと `state.ini` を退避し、終了後に 338828eb59124fc5（B で動作）と
a42fcfe8f3370a1c（A）へ復元。4 ファイルの SHA-256 が開始前と一致。

* `tests/device/gl1.czb` は 34 コマンド 21.6 秒で PASS。32 本とも Mesa との比較に合格。
* ホーム（ソラ）、zcode、Shader Lab（4 コアで 62.1 fps）の画面を確認。`v3d panelcheck` は 1 段より大きい差 0、`v3d tri` も正常。
* `examples/zclaw/sketch.mjs` を `node` で実行。規則、関数一覧（354 個、13 KB）、GLUT のティーポットの試し描き、シェーダーを
  使ったときのエラー文が期待どおり。カーネルと SD の `/sd/oxide/probe.bin` は組なので、同じビルドのものに一時的に
  入れ替えた。合わないと `TamaGo image mismatch` になる。
* **直したもの** 再描画を要求しない GLUT プログラムは 1 回しか描かないのに、`tgl run` は最後の（何もしない）フレームの
  時間を返し、`bin_us` と `render_us` が 0 だった。`script_us` も待ちのフレームで薄まっていた。描いたフレームだけを数える。
  robot.c は bin 123 / render 181 µs、スクリプト 48 → 581 µs。
* 起動後の約 40 秒間にタイマー割り込みが数千〜1 万回まとまって入るが、元のカーネルでも同じ。

未確認: 実モデルとつないだソラによるスケッチの作成（規則を変えてから）、パネルの見た目。

### run 62（2026-12-24）頂点の受け付けを軽くする

OpenGL 1.x 対応で増えたスケッチの CPU 時間を戻した。試験用カーネル（`-D CZ_ZCODE -D CZ_SELFTEST_TGL`）を一時的に入れて
計測し、338828eb59124fc5（B で動作）と a42fcfe8f3370a1c（A）へ復元、SHA-256 が一致。

**サイクル（1 フレーム、gcc / 機械語 / VM）** `tgltest scenes`。CPU は 600 MHz と 1 GHz の間で動くので時間では比べない。

| シーン | gcc | 機械語 | 機械語 ÷ gcc | run 58 の機械語 |
|---|---|---|---|---|
| 1 | 5,100 | 16,900 | 3.3 | 10,336 |
| 2 | 40,800 | 97,700 | 2.4 | 67,485 |
| 3 | 228,400 | 413,000 | 1.8 | 404,357 |
| 4 | 528,400 | 949,700 | 1.8 | 943,323 |
| 7 | 1,614,400 | 3,391,800 | 2.1 | 2,621,096 |

* 頂点 1 個（法線、色つき）は gcc 140 → 77、機械語 211 → 146 サイクル。三角形 1 枚ごとの `glBegin`/`glEnd` は 223 / 471。
* `tgl run --frames 60` の `script_us`（変更前 → 後）: cube 26 → 15、torus 2,531 → 1,694、waves 498 → 386、v3dbench 34 → 27。
* `tests/device/gl1.czb` は 34 コマンド PASS、32 本とも Mesa との比較に合格。
* **直したもの** `glEnd` までに揃わなかった三角形や四角形の頂点が残り、次の `glBegin` の図形に混ざっていた（前からの不具合）。
* **直したもの** `czterm.py put` と `update` は、長さが 512 の倍数で 4,096 の倍数でないファイルの最後を届けられず、10 秒で
  失敗していた。USB の短いパケットが来ないため。最後の 1 バイトを分けて送る。512、3,584、8,192 バイトで確認。

### run 63（2026-12-24）スケッチが持ち込む GLSL シェーダーを QPU で動かす

`tglFragmentShader()` で GLSL を端末上で QPU 命令にコンパイルし、全画面を描く。試験用カーネル（`-D CZ_ZCODE -D CZ_SELFTEST_TGL`、
e5f7339c57303323 から f1a61bad7425b840 まで数版）を一時的に入れ、338828eb59124fc5（B で動作）と a42fcfe8f3370a1c（A）へ復元、
SHA-256 が一致。置いた試験ファイルは削除した。

**時間（320 x 170、render）**

| シェーダー | 命令数（語） | 1 枚 |
|---|---|---|
| `examples/tinygl/shader.c`（溶け合う球、影、床） | - | 32.2 ms（約 30 fps） |
| `march.glsl`（球と床、70 歩） | 509 | 11.8 ms |
| `fbm.glsl`（ノイズ 5 段） | 492 | 9.9 ms |
| `plasma.glsl` | 84 | 0.46 ms |
| 上限すれすれ（sin を 900 回） | - | 235 ms |

QPU 使用率は 95〜100%、CPU の C コードは 1 µs ほど。上限を超えるものはコンパイル時に断る。V3D はその後も正常（`v3d tri`、cube）。

**CPU の計算との比較** `tgltest shaders`。上の 3 本は 16 画素に 1 画素を比べて、1/31 を超える差は 0。乱数で作った 57 本は、51 本で差が画素の 2% 以下。
残る 6 本のうち 2 本（4、52）は下の 13 ビットの誤差を拡大する式で、PC で同じ大きさの誤差を入れても同じくらい崩れる。
13 と 53 はループで値が桁あふれする。7 と 21 も増え続ける式だが、個別には確かめていない。

**測ったこと**
* 補間された varying は大半の画素で 1/512 画素より大きくずれる。`gl_FragCoord` を使う `fract()` や乱数が崩れるので、整数に
  丸めてから 0.5 を足すようにした。`mainImage()` の引数だけ丸める前の値を渡していた誤りも、PC のテストに同じずれを入れて見つけた。
* FADD と FMUL は 0 の方向へ切り捨てる。SFU（1/x、1/√x、exp2、log2）の相対誤差は約 1.5e-4（13 ビット）。
  整数の割り算は商が大きいと 1 ずれるので、補正を 1 段増やした。補正後は約 1,200 万までの整数で CPU と一致。
* FTOI は 32 ビットを超えると飽和せず、下位 32 ビットを残す。

**未確認** パネルの見た目（絵はメモリから読んだ）、`f1a61bad7425b840` より後の変更（自己テスト側の計算だけ）、`tests/device/shader.czb` の形での通し実行（中身は個別に実行した）、実モデルにシェーダーを書かせること。

**普段使いへの導入** ZClaw 構成の 044ca6edf29a3d55 を A スロットに入れた（B は 338828eb59124fc5 のまま）。組の `probe.bin` は
`/sd/oxide/044ca6.bin` にも残した。ホーム、`sketch.mjs` からの例のスケッチ（C 1 µs、V3D 32.6 ms）とエラー文、`v3d tri` を確認。
21 MB の `probe.bin` を端末内の `cp` で置くと 60 秒を超え、czterm の時間切れの後に再起動して壊した（`TamaGo image mismatch`）。
`czterm.py put` で直接送れば 52 秒で済み、SHA-256 も確かめられる。


### run 64（2026-12-24）ZClaw と Sync Strata でシェーダーを作り続ける

PC 上のモデル（Sync Strata、画像入力あり）で ZClaw のエージェントを PC 側で繰り返し動かし、見つかった問題を直してから実機で通した。
ZClaw 構成の cb12221ae30b5fca から後の数版を B スロットに入れて確認。最後は 025d9b7555f8ec02 が B で動作、A は 044ca6edf29a3d55 のまま。
推論は LAN 内の一時サーバーと使い捨ての鍵。試験後に設定とサーバーを撤去した。

**時間（320 x 170、30 フレーム、render）**

| スケッチ | 実機 | PC の見積もり |
|---|---:|---:|
| 炎（ノイズ 4 段） | 2.8 ms | 2.8 ms |
| 雪（6 層） | 3.8 ms | 4.1 ms |
| 溶岩ランプ | 4.7 ms | 4.9 ms |
| 雨の窓 | 16.2 ms | 13.7 ms |
| メンガーのスポンジ | 22.7 ms | 23.3 ms |
| 球 3 個、影、床 | 29.6 ms | 30.1 ms |
| `examples/tinygl/shader.c` | 30.4 ms（run 63 は 32.2 ms） | 32.9 ms |

`mainImage()` の途中の `return`、ハート、球 3 個の絵は PC の計算と全画素で一致（差 16/255 以内）。`sin()` で作る乱数を使う炎と惑星は模様の配置が変わる。

**実機の ZClaw** 「夜の炎」は 5.6 ms、「鼓動するハート」は 0.43 ms のシェーダーになり、30 fps で再生できた。各 1 回の試行。

**直したもの**
* `return` の後の書き込みが `out` の値を壊す誤り（ad179ff に含まれる）。
* 消灯からの復帰直後に押したキーと、ソラの作業中に暗くなった画面で押したキーが入力になる。消灯中の 2 連打が入力欄に残らないことを
  実機で確認。暗い段階のほうは QEMU の自己テストだけ。
* 完成したスケッチを見る方法が分かりにくい。ZClaw で空のまま Enter を押すと再生する。
* JavaScript の `Date` が UTC だったので、ソラの時計が 9 時間遅れ、夜も昼の空だった。`time.tz_offset_min` を使う。実機で 22 時台と夜空を確認。

**操作の失敗** 最初の導入の前に取ったはずの B スロット（338828eb59124fc5）の控えが、Git Bash の `/sd/...` のパス変換で失敗していた。
気付かずに上書きしたので、このビルドは戻せない。Git Bash から czterm を使うときは `MSYS_NO_PATHCONV=1` を付け、控えの大きさを見てから更新する。

**未確認** 暗い段階のキー（実機）、ホームでの F5、エディタの GLSL の補完と着色（QEMU だけ）、パネルの見た目（利用者は炎を見ている）。

### run 65（2026-12-24）入門アプリ「できること」

ZClaw 構成の eb19082031955743 を B スロットに入れ、`tour.app` を `czterm.py install` で導入。A は 044ca6edf29a3d55 のまま。
推論は run 64 と同じ LAN 内の一時サーバーと使い捨ての鍵で、試験後に設定とサーバーを撤去した。

* 炎は 2.72 ms、立方体 7 個は 0.08 ms（render）で、どちらも 30 fps。エディタで開いた炎も F5 で同じ速さ。
* Python のページ（550 点のマンデルブロ集合）は 37 ms。
* 定型文「鼓動するハートをシェーダーで描いて」を選ぶと `/wt/tour` ができ、ソラが `heart.c` を完成。Enter で再生（0.51 ms、30 fps）。
  最も大きくなる瞬間は画面からはみ出す。「あなたは何ができるの？」にも返答した。各 1 回の試行。

**QEMU で見つけて直したもの** 初めて ZClaw を開くとき、画面と作業係が同時にコンパイルを始め、画面側が「esbuild busy」で開かなかった。
コンパイラが空くまで待つようにした。

**未確認** 音の項目、本体の状態、キーの一覧（実機。QEMU では確認）、パネルの見た目。

### run 66（2026-12-24）推論サーバーの設定画面と Responses API

ZClaw 構成の 26533325fd8f905c を B スロットに入れ、`chat.mjs`、`inference.mjs`、`connect.mjs` を更新。A は 044ca6edf29a3d55 のまま。
推論は PC の一時的な Sync Strata（会話を保存しない）の手前に、会話を覚える試験用の中継を置いた。使い捨ての鍵で、試験後に撤去した。

* 設定画面で接続先を打ち込み、鍵なしの 401、鍵の入力と HTTP の確認、モデルの一覧からの選択、Responses への切り替え、接続テスト（差分送信: 使えます）、
  Chat Completions での接続テスト、設定の削除まで動いた。`connect.mjs` の初回はコンパイルで約 10 秒待つ。
* 会話の 2 回目は新しい発言 1 件だけを送った（211 バイト。全体なら 841 バイト）。
* 「鼓動するハートをシェーダーで描いて」は 6 回の推論で完成。送信は合計 497 KB。2 枚の画像 440 KB を除くと 57 KB で、うち 7.4 KB × 6 はツールの定義。
  Chat Completions の方式（毎回、最新の画像 1 枚を含む全体）で同じ内容を送ると約 780 KB（計算値）。各 1 回の試行。

**見つけたもの** 起動 10 秒後の確定で `state.ini` の書き込みが -16（使用中）になり、「試用中」の表示が残った。同時に `czterm.py` から
`update status` を読んでいたためと思われる。`os.txt` は切り替わっており、次の起動で確定した。コードは直していない。

**未確認** OpenAI の本物のサーバー、HTTPS での鍵、サーバーが会話を忘れたときの再送（PC の試験だけ）。

### run 67（2026-12-25）推論サーバーを複数登録、4 社に対応

ZClaw 構成の 8a3697b3319808d4 を B スロットに入れ、`chat.mjs`、`agent.mjs`、`make.mjs`、`inference.mjs`、`connect.mjs` を更新。A は 044ca6edf29a3d55 のまま。

* 最初は 4 社とも HTTPS でつながらなかった（`ERR_TLS_TRUST_STORE`）。SD に `/tools/node/ca.pem` がなかったため。
  PC の Ubuntu の `ca-certificates`（20260816）から `lib/node/ca.py` で 117 件を作って置いた。`connect.mjs` はこの場合の理由を表示するようにした。
* 無効な鍵で OpenAI、Anthropic、Google Gemini、OpenRouter の一覧と接続テストを試し、OpenRouter の一覧（鍵が要らない）のほかは、
  どれも「鍵が違う」（401、Gemini は 400）まで届いた。
* 設定画面で OpenRouter を追加し、一覧を `haiku` で絞り込み、選ぶと使用中になった。接続テストの 401、一覧、削除まで動いた。設定は残していない。

**見つけたもの** run 66 と同じ `state.ini` の書き込み失敗（-16）が、`czterm.py update` が確定を待つあいだにまた起きた。再起動で確定した。コードは直していない。

**未確認** 有効な鍵での会話、差分送信、ツールの呼び出し、画像（4 社とも。QEMU と PC の模擬サーバーだけで試した）。

### run 68（2026-12-25）4 つの通信方式での会話と作品作り

run 67 と同じ 8a3697b3319808d4 で `connect.mjs` だけを更新。相手は PC の一時的な Sync Strata（ローカルのモデル）。Chat Completions と Messages は
Sync Strata 自身の実装、Responses と Interactions は会話を覚える試験用の中継。使い捨ての鍵で、試験後に設定と一緒に撤去した。

* 接続テストは 4 方式とも成功。Responses と Interactions は「差分送信: 使えます」。
* 設定画面で Messages、Interactions の順に切り替え、どちらでも会話できた。Interactions の 2 回目は新しい発言 1 件だけを送った。
  この版では接続先を切り替えると会話が新しくなった（run 69 で変更）。
* Messages で「回る星をシェーダーで」は 3 回の推論で完成（画像 1 枚を含む）。続けて Interactions で「星を赤く」は 7 回、最初のほかはすべて差分。
  再生は 30 fps、V3D 22%。
* Interactions の差分は 1 回 17 KB で、ほとんどが毎回送る指示とツールの定義。画像のある回は 238 KB。

**直したもの** 接続テストでモデルが試験用のツールを呼ぶと、結果を返さずに次を送っていた。本物のサーバーではエラーになる形なので、結果を返すようにした。
`Date.now()` は 1 秒刻みなので、所要時間は `performance.now()` で測る。

**未確認** OpenAI、Anthropic、Google Gemini、OpenRouter での有効な鍵の会話。Anthropic のスレッド機能（Sync Strata にはなく、毎回すべて送った）。

### run 69（2026-12-25）サーバーを切り替えても会話が続く

ZClaw 構成の 0312ee95c8e84a2a を B スロットに入れ、`chat.mjs` を更新。A は 044ca6edf29a3d55 のまま。相手は run 68 と同じ一時的なサーバー。

* Responses で名前を教え、Messages、Interactions、Chat Completions、Responses の順に切り替えて聞くと、どれも名前を答えた。
* 切り替えた直後はそれまでの会話をすべて送り（Interactions で 5 件）、同じサーバーでの次の発言は新しい 1 件だけを送った。

**直したもの** モデルが何も言わずに終えると「接続失敗」と出ていたので、「返事が空だったよ」と分けた（実機では 1 回だけ起き、直したあとの表示は未確認）。

### run 70（2026-12-25）シェーダーの描画先と `sampler2D`（墨の一滴、月と水面）

`-D CZ_SELFTEST_TGL` の c1a1ec4a3f294444（未コミットの作業版）を B スロットに入れ、`tests/device/target.czb` を実行。終了後、B は 0312ee95c8e84a2a に戻した。
A は 044ca6edf29a3d55 のまま。`/sd/gl` に置いた試験用のファイルは消した。

* RGBA8888・T 形式への保存、320×192・96×32・32×192 の全画素の位置、四隅の色、範囲外の読み取り（端の色）、線形補間、4 枚同時の読み取りは最初から正しかった。
* `ink.c`（64×64 の 2 枚を交互に使う）を 1、8、64 ステップ進め、同じ計算の C と全画素を比べると、4 成分とも差は最大 1/255。
* テクスチャを使わない既存のシェーダーは変わらない（`shader.c` は 30.1 ms、CPU との比較も run 63 と同じ基準で合格）。

| スケッチ | 描画パス 1 フレーム | V3D の使用率 |
|---|---|---|
| `ink.c`（64×64 を 1 ステップ + 画面全体の表示） | 0.57 ms | 12% |
| `moon.c`（画面全体） | 4.2 ms | 91%（待たずに 216 fps で描いたとき） |

**見つけたもの** QPU が小数を 8 bit に詰める計算は四捨五入ではなく、`floor(256 v + .5 - floor(4 v) / 4)` だった（1/32 刻みで 0〜254 を測定）。最大で 1/4 段多く、
1 回なら見えないが、前の絵から次の絵を作ると積もる。最初の版は 64 ステップで墨の合計が 6〜17% 増え、最大 34/255 ずれた。

**直したもの** テクスチャを読むシェーダーは、詰める前に自分で四捨五入する（1 成分 7 演算）。`(n + 1/4) / 256` では n = 255 がちょうど境目になり、
65 回の複写で 255 が 191 まで減ったので、`(n + 3/8) / 256` にした。これで 65 回の複写でも 1 画素も変わらない。

**未確認** LCD に出し続けたときの見た目と消費電力（画像は `tgl run --shot` で確認）、`tgl.direct=1` との併用、実機での V3D の停止からの復帰。

### run 71（2026-12-25）描画先を使うスケッチの負荷と、パスの前後処理の削減

同じ `tests/device/passbench.c` を、変更前の c1a1ec4a3f294444 と変更後の 22f5fc9538a3386f（どちらも未コミットの作業版）で実行。CPU は 1000 MHz。
終了後、B は 0312ee95c8e84a2a に戻した。A は 044ca6edf29a3d55 のまま。置いた試験用のファイルは消した。

| 1 フレームの内容 | 変更前 | 変更後 |
|---|---|---|
| テクスチャを使わないシェーダーで画面全体 | 204 µs | 184 µs |
| 64×64 を読んで画面全体 | 522 µs | 428 µs |
| 64×64 を 1 ステップ + 表示 | 662 µs | 535 µs |
| 64×64 を 4 ステップ + 表示 | 1011 µs | 854 µs |
| 64×64 を 16 ステップ + 表示 | 2408 µs | 2132 µs |
| 320×192 を 1 ステップ + 表示 | 1718 µs | 1592 µs |

1 パスあたり 11〜26 µs、表示が約 100 µs 短くなった。どれも転送と LCD への出力を含まない（`tgl run`）。

**変えたこと** 検査済みのシェーダーを 4 本まで置いたままにし、切り替えのたびの検査と複写をなくした。キャッシュされないメモリへのキャッシュ操作と、
リスト全体の 0 埋めをやめた。テクスチャを読むシェーダーを画面に出すときは、バイトへの四捨五入（1 成分 7 演算）を省いた版を使う。描画先に描くときは省かない。
`tests/device/target.czb` は合格のまま（65 回の複写で全画素一致、墨は 64 ステップで最大 1/255）。

LCD に出し続けたとき（`tgl show FILE 4 --live`、約 30 fps、変更後だけ）:

| スケッチ | CPU / フレーム | CPU の空き | V3D |
|---|---|---|---|
| `moon.c` | 1.34 ms | 95.9% | 3.5 ms |
| `ink.c` | 2.72 ms（うち 1.54 ms は `draw()` で、C での検算を含む） | 91.7% | 0.51 ms |
| `cube.c` | 1.36 ms | 95.8% | 0.09 ms |
| `cube.c`（DMA チェーン） | - | 99.9% | - |

CPU の負荷のほとんどは、絵を LCD へ送るまでの処理（複写、比較、バイト順の変換）。シェーダーやパスのあるフレームは DMA チェーンに乗らない。

**未確認** 変更前の LCD 表示中の負荷（`--live` は変更後のカーネルにしかない）、消費電力、長時間の動作。`ps` の CPU 時間は 100 フレームの差から求めるため数十 µs の誤差がある。

### run 72（2026-12-25）V3D の絵を複写せずに LCD へ送る

カーネルは 3996f821b87c6377（未コミットの作業版）。CPU は 1000 MHz、画素クロックは 62.5 MHz。終了後、B は 0312ee95c8e84a2a に戻した。
A は 044ca6edf29a3d55 のまま。置いた試験用のファイルは消した。

`tests/device/passlive.czb`、同じカーネルで `--live`（直接）と `--copy`（従来の経路）を比較。約 30 fps:

| スケッチ | CPU / フレーム（従来） | CPU / フレーム（直接） | CPU の空き |
|---|---|---|---|
| `moon.c` | 1357 µs | 73 µs | 95.9% → 99.8% |
| `cube.c` | 1378 µs | 73 µs | 95.8% → 99.8% |
| `ink.c` | 2745 µs | 1594 µs（うち `draw()` 1523 µs） | 91.6% → 95.1% |

制限なし（`--fast`）では `moon.c` が 137 → 71 fps に下がる。直接送信は毎回全画面を送るため、SPI の速さ（1 枚 約 14 ms）が上限になる。
従来の経路は変わった行だけを送る。SPI のエラーは 0。

**バイト順** V3D の絵は下位バイトが先、パネルは上位バイトが先。RAMCTRL（B0h）の ENDIAN でパネル側に入れ替えさせた。データシートはこの設定を
パラレル接続用としているが、SPI でも効いた。**目視（人が確認）** `tests/device/bars.c` の色の帯、階調、動く四角を両方の経路で約 5 秒ずつ交互に表示し、
違いも乱れもなかった。

**重ね表示** トーストが出ている間の 51 フレームは従来の経路になり、消えた後の 99 フレームは直接送信に戻った。

**未確認** zcode のプレビュー画面からの使用（`tgl show --live` は同じ関数を使う）、表示中のスリープと復帰（ホスト試験のみ）、消費電力、長時間の動作。

### TinyGL の非同期コンパイルと春江花月夜

実機の試験ビルド a46f5dd778108fc7 で協調スレッド化し、扁舟→相思が20.8から28.7 fpsに改善。QPU命令の並べ替え時に最大約263 msの停止が残ったため、b84d82f5b1493470 で長い非同期ジョブの並べ替えをワーカーに委譲。同一ビルドで同期版20.8、先読み版30.5 fps。先読み中に2枚で終了する試験を2回実行し再起動できた。ドライバ用とは別の作業領域で BSS が1,104,256バイト増えた。長い並べ替えはプールの目安5 msを超え得る。詳細は[実機比較](../examples/zclaw/avatar/sketch/README.md)。消費電力、他のワーカー負荷との競合、等速30分は未測定。

### B3 ウサギの会話画面

スロットAの確定済みビルド `6952920d5b415cfd` で、`557a9ca` のB3と共有描画コードを一時導入した。実機の旧エントリはB1専用なので、試験中だけB3を選ぶエントリに差し替え、端末内で4秒ごとに表情を切り替えた。USBで取得した画面で全9モーション・12表情を確認。各表情の取得時に直近約1秒のCanvasコールバック頻度は15 fps。LCDの実表示頻度や瞬間的な最低値は未測定。

A03・A09・A11の撮影姿勢では肘を横断する線が消え、laughとshockの口に上下の突起は見えなかった。旧カーネルでは背景の網点が十字形になる。新しい楕円描画の実機検証は未実施。カーネルは変更せず、試験終了後に元のSora.jsとキャッシュを復元してSHA-256一致を確認し、試験ファイルを削除した。
