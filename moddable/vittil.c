/*
 * The module's native part: the device id and the uptime as the C SDK reads
 * them, the calls into the Vittil ESP-IDF component (start it with the
 * app's send as its transport, hand it the JavaScript record, add a log
 * line to the ring a native crash's report carries), frames(), which reads
 * the JavaScript frames still on the XS stack while the abort hook runs,
 * and instrumentation(), the memory and open resources at that moment,
 * which each ping of the component's carries too.
 */

#include "xsAll.h"
#include "xsmc.h"
#include "xsHost.h"
#include "mc.xs.h"

#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#if MODINSTRUMENTATION
	#include "modInstrumentation.h"
#endif
#include "vittil.h"
#include "vittil_js.h"

/* deviceId() -> the factory base MAC as 12 lowercase hex, the id the C SDK sends; undefined when it cannot be read */
void xs_vittil_device_id(xsMachine *the)
{
	uint8_t mac[6];
	char id[13];
	if (ESP_OK != esp_read_mac(mac, ESP_MAC_BASE))
		return;
	c_snprintf(id, sizeof(id), "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	xsmcSetString(xsResult, id);
}

/* uptime() -> milliseconds since boot, the clock the native summary's uptime reads */
void xs_vittil_uptime(xsMachine *the)
{
	xsmcSetNumber(xsResult, (xsNumberValue)(esp_timer_get_time() / 1000));
}

/*
 * The send path. The component's task sends every request (the boot's
 * report, the JavaScript record, the ping) through begin, write and end
 * below. They hand the request to the XS task, where vittil.js calls the
 * app's send, and wait there for answer(). One request at a time: the
 * component calls them from its one task only.
 *
 * A body goes one of two ways. Whole: collected here, then handed over as
 * one string. Streamed, for a body over VT_WHOLE_MAX (a coredump) when the
 * app gave a sendStream: handed over at begin with only its length, and
 * read() then takes each piece straight from write, which waits for it.
 */
#define VT_WHOLE_MAX 16384

static struct {
	xsMachine *the;
	xsSlot onRequest;			/* vittil.js: (url, auth, body or its length), then answer(status) */
	xsSlot onDone;				/* vittil.js: (status), the JavaScript record's round ended */
	SemaphoreHandle_t wake;		/* to the component's task: a piece was read, or the answer came */
	SemaphoreHandle_t ready;	/* to the XS task: a piece waits, or the body was cut */
	char *url, *auth, *body;	/* the request in flight: one block, freed by end */
	size_t length, at;			/* the body's size, and how much of it is written (whole) or read (streamed) */
	bool streams;				/* the app gave a sendStream */
	bool stream;				/* this request is streamed */
	bool live;					/* handed to the XS task and not answered yet */
	bool cut;					/* a streamed body that ends short of its length */
	const char *piece;			/* streamed: what write is waiting to have read */
	size_t left;
	int status;
	char *record;				/* the JavaScript record the component holds, until its done */
	char *stats;				/* a ping's body, where the XS task writes this machine's values */
	size_t room, wrote;
	bool reading;				/* the XS task has not written them yet */
} vt;

static size_t vt_ping_stats(char *dst, size_t n);	/* this machine's values for a ping, below */

/* to the XS task; its queue is short in a debug build, so a full one is tried again */
static void vt_post(modMessageDeliver callback, int value)
{
	while (0 != modMessagePostToMachine(vt.the, (uint8_t *)&value, sizeof(value), callback, C_NULL))
		vTaskDelay(1);
}

static void vt_answer(int status)
{
	vt.status = status;
	vt.live = false;
	xSemaphoreGive(vt.wake);
}

/* on the XS task: the request to vittil.js, which answers when the app's send has */
static void vt_request(void *the, void *refcon, uint8_t *message, uint16_t messageLength)
{
	xsBeginHost(the);
	xsTry {
		xsmcVars(3);
		xsmcSetString(xsVar(0), vt.url);
		if (vt.auth)
			xsmcSetString(xsVar(1), vt.auth);
		if (vt.stream)
			xsmcSetInteger(xsVar(2), (xsIntegerValue)vt.length);
		else
			xsmcSetString(xsVar(2), vt.body);
		xsCallFunction3(xsAccess(vt.onRequest), xsGlobal, xsVar(0), xsVar(1), xsVar(2));
	}
	xsCatch {
		vt_answer(-1);		/* never reached the app: no answer */
	}
	xsEndHost(the);
}

static void vt_hand(void)
{
	vt.status = -1;
	vt.live = true;
	vt_post(vt_request, 0);
}

static esp_err_t vt_begin(const char *url, const char *auth, size_t len, void **handle)
{
	size_t u = c_strlen(url) + 1, a = auth ? c_strlen(auth) + 1 : 0;
	bool stream = vt.streams && (len > VT_WHOLE_MAX);
	char *block = c_malloc(u + a + (stream ? 0 : len + 1));
	if (!block)
		return ESP_ERR_NO_MEM;
	vt.url = block;
	vt.auth = auth ? block + u : C_NULL;
	vt.body = block + u + a;
	vt.length = len;
	vt.at = 0;
	vt.stream = stream;
	vt.cut = false;
	vt.left = 0;
	c_memcpy(vt.url, url, u);
	if (auth)
		c_memcpy(vt.auth, auth, a);
	*handle = block;
	if (stream)
		vt_hand();
	return ESP_OK;
}

static esp_err_t vt_write(void *handle, const void *data, size_t len)
{
	if (len > vt.length - vt.at)
		return ESP_FAIL;
	if (!vt.stream) {
		c_memcpy(vt.body + vt.at, data, len);
		vt.at += len;
		return ESP_OK;
	}
	vt.piece = data;
	vt.left = len;
	xSemaphoreGive(vt.ready);
	while (vt.live && vt.left)
		xSemaphoreTake(vt.wake, portMAX_DELAY);
	return vt.left ? ESP_FAIL : ESP_OK;		/* answered before it read the piece: nothing more to send */
}

static int vt_end(void *handle, bool whole)
{
	if (vt.stream) {
		if (!whole) {
			vt.cut = true;		/* a read that waits, or comes later, throws: the app's send ends */
			xSemaphoreGive(vt.ready);
		}
	}
	else if (whole) {
		vt.body[vt.length] = 0;
		vt_hand();
	}
	while (vt.live)
		xSemaphoreTake(vt.wake, portMAX_DELAY);
	c_free(handle);
	return whole ? vt.status : -1;
}

/* answer(status): the app's send has answered the request in flight; -1 for no answer */
void xs_vittil_answer(xsMachine *the)
{
	vt_answer(xsmcToInteger(xsArg(0)));
}

/*
 * read(count): the next count bytes of the streamed body as an ArrayBuffer,
 * fewer at the body's end and undefined after it. Waits for the component's
 * task, which has each piece in memory or one flash read away. Throws when
 * the body was cut short.
 */
void xs_vittil_read(xsMachine *the)
{
	xsIntegerValue wanted = xsmcToInteger(xsArg(0));
	size_t count = (wanted > 0) ? (size_t)wanted : 0, done = 0;
	uint8_t *out;
	if (count > vt.length - vt.at)
		count = vt.length - vt.at;
	if (!count)
		return;
	xsmcSetArrayBuffer(xsResult, C_NULL, count);
	out = xsmcToArrayBuffer(xsResult);		/* nothing below allocates in the machine: it stays put */
	while (done < count) {
		size_t n;
		while (!vt.left && !vt.cut)
			xSemaphoreTake(vt.ready, portMAX_DELAY);
		if (!vt.left)
			xsUnknownError("Vittil: the body was cut short");
		n = (count - done < vt.left) ? count - done : vt.left;
		c_memcpy(out + done, vt.piece, n);
		done += n;
		vt.piece += n;
		vt.left -= n;
		if (!vt.left)
			xSemaphoreGive(vt.wake);
	}
	vt.at += count;
}

/* on the XS task: the round has ended */
static void vt_done(void *the, void *refcon, uint8_t *message, uint16_t messageLength)
{
	int status;
	c_memcpy(&status, message, sizeof(status));
	c_free(vt.record);
	vt.record = C_NULL;
	xsBeginHost(the);
	xsCallFunction1(xsAccess(vt.onDone), xsGlobal, xsInteger(status));
	xsEndHost(the);
}

/* on the component's task */
static void vt_round_done(int status, void *arg)
{
	vt_post(vt_done, status);
}

/*
 * start(key, version, streams, onRequest, onDone): the component's start,
 * with the functions above as its transport. key may be undefined: the
 * build's CONFIG_VITTIL_PROJECT_KEY is then the key. streams: the app gave
 * a sendStream. Returns the component's error, 0 when it started; it logs
 * why when it did not.
 */
void xs_vittil_start(xsMachine *the)
{
	static const vittil_transport_t transport = { vt_begin, vt_write, vt_end };
	vt.wake = xSemaphoreCreateBinary();
	vt.ready = xSemaphoreCreateBinary();
	if (!vt.wake || !vt.ready) {
		xsmcSetInteger(xsResult, ESP_ERR_NO_MEM);
		return;
	}
	vt.the = the;
	vt.streams = xsmcTest(xsArg(2));
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
	if (!vt.streams)
		printf("vittil: no sendStream given to start(): a coredump is sent only when its whole body fits in memory\n");
#endif
	vt.onRequest = xsArg(3);
	vt.onDone = xsArg(4);
	xsRemember(vt.onRequest);
	xsRemember(vt.onDone);
	if (xsmcTest(xsArg(0)))
		vittil_set_key(xsmcToString(xsArg(0)));
	vittil_set_version(xsmcToString(xsArg(1)));
	vittil_set_transport(&transport);
	vittil_js_instrumentation(vt_ping_stats);
	xsmcSetInteger(xsResult, vittil_start());
}

/*
 * send(body): the JavaScript record's body to the component's task, which
 * sends it after the boot's own report and then calls onDone. With no body
 * nothing is sent and onDone only says the round has ended. Returns the
 * component's error, 0 when taken.
 */
void xs_vittil_send(xsMachine *the)
{
	char *record = C_NULL;
	esp_err_t err;
	if (xsmcTest(xsArg(0))) {
		const char *body = xsmcToString(xsArg(0));
		size_t size = c_strlen(body) + 1;
		record = c_malloc(size);	/* the component reads it from its own task until done */
		if (!record) {
			xsmcSetInteger(xsResult, ESP_ERR_NO_MEM);
			return;
		}
		c_memcpy(record, body, size);
	}
	err = vittil_js_send(record, vt_round_done, C_NULL);
	if (ESP_OK == err)
		vt.record = record;
	else
		c_free(record);
	xsmcSetInteger(xsResult, err);
}

/* logLine(string): one line into the component's log ring */
void xs_vittil_log_line(xsMachine *the)
{
	const char *line = xsmcToString(xsArg(0));
	vittil_log_line(line, c_strlen(line));
}

/*
 * frames(): the frames of the failure, as text, one per line, tab-separated:
 * the function, then name=value per argument or local; an array's elements
 * and an object's fields follow their variable, each '>' one level in, and
 * '>+N' counts what was left out at that level:
 *
 *   readSensors<TAB>cycle=3<TAB>readings=Array(2)<TAB>>0=Object<TAB>>>sensor="temp"...
 *
 * a host function's arguments by position: JSON.parse<TAB>0="{\"t\":"
 *
 * XS's abort runs the hook before it unwinds: an exception nothing caught
 * jumps straight to the host's catch, which calls fxAbort with the->frame
 * still on the frame that threw (xs.h xsEndHost). The chain from here is
 * frames() itself, the hook, the (host) frame fxAbort's call opened, then
 * the failure's frames down to the next (host) frame. Each frame's locals
 * are the slots between its environment and the scope its callee saved, as
 * xsbug's fxListLocal reads them (xsDebug.c); names from the key table; an
 * array's items as xsbug's fxEchoInstance walks them.
 *
 * Written into a static buffer, so the only allocation is the result string.
 * The walk holds pointers into the chunk heap (string bodies, buffer bytes,
 * array items, key names), which a garbage collection may move: nothing
 * called before that last xsmcSetString may allocate in the machine.
 * VT_OUT stays under NVS's 4,000-byte string, where vittil.js keeps it.
 */
#define VT_FRAMES_MAX 12
#define VT_VARS_MAX 10
#define VT_DEPTH 2			/* a variable's elements or fields, and theirs */
#define VT_KIDS_MAX 8		/* at the first level */
#define VT_GRAND_MAX 4		/* at the second */
#define VT_STRING_MAX 32
#define VT_BYTES_MAX 8		/* a buffer's first bytes, in hex */
#define VT_OUT 3968

static char vtOut[VT_OUT];

/*
 * Appends whole UTF-8 characters only. A string cut at VT_STRING_MAX, a name
 * cut by its buffer, or the end of vtOut can each fall inside a character,
 * and XS does not expect a string that ends in part of one.
 */
static void vt_put(const char *s)
{
	const unsigned char *p = (const unsigned char *)s;
	size_t n = c_strlen(vtOut);
	while (*p) {
		size_t length = (*p < 0x80) ? 1 : ((*p & 0xE0) == 0xC0) ? 2 : ((*p & 0xF0) == 0xE0) ? 3 : ((*p & 0xF8) == 0xF0) ? 4 : 0, i;
		for (i = 1; i < length; i++) {
			if ((p[i] & 0xC0) != 0x80)
				break;		/* the string's end is not a continuation byte either */
		}
		if (i < length) {
			p += i;			/* a character cut short: left out */
			continue;
		}
		if (!length) {
			p++;			/* a continuation byte with no lead */
			continue;
		}
		if (n + length >= sizeof(vtOut))
			break;
		c_memcpy(vtOut + n, p, length);
		n += length;
		p += length;
	}
	vtOut[n] = 0;
}

/*
 * A preloaded object or module variable changed at run time lives in RAM,
 * found through the alias table; the slot in ROM keeps what the build left.
 * As xsbug's fxEchoInstance and fxEchoProperty read them (xsDebug.c).
 */
static txSlot *vt_alias(txMachine *the, txSlot *slot)
{
#if mxAliasInstance
	if (slot->ID) {
		txSlot *alias = the->aliasArray[slot->ID];
		if (alias)
			slot = alias;
	}
#endif
	return slot;
}

/* the slot a variable's value is in: itself, or the one its closure shares; NULL for a closure with none */
static txSlot *vt_slot(txMachine *the, txSlot *slot)
{
	if (slot->kind != XS_CLOSURE_KIND)
		return slot;
	slot = slot->value.closure;
	return slot ? vt_alias(the, slot) : C_NULL;
}

static txSlot *vt_instance(txMachine *the, txSlot *slot)
{
	slot = vt_slot(the, slot);
	return (slot && (slot->kind == XS_REFERENCE_KIND)) ? vt_alias(the, slot->value.reference) : C_NULL;
}

/* a key's name; NULL when id is no key (fxGetKey's bound, which a release build does not check) or has no name */
static const char *vt_key(txMachine *the, txID id)
{
	const char *key;
	if ((id <= 0) || (id >= the->keyIndex))
		return C_NULL;
	key = fxGetKeyString(the, id, C_NULL);
	return (key && *key) ? key : C_NULL;
}

/* a count with thousands commas: 71,680 */
static void vt_count(txMachine *the, txInteger n)
{
	char tmp[16], out[24];
	int len, i, o = 0;
	fxIntegerToString(the, n, tmp, sizeof(tmp));
	len = (int)c_strlen(tmp);
	for (i = 0; i < len; i++) {
		if (i && (tmp[i] != '-') && (tmp[i - 1] != '-') && (((len - i) % 3) == 0))
			out[o++] = ',';
		out[o++] = tmp[i];
	}
	out[o] = 0;
	vt_put(out);
}

/* the first bytes of a buffer in hex */
static void vt_bytes(const txByte *address, txInteger size)
{
	static const char hex[] = "0123456789abcdef";
	char tmp[4];
	txInteger i;
	for (i = 0; (i < size) && (i < VT_BYTES_MAX); i++) {
		tmp[0] = ' ';
		tmp[1] = hex[(address[i] >> 4) & 15];
		tmp[2] = hex[address[i] & 15];
		tmp[3] = 0;
		vt_put(tmp);
	}
	if (size > VT_BYTES_MAX)
		vt_put(" ...");
}

/*
 * A buffer-like instance: an ArrayBuffer's or a typed array's byte size, its
 * bytes, and for a typed array its type and length. Returns 0 for anything else.
 */
static int vt_buffer(txMachine *the, txSlot *instance, txInteger *size, const txByte **bytes, txID *type, txInteger *length)
{
	txSlot *internal = instance->next;
	if (!internal || !(internal->flag & XS_INTERNAL_FLAG))
		return 0;
	if (internal->kind == XS_ARRAY_BUFFER_KIND) {
		*bytes = internal->value.arrayBuffer.address;
		*size = *bytes ? internal->next->value.bufferInfo.length : 0;
		*type = XS_NO_ID;
		*length = *size;
		return 1;
	}
	if (internal->kind == XS_TYPED_ARRAY_KIND) {
		txTypeDispatch *dispatch = internal->value.typedArray.dispatch;
		txSlot *view = internal->next;
		txSlot *buffer = view->next;
		txByte *address = buffer->value.reference->next->value.arrayBuffer.address;
		*size = fxGetDataViewSize(the, view, buffer);
		*bytes = address ? address + view->value.dataView.offset : C_NULL;
		*type = dispatch->constructorID;
		*length = *size >> dispatch->shift;
		return 1;
	}
	return 0;
}

/* an instance's class: its prototype's constructor's name, otherwise when none or Object */
static void vt_class(txMachine *the, txSlot *instance, const char *otherwise)
{
	char tmp[48] = "";
	txSlot *prototype = fxGetPrototype(the, instance);
	txSlot *property = prototype ? prototype->next : C_NULL;
	for (; property; property = property->next) {
		if ((property->ID == mxID(_constructor)) && (property->kind == XS_REFERENCE_KIND) && mxIsFunction(property->value.reference)) {
			fxBufferFunctionName(the, tmp, sizeof(tmp), property->value.reference, "");
			break;
		}
	}
	/* a native handle made on Object.prototype (Moddable's timer) has no class of its own */
	vt_put(tmp[0] && c_strcmp(tmp, "Object") ? tmp : otherwise);
}

/*
 * An array whose items are all buffers of one type and size (a list of
 * blocks kept, the usual leak) is one line: "140 x ArrayBuffer 512 bytes =
 * 71,680 bytes". Returns 1 when it printed that.
 */
static int vt_uniform(txMachine *the, txSlot *internal, int print)
{
	txSlot *item = internal->value.array.address;
	txIndex count = item ? fxGetIndexSize(the, internal) : 0, i;
	txInteger size = 0, length = 0, s, l;
	txID type = XS_NO_ID, t;
	const txByte *bytes;
	char tmp[48];
	if ((count < 2) || (count != internal->value.array.length))
		return 0;
	for (i = 0; i < count; i++, item++) {
		if ((item->kind != XS_REFERENCE_KIND) || !vt_buffer(the, vt_alias(the, item->value.reference), &s, &bytes, &t, &l))
			return 0;
		if (i && ((s != size) || (t != type)))
			return 0;
		size = s; type = t; length = l;
	}
	if (!print)
		return 1;
	vt_count(the, (txInteger)count);
	vt_put(" x ");
	if (type == XS_NO_ID)
		vt_put("ArrayBuffer");
	else {
		const char *name = vt_key(the, type);
		vt_put(name ? name : "TypedArray");
		vt_put("(");
		vt_put(fxIntegerToString(the, length, tmp, sizeof(tmp)));
		vt_put(")");
	}
	vt_put(" ");
	vt_count(the, size);
	vt_put(" bytes = ");
	vt_count(the, size * (txInteger)count);
	vt_put(" bytes");
	return 1;
}

/* one value as a line's text: a leaf in full (a string cut), an aggregate by its kind */
static void vt_value(txMachine *the, txSlot *slot)
{
	char tmp[64];
	slot = vt_slot(the, slot);
	if (!slot) {
		vt_put("undefined");
		return;
	}
	switch (slot->kind) {
	case XS_UNDEFINED_KIND: vt_put("undefined"); break;
	case XS_NULL_KIND: vt_put("null"); break;
	case XS_BOOLEAN_KIND: vt_put(slot->value.boolean ? "true" : "false"); break;
	case XS_INTEGER_KIND: vt_put(fxIntegerToString(the, slot->value.integer, tmp, sizeof(tmp))); break;
	case XS_NUMBER_KIND: vt_put(fxNumberToString(the, slot->value.number, tmp, sizeof(tmp), 0, 0)); break;
	case XS_STRING_KIND:
	case XS_STRING_X_KIND: {
		const char *s = slot->value.string;
		int i = 0;
		vt_put("\"");
		while (*s && (i < VT_STRING_MAX) && (i < (int)sizeof(tmp) - 3)) {
			char c = *s++;
			if ((c == '"') || (c == '\\'))
				tmp[i++] = '\\';
			tmp[i++] = ((c == '\n') || (c == '\r') || (c == '\t')) ? ' ' : c;
		}
		tmp[i] = 0;
		vt_put(tmp);
		vt_put(*s ? "...\"" : "\"");
		break;
	}
	case XS_SYMBOL_KIND: vt_put("Symbol"); break;
	case XS_BIGINT_KIND:
	case XS_BIGINT_X_KIND: vt_put("BigInt"); break;
	case XS_REFERENCE_KIND: {
		txSlot *instance = vt_alias(the, slot->value.reference);
		txSlot *internal = instance->next;
		if (mxIsFunction(instance)) {
			tmp[0] = 0;
			fxBufferFunctionName(the, tmp, sizeof(tmp), instance, "");
			vt_put("function ");
			vt_put(tmp[0] ? tmp : "(anonymous)");
		}
		else {
			txInteger size, length;
			const txByte *bytes;
			txID type;
			char tmp2[48];
			if (vt_buffer(the, instance, &size, &bytes, &type, &length)) {
				if (type == XS_NO_ID)
					vt_put("ArrayBuffer ");
				else {
					const char *name = vt_key(the, type);
					vt_put(name ? name : "TypedArray");
					vt_put("(");
					vt_put(fxIntegerToString(the, length, tmp2, sizeof(tmp2)));
					vt_put(") ");
				}
				vt_count(the, size);
				vt_put(" bytes");
				if (bytes)
					vt_bytes(bytes, size);
				else
					vt_put(" detached");
			}
			else if (internal && (internal->flag & XS_INTERNAL_FLAG)) {
				switch (internal->kind) {
				case XS_ARRAY_KIND:
					if (!vt_uniform(the, internal, 1)) {
						vt_put("Array(");
						vt_put(fxIntegerToString(the, (txInteger)internal->value.array.length, tmp, sizeof(tmp)));
						vt_put(")");
					}
					break;
				case XS_ERROR_KIND: vt_class(the, instance, "Error"); break;
				case XS_PROMISE_KIND: vt_put("Promise"); break;
				case XS_DATE_KIND: vt_put("Date"); break;
				case XS_MAP_KIND: vt_put("Map"); break;
				case XS_SET_KIND: vt_put("Set"); break;
				case XS_HOST_KIND: vt_class(the, instance, "HostObject"); break;
				default: vt_class(the, instance, "Object"); break;
				}
			}
			else
				vt_class(the, instance, "Object");
		}
		break;
	}
	default: vt_put("?"); break;
	}
}

static void vt_field(txMachine *the, const char *name, txSlot *slot, int depth);

/* the '>+N' line of what a level left out */
static void vt_more(txMachine *the, int depth, txInteger more)
{
	char tmp[16];
	int d;
	if (more <= 0)
		return;
	vt_put("\t");
	for (d = 0; d < depth; d++)
		vt_put(">");
	vt_put("+");
	vt_put(fxIntegerToString(the, more, tmp, sizeof(tmp)));
}

/* an array's first items or a plain object's first own enumerable fields, one level in */
static void vt_kids(txMachine *the, txSlot *slot, int depth)
{
	char tmp[16];
	txSlot *instance = vt_instance(the, slot);
	txSlot *internal;
	int max = (depth == 1) ? VT_KIDS_MAX : VT_GRAND_MAX, n = 0;
	if (!instance || mxIsFunction(instance))
		return;
	internal = instance->next;
	if (internal && (internal->flag & XS_INTERNAL_FLAG)) {
		if ((internal->kind == XS_ARRAY_KIND) && !vt_uniform(the, internal, 0)) {
			txSlot *item = internal->value.array.address;
			txIndex count = item ? fxGetIndexSize(the, internal) : 0, i;
			for (i = 0; (i < count) && (n < max); i++, n++, item++)
				vt_field(the, fxIntegerToString(the, (txInteger)*((txIndex *)item), tmp, sizeof(tmp)), item, depth);
			vt_more(the, depth, (txInteger)internal->value.array.length - n);
		}
		return;		/* a buffer, a map, a host object: its kind is its text */
	}
	{
		txSlot *property = internal;
		txInteger left = 0;
		for (; property; property = property->next) {
			const char *key;
			if ((property->flag & (XS_INTERNAL_FLAG | XS_DONT_ENUM_FLAG)) || (property->kind == XS_ACCESSOR_KIND))
				continue;
			key = vt_key(the, property->ID);
			if (!key)
				continue;
			if (n < max) {
				vt_field(the, key, property, depth);
				n++;
			}
			else
				left++;
		}
		vt_more(the, depth, left);
	}
}

/* one variable: its name and value at its level, then its own items or fields */
static void vt_field(txMachine *the, const char *name, txSlot *slot, int depth)
{
	int d;
	vt_put("\t");
	for (d = 0; d < depth; d++)
		vt_put(">");
	vt_put(name);
	vt_put("=");
	vt_value(the, slot);
	if (depth < VT_DEPTH)
		vt_kids(the, slot, depth + 1);
}

static void vt_frame(txMachine *the, txSlot *frame, txSlot *scope)
{
	char name[96] = "";
	int n = 0;
	fxBufferFrameName(the, name, sizeof(name), frame, "");
	vt_put(name[0] && c_strcmp(name, "(host)") ? name : "(anonymous)");
	if (frame->flag & XS_C_FLAG) {
		/* a host function: its arguments by position */
		txInteger count = (txInteger)frame->ID, i;
		for (i = 0; (i < count) && (n < VT_VARS_MAX); i++, n++)
			vt_field(the, fxIntegerToString(the, i, name, sizeof(name)), frame - 1 - i, 0);
	}
	else if (scope) {
		/* a JavaScript function: its parameters and locals by name, as fxListLocal */
		txSlot *slot = mxFrameToEnvironment(frame);
		while ((slot > scope) && (n < VT_VARS_MAX)) {
			const char *key;
			txSlot *value;
			slot--;
			key = vt_key(the, slot->ID);
			if (!key || (*key == '#'))
				continue;
			value = vt_slot(the, slot);
			/* not yet initialized (a let before its line), or a function: the stack names those */
			if (!value || (value->kind == XS_UNINITIALIZED_KIND) || ((value->kind == XS_REFERENCE_KIND) && mxIsFunction(value->value.reference)))
				continue;
			vt_field(the, key, slot, 0);
			n++;
		}
	}
	vt_put("\n");
}

void xs_vittil_frames(xsMachine *the)
{
	txSlot *above = C_NULL;
	txSlot *frame = the->frame;
	int hosts = 0, n = 0;
	vtOut[0] = 0;
	while (frame && (n < VT_FRAMES_MAX)) {
		/* fxBeginHost's frame: a C frame with no function (xsAPI.c) */
		txBoolean host = (frame->flag & XS_C_FLAG) && ((frame + 2)->kind == XS_UNDEFINED_KIND);
		if (host) {
			if (++hosts == 2)
				break;		/* the failure's frames end at the next host frame */
		}
		else if (hosts == 1) {
			vt_frame(the, frame, above ? above->value.frame.scope : C_NULL);
			n++;
		}
		above = frame;
		frame = frame->next;
	}
	if (vtOut[0])
		xsmcSetString(xsResult, vtOut);
}

/*
 * instrumentation(): what the device held when the failure happened, as text,
 * tab-separated name=value: "system_free=182340<TAB>chunk_used=30112...".
 * Bytes, but for the keys and the last three, which are counts.
 *
 * The system heap is the component's vittil_heap(). The chunk heap, the slot
 * heap, the stack and the keys are the XS machine's own fields, there in
 * every build. The open sockets, timers and files are Moddable's counters,
 * which only an instrumented build keeps (mcconfig -i or -d): another build
 * sends the line without them.
 */
typedef struct {
	char *at, *end;			/* where the next pair goes, and where the room ends */
	const char *tab;		/* between pairs: a tab, or its JSON escape inside a ping's body */
	bool first;				/* nothing written yet: no tab before this pair */
} vtLine;

/* one name=value pair, whole or not at all */
static void vt_stat(txMachine *the, vtLine *line, const char *name, size_t value)
{
	char tmp[16];
	const char *text = fxIntegerToString(the, (txInteger)value, tmp, sizeof(tmp));
	size_t t = line->first ? 0 : c_strlen(line->tab), n = c_strlen(name), v = c_strlen(text);
	if (t + n + 1 + v > (size_t)(line->end - line->at))
		return;
	c_memcpy(line->at, line->tab, t);
	c_memcpy(line->at + t, name, n);
	line->at[t + n] = '=';
	c_memcpy(line->at + t + n + 1, text, v);
	line->at += t + n + 1 + v;
	line->first = false;
}

/* this machine's own values; on the XS task */
static void vt_stats(txMachine *the, vtLine *line)
{
	vt_stat(the, line, "chunk_used", the->currentChunksSize);
	vt_stat(the, line, "chunk_peak", the->peakChunksSize);
	vt_stat(the, line, "chunk_size", the->maximumChunksSize);
	vt_stat(the, line, "slot_used", the->currentHeapCount * sizeof(txSlot));
	vt_stat(the, line, "slot_peak", the->peakHeapCount * sizeof(txSlot));
	vt_stat(the, line, "slot_size", the->maximumHeapCount * sizeof(txSlot));
	vt_stat(the, line, "stack_used", (the->stackTop - the->stack) * sizeof(txSlot));
	vt_stat(the, line, "stack_size", (the->stackTop - the->stackBottom) * sizeof(txSlot));
	vt_stat(the, line, "keys_used", the->keyIndex - the->keyOffset - the->keyholeCount);
	vt_stat(the, line, "keys_size", the->keyCount - the->keyOffset);
#if MODINSTRUMENTATION
	vt_stat(the, line, "sockets", modInstrumentationGet(the, NetworkSockets));
	vt_stat(the, line, "timers", modInstrumentationGet(the, Timers));
	vt_stat(the, line, "files", modInstrumentationGet(the, Files));
#endif
}

void xs_vittil_instrumentation(xsMachine *the)
{
	vtLine line = { vtOut, vtOut + sizeof(vtOut) - 1, "\t", true };
	vittil_heap_t heap;
	vittil_heap(&heap);
	vt_stat(the, &line, "system_free", heap.free);
	vt_stat(the, &line, "system_min_free", heap.min_free);
	vt_stat(the, &line, "system_largest", heap.largest);
	vt_stats(the, &line);
	*line.at = 0;
	xsmcSetString(xsResult, vtOut);		/* the one allocation, after every value is read */
}

/*
 * The same values in each ping. The component's task builds the ping's body
 * with the system heap in it and calls vt_ping_stats for the rest; the
 * machine's fields are read on the XS task, which the component's task
 * waits for as it does for a send's answer.
 */
static void vt_stats_read(void *the, void *refcon, uint8_t *message, uint16_t messageLength)
{
	vtLine line = { vt.stats, vt.stats + vt.room, "\\t", false };
	vt_stats(the, &line);
	vt.wrote = line.at - vt.stats;
	vt.reading = false;
	xSemaphoreGive(vt.wake);
}

/* on the component's task */
static size_t vt_ping_stats(char *dst, size_t n)
{
	vt.stats = dst;
	vt.room = n;
	vt.wrote = 0;
	vt.reading = true;
	vt_post(vt_stats_read, 0);
	while (vt.reading)
		xSemaphoreTake(vt.wake, portMAX_DELAY);
	return vt.wrote;
}
