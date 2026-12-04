#!/bin/sh
# Restart this project's containers Docker marks unhealthy (compose.yaml's
# health checks; Docker itself only marks them). From the user's crontab on
# the Pi, every 5 minutes (crontab -e):
#
#   */5 * * * * /home/trond/Source/MultiDisplay/server/heal.sh
#
# Only multidisplay-* containers; each restart is logged to syslog
# (journalctl -t multidisplay-heal).
for c in $(docker ps --filter health=unhealthy --filter name=multidisplay- --format '{{.Names}}'); do
    logger -t multidisplay-heal "restarting $c (unhealthy)"
    docker restart "$c" >/dev/null
done
