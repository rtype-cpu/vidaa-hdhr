// Plays channels through the TV's own media player, set up as its media app sets it up ("LocalMedia",
// video play mode 7: a full-HD picture box and the media app's picture processing), for the relay's
// "TV's media player" picture mode.
//
// Run by the relay with the TV's own Node.js program (phoenix's) and its library path:
//     phoenix media-helper.js
// It reads commands, one a line, on its standard input:
//     play <address>     play this (a relay channel address); a player already playing is stopped first
//     stop               stop and remove the player
// and ends, stopping the player first, when its standard input closes (the relay has ended).
// What it is doing is kept in /dev/shm/hdhr-media.json for the page: {"state", "pid", "url", "error", "t"}
// with state one of: idle, creating, preparing, prepared, starting, playing, stopping, error.
//
// How: the model add-on of phoenix's tvinfo service (it can invoke any of the TV's model actions); the
// same four actions the system UI's media app uses: create.player, player.prepare, player.start,
// player.stop and destroy.player. The new player's id is not handed back to callers outside the system
// UI, so it is read from the TV's log, where the media service writes it (at the TV's normal log level);
// the player's state comes back as notifications.
'use strict';
const fs = require('fs');
const readline = require('readline');
const tvinfo = require('/APPS/pkgs/tv.vidaa.jsservice.basic/current/services/tvinfo/build/Release/tvinfo.node');

const APP = 'LocalMedia';
const A = 'kilby.action.media.';
const STATE_KEY = 'kilby.vstr.media.player.state';
const STATUS = '/dev/shm/hdhr-media.json';
const LOGS = ['/var/log/log.txt', '/var/log/log.txt.1'];
const STATES = { 0: 'idle', 1: 'preparing', 2: 'prepared', 3: 'starting', 4: 'playing', 5: 'paused', 6: 'stopping', 7: 'stopped', 200: 'error' };

let cur = null;          // { pid, resId, url, state }
let reqNo = 100 + Math.floor(Math.random() * 700);
let ready = false;
const queue = [];

function status(state, extra) {
    const o = Object.assign({ state, pid: cur ? cur.pid : '', url: cur ? cur.url : '', t: Date.now() }, extra || {});
    try {
        fs.writeFileSync(STATUS + '.tmp', JSON.stringify(o));
        fs.renameSync(STATUS + '.tmp', STATUS);
    } catch (e) { /* nothing to be done */ }
    console.log(JSON.stringify(o));
}
function invoke(key, args) {
    try { return tvinfo.set('action', A + key, args); } catch (e) { return 'error ' + e.message; }
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// the media service logs the create as "onActionMediaCreatePlayer() <media biz> reqid=N," and, a few lines
// on, the player's number ("createPlayer() plid=0000xxxx") and full id ("cnplId=0x1001xxxx")
function findPid(reqId) {
    for (const file of LOGS) {
        let log;
        try { log = fs.readFileSync(file, 'latin1').split('\n'); } catch (e) { continue; }
        for (let i = log.length - 1; i >= 0; i--) {
            if (!log[i].includes('onActionMediaCreatePlayer() <media biz> reqid=' + reqId + ',')) continue;
            for (let k = i; k < Math.min(log.length, i + 400); k++) {
                const m = log[k].match(/cnplId=0x([0-9a-fA-F]+)/);
                if (m) return String(parseInt(m[1], 16));
                const n = log[k].match(/HmsConnectionDefault::createPlayer\(\) plid=([0-9a-fA-F]+)/);
                if (n) return String(0x10010000 + parseInt(n[1], 16));
            }
            return null;
        }
    }
    return null;
}

async function stopCur() {
    const p = cur;
    if (!p) return;
    cur = null;
    status('stopping', { pid: p.pid, url: p.url });
    invoke('player.stop', [p.pid, p.resId, APP, '0']);
    await sleep(300);
    invoke('destroy.player', [p.pid, APP]);
    status('idle');
}

// One thing at a time: the media service mixes up creates that overlap (quick channel changes did), and
// a player whose create went wrong cannot be found again to remove. So requests only set what is wanted;
// one worker brings the player there step by step, always towards the latest wish, and every player it
// creates it also removes.
let wanted = '';          // the address wanted playing, '' for nothing
let busy = null;          // the worker, while it runs (a promise)

function want(url) {
    wanted = url;
    if (!busy) busy = worker().catch((e) => status('error', { error: String(e) })).then(() => { busy = null; });
}

async function worker() {
    for (;;) {
        const target = wanted;
        // already there, unless the player has stopped or failed meanwhile (the TV stops it by itself when
        // the app in front changes, Live TV closing for one)
        if ((cur ? cur.url : '') === target && !(cur && cur.state >= 6)) return;
        if (cur) await stopCur();
        if (target) await startOne(target);
    }
}

// create, prepare and start one player for url; returns early (leaving the player in cur, for the
// worker to remove) as soon as something else is wanted
async function startOne(url) {
    reqNo = reqNo >= 899 ? 100 : reqNo + 1;
    const reqId = String(reqNo);
    status('creating', { url });
    const r = invoke('create.player', [reqId, APP, '0']);
    if (r !== 'success') {
        status('error', { url, error: 'create: ' + r });
        if (wanted === url) wanted = '';               // not tried again until asked again
        return;
    }
    let pid = null;
    for (let i = 0; i < 80 && !pid; i++) {          // the log is written a few seconds late at times
        await sleep(250);
        pid = findPid(reqId);
    }
    if (!pid) {
        status('error', { url, error: 'no player id for request ' + reqId });
        if (wanted === url) wanted = '';
        return;
    }
    const p = { pid, resId: String(10000 + reqNo), url, state: 0 };
    cur = p;
    if (wanted !== url) return;
    const extend = { DLNA: false, Region: '', VideoPlayMode: 7, MultiviewMode: '0', SwitchSourceFlag: 0, BGMusic: false };
    status('preparing');
    invoke('player.prepare', [pid, p.resId, APP, url, '1', '0', JSON.stringify(extend)]);
    // "start" is taken only once the player is prepared
    for (let i = 0; i < 60 && wanted === url && p.state < 2; i++) await sleep(250);
    if (wanted !== url) return;
    for (let tries = 0; tries < 4 && wanted === url && p.state < 3; tries++) {
        status('starting');
        invoke('player.start', [pid, p.resId, APP, '0']);
        for (let i = 0; i < 12 && wanted === url && p.state < 3; i++) await sleep(250);
    }
    if (wanted === url && p.state < 3) status('error', { error: 'did not start (state ' + p.state + ')' });
}

// state notifications: [pid, resId, appName, url, state, ...]
function onNotify(v) {
    let o;
    try { o = JSON.parse(String(v)); } catch (e) { return; }
    Object.keys(o).forEach((k) => {
        const a = o[k];
        if (!Array.isArray(a) || !cur || String(a[0]) !== cur.pid) return;
        const st = parseInt(a[4], 10);
        if (isNaN(st)) return;
        cur.state = st;
        if (st === 200) status('error', { error: 'player error ' + (a[6] || '') + ' ' + (a[7] || '') });
        else status(STATES[st] || ('state ' + st));
    });
}

function command(line) {
    const sp = line.indexOf(' ');
    const cmd = sp < 0 ? line.trim() : line.slice(0, sp);
    const arg = sp < 0 ? '' : line.slice(sp + 1).trim();
    if (cmd === 'play' && arg) want(arg);
    else if (cmd === 'stop') want('');
}
async function finish() {
    wanted = '';
    if (busy) await busy;
    await stopCur();
    try { tvinfo.destroyBizProxy(); } catch (e) { /* ending anyway */ }
    process.exit(0);
}

tvinfo.startBizListener(onNotify);
tvinfo.init([A + 'create.player/x', A + 'player.prepare/x', A + 'player.start/x', A + 'player.stop/x',
             A + 'destroy.player/x', STATE_KEY + '/r'], (err) => {
    if (err) {
        status('error', { error: 'model: ' + err });
        process.exit(1);
    }
    try { tvinfo.registerBizObserver('vector_string', STATE_KEY, 'state'); } catch (e) { /* states then come only as the waits time out */ }
    ready = true;
    status('idle');
    queue.splice(0).forEach(command);
});
readline.createInterface({ input: process.stdin }).on('line', (l) => (ready ? command(l) : queue.push(l))).on('close', finish);
process.on('SIGTERM', finish);
