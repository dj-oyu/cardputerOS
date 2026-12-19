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
