import * as pdfjs from './lib/pdf.min.mjs';
pdfjs.GlobalWorkerOptions.workerSrc = new URL('./lib/pdf.worker.min.mjs', import.meta.url).href;
const { PDFDocument, PDFName, PDFArray } = window.PDFLib;
const $ = (id) => document.getElementById(id);
const sources = new Map();
let pages = [], selected = new Set(), undoStack = [], redoStack = [], busy = false;
let sourceCounter = 0, pageCounter = 0, generation = 0;
const thumbnailCache = new Map();
let observer, dragId = null;
let editPageId = null, editAreas = [], editBase = null, dragStart = null;
const canvas = $('edit-canvas');
const context = canvas.getContext('2d');
// Desktop mode: running inside the Delta PDF window (WebView2). The host saves files and can hand over command-line PDFs.
const host = window.chrome?.webview;
const desktop = !!host;
const SAVE = desktop ? 'Save' : 'Download';
const pdfOptions = {
  cMapUrl: new URL('./lib/cmaps/', import.meta.url).href,
  cMapPacked: true,
  standardFontDataUrl: new URL('./lib/standard_fonts/', import.meta.url).href,
  wasmUrl: new URL('./lib/wasm/', import.meta.url).href,
  isEvalSupported: false,
};

function announce(message, error = false) {
  $('notice').textContent = message;
  $('notice').classList.toggle('error', error);
  $('notice').hidden = !message;
}
function setBusy(value, message = '') {
  busy = value;
  $('busy-overlay').hidden = !value;
  $('busy-text').textContent = message;
  controls();
}
function controls() {
  $('download').disabled = busy || !pages.length;
  $('add-files').disabled = busy;
  $('choose-files').disabled = busy;
  $('undo').disabled = busy || !undoStack.length;
  $('redo').disabled = busy || !redoStack.length;
  $('clear').disabled = busy || !sources.size;
  $('delete-selected').disabled = busy || !selected.size;
  $('page-count').textContent = `${pages.length} ${pages.length === 1 ? 'page' : 'pages'}`;
  $('source-count').textContent = sources.size;
}
const snapshot = () => pages.map((p) => ({ ...p, edits: p.edits.map((a) => ({ ...a })) }));
function commit() { undoStack.push(snapshot()); if (undoStack.length > 40) undoStack.shift(); redoStack = []; }
function restore(stack, other) {
  if (!stack.length || busy) return;
  other.push(snapshot()); pages = stack.pop(); selected.clear(); render(); announce('Changes updated.');
}
function bytesLabel(n) { return n < 1048576 ? `${Math.round(n / 1024)} KB` : `${(n / 1048576).toFixed(1)} MB`; }
function sourceList() {
  const el = $('sources'); el.replaceChildren();
  if (!sources.size) {
    const p = document.createElement('p'); p.className = 'quiet source-placeholder'; p.textContent = 'Your PDFs will appear here.'; el.append(p);
  }
  for (const source of sources.values()) {
    const item = document.createElement('div'); item.className = 'source-item';
    const icon = document.createElement('div'); icon.className = 'source-symbol'; icon.textContent = 'PDF';
    const text = document.createElement('div'); text.className = 'source-text';
    const name = document.createElement('strong'); name.textContent = source.name; name.title = source.name;
    const meta = document.createElement('span');
    const kept = pages.filter((p) => p.sourceId === source.id).length;
    meta.textContent = `${kept} of ${source.count} pages · ${bytesLabel(source.bytes.length)}`;
    text.append(name, meta); item.append(icon, text); el.append(item);
  }
}
function svgButton(label, cls, drawing, onClick, disabled = false) {
  const b = document.createElement('button'); b.type = 'button'; b.className = cls; b.title = label; b.setAttribute('aria-label', label); b.disabled = disabled;
  b.innerHTML = `<svg viewBox="0 0 24 24" aria-hidden="true">${drawing}</svg>`;
  b.addEventListener('click', onClick); return b;
}
function render(focusPageId = null, focusClass = '') {
  observer?.disconnect();
  selected = new Set([...selected].filter((id) => pages.some((p) => p.id === id)));
  $('dropzone').hidden = !!pages.length;
  $('page-grid').hidden = !pages.length;
  $('workspace-description').textContent = pages.length ? 'Drag pages into order. Use Edit page to erase an image area.' : 'Delete, reorder, or remove an image from a page.';
  sourceList(); controls();
  const grid = $('page-grid'); grid.replaceChildren();
  observer = new IntersectionObserver((entries) => {
    for (const entry of entries) if (entry.isIntersecting) {
      observer.unobserve(entry.target);
      const page = pages.find((p) => p.id === entry.target.dataset.id);
      if (page) queueThumbnail(page, entry.target);
    }
  }, { rootMargin: '300px' });
  pages.forEach((page, index) => {
    const source = sources.get(page.sourceId);
    const card = document.createElement('article'); card.className = 'page-card'; card.dataset.id = page.id;
    const preview = document.createElement('div'); preview.className = 'page-preview'; preview.draggable = true;
    preview.classList.toggle('selected', selected.has(page.id));
    const check = document.createElement('input'); check.type = 'checkbox'; check.className = 'page-check'; check.checked = selected.has(page.id); check.setAttribute('aria-label', `Select page ${index + 1}`);
    check.addEventListener('change', () => { check.checked ? selected.add(page.id) : selected.delete(page.id); preview.classList.toggle('selected', check.checked); controls(); });
    check.addEventListener('pointerdown', (e) => e.stopPropagation());
    const img = document.createElement('img'); img.alt = `Preview of page ${index + 1}`; img.draggable = false;
    preview.append(check, img);
    const label = document.createElement('div'); label.className = 'page-label';
    const title = document.createElement('strong'); title.textContent = `Page ${index + 1}`; label.append(title);
    if (page.edits.length) { const tag = document.createElement('span'); tag.className = 'edited-tag'; tag.textContent = 'Edited'; label.append(tag); }
    const origin = document.createElement('p'); origin.className = 'page-origin'; origin.textContent = `${source.name} · p. ${page.index + 1}`; origin.title = origin.textContent;
    const actions = document.createElement('div'); actions.className = 'page-actions';
    actions.append(svgButton(`Move page ${index + 1} earlier`, 'move-earlier', '<path d="m14 6-6 6 6 6"/>', () => movePage(page.id, -1), index === 0));
    actions.append(svgButton(`Move page ${index + 1} later`, 'move-later', '<path d="m10 6 6 6-6 6"/>', () => movePage(page.id, 1), index === pages.length - 1));
    const edit = document.createElement('button'); edit.type = 'button'; edit.className = 'edit-page'; edit.textContent = 'Edit page'; edit.setAttribute('aria-label', `Edit page ${index + 1} and erase image areas`); edit.addEventListener('click', () => openEditor(page.id)); actions.append(edit);
    actions.append(svgButton(`Delete page ${index + 1}`, 'delete-page', '<path d="M4 7h16M9 7V4h6v3M6 7l1 13h10l1-13M10 11v5M14 11v5"/>', () => deletePages([page.id])));
    preview.addEventListener('dragstart', (e) => { dragId = page.id; card.classList.add('dragging'); e.dataTransfer.effectAllowed = 'move'; e.dataTransfer.setData('text/plain', page.id); });
    preview.addEventListener('dragend', () => { dragId = null; document.querySelectorAll('.dragging,.drop-target').forEach((el) => el.classList.remove('dragging', 'drop-target')); });
    card.addEventListener('dragover', (e) => { if (dragId && dragId !== page.id) { e.preventDefault(); e.dataTransfer.dropEffect = 'move'; card.classList.add('drop-target'); } });
    card.addEventListener('dragleave', (e) => { if (!card.contains(e.relatedTarget)) card.classList.remove('drop-target'); });
    card.addEventListener('drop', (e) => {
      if (!dragId || dragId === page.id) return;
      e.preventDefault(); e.stopPropagation();
      const from = pages.findIndex((p) => p.id === dragId), to = pages.findIndex((p) => p.id === page.id);
      commit(); const [moved] = pages.splice(from, 1); pages.splice(to, 0, moved); dragId = null; render(); announce(`Page moved to position ${to + 1}.`);
    });
    card.append(preview, label, origin, actions); grid.append(card); observer.observe(card);
  });
  if (focusPageId) requestAnimationFrame(() => grid.querySelector(`[data-id="${focusPageId}"] .${focusClass}`)?.focus());
}
function movePage(id, amount) {
  const index = pages.findIndex((p) => p.id === id), next = index + amount;
  if (busy || index < 0 || next < 0 || next >= pages.length) return;
  commit(); [pages[index], pages[next]] = [pages[next], pages[index]]; render(id, amount < 0 ? 'move-earlier' : 'move-later'); announce(`Page moved to position ${next + 1}.`);
}
function deletePages(ids) {
  if (busy || !ids.length) return;
  commit(); const toDelete = new Set(ids); pages = pages.filter((p) => !toDelete.has(p.id)); selected.clear(); render(); announce(`${ids.length === 1 ? 'Page deleted' : `${ids.length} pages deleted`}. Use Undo to restore.`);
}
async function addFiles(files, skipped = []) {
  if (busy || !files.length) return;
  setBusy(true, 'Opening PDFs…');
  const added = [], errors = [];
  for (const file of files) {
    let loading;
    try {
      $('busy-text').textContent = `Opening ${file.name}…`;
      if (file.size > 100 * 1024 * 1024) throw new Error('This file is over 100 MB. Use a smaller PDF.');
      const retainedBytes = [...sources.values()].reduce((total, source) => total + source.bytes.length, 0);
      if (retainedBytes + file.size > 150 * 1024 * 1024) throw new Error(`This workspace has reached its 150 MB document limit. ${SAVE} your work and start over to open more files.`);
      const bytes = new Uint8Array(await file.arrayBuffer());
      if (!new TextDecoder('latin1').decode(bytes.subarray(0, 1024)).includes('%PDF-')) throw new Error('Choose a valid PDF file.');
      const pdf = await PDFDocument.load(bytes, { updateMetadata: false });
      const form = pdf.catalog.lookup(PDFName.of('AcroForm'));
      if (form) {
        const fields = form.lookupMaybe(PDFName.of('Fields'), PDFArray);
        if (form.has(PDFName.of('XFA')) || (fields && fields.size())) throw new Error('This PDF has interactive form fields. Save a flattened copy before editing it here.');
      }
      loading = pdfjs.getDocument({ ...pdfOptions, data: bytes.slice() });
      loading.onPassword = () => loading.destroy();
      const previewDoc = await loading.promise;
      const id = `source-${++sourceCounter}`;
      sources.set(id, { id, name: file.name, bytes, pdf, previewDoc, loading, count: pdf.getPageCount() });
      for (let index = 0; index < pdf.getPageCount(); index++) added.push({ id: `page-${++pageCounter}`, sourceId: id, index, edits: [] });
      if (sources.size === 1 && !pages.length) $('filename').value = file.name.replace(/\.pdf$/i, '') + '-edited';
    } catch (err) {
      if (loading) await loading.destroy().catch(() => {});
      const encrypted = /encrypt|password/i.test(String(err));
      errors.push(`${file.name}: ${encrypted ? 'Password-protected PDFs are not supported. Save an unlocked copy first.' : (err.message || 'This PDF could not be opened.')}`);
    }
  }
  if (added.length) { commit(); pages.push(...added); selected.clear(); }
  setBusy(false); render();
  const summary = errors.length ? errors.join(' ') : `${added.length} ${added.length === 1 ? 'page' : 'pages'} added. Add another PDF to merge documents.`;
  announce([summary, ...skipped].join(' '), !!errors.length || !!skipped.length);
  $('file-input').value = '';
}

let thumbQueue = [], thumbActive = false;
function queueThumbnail(page, card) { thumbQueue.push({ page, card, generation }); runThumbnails(); }
function paintEdits(ctx, areas, width, height) {
  ctx.fillStyle = '#ffffff';
  for (const a of areas) {
    const x0 = Math.floor(a.x * width), y0 = Math.floor(a.y * height);
    const x1 = Math.ceil((a.x + a.w) * width), y1 = Math.ceil((a.y + a.h) * height);
    ctx.fillRect(x0, y0, x1 - x0, y1 - y0);
  }
}
async function rasterPage(page, maxWidth, maxPixels = 16000000) {
  const source = sources.get(page.sourceId);
  if (!source) throw new Error('The document is no longer open.');
  const original = await source.previewDoc.getPage(page.index + 1);
  const natural = original.getViewport({ scale: 1 });
  const scale = Math.min(maxWidth / natural.width, Math.sqrt(maxPixels / (natural.width * natural.height)));
  const viewport = original.getViewport({ scale });
  const c = document.createElement('canvas'); c.width = Math.ceil(viewport.width); c.height = Math.ceil(viewport.height);
  await original.render({ canvasContext: c.getContext('2d'), viewport, canvas: c }).promise;
  paintEdits(c.getContext('2d'), page.edits, c.width, c.height);
  return { canvas: c, width: natural.width, height: natural.height };
}
async function runThumbnails() {
  if (thumbActive) return; thumbActive = true;
  while (thumbQueue.length) {
    const job = thumbQueue.shift();
    if (job.generation !== generation || !job.card.isConnected) continue;
    const key = `${job.page.id}:${JSON.stringify(job.page.edits)}`;
    try {
      if (!thumbnailCache.has(key)) {
        const { canvas: c } = await rasterPage(job.page, 420, 1000000);
        thumbnailCache.set(key, c.toDataURL('image/jpeg', .85)); c.width = c.height = 0;
        if (thumbnailCache.size > 64) thumbnailCache.delete(thumbnailCache.keys().next().value);
      }
      if (job.card.isConnected && job.generation === generation) job.card.querySelector('img').src = thumbnailCache.get(key);
    } catch (e) {
      if (job.card.isConnected) { const msg = document.createElement('span'); msg.className = 'thumb-error'; msg.textContent = 'Preview unavailable. The original page will still be included.'; job.card.querySelector('img').replaceWith(msg); }
    }
  }
  thumbActive = false;
}
async function openEditor(id) {
  if (busy) return;
  const page = pages.find((p) => p.id === id); if (!page) return;
  setBusy(true, 'Preparing page editor…');
  try {
    const { canvas: c } = await rasterPage({ ...page, edits: [] }, 1000, 3000000);
    editPageId = id; editAreas = page.edits.map((a) => ({ ...a })); editBase = c;
    canvas.width = c.width; canvas.height = c.height;
    $('editor-source').textContent = `${sources.get(page.sourceId).name} · original page ${page.index + 1}`;
    paintEditor(); $('editor').showModal();
  } catch (err) { announce(`Unable to edit this page. ${err.message}`, true); }
  finally { setBusy(false); }
}
function paintEditor() {
  if (!editBase) return;
  context.drawImage(editBase, 0, 0); paintEdits(context, editAreas, canvas.width, canvas.height);
  context.strokeStyle = '#2f7bff'; context.lineWidth = 2;
  context.setLineDash([6, 4]);
  for (const a of editAreas) context.strokeRect(a.x * canvas.width, a.y * canvas.height, a.w * canvas.width, a.h * canvas.height);
  context.setLineDash([]);
  $('erase-count').textContent = editAreas.length ? `${editAreas.length} ${editAreas.length === 1 ? 'area' : 'areas'} marked` : 'No areas marked';
  const original = pages.find((p) => p.id === editPageId)?.edits ?? [];
  $('apply-erase').disabled = JSON.stringify(original) === JSON.stringify(editAreas);
  $('reset-areas').disabled = !editAreas.length;
}
function pointerPosition(e) {
  const rect = canvas.getBoundingClientRect();
  return { x: Math.max(0, Math.min(1, (e.clientX - rect.left) / rect.width)), y: Math.max(0, Math.min(1, (e.clientY - rect.top) / rect.height)) };
}
function currentArea(pos) { return { x: Math.min(dragStart.x, pos.x), y: Math.min(dragStart.y, pos.y), w: Math.abs(dragStart.x - pos.x), h: Math.abs(dragStart.y - pos.y) }; }
canvas.addEventListener('pointerdown', (e) => {
  if (e.button !== 0) return; e.preventDefault(); dragStart = pointerPosition(e); canvas.setPointerCapture(e.pointerId);
  $('selection').hidden = false;
  Object.assign($('selection').style, { left: `${dragStart.x * 100}%`, top: `${dragStart.y * 100}%`, width: '0', height: '0' });
});
canvas.addEventListener('pointermove', (e) => {
  if (!dragStart) return; const a = currentArea(pointerPosition(e));
  Object.assign($('selection').style, { left: `${a.x * 100}%`, top: `${a.y * 100}%`, width: `${a.w * 100}%`, height: `${a.h * 100}%` });
});
canvas.addEventListener('pointerup', (e) => {
  if (!dragStart) return; const a = currentArea(pointerPosition(e));
  if (a.w * canvas.width >= 8 && a.h * canvas.height >= 8) editAreas.push(a);
  dragStart = null; $('selection').hidden = true; paintEditor();
});
canvas.addEventListener('pointercancel', () => { dragStart = null; $('selection').hidden = true; });
$('reset-areas').addEventListener('click', () => { editAreas = []; paintEditor(); });
$('apply-erase').addEventListener('click', () => {
  const page = pages.find((p) => p.id === editPageId); if (!page) return;
  commit(); page.edits = editAreas.map((a) => ({ ...a })); $('editor').close(); render(page.id, 'edit-page'); announce(desktop ? 'Page edits applied. Save the PDF to keep your changes.' : 'Page edits applied. Download the PDF to save your changes.');
});
$('close-editor').addEventListener('click', () => $('editor').close());
$('editor').addEventListener('close', () => { dragStart = null; $('selection').hidden = true; if (editBase) editBase.width = editBase.height = 0; editBase = null; editPageId = null; canvas.width = canvas.height = 0; });

async function exportPdf() {
  if (busy || !pages.length) return;
  setBusy(true, 'Creating your PDF…');
  try {
    const result = await PDFDocument.create({ updateMetadata: false });
    result.setTitle($('filename').value || 'Edited report'); result.setProducer('Delta PDF'); result.setCreator('Delta PDF');
    const copiedPages = new Map();
    for (const source of sources.values()) {
      const unchanged = pages.filter((p) => p.sourceId === source.id && !p.edits.length);
      if (!unchanged.length) continue;
      const copies = await result.copyPages(source.pdf, unchanged.map((p) => p.index));
      unchanged.forEach((p, i) => copiedPages.set(p.id, copies[i]));
    }
    for (let i = 0; i < pages.length; i++) {
      const page = pages[i]; $('busy-text').textContent = `Saving page ${i + 1} of ${pages.length}…`;
      if (page.edits.length) {
        const { canvas: c, width, height } = await rasterPage(page, 2400);
        const blob = await new Promise((resolve) => c.toBlob(resolve, 'image/png'));
        if (!blob) throw new Error('Could not create the edited page image.');
        const image = await result.embedPng(await blob.arrayBuffer());
        const output = result.addPage([width, height]); output.drawImage(image, { x: 0, y: 0, width, height }); c.width = c.height = 0;
      } else {
        result.addPage(copiedPages.get(page.id));
      }
    }
    const bytes = await result.save();
    const url = URL.createObjectURL(new Blob([bytes], { type: 'application/pdf' }));
    const link = document.createElement('a'); link.href = url;
    const name = $('filename').value.trim().replace(/\.pdf$/i, '').replace(/[\\/:*?"<>|\x00-\x1f]/g, '-');
    const fileName = `${name || 'edited-report'}.pdf`;
    link.download = fileName;
    if (desktop) {
      // The host shows the Save As dialog; the status line waits for its answer instead of assuming success.
      const answer = nextSaveResult();
      host.postMessage({ cmd: 'prepareSave', name: fileName });
      $('busy-text').textContent = 'Choose where to save your PDF…';
      document.body.append(link); link.click(); link.remove(); setTimeout(() => URL.revokeObjectURL(url), 60000);
      const result = await answer;
      if (result.type === 'saved') announce(`Saved to ${result.path.split(/[\\/]/).pop()}. Your original files are unchanged.`);
      else if (result.type === 'save-cancelled') announce('Save cancelled. Your pages are still here.');
      else announce(`Could not save the PDF. ${result.reason || 'Please try another location.'}`, true);
    } else {
      document.body.append(link); link.click(); link.remove(); setTimeout(() => URL.revokeObjectURL(url), 60000);
      announce(`${pages.length}-page PDF downloaded. Your original files are unchanged.`);
    }
  } catch (err) { announce(`Could not create the PDF. ${err.message || 'Please try a smaller document.'}`, true); }
  finally { setBusy(false); }
}
$('add-files').addEventListener('click', () => $('file-input').click());
$('choose-files').addEventListener('click', () => $('file-input').click());
$('file-input').addEventListener('change', (e) => addFiles([...e.target.files]));
$('download').addEventListener('click', exportPdf);

// ---- Desktop mode only: host messages (save result, command-line PDFs) and wording.
let saveWaiter = null;
function nextSaveResult() { return new Promise((resolve) => { saveWaiter = resolve; }); }
function openFromHost(files, skipped) {
  if (busy) { setTimeout(() => openFromHost(files, skipped), 200); return; }
  if (files.length) addFiles(files, skipped);
  else announce(skipped.join(' '), true);
}
if (desktop) {
  const label = $('download'); label.lastChild.textContent = 'Save PDF';
  $('busy-overlay').querySelector('p').textContent = 'Please keep this window open.';
  const help = document.querySelector('.side-help p'); help.textContent = help.textContent.replace('then download.', 'then save.');
  host.addEventListener('message', async (event) => {
    const message = event.data || {};
    if (message.type === 'saved' || message.type === 'save-cancelled' || message.type === 'save-failed') {
      const resolve = saveWaiter; saveWaiter = null; resolve?.(message);
    } else if (message.type === 'hello') {
      if (message.selftest) import('./selftest.js').then((m) => m.run(message.selftest));   // only when the host was started with --selftest
    } else if (message.type === 'open') {
      const handles = event.additionalObjects ? [...event.additionalObjects] : [];   // copy now: valid only during the event
      const skipped = (message.skipped || []).map((item) => `${item.name} was skipped: ${item.reason}`);
      const files = [];
      for (const handle of handles) { try { files.push(await handle.getFile()); } catch { skipped.push('A file could not be read.'); } }
      openFromHost(files, skipped);
    }
  });
  host.postMessage({ cmd: 'hello' });
}
$('undo').addEventListener('click', () => restore(undoStack, redoStack));
$('redo').addEventListener('click', () => restore(redoStack, undoStack));
$('delete-selected').addEventListener('click', () => deletePages([...selected]));
$('clear').addEventListener('click', async () => {
  if (busy) return;
  if (!window.confirm('Start over? Your unsaved changes will be cleared.')) return;
  generation++; thumbQueue = []; pages = []; selected.clear(); undoStack = []; redoStack = []; thumbnailCache.clear();
  const oldSources = [...sources.values()]; sources.clear(); render(); announce('Workspace cleared. Add a PDF to begin again.'); $('filename').value = 'edited-report';
  for (const source of oldSources) await source.loading.destroy().catch(() => {});
});
let dragDepth = 0;
document.addEventListener('dragover', (e) => { if (e.dataTransfer.types.includes('Files')) e.preventDefault(); });
document.addEventListener('dragenter', (e) => { if (e.dataTransfer.types.includes('Files')) { e.preventDefault(); dragDepth++; $('dropzone').classList.add('drag-over'); } });
document.addEventListener('dragleave', (e) => { if (e.dataTransfer.types.includes('Files')) { dragDepth--; if (dragDepth <= 0) $('dropzone').classList.remove('drag-over'); } });
document.addEventListener('drop', (e) => { if (!e.dataTransfer.files.length) return; e.preventDefault(); dragDepth = 0; $('dropzone').classList.remove('drag-over'); if (!$('editor').open) addFiles([...e.dataTransfer.files]); });
document.addEventListener('keydown', (e) => {
  if ($('editor').open || e.target.matches('input,textarea') || busy) return;
  if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'z') { e.preventDefault(); e.shiftKey ? restore(redoStack, undoStack) : restore(undoStack, redoStack); }
  if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'y') { e.preventDefault(); restore(redoStack, undoStack); }
});
window.addEventListener('beforeunload', (e) => { if (pages.length) { e.preventDefault(); e.returnValue = ''; } });
render();
