// Which ways does the TV's model add-on report back? Registers observers on the create action and on the
// media player's state and reply keys, creates one LocalMedia player, prints every notification for a few
// seconds, then destroys any player whose id was reported. Run with phoenix's binary and library path.
// A checking tool, not part of a release.
'use strict';
const tvinfo = require('/APPS/pkgs/tv.vidaa.jsservice.basic/current/services/tvinfo/build/Release/tvinfo.node');
const A = 'kilby.action.media.';
const V = 'kilby.vstr.media.';
const keys = [A + 'create.player/xr', A + 'destroy.player/x', V + 'player.state/r', V + 'player.reply/r', V + 'player.event/r'];
const seen = [];
tvinfo.startBizListener((v) => {
    const t = String(v);
    console.log('notify:', t.slice(0, 400));
    const m = t.match(/"(\d{9})"/);
    if (m && seen.indexOf(m[1]) < 0) seen.push(m[1]);
});
tvinfo.init(keys, (err) => {
    if (err) { console.log('init error', err); process.exit(1); }
    [['vector_string', A + 'create.player', 'create'], ['string', A + 'create.player', 'create2'], ['vector_string', V + 'player.state', 'state'],
     ['vector_string', V + 'player.reply', 'reply'], ['vector_string', V + 'player.event', 'event']].forEach((o) => {
        let r;
        try { r = tvinfo.registerBizObserver(o[0], o[1], o[2]); } catch (e) { r = 'error ' + e.message; }
        console.log('observe', o[1], '->', r);
    });
    const r = tvinfo.set('action', A + 'create.player', ['931', 'LocalMedia', '0']);
    console.log('create ->', r);
    setTimeout(() => { ['vector_string', 'string', 'action'].forEach((t) => { try { console.log('get', t, '->', String(tvinfo.get(t, A + 'create.player')).slice(0, 300)); } catch (e) { console.log('get', t, 'error', e.message); } }); }, 1500);
    setTimeout(() => {
        seen.forEach((pid) => console.log('destroy', pid, '->', tvinfo.set('action', A + 'destroy.player', [pid, 'LocalMedia'])));
        setTimeout(() => process.exit(0), 1000);
    }, 5000);
});
setTimeout(() => process.exit(1), 20000);
