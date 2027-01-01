#!/bin/bash
# Installs the restricted public network relay on its server. Run as root ON THE SERVER:
#
#   sudo bash net_relay_install.sh jes68k_dev_server.py "ORIGIN ..." "TELNET_HOST ..." "OWN_PUBLIC_ADDRESS ..."
#
# The server's own start-up script writes jes16-relay.service again at every boot. Everything here therefore
# goes into files of its own: a systemd drop-in, a firewall table and a second copy of the program.
# To go back: remove the drop-in, "systemctl daemon-reload", "systemctl restart jes16-relay".
set -euo pipefail

CODE=$1 ORIGINS=$2 TELNET=$3 OWN=$4
SERVICE=jes16-relay
USER_ID=$(id -u jes16relay)
PROGRAM=/opt/jes16/jes16_net_relay_limited.py
RULES=/etc/nftables/jes16-relay-allow.nft
DROPIN=/etc/systemd/system/$SERVICE.service.d/50-limits.conf
LOGCONF=/etc/systemd/journald@$SERVICE.conf
CLEANUP=/etc/systemd/system/$SERVICE-log-cleanup

for word in $ORIGINS $TELNET $OWN; do
  [[ $word =~ ^[A-Za-z0-9.:/-]+$ ]] || { echo "unexpected characters: $word"; exit 1; }
done
[ -n "$ORIGINS" ] || { echo "without an origin the relay would be open to every web page"; exit 1; }
python3 -c 'import ast,sys; ast.parse(open(sys.argv[1]).read())' "$CODE"

keep=/root/relay-before-$(date -u +%Y%m%dT%H%M%S)
mkdir -p "$keep"
for f in "$PROGRAM" "$RULES" "$DROPIN" "$LOGCONF" "$CLEANUP.service" "$CLEANUP.timer"; do [ ! -e "$f" ] || cp -p "$f" "$keep/"; done
systemctl cat $SERVICE > "$keep/service.txt"

install -m 0755 "$CODE" "$PROGRAM"

# What the relay may open itself. Its answers to visitors belong to connections that already exist.
own_rule=""
[ -z "$OWN" ] || own_rule="ip daddr { $(echo $OWN | tr ' ' ',') } counter reject"
cat > "$RULES" <<EOF
table inet jes16_allow
delete table inet jes16_allow
table inet jes16_allow {
  chain output {
    type filter hook output priority 10; policy accept;
    meta skuid != $USER_ID accept
    ct state established,related accept
    ip daddr { 0.0.0.0/8, 10.0.0.0/8, 100.64.0.0/10, 127.0.0.0/8, 169.254.0.0/16, 172.16.0.0/12, 192.168.0.0/16, 224.0.0.0/3 } counter reject
    $own_rule
    ip daddr { 1.1.1.1, 8.8.8.8 } udp dport 53 accept
    ip protocol tcp tcp dport { 23, 80, 443 } accept
    icmp type echo-request accept
    counter reject
  }
}
EOF
nft -c -f "$RULES"
MAIN=/etc/sysconfig/nftables.conf
[ ! -f $MAIN ] || grep -q "$RULES" $MAIN || echo "include \"$RULES\"" >> $MAIN

# The log names visitors' addresses, so it is kept apart from the server's own log and deleted after 30 days, as the
# notice on the web pages says. A file is deleted as a whole: one file a day. Read it with
#   journalctl --namespace=jes16-relay
cat > "$LOGCONF" <<EOF
[Journal]
Storage=persistent
MaxFileSec=1day
MaxRetentionSec=29day
SystemMaxUse=400M
EOF
cat > "$CLEANUP.service" <<EOF
[Unit]
Description=Delete entries of the network relay's log that are older than 30 days
[Service]
Type=oneshot
ExecStart=/usr/bin/journalctl --namespace=$SERVICE --rotate --vacuum-time=29d
EOF
cat > "$CLEANUP.timer" <<EOF
[Unit]
Description=Daily clean-up of the network relay's log
[Timer]
OnCalendar=daily
Persistent=true
[Install]
WantedBy=timers.target
EOF

args="--host 0.0.0.0 --port 8080 --public-relay --max-clients 24 --state-file /var/lib/$SERVICE/today.json --verbose"
for x in $ORIGINS; do args="$args --allowed-origin $x"; done
for x in $TELNET; do args="$args --telnet-host $x"; done
for x in $OWN; do args="$args --blocked-dest $x"; done
mkdir -p "$(dirname "$DROPIN")"
cat > "$DROPIN" <<EOF
[Service]
# No firewall, no relay: the service does not start if this fails
ExecStartPre=+/usr/sbin/nft -f $RULES
ExecStart=
ExecStart=/usr/bin/python3 -u $PROGRAM $args
StateDirectory=$SERVICE
LogNamespace=$SERVICE
MemoryMax=220M
TasksMax=64
EOF
systemctl daemon-reload
systemctl try-restart "systemd-journald@$SERVICE.service"
systemctl enable --now "$SERVICE-log-cleanup.timer"
systemctl restart $SERVICE
for _ in 1 2 3 4 5 6 7 8 9 10; do
  curl -fsS -m 2 http://127.0.0.1:8080/healthz 2>/dev/null && { echo "relay is running; previous files in $keep"; exit 0; }
  sleep 1
done
echo "the relay does not answer; previous files in $keep"
journalctl --namespace=$SERVICE -n 15 --no-pager
exit 1
