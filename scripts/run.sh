#!/bin/sh
# Start the three daemons on the QNX target. Run from the project folder, as root.
# Demo: kill uplink (kill $(pidin -F "%a %n" | grep uplink)); safetyd keeps alarming.
HOST=${1:-127.0.0.1}
TRUCK=${2:-T1}
./bin/sensord data/drive.csv &
sleep 1
./bin/safetyd 2>safetyd.log &
sleep 1
./bin/uplink -h "$HOST" -t "$TRUCK" &
echo "started. alarms: tail -f safetyd.log"
