/*
 * MediaSource, SourceBuffer and what a <video> shows of them, for a WebKit without Media Source Extensions. ../mse.m plays;
 * this keeps the page's view of it: each call that needs an answer goes there as a message, and what happens there comes
 * back through __tubeMSE(). mse.m puts it in a function with `limits` before the page's own scripts run.
 */
'use strict';
const native = m => webkit.messageHandlers.mse.postMessage(m);
const say = (...a) => { try { webkit.messageHandlers.tube.postMessage('mse ' + a.map(String).join(' ')); } catch (e) {} };
native({ op: 'start' });
const HAVE = { NOTHING: 0, METADATA: 1, CURRENT: 2, FUTURE: 3, ENOUGH: 4 };

/* an event, and the on... property for it */
const fire = (target, type) => {
	const e = new Event(type), on = target['on' + type];
	target.dispatchEvent(e);
	if (!(target instanceof HTMLMediaElement) && typeof on === 'function') {
		try { on.call(target, e); } catch (x) { setTimeout(() => { throw x; }); }
	}
};
const later = f => setTimeout(f, 0);
const refuse = (name, what) => { throw new DOMException(what || name, name); };

class Ranges {
	constructor(list) { this.list = list || []; }
	get length() { return this.list.length; }
	start(i) { if (!(i in this.list)) refuse('IndexSizeError'); return this.list[i][0]; }
	end(i) { if (!(i in this.list)) refuse('IndexSizeError'); return this.list[i][1]; }
}
/* what is in both */
const both = (a, b) => {
	const out = [];
	for (const [s, e] of a) for (const [t, f] of b) if (Math.max(s, t) < Math.min(e, f)) out.push([Math.max(s, t), Math.min(e, f)]);
	return out;
};

/* what is played: H.264 without 10 bits, and AAC. By the processor, so only as large and as fast as `limits` say. */
const supported = type => {
	const parts = String(type).split(';').map(s => s.trim()), mime = (parts.shift() || '').toLowerCase(), has = {};
	for (const p of parts) {
		const i = p.indexOf('=');
		if (i > 0) has[p.slice(0, i).trim().toLowerCase()] = p.slice(i + 1).trim().replace(/^"|"$/g, '');
	}
	const codecs = (has.codecs || '').split(',').map(s => s.trim()).filter(Boolean);
	if (codecs.length > 1) return false;
	const n = k => k in has ? Number(has[k]) : 0, codec = codecs[0] || '';
	if (mime === 'audio/mp4') return (!codec || /^mp4a\.40\.0?[25]$/.test(codec)) && n('channels') <= 6 && n('bitrate') <= 1e6;
	if (mime !== 'video/mp4') return false;
	const avc = /^avc[13]\.(42|4d|58|64)[0-9a-f]{2}([0-9a-f]{2})$/i.exec(codec);
	if (codec && !(avc && parseInt(avc[2], 16) <= 0x34)) return false;
	return n('width') <= limits.height * 16 / 9 + 16 && n('height') <= limits.height && n('framerate') <= limits.fps + 1 &&
	    n('bitrate') <= 5e7 && (!has.eotf || has.eotf === 'bt709') && !has.cryptoblockformat && has['decode-to-texture'] !== 'true';
};

let names = 0;
const sources = new Map();              /* blob: address -> MediaSource */
const players = new Map();              /* the session's number -> Player */
const player_of = new WeakMap();        /* element -> Player */

class List extends EventTarget {
	constructor() { super(); this.all = []; this.onaddsourcebuffer = this.onremovesourcebuffer = null; }
	get length() { return this.all.length; }
	[Symbol.iterator]() { return this.all[Symbol.iterator](); }
	put(b) { this[this.all.length] = b; this.all.push(b); later(() => fire(this, 'addsourcebuffer')); }
	take(b) {
		const i = this.all.indexOf(b);
		if (i < 0) return;
		delete this[this.all.length - 1];
		this.all.splice(i, 1);
		this.all.forEach((x, k) => { this[k] = x; });
		later(() => fire(this, 'removesourcebuffer'));
	}
}

const base64 = bytes => {
	if (bytes.toBase64) return bytes.toBase64();
	let s = '';
	for (let i = 0; i < bytes.length; i += 8192) s += String.fromCharCode.apply(null, bytes.subarray(i, i + 8192));
	return btoa(s);
};

class SourceBuffer extends EventTarget {
	constructor(source, type) {
		super();
		Object.assign(this, { source, type, name: ++names, ranges: [], ready: false, work: 0, _updating: false, _offset: 0, _from: 0, _to: Infinity,
			_mode: 'segments', onupdatestart: null, onupdate: null, onupdateend: null, onerror: null, onabort: null });
	}
	get updating() { return this._updating; }
	get buffered() { this.check(); return new Ranges(this.ranges); }
	get mode() { return this._mode; }
	set mode(m) { this.free(); this._mode = m; }
	get timestampOffset() { return this._offset; }
	set timestampOffset(t) { this.free(); this._offset = Number(t); }
	get appendWindowStart() { return this._from; }
	set appendWindowStart(t) { this.free(); this._from = Number(t); }
	get appendWindowEnd() { return this._to; }
	set appendWindowEnd(t) { this.free(); this._to = Number(t); }
	get audioTracks() { return []; }
	get videoTracks() { return []; }
	check() { if (!this.source || !this.source.player) refuse('InvalidStateError', 'not in use any more'); }
	free() { this.check(); if (this._updating) refuse('InvalidStateError', 'still updating'); }
	send(m) { return this.source.player.send({ ...m, sb: this.name }); }
	/* something that takes a while: updatestart, then what `m` does, then update and updateend */
	update(m) {
		const work = ++this.work, source = this.source;
		this._updating = true;
		later(() => { if (work === this.work) fire(this, 'updatestart'); });
		this.send(m).then(a => {
			if (this.source !== source || !source.player) return;
			this.learn(a);
			if (work !== this.work) return;
			this._updating = false;
			if (a.error) {
				say('append:', a.error);
				fire(this, 'error');
				fire(this, 'updateend');
				source.endOfStream('decode');
				return;
			}
			source.player.look();
			fire(this, 'update');
			fire(this, 'updateend');
		});
	}
	learn(a) {
		if (a.buffered) {
			this.ranges = a.buffered;
			this.source.bytes = a.bytes;
			if (a.ready && !this.ready) this.duration = a.duration;
			this.ready = this.ready || a.ready;
			if (a.w && (a.w !== this.w || a.h !== this.h)) {
				this.w = a.w;
				this.h = a.h;
				this.source.player.size(a.w, a.h);
			}
		}
	}
	appendBuffer(data) {
		this.free();
		const p = this.source.player;
		if (p.error) refuse('InvalidStateError', 'the film has failed');
		if (this.source.bytes > limits.bytes) refuse('QuotaExceededError');
		const bytes = ArrayBuffer.isView(data) ? new Uint8Array(data.buffer, data.byteOffset, data.byteLength) : new Uint8Array(data);
		if (this.source.readyState === 'ended') this.source.reopen();
		this.update({ op: 'append', data: base64(bytes), offset: this._offset, from: this._from, to: isFinite(this._to) ? this._to : null });
	}
	remove(from, to) {
		this.free();
		if (!(from >= 0) || !(to > from)) throw new TypeError('a range that is none');
		if (this.source.readyState === 'ended') this.source.reopen();
		this.update({ op: 'cut', from, to: isFinite(to) ? to : null });
	}
	abort() {
		this.check();
		if (this.source.readyState !== 'open') refuse('InvalidStateError');
		if (this._updating) {
			this.work++;
			this._updating = false;
			later(() => { fire(this, 'abort'); fire(this, 'updateend'); });
		}
		this._from = 0;
		this._to = Infinity;
		this.send({ op: 'abort' });
	}
	changeType(type) {
		this.free();
		if (!supported(type)) refuse('NotSupportedError');
		this.type = type;
		this.send({ op: 'abort' });
	}
}

class MediaSource extends EventTarget {
	constructor() {
		super();
		Object.assign(this, { player: null, bytes: 0, _state: 'closed', _duration: NaN, sourceBuffers: new List(), activeSourceBuffers: new List(),
			onsourceopen: null, onsourceended: null, onsourceclose: null });
	}
	static isTypeSupported(type) { return supported(type); }
	static get canConstructInDedicatedWorker() { return false; }
	get readyState() { return this._state; }
	get duration() { return this._state === 'closed' ? NaN : this._duration; }
	set duration(d) {
		d = Number(d);
		if (!(d >= 0)) throw new TypeError('a duration that is none');
		if (this._state !== 'open' || [...this.sourceBuffers].some(b => b.updating)) refuse('InvalidStateError');
		this.lasts(d);
	}
	lasts(d) {
		if (d === this._duration) return;
		this._duration = d;
		if (this.player) this.player.fire('durationchange');
	}
	addSourceBuffer(type) {
		if (!type) throw new TypeError('no type');
		if (!supported(type)) refuse('NotSupportedError', type);
		if (this._state !== 'open') refuse('InvalidStateError');
		const b = new SourceBuffer(this, type), p = this.player;
		say('source buffer', type);
		p.send({ op: 'add', sb: b.name, type, volume: p.volume, muted: p.muted });
		this.sourceBuffers.put(b);
		this.activeSourceBuffers.put(b);
		return b;
	}
	removeSourceBuffer(b) {
		if (![...this.sourceBuffers].includes(b)) refuse('NotFoundError');
		b.work++;
		b._updating = false;
		b.send({ op: 'drop' });
		b.source = null;
		this.sourceBuffers.take(b);
		this.activeSourceBuffers.take(b);
	}
	endOfStream(error) {
		if (this._state !== 'open' || [...this.sourceBuffers].some(b => b.updating)) refuse('InvalidStateError');
		this._state = 'ended';
		later(() => fire(this, 'sourceended'));
		if (error) {
			this.player.fail(error === 'network' ? 2 : 3, 'the page or the player gave up: ' + error);
			return;
		}
		const end = Math.max(0, ...[...this.sourceBuffers].map(b => b.ranges.length ? b.ranges[b.ranges.length - 1][1] : 0));
		if (end) this.lasts(end);
		this.player.send({ op: 'eos', on: true, length: end });
		this.player.look();
	}
	reopen() {
		this._state = 'open';
		this.player.send({ op: 'eos', on: false, length: 0 });
		later(() => fire(this, 'sourceopen'));
	}
	setLiveSeekableRange(a, b) { this.live = [[a, b]]; }
	clearLiveSeekableRange() { this.live = null; }
}

/* a MediaSource on an element: what the element's own properties say while it has one */
class Player {
	constructor(element, source, address) {
		Object.assign(this, { element, source, address, id: ++names, paused: true, seeking: false, ended: false, error: null, state: HAVE.NOTHING,
			network: 2, going: false, at: 0, since: 0, shown: 0, rate: 1, w: 0, h: 0, frames: 0, dropped: 0, plays: [], rect: '', best: 0,
			volume: get(element, 'volume'), muted: get(element, 'muted') });
		players.set(this.id, this);
		player_of.set(element, this);
		this.send({ op: 'open' });
		this.placing = setInterval(() => this.place(), 250);
		source.player = this;
		later(() => {
			if (source.player !== this) return;
			this.fire('loadstart');
			this.place();
			source._state = 'open';
			fire(source, 'sourceopen');
		});
	}
	send(m) { return native({ ...m, id: this.id }).catch(e => ({ error: String(e) })); }
	fire(type) { fire(this.element, type); }

	get now() {
		/* (never back a little, when what mse.m says is behind what was thought here) */
		const t = this.going ? this.at + (performance.now() - this.since) / 1000 * this.rate : this.at;
		this.shown = Math.min(Math.max(t, t > this.shown - 1 ? this.shown : 0), this.source._duration || Infinity);
		return this.shown;
	}
	get ranges() {
		const all = [...this.source.sourceBuffers];
		if (!all.length) return [];
		const last = Math.max(...all.map(b => b.ranges.length ? b.ranges[b.ranges.length - 1][1] : 0));
		return all.map(b => {
			/* at the end of the film the shorter track counts as long as the other */
			const r = b.ranges.map(x => [...x]);
			if (this.source._state === 'ended' && r.length) r[r.length - 1][1] = last;
			return r;
		}).reduce(both);
	}
	/* where the element is, and nothing of the page's before the picture, which is behind the page */
	place() {
		const e = this.element, r = e.getBoundingClientRect(), all = [r.x, r.y, r.width, r.height].map(Math.round);
		for (let p = e; p && p.style; p = p.parentElement) {
			if (p.__clear) continue;
			p.__clear = true;
			p.style.setProperty('background', 'transparent', 'important');
		}
		if (String(all) === this.rect) return;
		this.rect = String(all);
		this.send({ op: 'rect', x: all[0], y: all[1], w: all[2], h: all[3], vw: innerWidth });
	}
	size(w, h) {
		if (w === this.w && h === this.h) return;
		say('picture', w + 'x' + h);
		this.w = w;
		this.h = h;
		if (this.state >= HAVE.METADATA) this.fire('resize');
	}
	/* readyState, from what there is, and its events */
	look() {
		const all = [...this.source.sourceBuffers], t = this.now, was = this.state;
		let s = HAVE.NOTHING;
		if (this.error || !this.source.player) return;
		if (was >= HAVE.METADATA || (all.length && all.every(b => b.ready))) {
			s = HAVE.METADATA;
			const here = this.ranges.find(([a, b]) => a <= t + 0.3 && b > t);
			if (here) s = here[1] - t >= 1 || this.source._state === 'ended' ? HAVE.ENOUGH : here[1] - t > 0.1 ? HAVE.FUTURE : HAVE.CURRENT;
			else if (t > 0 && (this.source._state === 'ended' || this.ranges.some(([a, b]) => a < t && b > t - 0.3))) s = HAVE.CURRENT;
			if (this.seeking && !here) s = HAVE.METADATA;
		}
		this.state = s;
		const best = this.best;
		this.best = Math.max(best, s);
		if (s >= HAVE.METADATA && !best) {
			if (isNaN(this.source._duration)) this.source.lasts(Math.max(...all.map(b => b.duration || 0)) || Infinity);
			this.fire('loadedmetadata');
			if (this.w) this.fire('resize');
		}
		if (s >= HAVE.CURRENT && best < HAVE.CURRENT) this.fire('loadeddata');
		if (s >= HAVE.FUTURE && was < HAVE.FUTURE) this.fire('canplay');
		if (s >= HAVE.ENOUGH && was < HAVE.ENOUGH) this.fire('canplaythrough');
		if (s >= HAVE.FUTURE && was < HAVE.FUTURE && this.paused && get(this.element, 'autoplay')) this.play();
		if (performance.now() - (this.progress || 0) > 350) {
			this.progress = performance.now();
			this.fire('progress');
		}
	}
	/* from mse.m */
	hear(m) {
		if (m.error) return this.fail(3, m.error);
		if ('frames' in m) { this.frames = m.frames; this.dropped = m.dropped; }
		if (!('seeked' in m) && this.seeking) return;
		this.at = m.t;
		this.since = performance.now();
		if (m.seeked) {
			this.seeking = false;
			this.look();
			this.fire('timeupdate');
			this.fire('seeked');
			return;
		}
		const was = this.going;
		this.going = m.going;
		if (m.ended && !this.ended) {
			this.ended = true;
			this.fire('timeupdate');
			if (!this.paused) { this.paused = true; this.fire('pause'); }
			this.fire('ended');
			return;
		}
		this.look();
		if (m.going && !was) {
			this.fire('playing');
			this.plays.splice(0).forEach(p => p.yes());
		} else if (!m.going && was && !this.paused) {
			this.fire('waiting');
		}
		this.fire('timeupdate');
	}
	fail(code, message) {
		if (this.error) return;
		say('failed:', message);
		this.error = { code, message, MEDIA_ERR_ABORTED: 1, MEDIA_ERR_NETWORK: 2, MEDIA_ERR_DECODE: 3, MEDIA_ERR_SRC_NOT_SUPPORTED: 4 };
		this.network = 1;
		this.going = false;
		this.send({ op: 'pause' });
		this.fire('error');
		this.plays.splice(0).forEach(p => p.no(new DOMException(message, 'NotSupportedError')));
	}
	play() {
		if (this.error) return Promise.reject(new DOMException(this.error.message, 'NotSupportedError'));
		if (this.ended) this.seek(0);
		if (this.paused) {
			this.paused = false;
			this.fire('play');
			if (this.state < HAVE.FUTURE) this.fire('waiting');
			this.send({ op: 'play' });
		} else if (this.going) {
			return Promise.resolve();
		}
		return new Promise((yes, no) => this.plays.push({ yes, no }));
	}
	pause() {
		if (this.paused) return;
		this.at = this.now;
		this.going = false;
		this.paused = true;
		this.send({ op: 'pause' });
		later(() => { this.fire('timeupdate'); this.fire('pause'); });
		this.plays.splice(0).forEach(p => p.no(new DOMException('paused', 'AbortError')));
	}
	seek(t) {
		t = Number(t);
		if (!isFinite(t)) throw new TypeError('a time that is none');
		t = Math.max(0, Math.min(t, this.source._duration || Infinity));
		this.at = this.shown = t;
		this.going = false;
		this.ended = false;
		if (!this.best) {
			this.send({ op: 'seek', t });
			return;
		}
		this.seeking = true;
		this.look();
		later(() => { if (this.seeking) this.fire('seeking'); });
		this.send({ op: 'seek', t });
	}
	close() {
		const s = this.source;
		clearInterval(this.placing);
		this.send({ op: 'close' });
		players.delete(this.id);
		player_of.delete(this.element);
		this.plays.splice(0).forEach(p => p.no(new DOMException('another film', 'AbortError')));
		for (const b of s.sourceBuffers) { b.work++; b._updating = false; b.source = null; }
		s.sourceBuffers.all.length = s.activeSourceBuffers.all.length = 0;
		s.player = null;
		s._state = 'closed';
		s.bytes = 0;
		later(() => fire(s, 'sourceclose'));
		this.fire('emptied');
	}
}
window.__tubeMSE = (id, m) => { const p = players.get(id); if (p) p.hear(m); };

/* ---- the element ---- */

const E = HTMLMediaElement.prototype, V = HTMLVideoElement.prototype;
const find = name => Object.getOwnPropertyDescriptor(E, name) || Object.getOwnPropertyDescriptor(V, name) ||
	Object.getOwnPropertyDescriptor(Element.prototype, name);
const originals = {};
for (const n of ['volume', 'muted', 'autoplay', 'playbackRate']) originals[n] = find(n);
const get = (e, n) => originals[n].get.call(e);

/* name: how it is read, and written, while there is a Player */
const say_instead = (proto, name, read, write) => {
	const was = Object.getOwnPropertyDescriptor(proto, name);
	Object.defineProperty(proto, name, { configurable: true, enumerable: true,
		get() { const p = player_of.get(this); return p ? read(p, this) : was && was.get ? was.get.call(this) : undefined; },
		set(v) { const p = player_of.get(this); if (p && write) write(p, v, this, was); else if (was && was.set) was.set.call(this, v); } });
	return was;
};
const open = (element, address) => {
	const old = player_of.get(element), s = sources.get(address);
	if (old) old.close();
	if (s) new Player(element, s, address);
	return !!s;
};

const src = Object.getOwnPropertyDescriptor(E, 'src');
Object.defineProperty(E, 'src', { configurable: true, enumerable: true,
	get() { const p = player_of.get(this); return p ? p.address : src.get.call(this); },
	set(v) { if (!open(this, String(v))) src.set.call(this, v); } });
const setAttribute = Element.prototype.setAttribute, removeAttribute = Element.prototype.removeAttribute;
E.setAttribute = function (n, v) {
	if (String(n).toLowerCase() === 'src' && open(this, String(v))) return;
	setAttribute.call(this, n, v);
};
E.removeAttribute = function (n) {
	const p = player_of.get(this);
	if (p && String(n).toLowerCase() === 'src') { p.leaving = true; return; }
	removeAttribute.call(this, n);
};
E.hasAttribute = function (n) { return player_of.has(this) && String(n).toLowerCase() === 'src' || Element.prototype.hasAttribute.call(this, n); };
E.getAttribute = function (n) {
	const p = player_of.get(this);
	return p && !p.leaving && String(n).toLowerCase() === 'src' ? p.address : Element.prototype.getAttribute.call(this, n);
};
const load = E.load, play = E.play, pause = E.pause;
E.load = function () {
	const p = player_of.get(this);
	if (!p) return load.call(this);
	const again = !p.leaving && p.address;
	p.close();
	if (again) open(this, again);
};
E.play = function () { const p = player_of.get(this); return p ? p.play() : play.call(this); };
E.pause = function () { const p = player_of.get(this); return p ? p.pause() : pause.call(this); };

say_instead(E, 'currentSrc', p => p.address);
say_instead(E, 'currentTime', p => p.now, (p, t) => p.seek(t));
say_instead(E, 'duration', p => p.best ? p.source._duration : NaN);
say_instead(E, 'paused', p => p.paused);
say_instead(E, 'ended', p => p.ended);
say_instead(E, 'seeking', p => p.seeking);
say_instead(E, 'readyState', p => p.state);
say_instead(E, 'networkState', p => p.network);
say_instead(E, 'error', p => p.error);
say_instead(E, 'buffered', p => new Ranges(p.ranges));
say_instead(E, 'played', p => new Ranges(p.now > 0 ? [[0, p.now]] : []));
say_instead(E, 'seekable', p => {
	const d = p.source._duration;
	if (p.source.live) return new Ranges(p.source.live);
	return new Ranges(d > 0 ? [[0, isFinite(d) ? d : Math.max(0, ...p.ranges.map(r => r[1]))]] : []);
});
say_instead(E, 'playbackRate', p => p.rate, (p, r, e, was) => {
	was.set.call(e, r);
	if (r === p.rate) return;
	p.at = p.now;
	p.since = performance.now();
	p.rate = r;
	p.send({ op: 'rate', rate: r });
	p.fire('ratechange');
});
for (const n of ['volume', 'muted']) {
	say_instead(E, n, p => p[n], (p, v, e, was) => {
		was.set.call(e, v);
		p[n] = v;
		p.send({ op: 'volume', volume: p.volume, muted: p.muted });
	});
}
say_instead(V, 'videoWidth', p => p.best ? p.w : 0);
say_instead(V, 'videoHeight', p => p.best ? p.h : 0);
say_instead(V, 'webkitDecodedFrameCount', p => p.frames);
say_instead(V, 'webkitDroppedFrameCount', p => p.dropped);
const quality = V.getVideoPlaybackQuality;
V.getVideoPlaybackQuality = function () {
	const p = player_of.get(this);
	return p ? { creationTime: performance.now(), totalVideoFrames: p.frames, droppedVideoFrames: p.dropped, corruptedVideoFrames: 0 } :
		quality ? quality.call(this) : { creationTime: 0, totalVideoFrames: 0, droppedVideoFrames: 0, corruptedVideoFrames: 0 };
};

/* ---- the window ---- */

const createObjectURL = URL.createObjectURL, revokeObjectURL = URL.revokeObjectURL;
URL.createObjectURL = o => {
	if (!(o instanceof MediaSource)) return createObjectURL.call(URL, o);
	const address = 'blob:' + location.origin + '/tube-' + ++names;
	sources.set(address, o);
	return address;
};
URL.revokeObjectURL = a => { if (!sources.delete(a)) revokeObjectURL.call(URL, a); };

const caps = navigator.mediaCapabilities, decodingInfo = caps && caps.decodingInfo;
if (decodingInfo) {
	caps.decodingInfo = function (c) {
		if (!c || c.type !== 'media-source') return decodingInfo.call(caps, c);
		const v = c.video, a = c.audio;
		const yes = !c.keySystemConfiguration && (!v || supported(`${v.contentType}; width=${v.width}; height=${v.height}; framerate=${Math.floor(Number(v.framerate))}`)) &&
		    (!a || supported(a.contentType));
		return Promise.resolve({ supported: yes, smooth: yes, powerEfficient: yes, configuration: c });
	};
}
for (const [name, value] of Object.entries({ MediaSource, SourceBuffer, SourceBufferList: List })) {
	Object.defineProperty(window, name, { configurable: true, writable: true, enumerable: false, value });
}
delete window.ManagedMediaSource;
