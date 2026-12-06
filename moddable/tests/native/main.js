/*
 * A native crash, end to end. Boot 1 logs two lines and crashes in C. On
 * boot 2 the component finds its crash summary and sends it through send
 * below, over Moddable's own fetch and TLS, to app.vittil.io (401 for this
 * made-up key); the body is traced so the summary can be decoded locally
 * against the build's ELF.
 *
 *   mcconfig -m -i -p esp32/esp32s3 ssid=... password=...
 *
 * The key is in the manifest's esp32Config, where the build finds it too
 * and uploads the ELF; start() then takes none.
 */

import Timer from "timer";
import { fetch } from "fetch";
import Vittil from "vittil";
import config from "mc/config";

function crash(address) { return native("xs_test_crash").call(this, address); }

let sent = false;

async function send(url, headers, body) {
	const response = await fetch(url, { method: "POST", headers, body });
	if (url.endsWith("/api/crashes")) {		// the ping comes through here too
		sent = true;
		console.log(`native test: ${response.status} ${(await response.text()).slice(0, 120)}`);
		console.log(`native test body: ${body}`);
	}
	return response.status;
}

await Vittil.start({ ...config.vittil, send });
if (sent)
	console.log("native test: done");
else {
	console.log("native test: sensor driver about to run");
	console.log("native test: reading register block");
	Timer.set(() => crash(0x0000_0000), 100);
}
