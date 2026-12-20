#!/system/bin/sh
# Turns the configuration into avin-guard options and becomes avin-guard.
# How it works: docs/INTERNALS.md in the source repository.

exec > /tmp/avin-mods.log 2>&1

# AV-in can come up 4s after dinit, while the system is still busy booting.
# package-config takes several processes per key, so read everything at once.
set -- $(jq -r '[.encoding // "OFF", ."encoding-advanced" // "OFF", (."disable-free-run" // false | tostring)] | join(" ")' \
    /opt/etc/package-config/avin-mods/config.json)
echo "[avin-mods] encoding=$1 encoding-advanced=$2 disable-free-run=$3"

ARGS=""
case "$1" in
    PAL)  ARGS="--pal" ;;
    NTSC) ARGS="--ntsc" ;;
esac
case "$2" in
    [01][01][01][01]) ARGS="$ARGS --standard=$((2#${2}0100))" ;; # low bits: documented defaults
esac
[ "$3" = "true" ] && ARGS="$ARGS --no-free-run"

# Recording while detection is frozen needs a hook in the glasses service, which only
# exists for the Goggles V2. The first time this restarts the service to load it.
if [ "$(getprop ro.product.device)" = "pigeon_wm170_gls" ]; then
    modmanager enable diy_glasses avin_mods &
fi

exec /opt/bin/avin-guard $ARGS
