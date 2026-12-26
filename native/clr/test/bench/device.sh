#!/usr/bin/env bash
# Runs passes of the comparison in the app on a real Android system: there both engines have the Wine
# and the translator that a player has. Usage: device.sh INPUT_FOLDER RESULTS_FOLDER compare|endure|endure-theirs|ending|leave|leave-theirs
set -uo pipefail
input=$1 results=$2 what=$3
here=$(dirname "$(realpath "$0")")
mkdir -p "$results"
package=app.gamedeck
launch=0
device() { timeout 180 adb -s localhost:5555 "$@"; }
on() { device shell "$@"; }
as_app() { on "run-as $package sh -c '$1'"; }
said() { as_app "cat files/wine/prefix/drive_c/gamedeck-test.log" 2> /dev/null | tr -d '\r'; }

docker run -d --name android --privileged -p 5555:5555 redroid/redroid:14.0.0_64only-latest \
  androidboot.redroid_gpu_mode=guest androidboot.redroid_width=1280 androidboot.redroid_height=720 > /dev/null
for _ in $(seq 120); do
  adb connect localhost:5555 > /dev/null 2>&1
  [ "$(on getprop sys.boot_completed 2> /dev/null | tr -d '\r')" = 1 ] && break
  sleep 2
done
on settings put global hidden_api_policy 1
on svc power stayon true
on settings put secure immersive_mode_confirmations confirmed
device install -g "$input/app-checked.apk" || exit 1
as_app "mkdir -p files/test files/settings"
tar -C "$input/passes" -cf "$results/passes.tar" .
device push "$results/passes.tar" /data/local/tmp/ > /dev/null
rm "$results/passes.tar"
# The app may open that file but not list the folder.
as_app "tar -C files/test -xf /data/local/tmp/passes.tar" || exit 1
# Our translator is asked for by its name, and the log has to show that it was there.
echo '{"program":null,"screen":"AUTO","frameLimit":"GAME","controls":"GAMEPAD","touch":"DIRECT","startSteam":false,"translator":"OWN"}' > "$results/0.json"
device push "$results/0.json" /data/local/tmp/0.json > /dev/null
as_app "cp /data/local/tmp/0.json files/settings/0.json"

failed=0
run() { # name, program and arguments, the most minutes
  launch=$((launch + 1))
  on am force-stop $package
  as_app "rm -f files/wine/prefix/drive_c/gamedeck-test.log"
  on "am start -n $package/.play.GameActivity --el launch $launch --es program 'Z:\\data\\user\\0\\$package\\files\\test\\$2' --es variables 'WINEDEBUG=err+all,+loaddll'"
  for n in $(seq $(($3 * 6))); do
    sleep 10
    said | grep -q '^passes begun' && break
    # The first start gets the runtime and sets Windows up.
    [ "$n" -gt 60 ] && ! on pidof $package:game > /dev/null && break
  done
  said > "$results/$1.log"
  as_app "cat files/wine/wine.log" > "$results/$1.wine.txt" 2>&1
  device logcat -d > "$results/$1.logcat.txt"
  echo "== $1"
  grep -v '^result\|^ended' "$results/$1.log" | tail -300
  local ours fex
  ours=$(grep -c 'loaddll:.*gamedeckcpu64' "$results/$1.wine.txt") fex=$(grep -ci 'loaddll:.*\(libarm64ecfex\|xtajit\)' "$results/$1.wine.txt")
  echo "$1: our translator was loaded $ours times, another one $fex times"
  [ "$ours" -gt 0 ] && [ "$fex" = 0 ] || failed=1
  grep -q '^passes begun [1-9][0-9]*, ended [1-9][0-9]*, stood still 0, hung at their end 0, broken off 0$' "$results/$1.log" || { echo "$1: not every pass came to its end"; tail -30 "$results/$1.wine.txt" | cut -c1-200; failed=1; }
}

if [ "$what" = endure ]; then
  run endure "passes.exe|endure|45|3|ours" 65
elif [ "$what" = endure-theirs ]; then
  run endure-theirs "passes.exe|endure|45|3|theirs" 65
elif [ "$what" = leave ]; then
  for engine in ours theirs; do run "leave-$engine" "passes.exe|leave|25|3|$engine" 35; done
elif [ "$what" = leave-theirs ]; then
  run leave-theirs "passes.exe|leave|45|3|theirs" 55
elif [ "$what" = ending ]; then
  run ending "ending.exe|40|4|C:\\gamedeck-test.log" 60
else
  run compare "passes.exe|compare" 45
  # A phone has far less memory left than this computer, so something else takes the rest of it.
  sudo swapoff -a
  for left in 1574 800; do
    rm -f taken
    python3 -c '
import sys, time
free = next(int(line.split()[1]) for line in open("/proc/meminfo") if line.startswith("MemAvailable")) >> 10
rest = [b"\1" * (1 << 20) for _ in range(max(free - int(sys.argv[1]), 0))]
print("taken", flush=True)
time.sleep(3600)' $left > taken &
    holder=$!
    until grep -qs taken taken || ! kill -0 $holder; do sleep 1; done
    echo "$left MB are to be left: $(grep MemAvailable /proc/meminfo)"
    run "level-$left" "passes.exe|level" 12
    kill $holder; wait $holder 2> /dev/null
  done
  python3 "$here/table.py" "$results"/compare.log "$results"/level-*.log
fi
exit $failed
