#!/bin/bash
# Runs the larp-vk probe build of the fork against the game, as a umu-based
# launcher would (umu + GE-Proton11-17), but with a copied prefix and data
# folder so the user's own saves and settings are untouched. Stops it after
# $1 seconds (default 240). stderr (the tracing log) goes to $2.
P=${LARPVK_PROBE_DIR:-$HOME/.cache/larp-vk/probe}   # build clone, copied prefix and data
GAME_DIR=${LARPVK_GAME_DIR:?set LARPVK_GAME_DIR to the game folder}
GAME_EXE=${LARPVK_GAME_EXE:?set LARPVK_GAME_EXE to the game executable file name inside LARPVK_GAME_DIR}
# Extra arguments passed to the game after "--" (optional).
GAME_ARGS=${LARPVK_GAME_ARGS:-}
winpath() { printf 'Z:%s' "$1" | tr / '\\'; }
GE=${LARPVK_PROTON:-$HOME/.local/share/Steam/compatibilitytools.d/GE-Proton11-17}
EXE=$P/larp/target-diag/x86_64-pc-windows-msvc/release/larp.exe
GAME=$(winpath "$GAME_DIR/$GAME_EXE")
LOG=${2:-$P/game.log}
export WINEPREFIX=$P/compatdata PROTONPATH=$GE GAMEID=umu-default STORE= PROTON_VERB=waitforexitandrun
export STEAM_COMPAT_DATA_PATH=$P/compatdata STEAM_COMPAT_SHADER_PATH=$P/compatdata/shadercache
export STEAM_COMPAT_INSTALL_PATH=$(dirname "$EXE") STEAM_COMPAT_APP_ID=0 SteamAppId=0 SteamGameId=0
export PRESSURE_VESSEL_FILESYSTEMS_RO=$GAME_DIR
export VKD3D_CONFIG=pipeline_library_app_cache LARP_FRAME_RATE=60 LARP_DSTORAGE_WORKERS=8
export LARP_DSTORAGE_STAGING_MB=128 LARP_DSTORAGE_CACHE_GB=64
export PROTON_FORCE_NVAPI=1 VKD3D_FILTER_DEVICE_NAME=NVIDIA DXVK_FILTER_DEVICE_NAME=NVIDIA
export LARP_DATA_DIR=$(winpath "$P/data")
export LARP_SHADER_REPLACE=$(winpath "$P/larp/target/shader-replace")
export LARP_DISPLAY_MODE=windowed
export LARP_LOG=${LARP_LOG:-info,larp=debug,larpvk_probe=info}
# Proton's own Wine on the copied prefix: umu would swallow the fork's
# stderr, where its tracing log goes.
export WINEPREFIX=$P/compatdata/pfx WINEDEBUG=-all WINEDLLOVERRIDES="d3d12,d3d12core,dxgi,d3d11,d3d10core,d3d9,nvapi64,nvofapi64=n,b" DXVK_ENABLE_NVAPI=1
"$GE/files/bin/wine" "$EXE" run "$GAME" --execute --console series-x -- $GAME_ARGS > "$LOG" 2>&1 &
pid=$!
# Until the game exits or $1 seconds pass. With LARPVK_MAPS=<prefix>, the
# host address map of the game process every 60 s as <prefix><n>.maps.
end=$((SECONDS + ${1:-240})) n=0 next=$((SECONDS + 60))
game() { pgrep -n -f 'target-diag.*release.larp.exe' || true; }
while kill -0 $pid 2>/dev/null && [ $SECONDS -lt $end ]; do
    sleep 2
    if [ -n "$LARPVK_MAPS" ] && [ $SECONDS -ge $next ]; then
        g=$(game); [ -n "$g" ] && cp /proc/$g/maps "$LARPVK_MAPS$((n++)).maps" 2>/dev/null
        next=$((SECONDS + 60))
    fi
done
WINEPREFIX=$P/compatdata/pfx "$GE/files/bin/wineserver" -k 2>/dev/null
sleep 5
kill $pid 2>/dev/null
g=$(game); [ -n "$g" ] && kill "$g" 2>/dev/null
echo "stopped; log $(wc -l < "$LOG") lines"
