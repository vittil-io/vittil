/*
 * Vittil for Moddable: crash reports from ESP32 devices. See README.md.
 *
 *   import Vittil from "vittil";
 *   Vittil.start({ key, version, send });  // send(url, headers, body) -> status or response
 *   trace("sensor: calibrated\n");          // kept as the report's log tail
 *
 * A JavaScript failure (unhandled exception or rejection, memory full) is
 * caught by the XS abort hook and saved to flash; a native crash is kept by
 * the Vittil ESP-IDF component. The next start hands the JavaScript record
 * to the component, whose task sends both (and its ping) through the app's
 * own send.
 */

import resetReason from "resetReason";

function nativeStart(key, version, streams, onRequest, onDone) { return native("xs_vittil_start").call(this, key, version, streams, onRequest, onDone); }
function nativeSend(body) { return native("xs_vittil_send").call(this, body); }
function nativeAnswer(status) { return native("xs_vittil_answer").call(this, status); }
function nativeRead(count) { return native("xs_vittil_read").call(this, count); }
function nativeLogLine(line) { return native("xs_vittil_log_line").call(this, line); }
function nativeFrames() { return native("xs_vittil_frames").call(this); }
function nativeInstrumentation() { return native("xs_vittil_instrumentation").call(this); }
function nativeUptime() { return native("xs_vittil_uptime").call(this); }
function nativeDeviceId() { return native("xs_vittil_device_id").call(this); }

const DOMAIN = "vittil";
const LOG_MAX = 1024;
const LINE_MAX = 256;		// a trace() line still waiting for its newline
const STACK_MAX = 1536;

/* esp_reset_reason_t in order, named as the C SDK names them. */
const RESETS = Object.freeze(["UNKNOWN", "POWERON", "EXT", "SW", "PANIC", "INT_WDT", "TASK_WDT", "WDT", "DEEPSLEEP",
	"BROWNOUT", "SDIO", "USB", "JTAG", "EFUSE", "PWR_GLITCH", "CPU_LOCKUP"]);

let store;		// open for the life of the app: the hook must not open it
let options;
let prior;		// an abort the app set before start
let eventId;	// made at start, written as is at a failure; the device id joins it at send time
let tail = "";	// the log tail, kept whole so the hook writes it without building it
let pending = "";	// trace() prints no newline of its own: the text after the last one waits here
let captured = false;	// the first failure of a boot is the record; what it sets off is not
let started;	// the Promise start() returned
let round;		// the Promise of the round in flight, and its resolve
let ended;
let last;		// the round's last /api/crashes status

function hex32() {
	return ((Math.random() * 0x100000000) >>> 0).toString(16).padStart(8, "0");
}

function stackOf(exception) {
	if (exception === undefined)
		return undefined;
	if (exception instanceof Error)
		return String(exception.stack ?? `${exception.name}: ${exception.message}`).slice(0, STACK_MAX);
	return `thrown: ${String(exception)}`.slice(0, STACK_MAX);
}

/* Strings that already exist go first, so memory full still leaves a
 * record; the stack and the time come after, each allowed to fail. */
function capture(message, exception) {
	const up = String(nativeUptime());	// the moment of the failure, before the writes
	let state;
	try { state = nativeInstrumentation(); } catch {}	// memory and open resources as the failure left them
	store.write("event", eventId);
	store.write("log", tail);
	store.write("kind", message);		// a record exists once kind is written
	try { store.write("stack", stackOf(exception) ?? ""); } catch {}
	try { store.write("frames", nativeFrames() ?? ""); } catch {}	// vittil.c bounds it (VT_OUT): no copy made here
	try { store.write("state", state ?? ""); } catch {}
	try { store.write("at", String(Date.now())); } catch {}
	try { store.write("up", up); } catch {}
}

function keep(line) {
	tail = (tail + line + "\n").slice(-LOG_MAX);
	nativeLogLine(line);		// a native crash's summary carries it too
}

/* What trace() printed, split into lines as the console shows them. */
function heard(text) {
	const lines = (pending + text).split("\n");
	pending = lines.pop().slice(-LINE_MAX);
	for (const line of lines) {
		const clean = line.endsWith("\r") ? line.slice(0, -1) : line;
		if (clean)
			keep(clean);
	}
}

/* The app's trace() is its log: start() puts this in front of it, so every
 * line still prints and is also kept for the report. */
function tapTrace() {
	const original = globalThis.trace;
	if (typeof original !== "function")
		return;
	function trace(...args) {
		try {
			for (const arg of args)
				heard(String(arg));
		}
		catch {}
		return original.apply(this, args);
	}
	for (const name of ["left", "center", "right"])	// xsbug's conversations
		if (original[name])
			trace[name] = original[name];
	globalThis.trace = trace;
}

function onAbort(message, exception) {
	if (!captured) {
		captured = true;
		try { capture(message, exception); } catch {}
	}
	return prior?.call(globalThis, message, exception);
}

function readRecord() {
	const kind = store.read("kind");
	if (kind === undefined)
		return;
	return {
		kind,
		event: store.read("event"),
		stack: store.read("stack"),
		frames: store.read("frames"),
		state: store.read("state"),
		log: store.read("log"),
		at: store.read("at"),
		up: store.read("up"),
	};
}

function clearRecord() {
	for (const key of ["kind", "event", "stack", "frames", "state", "log", "at", "up"])
		store.delete(key);
}

function facts(event, build) {
	const id = nativeDeviceId() ?? "";
	const body = {
		device_id: id,
		fw_version: options.version,
		reset_reason: RESETS[resetReason().reason] ?? "UNKNOWN",
		event_id: `${id}-${event}`,
		runtime: "moddable",
	};
	if (build)
		body.build_id = build;		// the service takes no empty id
	return body;
}

function bodyOf(record) {
	const at = Number(record.at);
	const body = facts(record.event, options.build ?? "");
	body.js_error = record.kind;
	if (record.stack)
		body.js_stack = record.stack;
	if (record.frames)
		body.js_frames = record.frames;
	if (record.state)
		body.js_instrumentation = record.state;
	if (record.log)
		body.log = record.log;
	if (Number(record.up) > 0)
		body.uptime_ms = Math.floor(Number(record.up));
	if (at > 1577836800000)		// the clock was set (after 2020)
		body.at = Math.floor(at / 1000);
	return JSON.stringify(body);
}

function statusOf(answer) {
	if (typeof answer === "number")
		return answer;
	return answer?.status;
}

/* 2xx is delivered; any other 4xx but 429 is the server's final answer, so
 * the record is dropped instead of sent forever; anything else is kept for
 * the next flush or start. */
function settled(status) {
	return status >= 200 && status < 500 && status !== 429;
}

/* One request of the component's (the boot's report, the JavaScript record,
 * the ping) through the app's send. body is a string, or for a coredump the
 * length of a body that the app's sendStream reads in pieces. A send that
 * throws (no network, no route, TLS) is no answer: the component tries again. */
async function onRequest(url, auth, body) {
	let status, reading = typeof body === "number";
	try {
		const headers = { "Content-Type": "application/json" };
		if (auth)
			headers.Authorization = auth;
		if (options.server)
			url = options.server + url.slice(url.indexOf("/api/"));
		if (reading) {
			headers["Content-Length"] = String(body);
			status = statusOf(await options.sendStream(url, headers, (count) => {
				if (!reading)
					throw new Error("Vittil: the request has ended");
				return nativeRead(count);
			}));
		}
		else
			status = statusOf(await options.send(url, headers, body));
	}
	catch {
	}
	reading = false;
	if (url.endsWith("/api/crashes"))
		last = status;
	nativeAnswer(typeof status === "number" ? status : -1);
}

/* The round has ended; status is the record's, -1 when none was sent. */
function onDone(status) {
	if (settled(status))
		clearRecord();
	const resolve = ended;
	round = ended = undefined;
	resolve(last);
}

/* One round: the waiting record, if any, to the component's task. The
 * Promise is of the round's last /api/crashes status, undefined when
 * nothing waited or no answer came. */
function deliver() {
	if (round)
		return round;
	const record = readRecord();
	if (nativeSend(record ? bodyOf(record) : undefined))
		return Promise.resolve();		// not taken: no memory for it now
	last = undefined;
	round = new Promise((resolve) => { ended = resolve; });
	return round;
}

const Vittil = {
	start(opts) {
		if (started)
			return started;
		if (typeof opts?.version !== "string" || !opts.version || typeof opts?.send !== "function" || ((opts.key !== undefined) && (typeof opts.key !== "string")) || ((opts.sendStream !== undefined) && (typeof opts.sendStream !== "function")))
			throw new TypeError("Vittil.start needs { version, send }, and key as a string and sendStream as a function when given");
		options = opts;
		store = device.keyValue.open({ path: DOMAIN, format: "string" });
		eventId = hex32();
		prior = globalThis.abort;
		globalThis.abort = onAbort;
		tapTrace();
		started = deliver();		// before the component starts, so the record goes in its first round
		if (nativeStart(opts.key, opts.version, opts.sendStream !== undefined, onRequest, onDone) && round)
			onDone(-1);		// not started (the component logged why): nothing is sent this boot
		return started;
	},
	flush() {
		return store ? deliver() : undefined;
	},
};

export default Object.freeze(Vittil);
