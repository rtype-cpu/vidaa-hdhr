// Uses the TV's own model add-on (the one phoenix's tvinfo service uses) from a separate Node process,
// run with phoenix's Node binary and library path:  phoenix model_probe.js <mode> [url]
//   read          read one harmless value (the software version)
//   play <url> [playerType] [videoPlayMode]
//                 create a "LocalMedia" media player and play <url> with it, as the system UI's media
//                 app does (video play mode 7); the player id is kept in ./player.json
//   stop          stop and destroy the player kept in ./player.json
//   destroy <id>  destroy players left over from earlier tries
// The player id the TV gives back is read from the TV's log (/var/log/log.txt, with log.on).
// A checking tool, not part of a release.
'use strict';
const fs = require('fs');
const tvinfo = require('/APPS/pkgs/tv.vidaa.jsservice.basic/current/services/tvinfo/build/Release/tvinfo.node');
const mode = process.argv[2] || 'read';
const url = process.argv[3] || '';
const A = 'kilby.action.media.';
const keys = ['kilby.sl2.str.hisfactory.software.version/r', A + 'create.player/x', A + 'player.prepare/x', A + 'player.start/x', A + 'player.stop/x', A + 'destroy.player/x'];
const APP = 'LocalMedia';

function invoke(key, args) {
    const r = tvinfo.set('action', key, args);
    console.log(key.replace(A, ''), JSON.stringify(args).slice(0, 200), '->', r);
    return r;
}
function findPid(reqId) {
    // the media biz logs the result of the create, with the request id and the new player id
    // ("onActionMediaCreatePlayer() <media biz> reqid=N ..." and, a few lines on, "cnplId=0x10012142")
    const log = fs.readFileSync('/var/log/log.txt', 'latin1').split('\n');
    for (let i = log.length - 1; i >= 0; i--) {
        if (log[i].includes('onActionMediaCreatePlayer() <media biz> reqid=' + reqId + ',')) {
            for (let k = i; k < Math.min(log.length, i + 60); k++) {
                const m = log[k].match(/cnplId=0x([0-9a-fA-F]+)/);
                if (m) return String(parseInt(m[1], 16));
                // the media service's own line comes first: the id is the LocalMedia connection (0x1001) and this number
                const n = log[k].match(/HmsConnectionDefault::createPlayer\(\) plid=([0-9a-fA-F]+)/);
                if (n) return String(0x10010000 + parseInt(n[1], 16));
            }
        }
    }
    return null;
}
tvinfo.startBizListener((v) => console.log('notify:', String(v).slice(0, 300)));
tvinfo.init(keys, (err) => {
    if (err) { console.log('init error', err); process.exit(1); }
    if (mode === 'read') {
        console.log('read:', tvinfo.get('string', 'kilby.sl2.str.hisfactory.software.version'));
        return setTimeout(() => process.exit(0), 500);
    }
    if (mode === 'stop') {
        const p = JSON.parse(fs.readFileSync('player.json', 'utf8'));
        invoke(A + 'player.stop', [p.pid, p.resId, APP, '0']);
        setTimeout(() => invoke(A + 'destroy.player', [p.pid, APP]), 1000);
        return setTimeout(() => process.exit(0), 2500);
    }
    if (mode === 'start') {                       // start the player kept in ./player.json again
        const p = JSON.parse(fs.readFileSync('player.json', 'utf8'));
        invoke(A + 'player.start', [p.pid, p.resId, APP, '0']);
        return setTimeout(() => process.exit(0), 1500);
    }
    if (mode === 'destroy') {                     // destroy <id> [<id> ...]: players left over from earlier tries
        process.argv.slice(3).forEach((pid) => invoke(A + 'destroy.player', [pid, APP]));
        return setTimeout(() => process.exit(0), 1500);
    }
    if (mode === 'play') {
        const reqId = String(900 + Math.floor(Math.random() * 99));
        invoke(A + 'create.player', [reqId, APP, process.argv[4] || '0']);
        let tries = 0;
        const wait = setInterval(() => {
            const pid = findPid(reqId);
            if (!pid && ++tries < 60) return;
            clearInterval(wait);
            if (!pid) { console.log('no player id found for request', reqId); process.exit(1); }
            const resId = '10777';
            console.log('player id', pid);
            fs.writeFileSync('player.json', JSON.stringify({ pid, resId }));
            const extend = { DLNA: false, Region: '', VideoPlayMode: parseInt(process.argv[5] || '7', 10), MultiviewMode: '0', SwitchSourceFlag: 0, BGMusic: false };
            invoke(A + 'player.prepare', [pid, resId, APP, url, '1', '0', JSON.stringify(extend)]);
            setTimeout(() => { invoke(A + 'player.start', [pid, resId, APP, '0']); setTimeout(() => process.exit(0), 1500); }, 3000);
        }, 250);
    }
});
setTimeout(() => { console.log('timeout'); process.exit(1); }, 30000);
