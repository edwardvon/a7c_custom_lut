#!/bin/sh
# wifi_shell loader entry (idempotent: returns 0 if daemon already running)
D=/tmp/wifi_shell
[ -x "$D/wifi_shell" ] || exit 127
exec "$D/wifi_shell" start
