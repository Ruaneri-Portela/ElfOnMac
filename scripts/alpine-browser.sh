#!/bin/sh
# XQuartz smoke run with a fresh Alpine profile.
set -eu
cd "$(dirname "$0")/.."
root=assets/eom-alpine
browser=${1:-}
case "$browser" in
  firefox|chromium|chrome) ;;
  *) echo "Usage: sh scripts/alpine-browser.sh firefox|chromium|chrome" >&2; exit 2 ;;
esac

profile=$(mktemp -d "$root/tmp/eom-$browser.XXXXXXXX")
trap 'rm -rf "$profile"' EXIT
guest_profile=/tmp/${profile##*/}
set -- timeout -k 2 3600 ./build/ElfOnMac --root "$root" --net all --x11 --vaapi --pulseaudio
url=https://www.google.com/

if [ "$browser" != firefox ]; then
  if [ "$browser" = chrome ]; then
    runtime=/opt/google/runtime
    lib=lib/aarch64-linux-gnu
    export LD_LIBRARY_PATH="$runtime/usr/$lib:$runtime/$lib:$runtime/usr/$lib/pulseaudio"
    set -- "$@" --bind "$PWD/$root$runtime/$lib/ld-linux-aarch64.so.1:/lib/ld-linux-aarch64.so.1" \
      --bind "$PWD/$root$runtime/usr/lib:/usr/lib" \
      /opt/google/chrome/chrome
  else
    set -- "$@" --gpu /usr/lib/chromium/chrome
  fi
  "$@" --no-sandbox --disable-gpu --no-zygote \
    --single-process --disable-dev-shm-usage --js-flags=--jitless \
    --no-first-run --user-data-dir="$guest_profile" "$url"
else
  cat >"$profile/user.js" <<'EOF'
user_pref("dom.ipc.forkserver.enable", false);
user_pref("dom.ipc.processPrelaunch.enabled", false);
user_pref("dom.ipc.processCount", 1);
user_pref("browser.startup.homepage_override.mstone", "ignore");
user_pref("browser.aboutwelcome.enabled", false);
user_pref("browser.shell.checkDefaultBrowser", false);
user_pref("gfx.webrender.software", true);
user_pref("javascript.options.baselinejit", false);
user_pref("javascript.options.ion", false);
user_pref("javascript.options.self_hosted.use_shared_memory", false);
user_pref("javascript.options.experimental.self_hosted_cache", false);
user_pref("javascript.options.other_processes_disable_jit", true);
EOF
  EOM_NO_INPROC_EXEC=1 EOM_X18_DIRECT_TP=1 "$@" --net all --gpu /usr/bin/env \
    MOZ_FORCE_DISABLE_FISSION=1 MOZ_DISABLE_CONTENT_SANDBOX=1 \
    MOZ_DISABLE_UTILITY_SANDBOX=1 MOZ_DISABLE_RDD_SANDBOX=1 \
    MOZ_DISABLE_SOCKET_PROCESS_SANDBOX=1 /usr/lib/firefox/firefox \
    -no-remote -profile "$guest_profile" "$url"
fi
