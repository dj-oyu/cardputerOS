# CardputerOS hardware check - runs once per boot when this file is on the
# card as /system/hwcheck.sh.  Output: /system/logs/hwcheck.txt, kernel log:
# /system/logs/boot.log (saved every 0.5 s while this runs).  Leave the
# device alone for 4 minutes.  Delete this file to switch the check off.
# One shell command per line, '#' comments.  "# timeout N": a step still
# running after N seconds is reported as TIMEOUT and the check goes on.
# timeout 30
version
hwinfo
uptime
free
ps
power
power ioe
power trim
battery
date
sdinfo
df
lcd
kbd
audio
audio codec
dwc2
dwc2 probe
usb
update status
# who wakes the CPU: 10 s, screen on, nobody typing
wakeups
sleep 10
wakeups
# radios (Bluetooth on UART0, WiFi on SDIO), each step max 60 s.
# "wifi test" powers the radio without saving wifi.enabled.
# timeout 60
bt on
bt
bt scan 5
bt off
wifi debug 2
wifi test
wifi debug 0
wifi status
ps
# screen asleep after 60 s without keys: wake-ups while sleeping
# timeout 100
sleep 75
wakeups
sleep 20
wakeups
power
battery
