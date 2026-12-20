#!/bin/sh
# stop wifi_shell daemon by pidfile
D=/tmp/wifi_shell
[ -x "$D/wifi_shell" ] || exit 127
exec "$D/wifi_shell" stop
