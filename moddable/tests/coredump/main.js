/*
 * A native crash with a coredump, end to end. The manifest brings a
 * partition table with a coredump partition and turns coredump to flash on.
 * Boot 1 crashes in C and ESP-IDF writes the dump. On boot 2 the component
 * finds it and sends it through sendStream below, which reads the body a
 * piece at a time into Moddable's HTTP client, so the dump is never in
 * memory whole. To app.vittil.io (401 for this made-up key).
 *
 *   mcconfig -m -i -p esp32/esp32s3 ssid=... password=...
 */

import Timer from "timer";
import { fetch } from "fetch";
import URL from "url";
import Vittil from "vittil";
import config from "mc/config";

function crash(address) { return native("xs_test_crash").call(this, address); }

let sent = false;

async function send(url, headers, body) {
	const response = await fetch(url, { method: "POST", headers, body });
	return response.status;
}

function sendStream(url, headers, read) {
	return new Promise((resolve, reject) => {
		const to = new URL(url);
		const secure = to.protocol === "https:";
		const options = secure ? device.network.https.client : device.network.http.client;
		const client = new options.io({
			...options,
			host: to.hostname,
			port: to.port || (secure ? 443 : 80),
			onError() {
				this.close();
				reject(new Error("no connection"));
			},
		});
		let status;
		client.request({
			method: "POST",
			path: to.pathname,
			headers: new Map(Object.entries(headers)),		// Content-Length is among them
			onWritable(count) {
				try {
					while (count)
						count = this.write(read(count));
				}
				catch (e) {		// the body was cut short: nothing more to send
					client.close();
					reject(e);
				}
			},
			onHeaders(code) {
				status = code;
			},
			onReadable(count) {
				this.read(count);
			},
			onDone(error) {
				client.close();
				if (error)
					return void reject(error);
				sent = true;
				console.log(`coredump test: ${headers["Content-Length"]} bytes sent, ${status}`);
				resolve(status);
			},
		});
	});
}

await Vittil.start({ ...config.vittil, send, sendStream });
if (sent)
	console.log("coredump test: done");
else {
	console.log("coredump test: sensor driver about to run");
	Timer.set(() => crash(0x0000_0000), 100);
}
