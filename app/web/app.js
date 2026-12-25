'use strict';

// Same code runs as a web page on the router and inside the Android app.
// In the app, window.Native does the HTTPS calls (pinned certificate) and keeps the password.
const native = window.Native;
const demo = !native && location.search.includes('demo');
const $ = s => document.querySelector(s);
const $$ = s => [...document.querySelectorAll(s)];
const NULL_SESSION = '0'.repeat(32);

let session = NULL_SESSION;
let tab = 'home';
let prevLive = null;
let live = [];
let timer = null;
let generation = 0;

if (!native) document.body.classList.add('web');

/* ---------- transport ---------- */

const pending = new Map();
let nextId = 1;
window.nativeReply = (id, ok, text) => {
	const p = pending.get(id);
	if (!p) return;
	pending.delete(id);
	ok ? p.resolve(text) : p.reject(new Error(text));
};

async function post(body) {
	if (native) {
		return new Promise((resolve, reject) => {
			const id = nextId++;
			pending.set(id, { resolve, reject });
			native.post(id, body);
		});
	}
	const r = await fetch('/ubus', { method: 'POST', body, signal: AbortSignal.timeout(20000) });
	return r.text();
}

async function ubus(object, method, args = {}) {
	if (demo) return demoCall(method, args);
	const reply = JSON.parse(await post(JSON.stringify({
		jsonrpc: '2.0', id: nextId++, method: 'call', params: [session, object, method, args]
	})));
	// -32002 = access denied (expired session), 6 = permission denied / wrong password
	const code = reply.error ? reply.error.code : reply.result[0];
	if (code) {
		const e = new Error(reply.error ? reply.error.message : 'ubus ' + code);
		e.denied = code === -32002 || code === 6;
		throw e;
	}
	return reply.result[1] || {};
}

async function login(user, pass) {
	session = NULL_SESSION;
	const r = await ubus('session', 'login', { username: user, password: pass, timeout: 900 });
	session = demo ? 'demo' : r.ubus_rpc_session;
}

let credentials = null;

async function call(method, args) {
	try {
		return await ubus('myhome', method, args);
	} catch (e) {
		if (!e.denied || !credentials) throw e;
		await login(credentials.user, credentials.pass);
		return ubus('myhome', method, args);
	}
}

/* ---------- helpers ---------- */

function el(tag, attrs = {}, ...children) {
	const n = document.createElement(tag);
	Object.assign(n, attrs);
	n.append(...children.filter(c => c !== null && c !== undefined));
	return n;
}

const mbps = v => (v >= 100 ? v.toFixed(0) : v.toFixed(1));

function duration(s) {
	const d = Math.floor(s / 86400), h = Math.floor(s % 86400 / 3600), m = Math.floor(s % 3600 / 60);
	return d ? `${d}η ${h}ω` : h ? `${h}ω ${m}λ` : `${m} λεπτά`;
}

/* ---------- charts (single y axis, hover/touch tooltip) ---------- */

function chart(box, times, series, unit) {
	box.textContent = '';
	if (times.length < 2) {
		box.append(el('p', { className: 'muted', textContent: 'Συλλέγονται δεδομένα…' }));
		return;
	}
	const W = Math.max(box.clientWidth, 280), H = 140, L = 34, B = 18, T = 6;
	const max = Math.max(1, ...series.flatMap(s => s.values.filter(v => v !== null))) * 1.1;
	const x = i => L + i * (W - L - 4) / (times.length - 1);
	const y = v => T + (H - T - B) * (1 - v / max);
	const NS = 'http://www.w3.org/2000/svg';
	const svg = document.createElementNS(NS, 'svg');
	svg.setAttribute('viewBox', `0 0 ${W} ${H}`);
	const add = (tag, attrs, text) => {
		const n = document.createElementNS(NS, tag);
		for (const k in attrs) n.setAttribute(k, attrs[k]);
		if (text !== undefined) n.textContent = text;
		svg.append(n);
		return n;
	};
	for (const f of [0, 0.5, 1]) {
		const v = max / 1.1 * f;
		add('line', { x1: L, x2: W, y1: y(v), y2: y(v), stroke: 'var(--line)' });
		add('text', { x: 0, y: y(v) + 4 }, v >= 10 ? v.toFixed(0) : v.toFixed(1));
	}
	const clock = t => new Date(t * 1000).toLocaleTimeString('el-GR', { hour: '2-digit', minute: '2-digit' });
	add('text', { x: L, y: H - 4 }, clock(times[0]));
	add('text', { x: W - 2, y: H - 4, 'text-anchor': 'end' }, clock(times[times.length - 1]));
	for (const s of series) {
		let d = '', pen = 'M';
		s.values.forEach((v, i) => {
			if (v === null) { pen = 'M'; return; }
			d += `${pen}${x(i).toFixed(1)},${y(v).toFixed(1)}`;
			pen = 'L';
		});
		add('path', { d, fill: 'none', stroke: `var(--${s.color})`, 'stroke-width': 2, 'stroke-linejoin': 'round' });
	}
	const cross = add('line', { y1: T, y2: H - B, stroke: 'var(--muted)', visibility: 'hidden' });
	const tip = $('#tooltip');
	svg.addEventListener('pointermove', ev => {
		const r = svg.getBoundingClientRect();
		const i = Math.max(0, Math.min(times.length - 1,
			Math.round(((ev.clientX - r.left) * W / r.width - L) / (W - L - 4) * (times.length - 1))));
		cross.setAttribute('x1', x(i));
		cross.setAttribute('x2', x(i));
		cross.setAttribute('visibility', 'visible');
		tip.textContent = [clock(times[i]), ...series.map(s =>
			`${s.name}: ${s.values[i] === null ? '–' : s.values[i].toFixed(1)} ${unit}`)].join('\n');
		tip.hidden = false;
		tip.style.left = Math.min(ev.clientX + 12, innerWidth - 150) + 'px';
		tip.style.top = (r.top - 10) + 'px';
	});
	svg.addEventListener('pointerleave', () => {
		tip.hidden = true;
		cross.setAttribute('visibility', 'hidden');
	});
	box.append(svg);
}

/* ---------- views ---------- */

async function refreshLive() {
	const l = await call('live');
	if (prevLive && l.time > prevLive.time && l.wan.rx >= prevLive.wan.rx) {
		const dt = l.time - prevLive.time;
		const rx = (l.wan.rx - prevLive.wan.rx) * 8 / 1e6 / dt;
		const tx = (l.wan.tx - prevLive.wan.tx) * 8 / 1e6 / dt;
		live.push({ time: l.time, rx, tx, cpu: 100 * (1 - (l.cpu.idle - prevLive.cpu.idle) / Math.max(1, l.cpu.total - prevLive.cpu.total)) });
		live = live.slice(-60);
		$('#rx-now').textContent = mbps(rx) + ' Mbps';
		$('#tx-now').textContent = mbps(tx) + ' Mbps';
		chart($('#chart-live'), live.map(p => p.time), [
			{ name: 'Λήψη', color: 'down', values: live.map(p => p.rx) },
			{ name: 'Αποστολή', color: 'up', values: live.map(p => p.tx) }
		], 'Mbps');
	}
	prevLive = l;
}

async function refreshSpeed() {
	const s = await call('speed');
	const r = s.result;
	const running = r && r.state === 'running' && Date.now() / 1000 - r.time < 120;
	$('#st-start').disabled = running;
	$('#st-start').textContent = running ? 'Μέτρηση σε εξέλιξη…' : 'Μέτρηση τώρα';
	$('#st-hourly').checked = s.hourly;
	const last = s.history[s.history.length - 1];
	$('#st-down').textContent = last ? mbps(last[1]) + ' Mbps' : '–';
	$('#st-up').textContent = last ? mbps(last[2]) + ' Mbps' : '–';
	const when = t => new Date(t * 1000).toLocaleString('el-GR', { day: '2-digit', month: '2-digit', hour: '2-digit', minute: '2-digit' });
	$('#st-info').textContent = running ? 'Διαρκεί περίπου 25 δευτερόλεπτα.'
		: last ? `Τελευταία: ${when(last[0])}, ping ${last[3] >= 0 ? last[3].toFixed(0) : '–'} ms` : 'Δεν έχει γίνει ακόμα μέτρηση.';
	$('#st-history').replaceChildren(el('table', {},
		el('tr', {}, ...['Πότε', 'Λήψη', 'Αποστολή'].map(h => el('th', { textContent: h }))),
		...s.history.slice().reverse().map(x => el('tr', {},
			...[when(x[0]), mbps(x[1]), mbps(x[2])].map(v => el('td', { textContent: v }))))));
}

function tile(label, value) {
	return el('div', { className: 'tile' }, label, el('strong', { textContent: value }));
}

function row(title, detail, ...side) {
	return el('li', {}, el('div', {}, title, el('small', { textContent: detail })), el('div', {}, ...side));
}

function state(ok, good, bad) {
	return el('span', { className: ok ? 'ok-text' : 'bad-text', textContent: ok ? '✓ ' + good : '✕ ' + bad });
}

function toggle(on, handler) {
	const b = el('button', { className: 'toggle' + (on ? ' on' : ''), textContent: on ? 'Ενεργό' : 'Κλειστό', onclick: handler });
	b.setAttribute('role', 'switch');
	b.setAttribute('aria-checked', on ? 'true' : 'false');
	return b;
}

async function refreshStatus() {
	const s = await call('status');
	const temp = s.temps.length ? Math.max(...s.temps) : 0;
	const cpu = live.length ? live[live.length - 1].cpu : null;
	$('#health').replaceChildren(
		tile('Μοντέλο', s.model || '–'),
		tile('Σε λειτουργία', duration(s.uptime)),
		tile('Θερμοκρασία', temp ? temp.toFixed(0) + ' °C' : '–'),
		tile('CPU', cpu === null ? '–' : cpu.toFixed(0) + ' %'),
		tile('Ελεύθερη RAM', (s.memory.available / 1048576).toFixed(0) + ' MB'),
		tile('Δίσκος', s.disk.total_kb ? (100 * s.disk.used_kb / s.disk.total_kb).toFixed(0) + ' %' : '–'),
		tile('Διαφημίσεις', s.adblock.domains.toLocaleString('el-GR'))
	);
	const wan = s.interfaces.wan || {};
	$('#services').replaceChildren(
		row('Internet', wan.ipv4 || '', state(wan.up, 'συνδεδεμένο', 'εκτός')),
		row('Adblock', s.adblock.domains.toLocaleString('el-GR') + ' domains', state(s.adblock.active, 'ενεργό', 'ανενεργό')),
		row('banIP (προστασία)', s.banip.elements, state(/active/.test(s.banip.status), 'ενεργό', s.banip.status)),
		row('Τηλέφωνο (VoIP)',
			s.voip.registration === 'registered' ? 'Εγγεγραμμένο στη Vodafone' : 'Χωρίς εγγραφή SIP',
			state(s.voip.running, 'τρέχει', 'σταματημένο')),
		...s.radios.map(r => row('Wi-Fi ' + (r.band || r.name),
			r.networks.map(n => n.ssid).join(', ') + ' · κανάλι ' + r.channel,
			state(r.up && !r.disabled, 'ενεργό', 'κλειστό')))
	);
}

async function refreshDevices() {
	const { devices } = await call('devices');
	devices.sort((a, b) => (b.online - a.online) || a.name.localeCompare(b.name));
	const online = devices.filter(d => d.online).length;
	$('#dev-title').textContent = `Συσκευές (${online} συνδεδεμένες)`;
	const badge = $('#dev-count');
	badge.textContent = online;
	badge.hidden = online === 0;
	$('#devices').replaceChildren(...devices.map(d => {
		const via = d.wifi ? `Wi-Fi ${d.wifi.band} · ${d.wifi.signal} dBm` : d.online ? 'καλώδιο / powerline' : 'εκτός';
		const rename = el('button', { className: 'small', textContent: 'Όνομα', onclick: async () => {
			const name = prompt('Νέο όνομα συσκευής', d.name);
			if (name === null) return;
			await act(() => call('rename', { mac: d.mac, name }));
			refreshDevices();
		} });
		const block = el('button', { className: 'small' + (d.blocked ? '' : ' danger'), textContent: d.blocked ? 'Ξεμπλοκάρισμα' : 'Μπλοκ', onclick: async () => {
			if (!d.blocked && !confirm(`Να κοπεί η πρόσβαση της συσκευής «${d.name}»; Αν είναι η συσκευή που κρατάς, θα χάσεις το internet.`)) return;
			await act(() => call('block', { mac: d.mac, blocked: !d.blocked }));
			refreshDevices();
		} });
		return row((d.online ? '● ' : '○ ') + d.name + (d.blocked ? ' (μπλοκαρισμένη)' : ''), `${d.ip || ''} · ${via}`, rename, block);
	}));
}

async function refreshPhone() {
	const v = await call('voice_get');
	const voip = v.voip || {};
	const registered = voip.registration === 'registered';
	$('#ph-status').replaceChildren(
		row('Εγγραφή SIP', registered ? 'Vodafone' : '',
			state(registered, 'Εγγεγραμμένο στη Vodafone', 'Χωρίς εγγραφή SIP')),
		row('Asterisk', '', state(voip.running, 'τρέχει', 'σταματημένο'))
	);
	$('#ph-driver').checked = !!v.driver_enabled;
	$('#ph-reapply').checked = !!v.reapply_on_reconnect;
}

async function refreshControl() {
	const s = await call('status');
	const byBand = {};
	s.radios.forEach(r => { if (r.band) byBand[r.band] = r; });
	const wifiRow = (band, label) => {
		const r = byBand[band];
		const on = !!(r && r.up && !r.disabled);
		return row('Wi-Fi ' + label,
			r ? (r.networks.map(n => n.ssid).join(', ') + ' · κανάλι ' + r.channel) : 'μη διαθέσιμο',
			toggle(on, async () => {
				if (on && !confirm(`Να κλείσει το Wi-Fi ${label}; Οι συσκευές σε αυτή τη ζώνη θα αποσυνδεθούν.`)) return;
				await act(() => call('wifi_band', { band, up: !on }));
				refreshControl();
			}));
	};
	$('#wifi-toggles').replaceChildren(wifiRow('2g', '2.4 GHz'), wifiRow('5g', '5 GHz'));
	const ad = s.adblock || {};
	const adOn = !!ad.active;
	$('#protection').replaceChildren(row('Adblock',
		ad.domains != null ? ad.domains.toLocaleString('el-GR') + ' domains' : '',
		toggle(adOn, async () => {
			await act(() => call('adblock_toggle', { enabled: !adOn }));
			refreshControl();
		})));
}

async function refreshHistory() {
	const { rows } = await call('history');
	const times = [], rx = [], tx = [], ping = [], temp = [];
	for (let i = 1; i < rows.length; i++) {
		const [t, r, x, p, c] = rows[i], dt = t - rows[i - 1][0];
		const dr = r - rows[i - 1][1], dx = x - rows[i - 1][2];
		times.push(t);
		rx.push(dt > 0 && dr >= 0 ? dr * 8 / 1e6 / dt : null);
		tx.push(dt > 0 && dx >= 0 ? dx * 8 / 1e6 / dt : null);
		ping.push(p >= 0 ? p : null);
		temp.push(c);
	}
	chart($('#chart-traffic'), times, [{ name: 'Λήψη', color: 'down', values: rx }, { name: 'Αποστολή', color: 'up', values: tx }], 'Mbps');
	chart($('#chart-ping'), times, [{ name: 'Ping', color: 'down', values: ping }], 'ms');
	chart($('#chart-temp'), times, [{ name: 'Θερμοκρασία', color: 'down', values: temp }], '°C');
	const cell = v => v === null || v === undefined ? '–' : v.toFixed(1);
	const body = times.map((t, i) => i % 15 ? null : el('tr', {},
		...[new Date(t * 1000).toLocaleTimeString('el-GR', { hour: '2-digit', minute: '2-digit' }),
			cell(rx[i]), cell(tx[i]), cell(ping[i]), cell(temp[i])].map(v => el('td', { textContent: v }))));
	$('#table').replaceChildren(el('table', {},
		el('tr', {}, ...['Ώρα', 'Λήψη', 'Αποστολή', 'Ping', '°C'].map(h => el('th', { textContent: h }))),
		...body.filter(Boolean)));
}

/* ---------- loop ---------- */

function setConn(ok, text) {
	const c = $('#conn');
	c.className = 'pill' + (ok === null ? '' : ok ? ' ok' : ' err');
	c.textContent = text;
}

async function act(fn) {
	try {
		const r = await fn();
		if (r && r.ok === false) throw new Error(r.error || 'απέτυχε');
		return r;
	} catch (e) {
		alert('Δεν έγινε: ' + e.message);
	}
}

// One loop at a time; a new call (tab change, login) replaces the old one.
async function loop() {
	clearTimeout(timer);
	const mine = ++generation;
	let tick = 0;
	const step = async () => {
		if (mine !== generation) return;
		if (!document.hidden) {
			try {
				if (tab === 'home') {
					await refreshLive();
					if (tick % 5 === 0) await refreshStatus();
					if (tick % 2 === 0) await refreshSpeed();
				} else if (tab === 'devices' && tick % 5 === 0) {
					await refreshDevices();
				} else if (tab === 'phone' && tick % 5 === 0) {
					await refreshPhone();
				} else if (tab === 'control' && tick % 5 === 0) {
					await refreshControl();
				} else if (tab === 'history' && tick % 30 === 0) {
					await refreshHistory();
				}
				tick++;
				setConn(true, 'συνδεδεμένο');
				$('#updated').textContent = 'ενημερώθηκε ' + new Date().toLocaleTimeString('el-GR', { hour: '2-digit', minute: '2-digit' });
			} catch (e) {
				setConn(false, 'χωρίς σύνδεση');
				if (e.denied) return logout(false);
			}
		}
		if (mine === generation) timer = setTimeout(step, 2000);
	};
	step();
}

function show(loggedIn) {
	$('#login').hidden = loggedIn;
	$('nav').hidden = !loggedIn;
	$$('.tab').forEach(t => t.hidden = !loggedIn || t.id !== 'tab-' + tab);
}

async function start(user, pass, remember) {
	$('#login-error').textContent = '';
	setConn(null, 'σύνδεση…');
	try {
		await login(user, pass);
	} catch (e) {
		setConn(false, 'χωρίς σύνδεση');
		$('#login-error').textContent = e.denied ? 'Λάθος χρήστης ή κωδικός.' : 'Δεν βρέθηκε το router: ' + e.message;
		show(false);
		return;
	}
	credentials = { user, pass };
	// The web page never stores the password itself; the browser's password manager can.
	if (native) native.save(remember ? JSON.stringify(credentials) : '');
	$('#pass').value = '';
	show(true);
	loop();
}

function logout(forget) {
	clearTimeout(timer);
	generation++;
	credentials = null;
	session = NULL_SESSION;
	if (forget && native) native.save('');
	show(false);
}

$('#login-form').addEventListener('submit', ev => {
	ev.preventDefault();
	if (native) native.hosts($('#host-lan').value.trim(), $('#host-vpn').value.trim());
	start($('#user').value.trim(), $('#pass').value, $('#remember').checked);
});

$$('nav button').forEach(b => b.addEventListener('click', () => {
	tab = b.dataset.tab;
	$$('nav button').forEach(x => x.removeAttribute('aria-current'));
	b.setAttribute('aria-current', 'page');
	show(true);
	prevLive = null;
	loop();
}));

$$('[data-action]').forEach(b => b.addEventListener('click', async () => {
	if (!confirm(b.dataset.confirm)) return;
	const r = await act(() => call('action', { name: b.dataset.action }));
	if (r) alert('Η εντολή στάλθηκε.');
}));

$('[data-ping]').addEventListener('click', async () => {
	$('#ping-result').textContent = 'Μέτρηση…';
	const r = await act(() => call('ping'));
	$('#ping-result').textContent = r ? `Μέσος όρος ${r.avg_ms ?? '–'} ms, απώλειες ${r.loss}%` : '';
});

$('#st-start').addEventListener('click', async () => {
	$('#st-start').disabled = true;
	await act(() => call('speed_start'));
});

$('#st-hourly').addEventListener('change', ev => act(() => call('speed_hourly', { enabled: ev.target.checked })));

$('#logout').addEventListener('click', () => logout(true));

const b01 = x => x ? '1' : '0';
$('#ph-driver').addEventListener('change', ev => act(() => call('voice_set', { driver_enabled: b01(ev.target.checked) })));
$('#ph-reapply').addEventListener('change', ev => act(() => call('voice_set', { reapply_on_reconnect: b01(ev.target.checked) })));
$('#ph-apply').addEventListener('click', async () => {
	const r = await act(() => call('voice_set', { driver_enabled: b01($('#ph-driver').checked), reapply_on_reconnect: b01($('#ph-reapply').checked) }));
	if (r) alert('Οι ρυθμίσεις εφαρμόστηκαν.');
});
$('#ph-restart').addEventListener('click', async () => {
	if (!confirm('Η τηλεφωνία θα κοπεί για λίγο. Συνέχεια;')) return;
	const r = await act(() => call('voice_restart'));
	if (r) alert('Η εντολή στάλθηκε.');
});

/* ---------- demo data (index.html?demo), used for testing without a router ---------- */

let demoRx = 0, demoTx = 0;
const demoSpeed = { state: 'done', time: 0 };
function demoCall(method, args) {
	const now = Math.floor(Date.now() / 1000);
	if (method === 'login') return {};
	if (method === 'live') {
		demoRx += 2e7 + Math.random() * 3e7;
		demoTx += 3e6 + Math.random() * 6e6;
		return { time: now + demoRx / 1e9, wan: { rx: demoRx, tx: demoTx }, cpu: { total: now * 100, idle: now * 92 } };
	}
	if (method === 'status') return {
		model: 'MyHome HH500V', uptime: 93000, temps: [64, 68], memory: { available: 587000000 }, disk: { total_kb: 72700, used_kb: 22100 },
		adblock: { active: true, domains: 255849 }, banip: { status: 'active', elements: '44 895' },
		voip: { running: true, registration: 'none' }, interfaces: { wan: { up: true, ipv4: '203.0.113.7' } },
		radios: [{ band: '5g', channel: 36, up: true, networks: [{ ssid: 'Demo' }] }, { band: '2g', channel: 11, up: true, networks: [{ ssid: 'Demo' }] }]
	};
	if (method === 'devices') return { devices: [
		{ mac: '02:00:00:00:00:01', name: 'Κινητό', ip: '192.168.1.20', online: true, wifi: { band: '5g', signal: -51 } },
		{ mac: '02:00:00:00:00:02', name: 'Laptop', ip: '192.168.1.21', online: true },
		{ mac: '02:00:00:00:00:03', name: 'Τηλεόραση', ip: '192.168.1.22', online: false, blocked: true }
	] };
	if (method === 'history') {
		let r = 0, t = 0;
		return { rows: Array.from({ length: 240 }, (_, i) => {
			r += 6e7 * (2 + Math.sin(i / 20) + Math.random());
			t += 1e7 * (1.5 + Math.cos(i / 25) + Math.random());
			return [now - (239 - i) * 60, r, t, 7 + Math.random() * 6, 64 + Math.sin(i / 30) * 4, 570000];
		}) };
	}
	if (method === 'speed') return {
		result: demoSpeed, hourly: false,
		history: [[now - 3600, 287.4, 139.2, 7.1], [now - 60, 291.0, 140.5, 6.8]]
	};
	if (method === 'ping') return { loss: 0, avg_ms: 7.4 };
		if (method === 'voice_get') return { driver_enabled: true, reapply_on_reconnect: true, voip: { running: true, registration: 'registered' } };
	return { ok: true };
}

/* ---------- boot ---------- */

(function boot() {
	if (demo) return start('myhome', 'demo-password', false);
	if (native) {
		const hosts = JSON.parse(native.getHosts());
		if (hosts.lan) $('#host-lan').value = hosts.lan;
		if (hosts.vpn) $('#host-vpn').value = hosts.vpn;
		const saved = native.load();
		if (saved) {
			const c = JSON.parse(saved);
			credentials = c;
			// if the router is unreachable right now, the login button retries with the saved password
			$('#user').value = c.user;
			$('#pass').value = c.pass;
			show(false);
			start(c.user, c.pass, true);
			return;
		}
	}
	setConn(null, 'αποσυνδεδεμένο');
	show(false);
})();
