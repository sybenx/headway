// Stand at real stops at set times and check what the phone tells the watch.
// Reads the data tools/data.sh builds; no watch and no network.
//
//   sh tools/data.sh && node tools/test-phone.js
process.env.TZ = 'America/Denver';
var fs = require('fs'), path = require('path'), vm = require('vm'), root = path.join(__dirname, '..');
var src = fs.readFileSync(root + '/src/pkjs/index.js', 'utf8');
var files = {}, RealDate = Date, failed = 0;
// A length-delimited protobuf field, and a number one, for a made-up alert.
function vi(n) { var o = []; do { var c = n % 128; n = Math.floor(n / 128); o.push(n ? c + 128 : c); } while (n); return o; }
function ld(f, b) { b = typeof b === 'string' ? Array.from(Buffer.from(b)) : b; return vi(f * 8 + 2).concat(vi(b.length), b); }
function num(f, v) { return vi(f * 8).concat(vi(v)); }
function alertFor(ids, text, from, until) {
  var a = ld(1, num(1, from).concat(num(2, until)));
  ids.forEach(function (id) { a = a.concat(ld(5, ld(5, id))); });
  return Uint8Array.from(ld(2, ld(1, 'x').concat(ld(5, a.concat(ld(10, ld(1, ld(1, 'Notice')))).concat(ld(11, ld(1, ld(1, text))))))));
}
function run(o, done) {
  var now = new RealDate(o.at).getTime(), sent = [], handlers = {}, store = {}, timers = [];
  function D(a, b, c, d, e, f) {
    if (!(this instanceof D)) return new RealDate(now).toString();
    return arguments.length === 0 ? new RealDate(now) : arguments.length === 1 ? new RealDate(a) : new RealDate(a, b, c, d || 0, e || 0, f || 0);
  }
  D.now = function () { return now; }; D.prototype = RealDate.prototype;
  function XHR() {}
  XHR.prototype = { open: function (m, u) { this.u = u; }, setRequestHeader: function () {}, send: function () {
    var me = this, m = /data\/v2\/(.*)$/.exec(me.u);
    setImmediate(function () {
      me.status = 200;
      if (m) { try { me.responseText = files[m[1]] = files[m[1]] || fs.readFileSync(root + '/site/data/v2/' + m[1], 'utf8'); } catch (e) { me.status = 404; } }
      else if (/alerts/.test(me.u) && o.alert) me.response = o.alert;
      else if (/live\.cacherider/.test(me.u) && o.live) me.responseText = JSON.stringify({ t: now / 1000, now: now / 1000, trips: o.live, at: (o.buses || []).map(function (b) { return [b[0], b[1], now / 1000 - b[2], b[3]]; }) });
      else me.status = 404;
      me.onload();
    });
  } };
  var ctx = { console: { log: function (x) { if (process.env.V) console.log('   ', x); } }, Date: D, XMLHttpRequest: XHR, Uint8Array: Uint8Array,
    setTimeout: function () {}, setInterval: function () {}, decodeURIComponent: decodeURIComponent, escape: escape,
    localStorage: { getItem: function (k) { return k in store ? store[k] : null; }, setItem: function (k, v) { store[k] = String(v); }, removeItem: function (k) { delete store[k]; } },
    navigator: { geolocation: { getCurrentPosition: function (ok) { setImmediate(function () { ok({ coords: { latitude: o.lat, longitude: o.lon, accuracy: 15 } }); }); } } },
    Pebble: { addEventListener: function (n, f) { handlers[n] = f; }, sendAppMessage: function (m) { sent.push(m); } },
    require: function (n) {
      if (/clay\/dist/.test(n)) return function () {};
      if (/clay-round/.test(n)) return function () {};
      return JSON.parse(fs.readFileSync(path.join(root, 'src/pkjs', n)));
    } };
  vm.runInNewContext(src, ctx);
  handlers.ready();
  setTimeout(function () {
    sent.length = 0;
    handlers.appmessage({ payload: o.buses ? { LATE: 1 } : { FLICK: 1 } });
    setTimeout(function () {
      if (!o.walk) return done(sent);
      // Then so many metres north, and the watch asks for a look.
      now += 5 * 60000; o.lat += o.walk / 111320; sent.length = 0;
      handlers.appmessage({ payload: { LOOK: 1 } });
      setTimeout(function () { done(sent); }, 250);
    }, 250);
  }, 400);
}
function stop(id) { var f = JSON.parse(fs.readFileSync(root + '/site/data/v2/cvtd/stops.json')).stops.filter(function (s) { return s[0] === id; })[0]; return { lat: f[1], lon: f[2] }; }
function clock(s) { var d = new RealDate(s * 1000); return d.getDay() + ' ' + d.getHours() + ':' + ('0' + d.getMinutes()).slice(-2); }
function said(sent) {
  var m = sent.filter(function (x) { return x.SV_N !== undefined; }).pop();
  if (!m) return 'nothing';
  if (m.SV_SHUT !== undefined) return m.SV_STOP + ' SHUT ' + m.SV_SHUT + ' ' + m.SV_DIST;
  return m.SV_STOP + ': ' + (m.SV_LIST || '').split('\n').map(function (l) {
    var f = l.split('|'); return f.length < 4 ? '' : clock(+f[0]) + ' ' + f[3].replace(/:\d+/g, '') + '>' + f[2] + (+f[1] & 1 ? ' TIMETABLE' : '') + (+f[1] & 2 ? ' LAST' : ''); }).join('; ');
}
module.exports = { run: run, stop: stop, said: said, alertFor: alertFor };
// The stops and times are in test-phone.json: what must be in the answer (has), and what must not (not).
if (require.main === module) {
  var list = JSON.parse(fs.readFileSync(__dirname + '/test-phone.json')), i = 0;
  (function next() {
    var t = list[i++];
    if (!t) { console.log(failed ? failed + ' FAILED' : 'all ' + list.length + ' good'); process.exit(failed ? 1 : 0); }
    var p = t.id ? stop(t.id) : t, o = { lat: p.lat, lon: p.lon, at: t.at, live: t.live, walk: t.walk };
    if (t.buses) { o.live = {}; o.buses = t.buses.map(function (b) { var s = stop(b[0]); return [s.lat + b[1] / 111320, s.lon, b[2], b[3]]; }); }
    if (t.alert) o.alert = alertFor(t.alert.stops, t.alert.text, new RealDate(t.at).getTime() / 1000 - 86400, new RealDate(t.at).getTime() / 1000 + 86400);
    run(o, function (sent) {
      var got = t.buses ? 'late ' + sent.filter(function (m) { return m.LATE; }).map(function (m) { return [0, 2].map(function (i) { var v = m.LATE[i] + 256 * m.LATE[i + 1]; return v === 65535 ? '-' : Math.floor(v / 60) + ':' + ('0' + v % 60).slice(-2); }).join(' '); }).join() : t.walk ? (sent.some(function (m) { return m.CD_END; }) ? 'gone' : 'still there') : t.hub ? JSON.stringify(sent.map(function (m) { return [m.TR_STATE, m.TR_L, m.TR_LI]; })) : said(sent);
      var bad = (t.has || []).filter(function (x) { return got.indexOf(x) < 0; }).concat((t.not || []).filter(function (x) { return got.indexOf(x) >= 0; }));
      if (bad.length) failed++;
      console.log((bad.length ? 'FAIL ' : 'ok   ') + t.what + '\n       ' + got + (bad.length ? '\n       wrong: ' + bad.join(' / ') : ''));
      next();
    });
  })();
}
