#!/bin/bash
# Takes a picture of every page of the app, upright and sideways, in several languages.
# Usage: screens.sh APK ANDROID_VERSION RESULTS_FOLDER PART, where a part is one of the functions at the end.
set -u
apk=$1 version=$2 results=$3 part=$4
mkdir -p "$results"
package=app.gamedeck
failed=0

device() { timeout 60 adb -s localhost:5555 "$@"; }
on() { device shell "$@"; }
say() { echo "== $(date +%T) $*"; }

docker run -d --name android --privileged -p 5555:5555 "redroid/redroid:${version}.0.0_64only-latest" \
    androidboot.redroid_gpu_mode=guest androidboot.redroid_width=1080 androidboot.redroid_height=2340 androidboot.redroid_dpi=420 >/dev/null
for _ in $(seq 90); do
    adb connect localhost:5555 >/dev/null 2>&1
    [ "$(on getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = 1 ] && break
    sleep 2
done
on svc power stayon true
on settings put secure immersive_mode_confirmations confirmed
device install -g "$apk" || exit 1

shot() { # name
    on screencap -p /data/local/tmp/shot.png && device pull /data/local/tmp/shot.png "$results/$1.png" >/dev/null
}
look() { on uiautomator dump /data/local/tmp/ui.xml >/dev/null 2>&1; on cat /data/local/tmp/ui.xml > "$results/ui.xml" 2>/dev/null; }
tap() { # what to look for in a node: a resource name, or words
    for _ in 1 2 3 4; do
        look
        at=$(python3 - "$1" "$results/ui.xml" <<'P'
import re, sys, xml.etree.ElementTree as tree
want = sys.argv[1]
try: nodes = list(tree.parse(sys.argv[2]).iter("node"))
except Exception: sys.exit()
for n in nodes:
    if n.get("resource-id", "").endswith("/" + want) or want in (n.get("text"), n.get("content-desc")):
        a, b, c, d = map(int, re.findall(r"-?\d+", n.get("bounds")))
        if c > a and d > b: print((a + c) // 2, (b + d) // 2); break
P
)
        [ -n "$at" ] && { on input tap $at; sleep 1.5; return 0; }
        sleep 1
    done
    say "FAIL nothing to tap: $1"
    failed=1
    return 1
}
width=1080 height=2340 density=420 lang=
screen() { on wm size "$1"; on wm density "$2"; width=${1%x*} height=${1#*x} density=$2; sleep 2; }
speak() { # Android 13 and later can be told from outside
    [ "$version" -ge 13 ] && on cmd locale set-app-locales $package --user 0 --locales "$1"
}
demo() { on am force-stop $package; on am start -W -n $package/.DemoActivity "$@" >/dev/null; }
# Whether the app has the phone's web engine loaded, which takes a moment and much memory.
engine() { on "run-as $package sh -c 'grep -qi \"webview.*[.]apk\" /proc/\$(pidof $package)/maps'"; }

pages() { # prefix
    demo; sleep "${PATIENCE:-6}"; shot "$1-library"
    on input swipe 500 900 500 300 200; sleep 1.5; shot "$1-scrolled"
    demo; sleep 3
    tap resume && shot "$1-game"
    # The first row of a game that is on the phone: its launch settings.
    tap row_name && shot "$1-options"
    on input swipe 500 900 500 200 200; sleep 1; shot "$1-options-end"
    tap tab_settings && shot "$1-settings"
    on input swipe 500 900 500 200 200; sleep 1; shot "$1-settings-end"
    tap tab_steam && sleep 12 && shot "$1-steam"
    tap steam_tab_chat && shot "$1-chat" && tap Alex && shot "$1-talk"
}

# A string of the app in the language it is being shown in: taps and checks work in any of them.
word() {
    python3 - "app/src/main/res/values${lang:+-$lang}/strings.xml" "$1" <<'P'
import sys, xml.etree.ElementTree as tree
for s in tree.parse(sys.argv[1]).iter("string"):
    if s.get("name") == sys.argv[2]: print(s.text.replace("\\'", "'").replace('\\"', '"'))
P
}
words() { # the same for one of a list of strings, by its number
    python3 - "app/src/main/res/values${lang:+-$lang}/strings.xml" "$1" "$2" <<'P'
import sys, xml.etree.ElementTree as tree
for a in tree.parse(sys.argv[1]).iter("string-array"):
    if a.get("name") == sys.argv[2]: print(a.findall("item")[int(sys.argv[3])].text)
P
}
shown() { # a resource name or words: is it on the screen now?
    python3 - "$1" "$results/ui.xml" <<'P'
import sys, xml.etree.ElementTree as tree
want = sys.argv[1]
try: nodes = tree.parse(sys.argv[2]).iter("node")
except Exception: sys.exit(1)
sys.exit(0 if any(n.get("resource-id", "").endswith("/" + want) or want in (n.get("text"), n.get("content-desc")) for n in nodes) else 1)
P
}
drag() { # up or down: moves the page by about half a screen, without a fling
    local from=$((height * 68 / 100)) to=$((height * 32 / 100))
    [ "$1" = down ] && { from=$to; to=$((height * 68 / 100)); }
    on input swipe $((width / 2)) $from $((width / 2)) $to 500
    sleep 1
}
low() { # is it at the very bottom, with perhaps only a sliver of its row to be seen?
    python3 - "$1" "$results/ui.xml" "$height" <<'P'
import re, sys, xml.etree.ElementTree as tree
for n in tree.parse(sys.argv[2]).iter("node"):
    if sys.argv[1] in (n.get("text"), n.get("content-desc")):
        sys.exit(0 if int(re.findall(r"-?\d+", n.get("bounds"))[3]) > int(sys.argv[3]) * 4 // 5 else 1)
sys.exit(1)
P
}
reach() { # scrolls until it is on the screen, clear of its lower edge if the page goes further
    for _ in 1 2 3 4 5 6 7 8; do
        look; shown "$1" && { low "$1" && drag up && look; return 0; }
        drag up
    done
    say "FAIL never on screen: $1"
    failed=1
    return 1
}
press() { reach "$1" && tap "$1"; }
back() { on input keyevent KEYCODE_BACK; sleep 1.2; }
checked() { # words of a row: what its switch shows
    look
    python3 - "$1" "$results/ui.xml" <<'P'
import re, sys, xml.etree.ElementTree as tree
root = tree.parse(sys.argv[2]).getroot()
parents = {child: parent for parent in root.iter() for child in parent}
for node in root.iter("node"):
    if node.get("text") != sys.argv[1]: continue
    # Up from the words to the first block that has a switch: their own row.
    while node in parents:
        node = parents[node]
        switches = [s for s in node.iter("node") if s.get("resource-id", "").endswith("/row_switch")]
        if switches:
            if len(switches) == 1: print(switches[0].get("checked"))
            sys.exit()
P
}
flip() { # words of a row, picture name: the switch must show each change, and keep showing it
    reach "$1" || return
    local before after again
    before=$(checked "$1")
    tap "$1"; sleep 2; reach "$1"
    after=$(checked "$1"); shot "$2-flipped"
    tap "$1"; sleep 2; reach "$1"
    again=$(checked "$1")
    if [ -n "$before" ] && [ "$before" != "$after" ] && [ "$before" = "$again" ]; then
        say "PASS switch $2: $before, $after, $again"
    else
        say "FAIL switch $2: $before, $after, $again"; failed=1
    fi
}
window() { # words of a row, picture name: what it opens, and the way back
    press "$1" && sleep 1 && shot "$2" && back
}

# Every control of the library, a game's page and the settings.
controls() {
    demo; sleep 6; shot g-library
    tap filter && shot g-filter-menu && back
    for name in filter_phone filter_unfinished filter_favorite filter_played filter_new; do
        demo; sleep 4; tap filter && look && at=$(word $name) && python3 - "$at" "$results/ui.xml" <<'P' > "$results/at"
import re, sys, xml.etree.ElementTree as tree
for n in tree.parse(sys.argv[2]).iter("node"):
    if n.get("text", "").startswith(sys.argv[1] + " "):
        a, b, c, d = map(int, re.findall(r"-?\d+", n.get("bounds"))); print((a + c) // 2, (b + d) // 2); break
P
        [ -s "$results/at" ] && { on input tap $(cat "$results/at"); sleep 2; shot "g-$name"; }
    done
    demo; sleep 4; tap sort && shot g-sort-menu && tap "$(word sort_name)" && sleep 1 && shot g-sort-name
    tap sort && tap "$(word sort_time)" && sleep 1 && shot g-sort-time
    demo; sleep 4; tap search && sleep 1.5 && on input text port && sleep 2 && shot g-search
    on input text zzzz && sleep 2 && shot g-search-nothing
    demo; sleep 4; tap refresh && sleep 4 && shot g-refresh

    say "a game in each state"
    demo; sleep 4; tap downloading && sleep 2 && shot g-downloading
    demo; sleep 4; press Half-Life && sleep 2 && shot g-not-installed && drag up && shot g-not-installed-end
    demo; sleep 4; tap resume && sleep 2 && shot g-installed
    flip "$(word favorite)" g-favorite
    window "$(word delete_game)" g-delete-question
    press "$(word store_page)" && sleep 15 && shot g-store-page && back && sleep 1 && shot g-back-from-store
    press "$(word community_hub)" && sleep 15 && shot g-hub && back
    demo; sleep 4; tap resume && press game_back && sleep 1 && shot g-back-to-library

    say "the settings"
    demo; sleep 4; tap tab_settings && shot g-settings
    window "$(word theme)" g-themes
    press "$(word theme)" && tap "$(word theme_own)" && sleep 1 && shot g-own-theme && tap "$(word theme_background)" && sleep 1 && shot g-backgrounds && back
    press "$(word theme)" && tap "$(word theme_own)" && sleep 1 && tap "$(word theme_accent)" && sleep 1 && shot g-accents && back
    flip "$(word steam_original)" g-original
    window "$(word language)" g-languages
    press "$(word version_label)" && shot g-version
    window "$(word phone_details)" g-phone
    drag up; shot g-settings-middle
    window "$(word free_space)" g-storage
    # Where what runs Windows is not there yet, the test asks before it fetches it.
    press "$(word windows_test)" && { sleep 1; look; shown "$(word download)" && tap "$(word download)"; sleep 3; } && shot g-windows-test && drag up && shot g-windows-test-report
    window "$(word sign_out)" g-sign-out

    say "Steam as it is sent"
    demo; sleep 4; tap tab_settings && press "$(word steam_original)" && sleep 3 && shot g-original-on
    tap tab_steam && sleep 20 && shot g-original-store && drag up && shot g-original-store-scrolled
    tap tab_settings && press "$(word steam_original)" && sleep 3 && shot g-original-off
    tap tab_steam && sleep 10 && shot g-original-off-store
}

# Every row of a game's launch settings.
options() {
    demo; sleep 4; tap resume && press "$(word launch_settings)" && sleep 2 && shot o-top
    window "$(word option_preset)" o-preset
    for name in option_screen option_frame_limit controls; do window "$(word $name)" "o-$name"; done
    press "$(word advanced)" && shot o-advanced
    flip "$(word picture_stretched)" o-stretched
    flip "$(word option_fps)" o-fps
    shot o-graphics
    window "$(word touch)" o-touch
    window "$(word stick_speed)" o-stick-speed
    window "$(word camera_speed)" o-camera
    window "$(word mouse_speed)" o-mouse
    flip "$(word vibration)" o-vibration
    window "$(word controller_buttons)" o-buttons
    flip "$(word option_save_memory)" o-memory
    flip "$(word option_short_queue)" o-queue
    flip "$(word option_fast_cores)" o-cores
    shot o-speed
    for name in option_direct3d option_translator; do window "$(word $name)" "o-$name"; done
    flip "$(word option_fast_translation)" o-translation
    flip "$(word option_fast_sync)" o-sync
    window "$(word option_program)" o-program
    window "$(word option_arguments)" o-arguments
    flip "$(word option_steam)" o-steam
    window "$(word option_reset)" o-reset
    shot o-end
    press options_back || { drag down; drag down; drag down; drag down; tap options_back; }
    shot o-back
}

# A row of games must follow a finger that does not move quite level.
slant() {
    demo; sleep 4; tap tab_steam; sleep 15
    local y before after down
    look
    y=$(python3 - "$results/ui.xml" <<'P'
import re, sys, xml.etree.ElementTree as tree
for n in tree.parse(sys.argv[1]).iter("node"):
    if n.get("resource-id", "").endswith("/item_art"):
        a, b, c, d = map(int, re.findall(r"-?\d+", n.get("bounds"))); print((b + d) // 2); break
P
)
    names() { look; grep -o 'text="[^"]*" resource-id="app.gamedeck:id/item_name"[^>]*bounds="[^"]*"' "$results/ui.xml" | md5sum; }
    for down in 250 450 600; do
        before=$(names)
        on input swipe 850 $y 300 $((y + down)) 250; sleep 2
        after=$(names)
        shot "s-slant-$down"
        if [ "$before" != "$after" ]; then say "PASS a swipe 550 across and $down down moves the row"; else say "FAIL a swipe 550 across and $down down moves the row"; failed=1; fi
        before=$after
        on input swipe 300 $((y + 100)) 850 $((y + 100 - down / 4)) 250; sleep 2
    done
    # Upright is still the page's.
    before=$(names); on input swipe 540 $((y + 600)) 600 $y 300; sleep 2; after=$(names)
    if [ "$before" != "$after" ]; then say "PASS an upright swipe scrolls the page"; else say "FAIL an upright swipe scrolls the page"; failed=1; fi
}

# What is over a running game: the controller, the menu with its two pages, and the editor of the layout.
play() { on am force-stop $package; on "am start -W -n $package/.play.GameActivity --el launch $(date +%s) --ei app 70 --es title Half-Life --ez look true" >/dev/null; sleep "${PATIENCE:-4}"; }
hold() { on input swipe "$1" "$2" "$1" "$2" 2500 & sleep 1.2; shot "$3"; wait $!; }
menu() { tap "$(word game_menu)"; }
playing() {
    play; shot p-gamepad
    # Its A button, and its left stick away from where it is drawn.
    local across=$((width - 109 * density / 160)) down=$((height - 71 * density / 160))
    hold $across $down p-button
    hold $((130 * density / 160)) $((height - 70 * density / 160)) p-stick
    menu && shot p-menu
    tap "$(word group_controls)" && shot p-settings
    window "$(word controls)" p-controls
    window "$(word touch)" p-touch
    window "$(word stick_speed)" p-stick-speed
    window "$(word camera_speed)" p-camera
    window "$(word controller_buttons)" p-buttons
    back; shot p-menu-again
    look
    if shown "$(word edit_controls)"; then say "PASS the second page leads back to the first"; else say "FAIL the second page leads back to the first"; failed=1; fi
    tap "$(word group_controls)" && tap "$(word edit_controls)" && shot p-editor
    # The same A button, chosen and pulled up.
    on input swipe $across $down $across $((height - 120 * density / 160)) 600
    sleep 1; shot p-editor-moved
    window "$(word pad_button)" p-assign
    window "$(word pad_add)" p-add
    window "$(word pad_layouts_title)" p-layouts
    tap "$(word 'done')"; sleep 1; shot p-moved
    if on run-as $package cat files/pads/70-pad.json | grep -q '"does":"A"'; then say "PASS the moved buttons are kept"; else say "FAIL the moved buttons are kept"; failed=1; fi
    local layout
    for layout in 1 2; do
        menu && tap "$(word group_controls)" && tap "$(word edit_controls)" && tap "$(word pad_layouts_title)" && tap "$(words pad_layouts $layout)" && tap "$(word 'done')" && shot "p-pad-$layout"
    done
    menu && tap "$(word group_controls)" && tap "$(word controls)" && tap "$(words controls 1)" && back && back && sleep 1 && shot p-keys-0
    for layout in 1 2; do
        menu && tap "$(word group_controls)" && tap "$(word edit_controls)" && tap "$(word pad_layouts_title)" && tap "$(words key_layouts $layout)" && tap "$(word 'done')" && shot "p-keys-$layout"
    done
}
playing_wide() { screen 2340x1080 420; playing; }
playing_small() { russian; screen 1280x720 320; playing; }
playing_languages() {
    screen 1280x720 320
    local l
    for l in de uk fr es pt-BR pl tr zh-CN ja ko; do
        speak $l; lang=${l/-/-r}; play
        menu && shot "$l-menu" && tap "$(word group_controls)" && shot "$l-settings"
        tap "$(word edit_controls)" && on input tap $((width - 109 * density / 160)) $((height - 71 * density / 160)) && sleep 1 && shot "$l-editor"
    done
}

russian() { speak ru; lang=ru; }
controls_small() { russian; screen 720x1280 320; controls; }
options_small() { russian; screen 720x1280 320; options; }
controls_wide() { screen 2340x1080 420; controls; }
options_wide() { screen 2340x1080 420; options; }
steam_small() { russian; screen 720x1280 320; steam; }
steam_wide() { screen 2340x1080 420; steam; }

# Words that must be on the screen for a step to count as done.
expect() {
    look
    if grep -q "$1" "$results/ui.xml"; then say "PASS $2"; else say "FAIL $2"; failed=1; fi
}

steam() {
    demo; sleep 4; tap tab_steam; sleep 15; shot f-store
    expect 'id/item_name' "the store's shelves are filled"
    drag up; sleep 3; shot f-store-scrolled
    tap steam_search && sleep 2 && on input text portal && sleep 10 && shot f-search
    expect 'Portal 2' "the search finds a game"
    tap "Portal 2" && sleep 15 && shot f-game
    expect 'id/product_buy' "a game's page opens"
    drag up; sleep 3; shot f-game-scrolled
    drag up; sleep 3; shot f-game-end
    tap steam_back && sleep 2 && shot f-back
    tap steam_back && sleep 2
    tap "$(word steam_wishlist)" && sleep 10 && shot f-wishlist
    tap steam_back && sleep 2
    tap steam_tab_community && sleep 30 && shot f-community
    drag up; sleep 5; shot f-community-scrolled
    tap steam_cart && sleep 30 && shot f-cart
    expect 'id/steam_back' "the cart can be left"
    tap steam_back && sleep 2
    tap steam_more && shot f-more
    expect 'id/steam_back' "everything else of Steam has its screen"
    drag up; sleep 2; shot f-more-scrolled
    on input keyevent KEYCODE_BACK; sleep 1
    tap steam_tab_chat && sleep 2 && shot f-chat
    tap Alex && sleep 2 && shot f-talk
    tap talk_line && sleep 2 && on input text hello && sleep 1 && shot f-typing
    tap talk_send && sleep 2 && shot f-sent
    expect 'text="hello"' "what was typed is in the conversation"
    expect 'id/steam_call' "a conversation can be called from"
    tap steam_call && sleep 30 && shot f-call
}

language() {
    say "signing in"
    on am start -W -n $package/.SignInActivity >/dev/null; sleep 6; shot a-signin
    tap use_password && shot b-password
    screen 2340x1080 420; shot x-password-sideways
    on am force-stop $package; on am start -W -n $package/.SignInActivity >/dev/null; sleep 5; shot x-signin-sideways

    say "choosing a language in the app"
    screen 1080x2340 420
    demo; sleep 4
    tap tab_settings && tap Language && shot c-languages
    tap "Deutsch" && sleep 2; shot d-chosen
    look
    if grep -q 'text="Einstellungen"' "$results/ui.xml"; then say "PASS the app speaks the chosen language"; else say "FAIL the app speaks the chosen language"; failed=1; fi
    demo; sleep 4; look
    if grep -q 'text="Bibliothek"' "$results/ui.xml"; then say "PASS it is remembered"; else say "FAIL it is remembered"; failed=1; fi
    screen 2340x1080 420; pages x-de
}

upright() {
    pages a
    demo; sleep 4
    if engine; then say "FAIL the library does without the phone's web engine"; failed=1; else say "PASS the library does without the phone's web engine"; fi
    tap filter && shot b-filter && tap "Downloaded  2"
    tap sort && shot b-sort
    demo; sleep 4; tap tab_settings && tap Theme && shot d-themes && tap "Plum" && sleep 3 && shot d-plum
    # Leaving the app puts the icon of the theme on the home screen.
    on input keyevent KEYCODE_HOME; sleep 5
    icon=$(on cmd package resolve-activity --brief -a android.intent.action.MAIN -c android.intent.category.LAUNCHER $package | tail -1 | tr -d '\r')
    case $icon in *icon.ThemePlum) say "PASS the icon follows the theme" ;; *) say "FAIL the icon follows the theme: $icon"; failed=1 ;; esac
    on am start -W -n "$icon" >/dev/null; sleep 5; shot d-plum-icon
    if on dumpsys activity activities | grep -q "ResumedActivity.*$package/"; then say "PASS the app opens from that icon"; else say "FAIL the app opens from that icon"; failed=1; fi
    on input keyevent KEYCODE_HOME; sleep 2; on input swipe 540 1800 540 300 300; sleep 3; shot d-plum-home
    demo; sleep 4; shot d-plum-library; tap resume && tap row_name && tap "Settings preset" && shot d-presets
    demo; sleep 4; tap resume && tap Favorite && shot d-favorite-page && tap game_back && shot d-favorite
    demo --es web https://store.steampowered.com/app/620/; sleep 25; shot e-steam-page
    if engine; then say "PASS the phone's web engine is there for a page of Steam's"; else say "FAIL the phone's web engine is there for a page of Steam's"; failed=1; fi
    on input swipe 500 1800 500 400 300; sleep 3; shot e-steam-page-scrolled
    demo --ez empty true; sleep 5; shot c-empty
    steam
}

sideways() {
    screen 2340x1080 420; pages x
    say "a game that cannot start"
    # Nothing of this one is on the phone, so there is no program to run.
    on "am start -n $package/.play.GameActivity --el launch 1 --ei app 70 --es title Half-Life --es art https://cdn.cloudflare.steamstatic.com/steam/apps/70/capsule_616x353.jpg" >/dev/null
    sleep 4; shot x-starting
    for _ in $(seq 24); do
        look; grep -q failed_why "$results/ui.xml" && break
        sleep 2
    done
    if grep -q failed_why "$results/ui.xml"; then say "PASS it says why"; else say "FAIL it says why"; failed=1; fi
    shot x-failed
    say "Windows that cannot be set up"
    # Its registry has nowhere to go. By then Windows has said a good deal, so there are details to be read.
    on am force-stop $package
    on "run-as $package sh -c 'rm -rf files/wine/prefix/system.reg && mkdir -p files/wine/prefix/system.reg/taken'"
    on "am start -n $package/.play.GameActivity --el launch 2 --ei app 70 --es title Half-Life" >/dev/null
    for _ in $(seq 60); do
        look; grep -q failed_why "$results/ui.xml" && break
        sleep 2
    done
    tap failed_details && shot x-failed-log
}

small() {
    speak ru
    screen 720x1280 320; pages a
    screen 1280x720 320; pages x
}

languages() {
    for l in ru uk de fr es pt-BR pl tr zh-CN ja ko; do
        speak $l; demo; sleep 3; tap resume && shot "$l-a"; tap row_name && shot "$l-b"; tap tab_settings && shot "$l-c"
        tap tab_steam && sleep 8 && shot "$l-d"
    done
}

$part

look
# Only the app's own crashes: the system's screen reader falls over by itself now and then.
device logcat -d | grep -A25 'FATAL EXCEPTION' | grep -A23 "Process: $package" > "$results/crash.txt"
if [ -s "$results/crash.txt" ]; then say "FAIL the app crashed"; head -40 "$results/crash.txt"; failed=1; else say "PASS nothing crashed"; fi

cd "$results" && rm -f ui.xml at
# Sheets of a few pictures each, small enough to be read and big enough to see what is crooked.
pictures=(*.png)
for ((i = 0; i < ${#pictures[@]}; i += 8)); do
    montage -label '%t' "${pictures[@]:i:8}" -tile 4x -geometry 540x1170+10+10 "$(printf 'sheet-%02d.jpg' $((i / 8 + 1)))"
done
exit $failed
