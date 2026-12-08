#!/bin/sh
# Start the three daemons on the QNX target. Run as root. Works from any
# directory; also makes mosquitto_pub next to the binaries findable by uplink.
# Demo: kill uplink (kill $(pidin -F "%a %n" | grep uplink)); safetyd keeps alarming.
here=$(dirname "$0")
if [ -x "$here/bin/sensord" ]; then cd "$here"; else cd "$here/.."; fi || exit 1
PATH="$PWD/bin:$PATH"
HOST=${1:-127.0.0.1}
TRUCK=${2:-T1}
./bin/sensord data/drive.csv &
sleep 1
./bin/safetyd 2>safetyd.log &
sleep 1
./bin/uplink -h "$HOST" -t "$TRUCK" &
echo "started. alarms: tail -f safetyd.log"
