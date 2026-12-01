"""Makes pictures of the page for the read-me, on the PC, without the TV.

    python tools/make_screenshots.py <lineup.json> <guide.json> <output folder> [<browser>] [<scenes>]

The page (its release form) is opened in a headless browser at the TV's size, 1920x1080, with the
relay's answers supplied from two files fetched beforehand:
    lineup.json   the HDHomeRun's own channel list   (http://<HDHomeRun>/lineup.json)
    guide.json    Silicondust's guide answer         (what the page itself asks for)
so the lists show real channels and programmes as they were when the files were fetched. Channel logos
are loaded from Silicondust's picture server by the page, as on the TV. No broadcast picture is used:
the video plane behind the page is stood in for by a plain backdrop, or by a picture of one's own
named in SHOT_BACKDROP (a 1920x1080 image, for the read-me a public-domain photograph, so that no
broadcaster's programme is shown).

<scenes>, comma separated, chooses among: list, guide, banner, settings, settings2 (the settings
panel in the TV's-own-player picture mode), help.

One picture is saved for each scene: the channel list, the guide, the banner, the settings panel and
the help screen. The browser is Microsoft Edge or Chrome (found in their usual places, or named).
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
lineup_path, guide_path, out_dir = sys.argv[1], sys.argv[2], os.path.abspath(sys.argv[3])
browser = sys.argv[4] if len(sys.argv) > 4 else next(
    (p for p in (r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe", r"C:\Program Files\Microsoft\Edge\Application\msedge.exe",
                 r"C:\Program Files\Google\Chrome\Application\chrome.exe", "/usr/bin/chromium", "/usr/bin/google-chrome") if os.path.exists(p)), None)
if not browser:
    raise SystemExit("no browser found: give its path as the fourth argument")
os.makedirs(out_dir, exist_ok=True)
work = tempfile.mkdtemp(prefix="livetv-shots-")
page = os.path.join(work, "release.html")
subprocess.run([sys.executable, os.path.join(HERE, "release_page.py"), os.path.join(HERE, "..", "tile", "tvplayer.template.html"), page],
               check=True, stdout=subprocess.DEVNULL)
html = open(page, encoding="utf-8").read()
lineup = json.load(open(lineup_path, encoding="utf-8"))
guide = json.load(open(guide_path, encoding="utf-8"))

STUB = r"""
/* ---- for the read-me's pictures only: the relay's answers come from two files, nothing is played ---- */
var SHOT_LINEUP = %s, SHOT_GUIDE = %s, SHOT = (location.hash || '#list').slice(1);
try { localStorage.clear(); if (SHOT === 'settings2') localStorage.setItem('hdhr-sd-mode-v5', '1'); localStorage.setItem('hdhr-favs', JSON.stringify(['28', '30', '33'])); localStorage.setItem('hdhr-last-channel', '30'); } catch (e) {}
favs = ['28', '30', '33'];
if (SHOT === 'settings2') sdMode = 1;      /* the settings panel in the TV's-own-player picture mode */
function shotNowNext(n) {
  var t = Date.now() / 1000, g = null, i, now = null, next = null;
  SHOT_GUIDE.forEach(function (c) { if (String(c.GuideNumber) === n) g = c.Guide; });
  if (!g) return '{}';
  for (i = 0; i < g.length; i++) if (g[i].StartTime <= t && g[i].EndTime > t) { now = g[i]; next = g[i + 1] || null; }
  function ev(e) { return e ? { title: e.Title, text: e.Synopsis || '', start: e.StartTime, duration: e.EndTime - e.StartTime } : null; }
  return JSON.stringify({ now: ev(now), next: ev(next) });
}
get = function (url, cb) {
  var u = url.replace(RELAY, '');
  setTimeout(function () {
    if (u === '/lineup.json') cb(JSON.stringify(SHOT_LINEUP), 200);
    else if (u === '/discover.json') cb(JSON.stringify({ DeviceAuth: 'x', FriendlyName: 'HDHomeRun CONNECT QUATRO' }), 200);
    else if (url.indexOf(GUIDE_API) === 0) cb(JSON.stringify(SHOT_GUIDE), 200);
    else if (u.indexOf('/nownext/') === 0) cb(shotNowNext(u.slice(9)), 200);
    else if (u === '/tuners.json') cb(JSON.stringify([{ Resource: 'tuner0', VctNumber: cur >= 0 ? channels[cur].GuideNumber : '', SignalStrengthPercent: 100, SignalQualityPercent: 100, SymbolQualityPercent: 100 }]), 200);
    else if (u === '/devices.json') cb(JSON.stringify([{ address: '192.0.2.10', name: 'HDHomeRun CONNECT QUATRO', tuners: 4, channels: SHOT_LINEUP.length }]), 200);
    else if (u === '/tracks') cb('{"tracks":[{"lang":"eng","kind":0},{"lang":"aus","kind":3}]}', 200);
    else if (u === '/reception') cb(JSON.stringify({ channel: cur >= 0 ? channels[cur].GuideNumber : '', minute: SHOT === 'banner2' ? 4 : SHOT === 'banner3' ? 60 : 0 }), 200);
    else if (u === '/status') cb('relay for 192.0.2.10, a channel is playing', 200);
    else cb(null, 404);
  }, 20);
};
startRelay = function (cb) { cb(200); };
waitForRelay = function (tries, cb) { cb(true); };
window.fetch = function () { return new Promise(function () {}); };       /* a channel "plays": the request simply stays open */
function shotKey(k) { var e = document.createEvent('Event'); e.initEvent('keydown', true, true); e.keyCode = k; document.dispatchEvent(e); }
/* the video plane is behind the page on the TV; here a plain backdrop stands in for the picture */
var shotBack = document.createElement('div');
shotBack.style.cssText = 'position:fixed;left:0;top:0;width:1920px;height:1080px;z-index:-1;background:' +
  (%s ? 'url(backdrop.png) center / cover no-repeat' : 'radial-gradient(ellipse at 68%% 42%%, #5f7fa6 0%%, #2c4466 38%%, #101c30 78%%, #070c16 100%%)');
document.addEventListener('DOMContentLoaded', function () { document.body.appendChild(shotBack); });
if (document.body) document.body.appendChild(shotBack);
setTimeout(function () {
  document.documentElement.style.background = 'transparent';
  document.body.style.background = 'transparent';
  if (SHOT === 'list') { shotKey(13); setTimeout(function () { shotKey(40); }, 1500); }
  else if (SHOT === 'guide') { shotKey(13); setTimeout(function () { shotKey(39); }, 1500); setTimeout(function () { shotKey(40); }, 2600); }
  else if (SHOT.indexOf('banner') === 0) { setTimeout(function () { shotKey(406); }, 1200); }
  else if (SHOT.indexOf('settings') === 0) { shotKey(39); setTimeout(function () { shotKey(40); }, 600); }
  else if (SHOT === 'help') { shotKey(403); }
}, 1200);
"""
backdrop = os.environ.get("SHOT_BACKDROP")
if backdrop:
    shutil.copyfile(backdrop, os.path.join(work, "backdrop.png"))
stub = STUB % (json.dumps(lineup), json.dumps(guide), "true" if backdrop else "false")
marker = "startRelay(function () {\n  waitForRelay(25,"
if marker not in html.replace("\r\n", "\n"):
    raise SystemExit("the page's start-up lines were not found: has the page changed?")
html = html.replace("\r\n", "\n").replace(marker, stub + "\n" + marker)
shot_page = os.path.join(work, "shot.html")
open(shot_page, "w", encoding="utf-8").write(html)
for scene in (sys.argv[5].split(",") if len(sys.argv) > 5 else ("list", "guide", "banner", "settings", "help")):
    target = os.path.join(out_dir, "%s.png" % scene)
    if os.path.exists(target):
        os.remove(target)
    subprocess.run([browser, "--headless=new", "--disable-gpu", "--hide-scrollbars", "--force-device-scale-factor=1",
                    "--window-size=1920,1080", "--virtual-time-budget=9000", "--user-data-dir=" + os.path.join(work, "profile-" + scene),
                    "--screenshot=" + target, "file:///" + shot_page.replace("\\", "/") + "#" + scene],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=120)
    for _ in range(60):                 # the browser returns before the picture is written
        if os.path.exists(target) and os.path.getsize(target) > 0:
            break
        time.sleep(0.5)
    print(scene, "saved" if os.path.exists(target) else "NOT saved", target)
