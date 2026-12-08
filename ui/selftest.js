// Delta PDF self-test. Loaded by app.js ONLY when the host was started with --selftest (a build for the owner never
// runs it). It drives the real interface through the DOM and through real mouse input (host DevTools bridge):
// command-line open -> thumbnails -> move -> delete -> erase an area -> save through the host (no dialog; the host
// writes to the path given with --save-to). A node script (tests/verify-output.cjs) then checks the saved file.
const host = window.chrome.webview;
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const waiters = new Map();
let nextId = 1;
host.addEventListener('message', (event) => {
  const m = event.data || {};
  if (m.type === 'reply' && waiters.has(m.id)) { waiters.get(m.id)(m); waiters.delete(m.id); }
});
function call(cmd, args = {}) {
  const id = nextId++;
  return new Promise((resolve) => { waiters.set(id, resolve); host.postMessage({ cmd, id, ...args }); });
}
async function cdp(method, params) {
  const reply = await call('testCdp', { method, params });
  if (!reply.ok) throw new Error(`${method}: ${reply.error}`);
  return reply;
}
async function waitFor(what, test, timeout = 15000) {
  const start = performance.now();
  for (;;) {
    const value = await test();
    if (value) return value;
    if (performance.now() - start > timeout) throw new Error(`timeout waiting for ${what}`);
    await sleep(60);
  }
}
const $ = (id) => document.getElementById(id);
const cards = () => [...document.querySelectorAll('.page-card')];
const origins = () => cards().map((c) => c.querySelector('.page-origin').textContent);

async function pixels(dataUrl) {
  const image = new Image();
  image.src = dataUrl;
  await image.decode();
  const canvas = document.createElement('canvas');
  canvas.width = image.naturalWidth; canvas.height = image.naturalHeight;
  const ctx = canvas.getContext('2d', { willReadFrequently: true });
  ctx.drawImage(image, 0, 0);
  return { ctx, width: canvas.width, height: canvas.height };
}
function darkFraction(ctx, x, y, w, h) {
  const data = ctx.getImageData(Math.floor(x), Math.floor(y), Math.max(1, Math.floor(w)), Math.max(1, Math.floor(h))).data;
  let dark = 0;
  for (let i = 0; i < data.length; i += 4) if (data[i] * 0.3 + data[i + 1] * 0.59 + data[i + 2] * 0.11 < 110) dark++;
  return dark / (data.length / 4);
}
async function hashOf(dataUrl) {
  const bytes = new TextEncoder().encode(dataUrl);
  const digest = await crypto.subtle.digest('SHA-1', bytes);
  return [...new Uint8Array(digest)].slice(0, 6).map((b) => b.toString(16).padStart(2, '0')).join('');
}
const thumbSource = (card) => card.querySelector('img')?.src || '';
async function thumbnails() {
  // Cards only render once they are visible: bring each one into view in turn, then wait for its picture.
  const out = [];
  for (const card of cards()) {
    card.scrollIntoView({ block: 'center' });
    await waitFor('thumbnail', () => thumbSource(card).startsWith('data:image/jpeg') || card.querySelector('.thumb-error'), 20000);
    out.push(card.querySelector('.thumb-error') ? '' : thumbSource(card));
  }
  return out;
}

async function workerProbe() {
  // Does a dedicated worker's fetch reach the virtual host? (pdf.js fetches cmaps, fonts and wasm from its worker.)
  const files = [
    ['/index.html', 'text/html'], ['/app.js', 'text/javascript'], ['/style.css', 'text/css'],
    ['/lib/pdf.worker.min.mjs', 'text/javascript'], ['/lib/pdf.min.mjs', 'text/javascript'],
    ['/lib/cmaps/78-EUC-H.bcmap', 'any'], ['/lib/standard_fonts/FoxitSerif.pfb', 'any'], ['/lib/standard_fonts/LiberationSans-Bold.ttf', 'any'],
    ['/lib/wasm/openjpeg.wasm', 'application/wasm'], ['/icons/32.png', 'image/png'], ['/lib/LICENSE-pdfjs.txt', 'text/plain'],
  ];
  const source = `self.onmessage = async (e) => { const out = []; for (const [path] of e.data.files) {
    try { const r = await fetch(e.data.origin + path); const b = await r.arrayBuffer(); out.push({ path, status: r.status, type: r.headers.get('content-type'), bytes: b.byteLength }); }
    catch (err) { out.push({ path, error: String(err) }); } } self.postMessage(out); };`;
  const worker = new Worker(URL.createObjectURL(new Blob([source], { type: 'text/javascript' })));
  const result = await new Promise((resolve, reject) => {
    worker.onmessage = (e) => resolve(e.data);
    worker.onerror = (e) => reject(new Error(`probe worker error: ${e.message}`));
    worker.postMessage({ origin: location.origin, files });
  });
  worker.terminate();
  return files.map(([path, type]) => {
    const found = result.find((r) => r.path === path) || {};
    const ok = found.status === 200 && found.bytes > 0 && (type === 'any' || (found.type || '').toLowerCase().startsWith(type));   // binary data files are read as bytes; their type is only reported
    return { path, expected: type, status: found.status, type: found.type, bytes: found.bytes, error: found.error, ok };
  });
}

async function drag(canvas, from, to) {
  const rect = canvas.getBoundingClientRect();
  const at = (f) => ({ x: Math.round(rect.left + rect.width * f[0]), y: Math.round(rect.top + rect.height * f[1]) });
  const a = at(from), b = at(to);
  await cdp('Input.dispatchMouseEvent', { type: 'mouseMoved', x: a.x, y: a.y });
  await cdp('Input.dispatchMouseEvent', { type: 'mousePressed', x: a.x, y: a.y, button: 'left', buttons: 1, clickCount: 1 });
  for (let i = 1; i <= 4; i++) await cdp('Input.dispatchMouseEvent', { type: 'mouseMoved', x: Math.round(a.x + (b.x - a.x) * i / 4), y: Math.round(a.y + (b.y - a.y) * i / 4), buttons: 1 });
  await cdp('Input.dispatchMouseEvent', { type: 'mouseReleased', x: b.x, y: b.y, button: 'left', buttons: 0, clickCount: 1 });
}

export async function run(info) {
  const started = performance.now();
  const result = { checks: [], notes: {} };
  const check = (name, ok, detail) => { result.checks.push({ name, ok: !!ok, detail: detail === undefined ? undefined : String(detail) }); };
  const notices = [];
  new MutationObserver(() => { if (!$('notice').hidden) notices.push($('notice').textContent); }).observe($('notice'), { childList: true, characterData: true, subtree: true, attributes: true });
  try {
    // --- interface wording in desktop mode
    check('export button says Save PDF', $('download').textContent.trim() === 'Save PDF', $('download').textContent.trim());
    check('help text says save, not download', /then save\./.test(document.querySelector('.side-help p').textContent) && !/download/i.test(document.querySelector('.side-help p').textContent), document.querySelector('.side-help p').textContent);

    // --- worker fetch through the virtual host
    const probe = await workerProbe();
    result.notes.workerFetch = probe;
    check('dedicated worker can fetch cmaps, fonts, wasm and modules, with correct MIME types', probe.every((p) => p.ok), JSON.stringify(probe.filter((p) => !p.ok)));

    // --- files from the command line (A.pdf: A1-A3, B.pdf: B1-B2, notes.txt is not a PDF)
    await waitFor('5 pages from the command line', () => cards().length === 5, 20000);
    check('five pages arrived from the command line in order', origins().join('|') === 'A.pdf · p. 1|A.pdf · p. 2|A.pdf · p. 3|B.pdf · p. 1|B.pdf · p. 2', origins().join('|'));
    check('non-PDF argument produced a clear message', /notes\.txt was skipped: it is not a PDF file/.test($('notice').textContent), $('notice').textContent);
    check('source list shows both documents', document.querySelectorAll('.source-item').length === 2);

    // --- thumbnails really render (worker + cmaps/fonts load)
    const thumbs = await thumbnails();
    const stats = [];
    for (const [i, url] of thumbs.entries()) {
      if (!url) { stats.push({ page: i + 1, error: 'preview unavailable' }); continue; }
      const { ctx, width, height } = await pixels(url);
      stats.push({ page: i + 1, width, height, dark: +darkFraction(ctx, 0, 0, width, height).toFixed(4), hash: await hashOf(url) });
    }
    result.notes.thumbnails = stats;
    check('all thumbnails rendered with visible content', stats.every((s) => !s.error && s.dark > 0.003), JSON.stringify(stats));
    check('thumbnails differ page to page', new Set(stats.map((s) => s.hash)).size >= 4, stats.map((s) => s.hash).join(','));
    check('B1 has its own (smaller) page size', stats[3].width / stats[3].height > 1.3 && stats[0].width / stats[0].height < 0.9, `${stats[3].width}x${stats[3].height} / ${stats[0].width}x${stats[0].height}`);
    const before = await pixels(thumbs[3]);
    result.notes.b1DarkBeforeErase = +darkFraction(before.ctx, before.width * 0.3, before.height * 0.1, before.width * 0.4, before.height * 0.15).toFixed(3);

    // --- move page 1 later
    cards()[0].querySelector('.move-later').click();
    await waitFor('page moved', () => origins()[0] === 'A.pdf · p. 2');
    check('move: A1 and A2 swapped', origins().join('|') === 'A.pdf · p. 2|A.pdf · p. 1|A.pdf · p. 3|B.pdf · p. 1|B.pdf · p. 2', origins().join('|'));

    // --- delete page 3 (A3)
    cards()[2].querySelector('.delete-page').click();
    await waitFor('page deleted', () => cards().length === 4);
    check('delete: A3 gone', origins().join('|') === 'A.pdf · p. 2|A.pdf · p. 1|B.pdf · p. 1|B.pdf · p. 2', origins().join('|'));
    check('page count label', $('page-count').textContent === '4 pages', $('page-count').textContent);

    // --- erase an image area on B1 with a real mouse drag
    cards()[2].querySelector('.edit-page').click();
    await waitFor('editor open', () => $('editor').open && $('edit-canvas').width > 0);
    const canvas = $('edit-canvas');
    canvas.scrollIntoView({ block: 'start' });
    await sleep(150);
    await drag(canvas, [0.12, 0.03], [0.88, 0.40]);
    await waitFor('area marked', () => /1 area marked/.test($('erase-count').textContent), 5000);
    check('erase: area marked by mouse drag', /1 area marked/.test($('erase-count').textContent), $('erase-count').textContent);
    check('erase: Apply edits enabled', !$('apply-erase').disabled);
    $('apply-erase').click();
    await waitFor('edit applied', () => !$('editor').open && /Page edits applied/.test($('notice').textContent));
    check('erase: card marked Edited', !!cards()[2].querySelector('.edited-tag'));
    check('erase: notice says Save (desktop wording)', /Save the PDF to keep your changes/.test($('notice').textContent), $('notice').textContent);
    const card = cards()[2];
    card.scrollIntoView({ block: 'center' });
    await waitFor('edited thumbnail', () => thumbSource(card).startsWith('data:image/jpeg') && thumbSource(card) !== thumbs[3]);
    const after = await pixels(thumbSource(card));
    const darkAfter = +darkFraction(after.ctx, after.width * 0.3, after.height * 0.1, after.width * 0.4, after.height * 0.15).toFixed(3);
    result.notes.b1DarkAfterErase = darkAfter;
    check('erase: the marked image area is white in the thumbnail', result.notes.b1DarkBeforeErase > 0.8 && darkAfter < 0.01, `before ${result.notes.b1DarkBeforeErase}, after ${darkAfter}`);

    // --- save through the host
    const noticesBefore = notices.length;
    $('download').click();
    await waitFor('save answer', () => /^Saved to /.test($('notice').textContent) || /Save cancelled|Could not save/.test($('notice').textContent), 25000);
    const expectedName = info.saveTo.split(/[\\/]/).pop();
    check('save: status line reports the host answer', $('notice').textContent === `Saved to ${expectedName}. Your original files are unchanged.`, $('notice').textContent);
    const claims = notices.slice(noticesBefore, -1).filter((t) => /saved|downloaded/i.test(t) && !/^Page edits applied/.test(t));
    check('save: no success claimed before the host confirmed', claims.length === 0, claims.join(' / '));
    check('save: no error styling', !$('notice').classList.contains('error'));
    check('save: workspace stays usable afterwards', !$('download').disabled && $('busy-overlay').hidden);
  } catch (error) {
    check('self-test ran to the end', false, error && error.stack ? error.stack : error);
  }
  result.passed = result.checks.length > 0 && result.checks.every((c) => c.ok);
  result.seconds = +((performance.now() - started) / 1000).toFixed(1);
  const done = await call('selftestDone', { result });
  if (!done.ok) console.warn('selftestDone refused:', done.error);
}
