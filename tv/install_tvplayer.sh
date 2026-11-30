#!/bin/sh
# Puts a newly built relay and page in place on the TV, for development (the installer in installer/
# is the way to install). Run on the TV after copying hdhr-relay.new and tvplayer.template.html into
# /APPS/hdhr. The page it first replaced is kept beside the new one, named with the date below.
set -e
D=2026-11-29
cd /APPS/hdhr
# stop relays left from testing (ours), then put the new one in place
for P in $(ps | awk '/[h]dhr-relay|[L]auncher-hdhrtv/{print $1}'); do kill $P 2>/dev/null || true; done
sleep 1
mv -f hdhr-relay.new hdhr-relay
chmod 755 hdhr-relay
rm -f /APPS/launcher/bin/Launcher-hdhrtv
ln hdhr-relay /APPS/launcher/bin/Launcher-hdhrtv
# launcher entry: address, port, seconds without a caller before it exits
[ -f /APPS/launcher/allowlist.before-hdhrtv-$D ] || cp -p /APPS/launcher/allowlist /APPS/launcher/allowlist.before-hdhrtv-$D
grep -v '^hdhrtv=' /APPS/launcher/allowlist > /APPS/launcher/allowlist.new
# "auto": the relay finds the HDHomeRun on the home network itself (an address may be given instead)
echo 'hdhrtv=Launcher-hdhrtv auto 18555 10' >> /APPS/launcher/allowlist.new
cat /APPS/launcher/allowlist.new > /APPS/launcher/allowlist
rm -f /APPS/launcher/allowlist.new
# the tile's page, with the launcher's token put in here on the TV (it is never printed)
[ -f /var/local/hdhr/index.html.ffplay-$D ] || cp -p /var/local/hdhr/index.html /var/local/hdhr/index.html.ffplay-$D
sed "s/@TOKEN@/$(cat /APPS/launcher/token)/" tvplayer.template.html > /var/local/hdhr/index.html.new
cat /var/local/hdhr/index.html.new > /var/local/hdhr/index.html
rm -f /var/local/hdhr/index.html.new
chmod 644 /var/local/hdhr/index.html
echo "installed: $(grep -c '@TOKEN@' /var/local/hdhr/index.html) token placeholders left, $(grep -c 'hdhrtv' /var/local/hdhr/index.html) launcher references"
ls -l /APPS/launcher/bin/Launcher-hdhrtv /var/local/hdhr/
grep '^hdhr' /APPS/launcher/allowlist
