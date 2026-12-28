/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the clipboard's types in the browser engine: ClipboardItem
 * (its construction, types, getType and supports), navigator.clipboard.write
 * (its errors in their order, the forms it writes and the web data), read and
 * readText refused, the types a copy's setData writes and a paste's
 * DataTransfer gives back, the types a paste asks for, a picture, web data
 * that does not read, a form longer than the limit, a copy whose text is
 * longer than that, a Blob of a frame's, a document that is not in a secure
 * context, and a view of its own threads.  The clipboard is a mock that keeps
 * what is written and answers a read with what it offers.
 *
 *   browser-clipboard-items-host-test BUILD_DIR
 */

#include <browser/browser.h>
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* Settle duration in milliseconds and buffer capacities. */
#define SETTLE_MS	1000.0
#define OUTPUT_MAX	32768
#define FORMS_MAX	8
#define TYPE_MAX	64
#define PATH_MAX_LEN	512

/* The engine's limit of one form, and one more. */
#define TOO_LONG	(16U * 1024U * 1024U + 1U)

/* One form on the mock clipboard. */
struct form {
	char type[TYPE_MAX];
	unsigned char *data;
	size_t length;
};

/* The mock clipboard: what was written last, what a read is answered with, and what a read asked for. */
struct mock_clipboard {
	int write_error;
	struct form written[FORMS_MAX];
	size_t written_count;
	unsigned writes;
	struct form offered[FORMS_MAX];
	size_t offered_count;
	char asked[256];
	unsigned reads;
};

static struct mock_clipboard mock;

/* Console output captured for the active check. */
static char output[OUTPUT_MAX];
static size_t output_used;

/* Test counters for checks executed and failures observed. */
static unsigned checks;
static unsigned failures;

/* A one pixel PNG. */
static const unsigned char png_bytes[] = {
	137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 1, 0, 0, 0, 1,
	8, 2, 0, 0, 0, 144, 119, 83, 222, 0, 0, 0, 12, 73, 68, 65, 84, 120, 156, 99, 248, 207,
	192, 0, 0, 3, 1, 1, 0, 201, 254, 146, 239, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130
};

/* The head every page starts with: a line of what happened, of a call that may throw, and of a promise. */
#define PAGE_HEAD \
	"<!doctype html><html><head><meta charset=utf-8></head><body style='margin:0'>" \
	"<button id=go style='position:fixed;left:10px;top:10px;width:200px;height:60px'>Go</button>" \
	"<div id=src style='position:fixed;left:10px;top:100px'>source</div>" \
	"<script>" \
	"function L(n,v){console.log(n+' '+v);}" \
	"function S(n,f){try{L(n,f());}catch(e){L(n,e.name+': '+e.message);}}" \
	"function T(n,f){var p;try{p=f();}catch(e){L(n,'THROW '+e.name+': '+e.message);return;}" \
	" p.then(function(v){L(n,'OK '+v);},function(e){L(n,'REJ '+e.name+': '+e.message);});}" \
	"var PNG=new Uint8Array([137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,1,0,0,0,1," \
	"8,2,0,0,0,144,119,83,222,0,0,0,12,73,68,65,84,120,156,99,248,207,192,0,0,3,1,1,0,201,254,146,239," \
	"0,0,0,0,73,69,78,68,174,66,96,130]);" \
	"function item(o){return new ClipboardItem(o);}" \
	"function blob(s,t){return new Blob([s],{type:t});}" \
	"function write(o){return navigator.clipboard.write([item(o)]);}" \
	"document.addEventListener('paste',function(e){" \
	" var d=e.clipboardData,i,t=d.types,f;" \
	" L('ptypes',JSON.stringify(t));" \
	" for(i=0;i<t.length;i++)if(t[i]!=='Files')L('d '+t[i],d.getData(t[i]));" \
	" L('pitems',JSON.stringify(Array.from(d.items).map(function(it){return [it.kind,it.type];})));" \
	" f=d.files;L('pfiles',f.length+(f.length?' '+f[0].type+' '+f[0].name+' '+f[0].size:''));" \
	" e.preventDefault();" \
	"});"

/* The main page: what is logged as it loads, and one step for each click of the button. */
static const char main_page_html[] =
	PAGE_HEAD
	"S('fn',function(){return typeof ClipboardItem+' '+ClipboardItem.length;});"
	"S('proto',function(){var n=Object.getOwnPropertyNames(ClipboardItem.prototype);"
	" return [n.indexOf('types')>=0,n.indexOf('getType')>=0,n.indexOf('constructor')>=0,'presentationStyle' in ClipboardItem.prototype]+'';});"
	"S('tag',function(){return Object.prototype.toString.call(item({'text/plain':'x'}));});"
	"S('noarg',function(){return new ClipboardItem();});"
	"S('null',function(){return item(null);});"
	"S('num',function(){return item(5);});"
	"S('empty',function(){return item({});});"
	"S('nonew',function(){return ClipboardItem({'text/plain':'x'});});"
	"S('bad',function(){return JSON.stringify(item({'bad':'x'}).types);});"
	"S('case',function(){return JSON.stringify(item({'Text/PLAIN':'a','TEXT/html; charset=utf-8':'b'}).types);});"
	"S('frozen',function(){var i=item({'text/plain':'x'});return [Object.isFrozen(i.types),i.types===i.types]+'';});"
	"S('sup',function(){return ['text/plain','text/html','image/png','image/svg+xml','web foo/bar','web text/html',"
	" 'text/uri-list','text/rtf','image/jpeg','TEXT/PLAIN','web foo/bar;a=1','WEB foo/bar'].map(function(t){return ClipboardItem.supports(t);})+'';});"
	"S('sup0',function(){return ClipboardItem.supports();});"
	"var one=item({'text/plain':'x'});"
	"T('gtmiss',function(){return one.getType('text/html');});"
	"T('gtcase',function(){return one.getType('Text/Plain');});"
	"T('gt0',function(){return one.getType();});"
	"T('gtrej',function(){return item({'text/plain':Promise.reject(new RangeError('no'))}).getType('text/plain');});"
	"T('gt',function(){return one.getType('text/plain').then(function(b){return b.text().then(function(s){return b.type+' '+b.size+' '+s;});});});"
	"T('gtweb',function(){return item({'web a/b':blob('x','c/d')}).getType('web a/b').then(function(b){return b.type+' '+b.size;});});"
	"T('gtnum',function(){return item({'text/plain':5}).getType('text/plain').then(function(b){return b.text();});});"
	"T('gto',function(){return item({'text/plain':{toString:function(){return 'obj';}}}).getType('text/plain').then(function(b){return b.text();});});"
	"T('w0',function(){return navigator.clipboard.write();});"
	"T('wnull',function(){return navigator.clipboard.write(null);});"
	"T('wstr',function(){return navigator.clipboard.write('abc');});"
	"T('wblob',function(){return navigator.clipboard.write(blob('x','text/plain'));});"
	"T('wbadel',function(){return navigator.clipboard.write([1]);});"
	"T('wempty',function(){return navigator.clipboard.write([]);});"
	"T('wnoact',function(){return write({'text/plain':'x'});});"
	"T('wtnoact',function(){return navigator.clipboard.writeText('x');});"
	"T('read',function(){return navigator.clipboard.read();});"
	"T('readtext',function(){return navigator.clipboard.readText();});"
	"var steps=["
	"function(){T('two',function(){return navigator.clipboard.write([item({'text/plain':'a'}),item({'text/plain':'b'})]);});},"
	"function(){T('unsup',function(){return write({'text/plain':'y','application/z':'x'});});},"
	"function(){T('params',function(){return write({'text/plain;charset=utf-8':'x'});});},"
	"function(){T('rej',function(){return write({'text/plain':Promise.reject(new RangeError('no'))});});},"
	"function(){T('mism',function(){return write({'text/plain':blob('x','text/html')});});},"
	"function(){T('mismcase',function(){return write({'text/plain':blob('x','TEXT/PLAIN;charset=utf-8')});});},"
	"function(){T('pngstr',function(){return write({'image/png':'abc'});});},"
	"function(){T('pngbad',function(){return write({'image/png':blob('notpng','image/png')});});},"
	"function(){T('full',function(){return write({'text/plain':'pl','text/html':'<b>h</b>','image/png':blob(PNG,'image/png'),'web a/b':blob('cust','a/b')});});},"
	"function(){T('slow',function(){return write({'text/plain':new Promise(function(r){setTimeout(function(){r('slow');},100);})});});},"
	"function(){T('latin',function(){return write({'web x/y':'\\u00e9'});});},"
	"function(){T('svg',function(){return write({'image/svg+xml':'<svg/>'});});},"
	"function(){T('fail',function(){return write({'text/plain':'x'});});},"
	"function(){T('wt',function(){return navigator.clipboard.writeText('wt');});}"
	"];var next=0;"
	"go.addEventListener('click',function(){steps[next++]();});"
	"document.addEventListener('copy',function(e){var d=e.clipboardData;d.setData('text/html','<p>raw</p>');"
	" d.setData('text/plain','pt');d.setData('application/x-foo','FOO');e.preventDefault();});"
	"</script></body></html>";

/* A page whose only taker of a paste is a form's control. */
static const char field_page_html[] =
	"<!doctype html><html><head><meta charset=utf-8></head><body style='margin:0'>"
	"<textarea id=ta style='position:fixed;left:10px;top:10px;width:200px;height:100px'></textarea>"
	"<script>addEventListener('keydown',function(e){if(e.key==='F5'){e.preventDefault();console.log('ta '+ta.value);}},true);</script>"
	"</body></html>";

/* A page whose copies leave forms longer than the limit, and that writes Blobs of a frame's. */
static const char edge_page_html[] =
	PAGE_HEAD
	"var big='x'.repeat(16*1024*1024+1),forms=null,frame=document.createElement('iframe');"
	"frame.style.cssText='position:fixed;left:10px;top:200px';document.body.appendChild(frame);"
	"document.addEventListener('copy',function(e){for(var t in forms)e.clipboardData.setData(t,forms[t]);e.preventDefault();});"
	"function copy(n,f){forms=f;L(n,document.execCommand('copy'));}"
	"function other(b,t){return new frame.contentWindow.Blob([b],{type:t});}"
	"var steps=["
	"function(){copy('bigtext',{'text/plain':big,'text/html':'small','a/b':'c'});},"
	"function(){copy('bightml',{'text/html':big,'text/plain':'small'});},"
	"function(){copy('bigown',{'a/b':big,'text/html':'h','text/plain':'small'});},"
	"function(){L('foreign',other('x','text/plain') instanceof Blob);"
	" T('frblob',function(){return write({'text/html':other('<b>x</b>','text/html'),'image/png':other(PNG,'image/png'),"
	" 'web a/b':other('w','a/b'),'text/plain':Promise.resolve('str')});});},"
	"function(){T('frmism',function(){return write({'text/plain':other('x','text/html')});});},"
	"function(){T('frget',function(){return item({'text/plain':other('abc','text/plain')}).getType('text/plain').then(function(b){return b.size;});});},"
	"function(){T('plainobj',function(){return write({'text/plain':{a:1}});});}"
	"];var next=0;"
	"go.addEventListener('click',function(){steps[next++]();});"
	"</script></body></html>";

/* A page that says what a document has of the clipboard. */
static const char context_page_html[] =
	"<!doctype html><html><body><script>"
	"console.log('context '+[isSecureContext,typeof ClipboardItem,'ClipboardItem' in window,typeof navigator.clipboard]);"
	"</script></body></html>";

/* The page of the view of its own threads. */
static const char thread_page_html[] =
	PAGE_HEAD
	"go.addEventListener('click',function(){T('tw',function(){return write({'text/plain':'tp','text/html':'<i>t</i>'});});});"
	"</script></body></html>";

static void console_cb(void *context, struct browser_view *view, int level, const char *text, size_t length);
static int clipboard_cb(void *context, struct browser_view *view, const struct browser_clipboard_request *request);
static void wake_cb(void *context);
static void forms_clear(struct form *forms, size_t *count);
static void form_add(struct form *forms, size_t *count, const char *type, const void *data, size_t length);
static void offer(const char *type, const char *text);
static void offer_written(void);
static int create_view(int threaded, void *stack_base, struct browser_view **out);
static int load_page(struct browser_view *view, const char *dir, const char *name, const char *html);
static void press(struct browser_view *view, const char *key, const char *code, uint32_t mods);
static void click(struct browser_view *view, double x, double y);
static void pump(struct browser_view *view, const char *line);
static void reset_capture(void);
static void expect_line(const char *label, const char *line);
static void expect_no(const char *label, const char *text);
static void expect_uint(const char *label, size_t got, size_t expected);
static void expect_str(const char *label, const char *got, const char *expected);
static void expect_written(const char *label, size_t at, const char *type, const void *data, size_t length);
static void step(struct browser_view *view, int write_error);
static void test_load_checks(struct browser_view *view, const char *dir);
static void test_write(struct browser_view *view);
static void test_copy_paste(struct browser_view *view);
static void test_pasted_forms(struct browser_view *view);
static void test_field(struct browser_view *view, const char *dir);
static void test_edges(struct browser_view *view, const char *dir);
static void test_context(struct browser_view *view, const char *dir);
static void *serve_context_page(void *argument);
static void test_threads(const char *dir, void *stack_base);

int
main(
	int argc,
	char **argv)
{
	struct browser_view *view;
	const char *verdict;
	void *stack_base;
	int error;

	/* The stack's base, taken before any call into the view. */
	stack_base = PORTABLE_FRAME_ADDRESS();

	/* The pages are written into a scratch directory. */
	if (argc < 2) {
		fprintf(stderr, "usage: browser-clipboard-items-host-test BUILD_DIR\n");
		return 2;
	}

	/* The engine keeps its files there too. */
	setenv("XDG_DATA_HOME", argv[1], 1);

	/* The engine's threads. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: browser_threads_set (%d)\n", error);
		return 2;
	}

	/* A view of the caller's thread. */
	error = create_view(0, stack_base, &view);
	if (error != 0) {
		printf("FAIL: create_view (%d)\n", error);
		return 2;
	}

	/* The page as it loads, then its steps, copies and pastes. */
	test_load_checks(view, argv[1]);
	test_write(view);
	test_copy_paste(view);
	test_pasted_forms(view);
	test_field(view, argv[1]);
	test_edges(view, argv[1]);
	test_context(view, argv[1]);
	browser_view_destroy(view);

	/* A view of its own threads. */
	test_threads(argv[1], stack_base);
	forms_clear(mock.written, &mock.written_count);
	forms_clear(mock.offered, &mock.offered_count);

	/* The summary. */
	verdict = "PASS";
	if (failures != 0)
		verdict = "FAIL";

	/* The summary's status. */
	printf("browser-clipboard-items-host-test: %s (%u of %u failed)\n", verdict, failures, checks);
	if (failures != 0)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/* Keeps a console line of the page. */
static void
console_cb(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	size_t room;

	/* Only the text counts. */
	(void)context;
	(void)view;
	(void)level;

	/* Each line ends with a newline, for expect_line. */
	room = sizeof(output) - 2 - output_used;
	if (length > room)
		length = room;

	/* The line and its newline. */
	memcpy(output + output_used, text, length);
	output_used += length;
	output[output_used++] = '\n';
	output[output_used] = '\0';
}

/* The mock clipboard: a write is kept and answered at once, a read is answered with the offered forms of the types asked for. */
static int
clipboard_cb(
	void *context,
	struct browser_view *view,
	const struct browser_clipboard_request *request)
{
	struct browser_clipboard_item items[FORMS_MAX];
	const char *separator;
	size_t index;
	size_t at;
	size_t count;
	size_t used;
	int same;

	/* The mock is the test's own. */
	(void)context;

	/* A write is kept whole. */
	if (request->operation == BROWSER_CLIPBOARD_WRITE) {
		forms_clear(mock.written, &mock.written_count);
		for (index = 0; index < request->item_count; index++) {
			form_add(mock.written, &mock.written_count, request->items[index].type,
			         request->items[index].data, request->items[index].length);
		}

		/* The answer is given in the callback. */
		mock.writes++;
		(void)browser_view_clipboard_answer(view, request->id, mock.write_error, NULL, 0);
		return 0;
	}

	/* A cancel needs nothing. */
	if (request->operation != BROWSER_CLIPBOARD_READ)
		return 0;

	/* What was asked for, in its order. */
	mock.reads++;
	mock.asked[0] = '\0';
	used = 0;
	count = 0;
	for (index = 0; index < request->item_count; index++) {
		separator = "";
		if (index != 0)
			separator = " ";

		/* The type, after those before it. */
		used += (size_t)snprintf(mock.asked + used, sizeof(mock.asked) - used, "%s%s", separator, request->items[index].type);

		/* The offered form of the type, if any. */
		for (at = 0; at < mock.offered_count && count < FORMS_MAX; at++) {
			same = strcmp(mock.offered[at].type, request->items[index].type);
			if (same != 0)
				continue;

			/* The form goes into the answer. */
			items[count].type = mock.offered[at].type;
			items[count].data = (const char *)mock.offered[at].data;
			items[count].length = mock.offered[at].length;
			count++;
		}
	}

	/* The answer. */
	if (count == 0)
		(void)browser_view_clipboard_answer(view, request->id, ENOENT, NULL, 0);
	else
		(void)browser_view_clipboard_answer(view, request->id, 0, items, count);

	/* Succeeded: the read is answered. */
	return 0;
}

/* The view's wake and frame wake: the test polls the view. */
static void
wake_cb(
	void *context)
{
	(void)context;
}

/* Frees the forms of a list. */
static void
forms_clear(
	struct form *forms,
	size_t *count)
{
	size_t index;

	/* Each copy of the bytes. */
	for (index = 0; index < *count; index++)
		free(forms[index].data);

	/* The list is empty. */
	*count = 0;
}

/* Adds a copy of a form to a list. */
static void
form_add(
	struct form *forms,
	size_t *count,
	const char *type,
	const void *data,
	size_t length)
{
	struct form *form;

	/* The list keeps as many as fit. */
	if (*count >= FORMS_MAX)
		return;

	/* The next place of the list. */
	form = &forms[*count];
	form->data = malloc(length + 1);
	if (form->data == NULL)
		return;

	/* The bytes, and a zero after them for printing. */
	if (length != 0)
		memcpy(form->data, data, length);

	/* The zero is not of the form. */
	form->data[length] = '\0';
	form->length = length;
	snprintf(form->type, sizeof(form->type), "%s", type);
	(*count)++;
}

/* Offers one text form to the next reads, after those offered. */
static void
offer(
	const char *type,
	const char *text)
{
	form_add(mock.offered, &mock.offered_count, type, text, strlen(text));
}

/* Offers what was written last to the next reads. */
static void
offer_written(void)
{
	size_t index;

	/* What was offered before goes. */
	forms_clear(mock.offered, &mock.offered_count);

	/* A copy of each written form. */
	for (index = 0; index < mock.written_count; index++) {
		form_add(mock.offered, &mock.offered_count, mock.written[index].type,
		         mock.written[index].data, mock.written[index].length);
	}
}

/* A focused view with the mock clipboard, of the caller's thread or of its own threads. */
static int
create_view(
	int threaded,
	void *stack_base,
	struct browser_view **out)
{
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_fonts fonts;
	struct browser_view *view;
	int error;

	/* The fonts of the tree. */
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	/* The page's console and the mock clipboard. */
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = console_cb;
	callbacks.clipboard = clipboard_cb;

	/* The view's size and how it fetches. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = 800;
	options.height = 600;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	if (threaded) {
		options.threading = BROWSER_THREADING_OWN;
		options.wake = wake_cb;
		options.frame_wake = wake_cb;
	}

	/* The view, with the focus. */
	error = browser_view_create(&options, &view);
	if (error != 0)
		return error;

	/* Keys go to it. */
	browser_view_focus(view, 1);
	*out = view;

	/* Succeeded: the view is ready. */
	return 0;
}

/* Writes a page into dir and loads it. */
static int
load_page(
	struct browser_view *view,
	const char *dir,
	const char *name,
	const char *html)
{
	char path[PATH_MAX_LEN];
	char url[PATH_MAX_LEN + 16];
	FILE *file;
	size_t length;
	size_t wrote;
	int error;

	/* The page's file. */
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	file = fopen(path, "wb");
	if (file == NULL)
		return errno;

	/* The whole text. */
	length = strlen(html);
	wrote = fwrite(html, 1, length, file);
	fclose(file);
	if (wrote != length)
		return EIO;

	/* The page, loaded and laid out. */
	snprintf(url, sizeof(url), "file://%s", path);
	error = browser_view_load(view, url);
	if (error != 0)
		return error;

	/* Its scripts have run and it is laid out. */
	error = browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	if (error != 0)
		return error;

	/* Succeeded: the page is shown. */
	return 0;
}

/* Presses and lets go of a key, and settles the view. */
static void
press(
	struct browser_view *view,
	const char *key,
	const char *code,
	uint32_t mods)
{
	(void)browser_view_key(view, key, code, NULL, 1, 0, mods);
	(void)browser_view_key(view, key, code, NULL, 0, 0, mods);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
}

/* A click of the left button, and settles the view. */
static void
click(
	struct browser_view *view,
	double x,
	double y)
{
	(void)browser_view_pointer_move(view, (float)x, (float)y, 0U);
	(void)browser_view_pointer_button(view, (float)x, (float)y, 0, 1, 0U);
	(void)browser_view_pointer_button(view, (float)x, (float)y, 0, 0, 0U);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
}

/* Runs a view of its own threads until the page logged a line, at most about three seconds. */
static void
pump(
	struct browser_view *view,
	const char *line)
{
	const char *found;
	int turn;

	/* The callbacks run from browser_view_process. */
	for (turn = 0; turn < 300; turn++) {
		browser_view_process(view);
		found = strstr(output, line);
		if (found != NULL)
			return;

		/* The view's thread gets its turn. */
		(void)browser_view_settle(view, 10.0, BROWSER_SETTLE_LAYOUT);
		usleep(10000);
	}
}

/* Clears the console output and the mock's record of writes and reads. */
static void
reset_capture(void)
{
	output_used = 0;
	output[0] = '\0';
	forms_clear(mock.written, &mock.written_count);
	mock.writes = 0;
	mock.reads = 0;
	mock.asked[0] = '\0';
}

/* Checks that the page logged exactly this line. */
static void
expect_line(
	const char *label,
	const char *line)
{
	const char *found;
	size_t length;

	/* A match counts when it is a whole line. */
	checks++;
	length = strlen(line);
	found = strstr(output, line);
	while (found != NULL) {
		if ((found == output || found[-1] == '\n') && found[length] == '\n') {
			printf("PASS %s\n", label);
			return;
		}

		/* The next match. */
		found = strstr(found + 1, line);
	}

	/* None was. */
	failures++;
	printf("FAIL %s: no line [%s] in [%s]\n", label, line, output);
}

/* Checks that the page logged nothing with this text. */
static void
expect_no(
	const char *label,
	const char *text)
{
	const char *found;

	/* One more check. */
	checks++;
	found = strstr(output, text);
	if (found == NULL) {
		printf("PASS %s\n", label);
		return;
	}

	/* The text is there. */
	failures++;
	printf("FAIL %s: [%s] has [%s]\n", label, output, text);
}

/* Checks two counts are the same. */
static void
expect_uint(
	const char *label,
	size_t got,
	size_t expected)
{
	checks++;
	if (got == expected) {
		printf("PASS %s\n", label);
		return;
	}

	/* They differ. */
	failures++;
	printf("FAIL %s: got %zu expected %zu\n", label, got, expected);
}

/* Checks two strings are the same. */
static void
expect_str(
	const char *label,
	const char *got,
	const char *expected)
{
	int differs;

	/* One more check. */
	checks++;
	differs = strcmp(got, expected);
	if (differs == 0) {
		printf("PASS %s\n", label);
		return;
	}

	/* They differ. */
	failures++;
	printf("FAIL %s: got [%s] expected [%s]\n", label, got, expected);
}

/* Checks the type and bytes of the form written at a place. */
static void
expect_written(
	const char *label,
	size_t at,
	const char *type,
	const void *data,
	size_t length)
{
	const struct form *form;
	int same_type;
	int same_bytes;

	/* One more check. */
	checks++;
	if (at >= mock.written_count) {
		failures++;
		printf("FAIL %s: %zu forms written\n", label, mock.written_count);
		return;
	}

	/* The form at the place. */
	form = &mock.written[at];
	same_type = strcmp(form->type, type);
	same_bytes = form->length == length && memcmp(form->data, data, length) == 0;
	if (same_type == 0 && same_bytes) {
		printf("PASS %s\n", label);
		return;
	}

	/* No form, or another one. */
	failures++;
	printf("FAIL %s: got %s [%s] (%zu bytes)\n", label, form->type, (const char *)form->data, form->length);
}

/* Runs the next step of the main page with a click, its write answered with write_error. */
static void
step(
	struct browser_view *view,
	int write_error)
{
	reset_capture();
	mock.write_error = write_error;
	click(view, 100.0, 40.0);
	mock.write_error = 0;
}

/* What a page sees of ClipboardItem and of a write without the person's activation. */
static void
test_load_checks(
	struct browser_view *view,
	const char *dir)
{
	int error;

	/* The page's lines of this load alone. */
	reset_capture();
	error = load_page(view, dir, "main.html", main_page_html);
	expect_uint("load", (size_t)error, 0U);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);

	/* The interface. */
	expect_line("fn", "fn function 1");
	expect_line("proto", "proto true,true,true,false");
	expect_line("tag", "tag [object ClipboardItem]");
	expect_line("noarg", "noarg TypeError: Failed to construct 'ClipboardItem': 1 argument required, but only 0 present.");
	expect_line("null", "null TypeError: Failed to construct 'ClipboardItem': Only objects can be converted to record<K,V> types");
	expect_line("num", "num TypeError: Failed to construct 'ClipboardItem': Only objects can be converted to record<K,V> types");
	expect_line("empty", "empty TypeError: Failed to construct 'ClipboardItem': Empty dictionary argument");
	expect_line("nonew",
	            "nonew TypeError: Failed to construct 'ClipboardItem': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
	expect_line("bad-name-kept", "bad [\"bad\"]");
	expect_line("case-kept", "case [\"Text/PLAIN\",\"TEXT/html; charset=utf-8\"]");
	expect_line("frozen", "frozen true,true");
	expect_line("supports", "sup true,true,true,true,true,true,false,false,false,false,false,false");
	expect_line("supports-noarg", "sup0 TypeError: Failed to execute 'supports' on 'ClipboardItem': 1 argument required, but only 0 present.");

	/* getType. */
	expect_line("gt-missing", "gtmiss REJ NotFoundError: Failed to execute 'getType' on 'ClipboardItem': The type was not found");
	expect_line("gt-case", "gtcase REJ NotFoundError: Failed to execute 'getType' on 'ClipboardItem': The type was not found");
	expect_line("gt-noarg", "gt0 REJ TypeError: Failed to execute 'getType' on 'ClipboardItem': 1 argument required, but only 0 present.");
	expect_line("gt-rejected", "gtrej REJ RangeError: no");
	expect_line("gt-string", "gt OK text/plain 1 x");
	expect_line("gt-blob", "gtweb OK c/d 1");
	expect_line("gt-number", "gtnum OK 5");
	expect_line("gt-object", "gto OK obj");

	/* write's arguments, then its permission. */
	expect_line("write-noarg", "w0 REJ TypeError: Failed to execute 'write' on 'Clipboard': 1 argument required, but only 0 present.");
	expect_line("write-null", "wnull REJ TypeError: Failed to execute 'write' on 'Clipboard': The provided value cannot be converted to a sequence.");
	expect_line("write-string", "wstr REJ TypeError: Failed to execute 'write' on 'Clipboard': The provided value cannot be converted to a sequence.");
	expect_line("write-blob", "wblob REJ TypeError: Failed to execute 'write' on 'Clipboard': The object must have a callable @@iterator property.");
	expect_line("write-element", "wbadel REJ TypeError: Failed to execute 'write' on 'Clipboard': Failed to convert value to 'ClipboardItem'.");
	expect_line("write-empty", "wempty OK undefined");
	expect_line("write-noact", "wnoact REJ NotAllowedError: Failed to execute 'write' on 'Clipboard': Write permission denied.");
	expect_line("writetext-noact", "wtnoact REJ NotAllowedError: Failed to execute 'writeText' on 'Clipboard': Write permission denied.");
	expect_line("read-refused", "read REJ NotAllowedError: Failed to execute 'read' on 'Clipboard': Read permission denied.");
	expect_line("readtext-refused", "readtext REJ NotAllowedError: Failed to execute 'readText' on 'Clipboard': Read permission denied.");
	expect_uint("noact-writes", mock.writes, 0U);
}

/* The steps of write, each with the person's activation. */
static void
test_write(
	struct browser_view *view)
{
	step(view, 0);
	expect_line("two", "two REJ NotAllowedError: Failed to execute 'write' on 'Clipboard': Support for multiple ClipboardItems is not implemented.");
	step(view, 0);
	expect_line("unsupported", "unsup REJ NotAllowedError: Failed to execute 'write' on 'Clipboard': Type application/z not supported on write.");
	expect_uint("unsupported-writes", mock.writes, 0U);
	step(view, 0);
	expect_line("params",
	            "params REJ NotAllowedError: Failed to execute 'write' on 'Clipboard': Type text/plain;charset=utf-8 not supported on write.");
	step(view, 0);
	expect_line("rejected", "rej REJ RangeError: no");
	step(view, 0);
	expect_line("mismatch",
	            "mism REJ NotAllowedError: Failed to execute 'write' on 'Clipboard': Type text/plain does not match the blob's type text/html");
	step(view, 0);
	expect_line("mismatch-case", "mismcase OK undefined");
	expect_written("mismatch-case-form", 0, "text/plain", "x", 1);
	step(view, 0);
	expect_line("png-string",
	            "pngstr REJ DataError: Failed to execute 'write' on 'Clipboard': Failed to read or decode ClipboardItemData for type image/png.");
	step(view, 0);
	expect_line("png-broken",
	            "pngbad REJ DataError: Failed to execute 'write' on 'Clipboard': Failed to read or decode ClipboardItemData for type image/png.");
	expect_uint("png-broken-writes", mock.writes, 0U);

	/* Every kind of form in one write, the richest first. */
	step(view, 0);
	expect_line("full", "full OK undefined");
	expect_uint("full-count", mock.written_count, 4U);
	expect_written("full-html", 0, "text/html", "<b>h</b>", 8);
	expect_written("full-png", 1, "image/png", png_bytes, sizeof(png_bytes));
	expect_written("full-web", 2, "application/x-keiland-web-data", "{\"web\":{\"web a/b\":\"cust\"}}", 26);
	expect_written("full-plain", 3, "text/plain", "pl", 2);

	/* A value that comes late is still written. */
	step(view, 0);
	expect_line("slow", "slow OK undefined");
	expect_written("slow-form", 0, "text/plain", "slow", 4);

	/* One character for each byte of a web format (U+00E9 is C3 A9, written as U+00C3 U+00A9). */
	step(view, 0);
	expect_line("latin", "latin OK undefined");
	expect_written("latin-form", 0, "application/x-keiland-web-data", "{\"web\":{\"web x/y\":\"\xc3\x83\xc2\xa9\"}}", 26);

	/* Each click runs the next step. */
	step(view, 0);
	expect_line("svg", "svg OK undefined");
	expect_written("svg-form", 0, "image/svg+xml", "<svg/>", 6);
	step(view, EACCES);
	expect_line("fail", "fail REJ NotAllowedError: Failed to execute 'write' on 'Clipboard': Write permission denied.");
	step(view, 0);
	expect_line("writetext", "wt OK undefined");
	expect_uint("writetext-count", mock.written_count, 1U);
	expect_written("writetext-form", 0, "text/plain", "wt", 2);
}

/* What a copy's setData writes, and the same pasted back. */
static void
test_copy_paste(
	struct browser_view *view)
{
	static const char all[] = "text/html image/png application/x-keiland-web-data text/plain";

	/* Ctrl+C: the listener's data. */
	reset_capture();
	press(view, "c", "KeyC", BROWSER_MOD_CTRL);
	expect_uint("copy-count", mock.written_count, 3U);
	expect_written("copy-html", 0, "text/html", "<p>raw</p>", 10);
	expect_written("copy-web", 1, "application/x-keiland-web-data", "{\"event\":{\"application/x-foo\":\"FOO\"}}", 37);
	expect_written("copy-plain", 2, "text/plain", "pt", 2);

	/* Ctrl+V: the same, as it was set. */
	offer_written();
	reset_capture();
	press(view, "v", "KeyV", BROWSER_MOD_CTRL);
	expect_str("paste-asked", mock.asked, all);
	expect_line("paste-types", "ptypes [\"text/plain\",\"text/html\",\"application/x-foo\"]");
	expect_line("paste-plain", "d text/plain pt");
	expect_line("paste-html", "d text/html <p>raw</p>");
	expect_line("paste-own", "d application/x-foo FOO");
	expect_line("paste-items", "pitems [[\"string\",\"text/plain\"],[\"string\",\"text/html\"],[\"string\",\"application/x-foo\"]]");
	expect_line("paste-files", "pfiles 0");

	/* Ctrl+Shift+V: the text alone. */
	reset_capture();
	press(view, "V", "KeyV", BROWSER_MOD_CTRL | BROWSER_MOD_SHIFT);
	expect_str("shift-asked", mock.asked, "text/plain");
	expect_line("shift-types", "ptypes [\"text/plain\"]");
}

/* A picture, web data as other programs could write it, and a form longer than the limit. */
static void
test_pasted_forms(
	struct browser_view *view)
{
	char *large;

	/* A picture is a file named image.png. */
	forms_clear(mock.offered, &mock.offered_count);
	form_add(mock.offered, &mock.offered_count, "image/png", png_bytes, sizeof(png_bytes));
	offer("text/plain", "cap");
	reset_capture();
	press(view, "v", "KeyV", BROWSER_MOD_CTRL);
	expect_line("png-types", "ptypes [\"text/plain\",\"Files\"]");
	expect_line("png-items", "pitems [[\"string\",\"text/plain\"],[\"file\",\"image/png\"]]");
	expect_line("png-file", "pfiles 1 image/png image.png 69");

	/* Web data that is not JSON is passed over. */
	forms_clear(mock.offered, &mock.offered_count);
	offer("application/x-keiland-web-data", "{bad");
	offer("text/plain", "x");
	reset_capture();
	press(view, "v", "KeyV", BROWSER_MOD_CTRL);
	expect_line("broken-types", "ptypes [\"text/plain\"]");

	/* A value that is no string is passed over, a type is lower case, and the plain text stays its own. */
	forms_clear(mock.offered, &mock.offered_count);
	offer("application/x-keiland-web-data", "{\"event\":{\"a/b\":1,\"C/D\":\"ok\",\"text/plain\":\"no\"}}");
	offer("text/plain", "x");
	reset_capture();
	press(view, "v", "KeyV", BROWSER_MOD_CTRL);
	expect_line("odd-types", "ptypes [\"text/plain\",\"c/d\"]");
	expect_line("odd-own", "d c/d ok");
	expect_line("odd-plain", "d text/plain x");

	/* A form longer than the limit makes the whole answer EFBIG: the paste has nothing, not even the plain text. */
	large = malloc(TOO_LONG);
	if (large == NULL) {
		failures++;
		printf("FAIL large: no memory\n");
		return;
	}

	/* Every byte of it is a letter. */
	memset(large, 'x', TOO_LONG);
	forms_clear(mock.offered, &mock.offered_count);
	form_add(mock.offered, &mock.offered_count, "text/html", large, TOO_LONG);
	offer("text/plain", "p");
	free(large);
	reset_capture();
	press(view, "v", "KeyV", BROWSER_MOD_CTRL);
	expect_uint("large-read", mock.reads, 1U);
	expect_line("large-no-types", "ptypes []");
	expect_no("large-no-data", "d text/");

	/* The next paste is as before. */
	forms_clear(mock.offered, &mock.offered_count);
	offer("text/plain", "after");
	reset_capture();
	press(view, "v", "KeyV", BROWSER_MOD_CTRL);
	expect_line("after-large", "d text/plain after");
}

/* A page where only a form's control takes a paste asks for the text alone. */
static void
test_field(
	struct browser_view *view,
	const char *dir)
{
	int error;

	/* The page with the field. */
	error = load_page(view, dir, "field.html", field_page_html);
	expect_uint("field-load", (size_t)error, 0U);
	click(view, 50.0, 50.0);
	forms_clear(mock.offered, &mock.offered_count);
	offer("text/html", "<b>no</b>");
	offer("text/plain", "field");
	reset_capture();
	press(view, "v", "KeyV", BROWSER_MOD_CTRL);
	press(view, "F5", "F5", 0U);
	expect_str("field-asked", mock.asked, "text/plain");
	expect_line("field-value", "ta field");
}

/* Copies with a form longer than the limit, and writes of a frame's Blobs. */
static void
test_edges(
	struct browser_view *view,
	const char *dir)
{
	int error;

	/* The page with the frame. */
	reset_capture();
	error = load_page(view, dir, "edge.html", edge_page_html);
	expect_uint("edge-load", (size_t)error, 0U);

	/* A copy whose text is too long writes nothing of it, and says so. */
	step(view, 0);
	expect_line("copy-long-text", "bigtext false");
	expect_uint("copy-long-text-writes", mock.writes, 0U);

	/* One whose HTML, or whose own type, is too long writes the others. */
	step(view, 0);
	expect_line("copy-long-html", "bightml true");
	expect_uint("copy-long-html-count", mock.written_count, 1U);
	expect_written("copy-long-html-plain", 0, "text/plain", "small", 5);
	step(view, 0);
	expect_line("copy-long-own", "bigown true");
	expect_uint("copy-long-own-count", mock.written_count, 2U);
	expect_written("copy-long-own-html", 0, "text/html", "h", 1);
	expect_written("copy-long-own-plain", 1, "text/plain", "small", 5);

	/* A frame's Blobs are written with their bytes. */
	step(view, 0);
	expect_line("frame-blob-other", "foreign false");
	expect_line("frame-blob", "frblob OK undefined");
	expect_uint("frame-blob-count", mock.written_count, 4U);
	expect_written("frame-blob-html", 0, "text/html", "<b>x</b>", 8);
	expect_written("frame-blob-png", 1, "image/png", png_bytes, sizeof(png_bytes));
	expect_written("frame-blob-web", 2, "application/x-keiland-web-data", "{\"web\":{\"web a/b\":\"w\"}}", 23);
	expect_written("frame-blob-plain", 3, "text/plain", "str", 3);

	/* Their type is looked at, and getType gives them. */
	step(view, 0);
	expect_line("frame-blob-mismatch",
	            "frmism REJ NotAllowedError: Failed to execute 'write' on 'Clipboard': Type text/plain does not match the blob's type text/html");
	expect_uint("frame-blob-mismatch-writes", mock.writes, 0U);
	step(view, 0);
	expect_line("frame-blob-get", "frget OK 3");

	/* Another object is its string still. */
	step(view, 0);
	expect_line("object-value", "plainobj OK undefined");
	expect_written("object-value-plain", 0, "text/plain", "[object Object]", 15);
}

/* A document in a secure context has ClipboardItem, and one that is not has none. */
static void
test_context(
	struct browser_view *view,
	const char *dir)
{
	struct sockaddr_in address;
	pthread_t thread;
	socklen_t size;
	char url[64];
	int listener;
	int error;

	/* A file is in one. */
	reset_capture();
	error = load_page(view, dir, "context.html", context_page_html);
	expect_uint("context-file-load", (size_t)error, 0U);
	expect_line("context-file", "context true,function,true,object");

	/* A server of this machine. */
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	size = sizeof(address);
	listener = socket(AF_INET, SOCK_STREAM, 0);
	error = listener < 0 || bind(listener, (struct sockaddr *)&address, size) != 0 || listen(listener, 8) != 0 ||
	        getsockname(listener, (struct sockaddr *)&address, &size) != 0 ||
	        pthread_create(&thread, NULL, serve_context_page, &listener) != 0;
	expect_uint("context-server", (size_t)error, 0U);
	if (error != 0)
		return;

	/* 0.0.0.0 reaches this machine, and is not one of the names that are taken for it. */
	reset_capture();
	snprintf(url, sizeof(url), "http://0.0.0.0:%u/", (unsigned)ntohs(address.sin_port));
	error = browser_view_load(view, url);
	expect_uint("context-http-load", (size_t)error, 0U);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	expect_line("context-http", "context false,undefined,false,undefined");

	/* The server ends with its socket. */
	(void)shutdown(listener, SHUT_RDWR);
	(void)pthread_join(thread, NULL);
	close(listener);
}

/* Answers every connection with the page that says what a document has, until the socket is shut down. */
static void *
serve_context_page(
	void *argument)
{
	char request[4096];
	char head[128];
	size_t length;
	int listener;
	int peer;

	/* One connection at a time. */
	listener = *(int *)argument;
	length = strlen(context_page_html);
	for (;;) {
		peer = accept(listener, NULL, NULL);
		if (peer < 0)
			break;

		/* The request is not looked at. */
		if (read(peer, request, sizeof(request)) > 0) {
			snprintf(head, sizeof(head), "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
			         length);
			(void)send(peer, head, strlen(head), MSG_NOSIGNAL);
			(void)send(peer, context_page_html, length, MSG_NOSIGNAL);
		}

		/* The connection is over. */
		close(peer);
	}

	/* Nothing to give back. */
	return NULL;
}

/* A view of its own threads gives every form, both ways. */
static void
test_threads(
	const char *dir,
	void *stack_base)
{
	struct browser_view *view;
	int error;

	/* The view. */
	error = create_view(1, stack_base, &view);
	if (error != 0) {
		failures++;
		printf("FAIL create_view threads (%d)\n", error);
		return;
	}

	/* The load. */
	reset_capture();
	error = load_page(view, dir, "thread.html", thread_page_html);
	expect_uint("thread-load", (size_t)error, 0U);
	pump(view, "no line: only the load");

	/* The write. */
	reset_capture();
	(void)browser_view_pointer_move(view, 100.0F, 40.0F, 0U);
	(void)browser_view_pointer_button(view, 100.0F, 40.0F, 0, 1, 0U);
	(void)browser_view_pointer_button(view, 100.0F, 40.0F, 0, 0, 0U);
	pump(view, "tw OK");
	expect_line("thread-write", "tw OK undefined");
	expect_uint("thread-write-count", mock.written_count, 2U);
	expect_written("thread-write-html", 0, "text/html", "<i>t</i>", 8);
	expect_written("thread-write-plain", 1, "text/plain", "tp", 2);

	/* The paste of both. */
	offer_written();
	reset_capture();
	(void)browser_view_key(view, "v", "KeyV", NULL, 1, 0, BROWSER_MOD_CTRL);
	(void)browser_view_key(view, "v", "KeyV", NULL, 0, 0, BROWSER_MOD_CTRL);
	pump(view, "pfiles");
	expect_line("thread-paste-types", "ptypes [\"text/plain\",\"text/html\"]");
	expect_line("thread-paste-plain", "d text/plain tp");
	expect_line("thread-paste-html", "d text/html <i>t</i>");

	/* The view goes. */
	browser_view_destroy(view);
}
