CardputerOS @VERSION@ - SD card
==============================================================================

CardputerOS is a small bare-metal operating system for the M5Stack Cardputer
Zero (Raspberry Pi CM0). No Linux: the Raspberry Pi boot firmware on this card
loads kernel8.img and CardputerOS takes over the machine.

Files on this card
  bootcode.bin, start_cd.elf, fixup_cd.dat   Raspberry Pi boot firmware (Broadcom
  start.elf, fixup.dat, LICENCE.broadcom     licence, see LICENCE.broadcom)
  config.txt              firmware settings (64-bit, 16 MB GPU memory, power saving)
  kernel8.img             CardputerOS (kernel slot A)
  kernel8b.img            kernel slot B (after the first update)
  os.txt                  selects the slot; tryboot.txt = one-time trial boot
  firmware/brcm/          WiFi (CYW43436) and Bluetooth firmware, firmware/licenses/
  system/settings.ini     settings (brightness, sleep timers, volume, WiFi, SSH ...)
  system/ssh/             SSH host key (created on first boot) and authorized_keys
  apps/                   apps that are not part of the OS (*.app): add or delete
  music/                  put .mp3 / .flac / .wav files here (sample tracks are CC0)

First steps
  * Power on. The launcher appears after about 2-3 seconds.
  * Arrow keys = Fn + F (up) / Z X C (left, down, right). Enter opens, Esc goes back.
  * The SSH server is enabled: any user name, password "cardputer".
    CHANGE THE PASSWORD in Settings (or edit system/settings.ini: ssh.password=...)
    or disable SSH (ssh.enabled=0). For key login copy your public key to
    system/ssh/authorized_keys.
  * WiFi: Settings > WiFi, pick a network (the radio switches itself off after
    2 minutes when no saved network is around).

Updating (over USB, fail-safe):
  * Set the USB switch to Slave, connect the right USB-C port to your PC, open
    the USB app and choose "Connect to PC": the card appears as a drive.
  * Copy cardputeros-<version>-update.czu onto it, eject the drive.
  * The device offers the update, installs it into the other kernel slot and
    tries it once; it is kept only if it boots. Settings in system/ survive.
  * Without USB: copy the .czu with a card reader instead; the device offers it
    at the next boot.
Recovery: os.txt selects the kernel (kernel=kernel8.img = slot A,
kernel=kernel8b.img = slot B). Edit it on a PC to go back to the other slot.

Documentation: README.md, docs/USAGE.md and docs/FLASHING.md in the CardputerOS source tree.

----------------------------------------------------------------------------
CardputerOS は M5Stack Cardputer Zero (Raspberry Pi CM0) 用の軽量ベアメタル OS です。
Linux は使いません。電源を入れると約 2〜3 秒でランチャーが表示されます。
時刻は日本時間 (JST) に設定済みです (設定 > Date & time で変更可)。
  * 矢印キー = Fn + F (上) / Z X C (左・下・右)。Enter で起動、Esc で戻る
  * SSH は有効 (ユーザー名は任意 / パスワード cardputer)。必ず設定アプリか
    system/settings.ini の ssh.password を変更してください。
  * OS に含まれないアプリ (*.app) は apps/ フォルダへ。追加・削除に OS の更新は不要です。
  * 音楽ファイル (.mp3 .flac .wav) は music/ フォルダへ。
  * 設定は system/settings.ini に保存されます。更新時は kernel8.img だけ差し替えます。
