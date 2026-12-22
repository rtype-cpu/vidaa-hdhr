#!/bin/sh
# Starts Live TV HDHR as an alvidaa Lane 4 app. Settings go in the app's data folder.
app="${ALVIDAA_APP_DIR:-$PWD}"
# some versions of the installer make only this script executable
for f in livetv hdhr-relay hdhr-fetch tvgpu-helper ffmpeg; do
    [ -x "$app/bin/$f" ] || chmod 755 "$app/bin/$f"
done
exec "$app/bin/livetv" "$app" "${ALVIDAA_APP_DATA:-$HOME}"
