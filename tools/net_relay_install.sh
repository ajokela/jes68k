#!/bin/bash
# Installs the public network relay on its server, completely. Run as root ON THE SERVER:
#
#   sudo bash net_relay_install.sh jes68k_dev_server.py "ORIGIN ..." "TELNET_HOST ..." "OWN_PUBLIC_ADDRESS ..."
#
# A new server needs the key that CloudFront sends first, in /etc/jes68k-relay.env (mode 600):
#   JES68K_RELAY_SECRET=...
# Everything is on the disk afterwards; the server's start-up script (user data) has nothing to do with the relay.
set -euo pipefail

CODE=$1 ORIGINS=$2 TELNET=$3 OWN=$4
SERVICE=jes68k-relay
ACCOUNT=jes68krelay
PROGRAM=/opt/jes68k/jes68k_net_relay.py
SECRET=/etc/$SERVICE.env
RULES=/etc/nftables/$SERVICE.nft
UNIT=/etc/systemd/system/$SERVICE.service
LOGCONF=/etc/systemd/journald@$SERVICE.conf
CLEANUP=/etc/systemd/system/$SERVICE-log-cleanup
SYSCTL=/etc/sysctl.d/99-$SERVICE.conf

for word in $ORIGINS $TELNET $OWN; do
  [[ $word =~ ^[A-Za-z0-9.:/-]+$ ]] || { echo "unexpected characters: $word"; exit 1; }
done
[ -n "$ORIGINS" ] || { echo "without an origin the relay would be open to every web page"; exit 1; }
grep -q '^JES68K_RELAY_SECRET=.' "$SECRET" || { echo "$SECRET does not contain the key"; exit 1; }
python3 -c 'import ast,sys; ast.parse(open(sys.argv[1]).read())' "$CODE"
command -v nft >/dev/null || dnf install -y --setopt=install_weak_deps=False nftables

keep=/root/relay-before-$(date -u +%Y%m%dT%H%M%S)
mkdir -p -m 700 "$keep"
for f in "$PROGRAM" "$RULES" "$UNIT" "$LOGCONF" "$CLEANUP.service" "$CLEANUP.timer" "$SYSCTL"; do [ ! -e "$f" ] || cp -p "$f" "$keep/"; done

id -u $ACCOUNT >/dev/null 2>&1 || useradd -r -M -s /sbin/nologin $ACCOUNT
USER_ID=$(id -u $ACCOUNT)
chown $ACCOUNT:$ACCOUNT "$SECRET"
chmod 0600 "$SECRET"
mkdir -p "$(dirname "$PROGRAM")" /etc/nftables
install -m 0755 "$CODE" "$PROGRAM"

# The relay pings for its visitors without root rights
echo "net.ipv4.ping_group_range = 0 2147483647" > "$SYSCTL"
sysctl -q -p "$SYSCTL"

# What the relay may open itself. Its answers to visitors belong to connections that already exist. IPv6, mail, file
# sharing, databases and everything else end at the last line.
own_rule=""
[ -z "$OWN" ] || own_rule="ip daddr { $(echo $OWN | tr ' ' ',') } counter reject"
cat > "$RULES" <<EOF
table inet jes68k_relay
delete table inet jes68k_relay
table inet jes68k_relay {
  chain output {
    type filter hook output priority 0; policy accept;
    meta skuid != $USER_ID accept
    ct state established,related accept
    ip daddr { 0.0.0.0/8, 10.0.0.0/8, 100.64.0.0/10, 127.0.0.0/8, 169.254.0.0/16, 172.16.0.0/12, 192.0.0.0/24, 192.0.2.0/24, 192.168.0.0/16, 198.18.0.0/15, 198.51.100.0/24, 203.0.113.0/24, 224.0.0.0/3 } counter reject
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
systemctl enable nftables

# The log names visitors' addresses, so it is kept apart from the server's own log and deleted after 30 days, as the
# notice on the web pages says. A file is deleted as a whole: one file a day. Read it with
#   journalctl --namespace=jes68k-relay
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
cat > "$UNIT" <<EOF
[Unit]
Description=JES-68K public network relay (WebSocket to the internet)
After=network-online.target nftables.service
Wants=network-online.target

[Service]
Type=simple
User=$ACCOUNT
Group=$ACCOUNT
EnvironmentFile=$SECRET
# No firewall, no relay: the service does not start if this fails
ExecStartPre=+/usr/sbin/nft -f $RULES
ExecStart=/usr/bin/python3 -u $PROGRAM $args
Restart=always
RestartSec=2
StateDirectory=$SERVICE
LogNamespace=$SERVICE
MemoryMax=220M
TasksMax=64
LimitNOFILE=4096
NoNewPrivileges=yes
ProtectSystem=strict
ProtectHome=yes
PrivateTmp=yes
ProtectKernelTunables=yes
ProtectControlGroups=yes
CapabilityBoundingSet=
RestrictAddressFamilies=AF_INET

[Install]
WantedBy=multi-user.target
EOF
systemctl daemon-reload
systemctl try-restart "systemd-journald@$SERVICE.service"
systemctl enable --now "$SERVICE-log-cleanup.timer"
systemctl enable $SERVICE
systemctl restart $SERVICE
for _ in 1 2 3 4 5 6 7 8 9 10; do
  curl -fsS -m 2 http://127.0.0.1:8080/healthz 2>/dev/null && { echo "relay is running; previous files in $keep"; exit 0; }
  sleep 1
done
echo "the relay does not answer; previous files in $keep"
journalctl --namespace=$SERVICE -n 15 --no-pager
exit 1
