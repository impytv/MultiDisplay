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

# The update-check log (nginx.conf, the list of displays): above 4 MB, only
# its last 1 MB kept (nginx opens it per write, so replacing it is safe).
log="$(dirname "$0")/skjermlogg/sjekk.log"
if [ -f "$log" ] && [ "$(stat -c %s "$log")" -gt 4194304 ]; then
    tail -c 1048576 "$log" | tail -n +2 > "$log.ny" && chmod 666 "$log.ny" && mv "$log.ny" "$log"
    logger -t multidisplay-heal "update-check log cut to its last 1 MB"
fi
