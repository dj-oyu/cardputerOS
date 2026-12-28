# 軽さと電池持ちの実測（Benchmark）

Cardputer Zero には標準で Linux が入っていますが、CardputerOS は Linux を使わないベアメタル OS です。
「軽くて電池持ちが良い」ことを数字で確かめるため、CardputerOS を Cardputer Zero と同じ SoC
（BCM2837、512 MB）の QEMU で実機用ドライバの経路のまま動かして測りました。Linux は起動して比べることは
しておらず、同じ SoC 向け Linux（Alpine Linux の linux-rpi）のファイルを調べただけです。

再現方法:

```sh
python3 tools/build.py -B build/hwtest -j8 -D CZ_FORCE_PLATFORM_HW
python3 tools/mkimage.py --emu -B build/hwtest
python3 tools/bench/linux_vs_cz.py --linux-dir <alpine-rpi を展開したディレクトリ> \
    --cz-kernel build/hwtest/kernel8.img --cz-sd build/hwtest/sd.img --window 30
```

## 結果（2026-12-19）

## CardputerOS, measured (QEMU raspi3ap = BCM2837, 512 MB; real-hardware driver paths)

| | value |
|---|---|
| Boot to shell prompt (host wall time, incl. QEMU start) | 0.13 s |
| RAM in use after boot (heap + kernel text/data/bss) | 2.7 MiB |
| Interrupts (CPU wakeups) per second, idle, display on (status-bar clock) | 2.03 |
| Interrupts (CPU wakeups) per second, idle, display asleep | 0.17 |
| Threads | 14 |
| Boot image (kernel8.img, everything included) | 1.16 MiB |

Window 30 s.

## Linux for the same SoC, static (Alpine linux-rpi 6.18.68-0-rpi)

| | value |
|---|---|
| Kernel Image | 23.1 MiB |
| initramfs | 6.7 MiB |
| Kernel modules (modloop) | 49.6 MiB |
| Total before any userland | 79.4 MiB |
| Tick | HZ=250, NO_HZ_IDLE=yes |

## 読み方

- **イメージの大きさ**: CardputerOS は WiFi・BT・SSH・音楽デコーダ・GUI まで全部入りで 1.2 MiB。
  同じ SoC 向けの Linux は、ユーザーランドなしのカーネルとモジュールだけで約 79 MiB あります。
- **RAM**: 起動後の使用量は 2.7 MiB で、512 MB のほとんどが空いています。
- **CPU の起床回数**: 画面オフで放置すると割り込みは毎秒 0.17 回（約 6 秒に 1 回）。
  CPU はほぼずっと WFI で寝ています。画面オンでは、ステータスバーの時計の 1 秒更新などで毎秒約 2 回です。
  Linux も NO_HZ_IDLE（アイドル時は tickless）ですが、HZ=250 のカーネルに多数のカーネルスレッドと
  デーモンが加わります。
- **起動**: QEMU の起動を含めて 0.13 秒でシェルが使えます。実機では、これに GPU ファームウェアの
  約 2 秒が加わります。
- **注意**: QEMU での測定です。実際の消費電流（mA）は実機でテスターを使って測る必要があり、
  [HW_BRINGUP.md](HW_BRINGUP.md) の最後の項目にしてあります。

## リンク済み頂点・フラグメントシェーダーの実機比較

Cardputer Zero、通常版 e92bcd0b99e7188e の `webgltest native` を5セット実行した。
128×96、RGB565、オフスクリーン。各ケースは行列変換で画面の中央96×72に四角形を描く。
2三角形、6頂点、32バイトストライドの同一VBOを使い、CPU評価とQPU描画を交互に実行。
CPU評価時も三角形の被覆判定にはV3Dを使う。テクスチャとdiscardは深度テストと深度の書き戻しを含む。
最初の1組を除く9組の中央値を求め、さらに5セットの中央値を採用した。
描画時間はクリア開始から描画完了まで。プログラム作成・コンパイル・リンクは別計測し、
画素比較、コンソール出力、LCD転送は描画時間に含めていない。クロックは固定していない。

| ケース | 作成〜リンク µs | CPU評価 µs | QPU描画 µs | 時間比（CPU/QPU） |
|---|---:|---:|---:|---:|
| 単色 | 604 | 13,913 | 2,002 | 6.95 |
| グラデーション | 635 | 17,272 | 2,001 | 8.63 |
| 2×2テクスチャ | 576 | 18,786 | 2,399 | 7.83 |
| 条件付きdiscard | 586 | 14,661 | 2,389 | 6.14 |

ウォームアップを含むQPU側200描画で全てVBOを直接参照した。CSは82語、VSは85語、
FSは表の順に25、38、35、33語。グラデーションは各セット122,880画素比較中25,940画素で
差があり、全てRGB565各成分で1段階以内。他3ケースは色が完全一致した。深度は背景・破棄部分の1と
描画部分の0.5を許容差0.00001で確認し、不一致0。頂点数が多い場面や画面転送を含むアプリ全体の
性能は測定していない。
