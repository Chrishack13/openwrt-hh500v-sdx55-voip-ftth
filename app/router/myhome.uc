// rpcd ucode plugin: ubus object "myhome" (installed to /usr/share/rpcd/ucode/myhome.uc)
// Everything the app may do on the router is listed here. Nothing else is exposed.
// Note: never call ubus objects served by rpcd itself (iwinfo, luci*, uci) from here.
'use strict';

import { readfile, writefile, popen, lsdir, mkdir, stat } from 'fs';
import { connect } from 'ubus';

const DIR = '/etc/myhome';
const WAN_DEV = 'pppoe-wan';

function sh(cmd) {
	let p = popen(cmd, 'r');
	if (!p)
		return '';
	let out = p.read('all') ?? '';
	p.close();
	return out;
}

function num(path) {
	return +trim(readfile(path) ?? '0');
}

function bus(object, method, args) {
	let b = connect();
	let r = b ? b.call(object, method, args ?? {}) : null;
	b?.disconnect();
	return r;
}

function valid_mac(mac) {
	return type(mac) == 'string' && match(mac, /^([0-9a-f]{2}:){5}[0-9a-f]{2}$/) != null;
}

function load_json(path, fallback) {
	let s = readfile(path);
	if (!s)
		return fallback;
	try { return json(s); }
	catch (e) { return fallback; }
}

function save_json(path, value) {
	mkdir(DIR, 0700);
	return writefile(path, sprintf('%J\n', value)) != null;
}

function wan_bytes() {
	let base = `/sys/class/net/${WAN_DEV}/statistics/`;
	return { rx: num(base + 'rx_bytes'), tx: num(base + 'tx_bytes') };
}

function temps() {
	let list = [];
	for (let z in (lsdir('/sys/class/thermal') ?? [])) {
		if (index(z, 'thermal_zone') != 0)
			continue;
		let t = num(`/sys/class/thermal/${z}/temp`);
		if (t > 1000)
			t = t / 1000.0;
		if (t > 0 && t < 150)
			push(list, t);
	}
	return list;
}

function cpu_ticks() {
	let f = split(trim(split(readfile('/proc/stat') ?? '', '\n')[0] ?? ''), /\s+/);
	let total = 0;
	for (let i = 1; i < length(f) && i <= 8; i++)
		total += +f[i];
	return { total: total, idle: +(f[4] ?? 0) + +(f[5] ?? 0) };
}

function disk() {
	let line = split(trim(sh('df -k /overlay 2>/dev/null | tail -n 1')), /\s+/);
	return { total_kb: +(line[1] ?? 0), used_kb: +(line[2] ?? 0) };
}

function interfaces() {
	let out = {};
	for (let i in (bus('network.interface', 'dump')?.interface ?? [])) {
		out[i.interface] = {
			up: i.up,
			uptime: i.uptime ?? 0,
			ipv4: i['ipv4-address']?.[0]?.address,
			ipv6: i['ipv6-prefix']?.[0] ? `${i['ipv6-prefix'][0].address}/${i['ipv6-prefix'][0].mask}` : null
		};
	}
	return out;
}

function adblock() {
	let file = '/var/run/adblock-fast/dnsmasq.servers';
	let st = stat(file);
	if (!st)
		return { active: false, domains: 0 };
	// counting a 5 MB file on every poll is wasteful, cache by mtime
	let cache = load_json('/tmp/myhome-adblock.json', {});
	if (cache.mtime != st.mtime) {
		cache = { mtime: st.mtime, domains: +trim(sh(`wc -l < ${file}`)) };
		writefile('/tmp/myhome-adblock.json', sprintf('%J', cache));
	}
	return { active: cache.domains > 0, domains: cache.domains };
}

function banip() {
	let r = load_json('/var/run/banIP/banIP.runtime.json', {});
	return { status: r.status ?? 'unknown', elements: r.element_count ?? '', last_run: r.last_run ?? '' };
}

function voip() {
	let out = sh('asterisk -rx "pjsip show registrations" 2>/dev/null');
	let state = 'none';
	if (match(out, /Registered/))
		state = 'registered';
	else if (match(out, /Rejected|Unregistered|Stopped/))
		state = 'failed';
	return { running: index(sh('pidof asterisk'), '\n') >= 0, registration: state };
}

function radios() {
	let out = [];
	let st = bus('network.wireless', 'status') ?? {};
	for (let name, r in st) {
		let ssids = [];
		for (let i in (r.interfaces ?? []))
			push(ssids, { ifname: i.ifname, ssid: i.config?.ssid });
		push(out, { name: name, up: r.up, disabled: r.disabled, band: r.config?.band,
		            channel: r.config?.channel, networks: ssids });
	}
	return out;
}

function devices() {
	let names = load_json(DIR + '/names.json', {});
	let blocked = load_json(DIR + '/blocked.json', {});
	let map = {};

	function entry(mac) {
		mac = lc(mac);
		map[mac] ??= { mac: mac, online: false };
		return map[mac];
	}

	for (let line in split(readfile('/tmp/dhcp.leases') ?? '', '\n')) {
		let f = split(line, ' ');
		if (length(f) < 4)
			continue;
		let d = entry(f[1]);
		d.ip = f[2];
		if (f[3] != '*')
			d.hostname = f[3];
	}

	for (let line in split(sh('ip -4 neigh show dev br-lan 2>/dev/null'), '\n')) {
		let m = match(line, /^([0-9.]+) lladdr ([0-9a-f:]+) (.*)$/);
		if (!m)
			continue;
		let d = entry(m[2]);
		d.ip = m[1];
		if (match(m[3], /REACHABLE|DELAY|PROBE/))
			d.online = true;
	}

	for (let radio in radios()) {
		for (let net in radio.networks) {
			if (!net.ifname)
				continue;
			let clients = bus(`hostapd.${net.ifname}`, 'get_clients')?.clients ?? {};
			for (let mac, c in clients) {
				let d = entry(mac);
				d.online = true;
				d.wifi = { band: radio.band, ssid: net.ssid, signal: c.signal,
				           rx_rate: c.rate?.rx, tx_rate: c.rate?.tx };
			}
		}
	}

	for (let mac in keys(blocked))
		entry(mac).blocked = true;

	for (let mac, d in map)
		d.name = names[mac] ?? d.hostname ?? mac;

	return values(map);
}

function hourly_enabled() {
	return index(readfile('/etc/crontabs/root') ?? '', 'myhome-speedtest') >= 0;
}

function apply_blocks() {
	return system(['/etc/init.d/myhome', 'reload']) == 0;
}

const methods = {
	live: {
		call: function() {
			return { time: time(), wan: wan_bytes(), cpu: cpu_ticks() };
		}
	},

	status: {
		call: function() {
			let board = bus('system', 'board') ?? {};
			let info = bus('system', 'info') ?? {};
			return {
				time: time(),
				model: board.model,
				firmware: board.release?.description,
				uptime: info.uptime,
				load: map(info.load ?? [], v => v / 65536.0),
				memory: { total: info.memory?.total, available: info.memory?.available },
				disk: disk(),
				temps: temps(),
				wan: wan_bytes(),
				interfaces: interfaces(),
				radios: radios(),
				adblock: adblock(),
				banip: banip(),
				voip: voip()
			};
		}
	},

	devices: {
		call: function() {
			return { devices: devices() };
		}
	},

	history: {
		call: function() {
			// one line per minute, written by /usr/libexec/myhome-collect
			let rows = [];
			for (let line in split(readfile('/tmp/myhome-history') ?? '', '\n')) {
				let f = split(line, ' ');
				if (length(f) == 6)
					push(rows, map(f, v => +v));
			}
			return { columns: ['time', 'rx', 'tx', 'ping_ms', 'temp', 'mem_available_kb'], rows: rows };
		}
	},

	speed: {
		call: function() {
			let rows = [];
			for (let line in split(readfile('/tmp/myhome-speed-history') ?? '', '\n')) {
				let f = split(line, ' ');
				if (length(f) == 4)
					push(rows, map(f, v => +v));
			}
			return { result: load_json('/tmp/myhome-speed.json', null), history: rows, hourly: hourly_enabled() };
		}
	},

	speed_start: {
		call: function() {
			return { ok: system('/usr/libexec/myhome-speedtest >/dev/null 2>&1 &') == 0 };
		}
	},

	speed_hourly: {
		args: { enabled: true },
		call: function(req) {
			// fixed lines only, nothing from the request reaches the shell
			let cmd = "sed -i '/myhome-speedtest/d' /etc/crontabs/root";
			if (req.args.enabled)
				cmd += " && echo '17 * * * * /usr/libexec/myhome-speedtest' >> /etc/crontabs/root";
			let ok = system(cmd) == 0;
			system('/etc/init.d/cron restart >/dev/null 2>&1');
			return { ok: ok };
		}
	},

	block: {
		args: { mac: '', blocked: true },
		call: function(req) {
			let mac = lc(req.args.mac ?? '');
			if (!valid_mac(mac))
				return { ok: false, error: 'invalid mac' };
			let list = load_json(DIR + '/blocked.json', {});
			if (req.args.blocked)
				list[mac] = time();
			else
				delete list[mac];
			if (!save_json(DIR + '/blocked.json', list))
				return { ok: false, error: 'cannot save' };
			return { ok: apply_blocks() };
		}
	},

	rename: {
		args: { mac: '', name: '' },
		call: function(req) {
			let mac = lc(req.args.mac ?? '');
			if (!valid_mac(mac))
				return { ok: false, error: 'invalid mac' };
			let names = load_json(DIR + '/names.json', {});
			let name = trim(substr(req.args.name ?? '', 0, 64));
			if (name == '')
				delete names[mac];
			else
				names[mac] = name;
			return { ok: save_json(DIR + '/names.json', names) };
		}
	},

	action: {
		args: { name: '' },
		call: function(req) {
			// fixed commands only; the argument is a key, never part of a command line
			const actions = {
				reboot: '(sleep 2; reboot) >/dev/null 2>&1 &',
				wifi_restart: '(sleep 2; wifi) >/dev/null 2>&1 &',
				wan_reconnect: '(sleep 2; ifup wan) >/dev/null 2>&1 &',
				adblock_update: '/etc/init.d/adblock-fast reload >/dev/null 2>&1 &'
			};
			let cmd = actions[req.args.name];
			if (!cmd)
				return { ok: false, error: 'unknown action' };
			system(['logger', '-t', 'myhome', `action ${req.args.name}`]);
			return { ok: system(cmd) == 0 };
		}
	},

	ping: {
		call: function() {
			let out = sh('ping -c 5 -W 2 1.1.1.1 2>/dev/null');
			let loss = match(out, /([0-9]+)% packet loss/);
			let rtt = match(out, /= [0-9.]+\/([0-9.]+)\//);
			return { loss: loss ? +loss[1] : 100, avg_ms: rtt ? +rtt[1] : null };
		}
	},

	voice_get: {
		call: function() {
			return {
				driver_enabled: trim(sh("uci -q get hh500v_voice.main.enabled")) == "1",
				reapply_on_reconnect: trim(sh("uci -q get hh500v_voice.main.reapply_on_reconnect")) == "1",
				voip: voip()
			};
		}
	},

	voice_set: {
		args: { driver_enabled: '', reapply_on_reconnect: '' },
		call: function(req) {
			// only the literal '0'/'1' reaches uci, never any other request value;
			// an empty/absent field leaves that option unchanged
			let touched = false;
			let de = req.args.driver_enabled;
			if (de == '0' || de == '1') {
				system(['uci', 'set', 'hh500v_voice.main.enabled=' + de]);
				touched = true;
			}
			let rr = req.args.reapply_on_reconnect;
			if (rr == '0' || rr == '1') {
				system(['uci', 'set', 'hh500v_voice.main.reapply_on_reconnect=' + rr]);
				touched = true;
			}
			if (!touched)
				return { ok: false, error: 'nothing to set' };
			system(['uci', 'commit', 'hh500v_voice']);
			system('/etc/init.d/hh500v-voice reload >/dev/null 2>&1 &');
			return { ok: true };
		}
	},

	voice_restart: {
		call: function() {
			system('(/etc/init.d/asterisk restart; /etc/init.d/hh500v-voice reload) >/dev/null 2>&1 &');
			system(['logger', '-t', 'myhome', 'voice_restart']);
			return { ok: true };
		}
	},

	wifi_band: {
		args: { band: '', up: false },
		call: function(req) {
			let band = req.args.band;
			if (band != '2g' && band != '5g')
				return { ok: false, error: 'invalid band' };
			if (type(req.args.up) != "bool")
				return { ok: false, error: 'invalid up' };
			// radio name comes from config via radios(), never from the request
			let radio = null;
			for (let r in radios()) {
				if (r.band == band) {
					radio = r.name;
					break;
				}
			}
			if (!radio)
				return { ok: false, error: 'radio not found' };
			system(['uci', 'set', 'wireless.' + radio + '.disabled=' + (req.args.up ? '0' : '1')]);
			system(['uci', 'commit', 'wireless']);
			system('wifi reload >/dev/null 2>&1 &');
			return { ok: true };
		}
	},

	adblock_toggle: {
		args: { enabled: false },
		call: function(req) {
			if (type(req.args.enabled) != "bool")
				return { ok: false, error: 'invalid enabled' };
			if (req.args.enabled)
				system('/etc/init.d/adblock-fast enable >/dev/null 2>&1; /etc/init.d/adblock-fast start >/dev/null 2>&1 &');
			else
				system('/etc/init.d/adblock-fast stop >/dev/null 2>&1; /etc/init.d/adblock-fast disable >/dev/null 2>&1 &');
			return { ok: true };
		}
	}
};

return { myhome: methods };
