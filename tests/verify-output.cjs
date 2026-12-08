// Checks the PDF the self-test saved: page count, page order (from the labels in the content streams) and the
// rasterised page of the erase tool. Usage: node tests/verify-output.cjs <saved.pdf>
const fs = require('fs');
const { PDFDocument, PDFName, PDFArray, PDFRawStream, decodePDFRawStream, PDFRef } = require('../ui/lib/pdf-lib.min.js');

function streamText(doc, node) {
  if (!node) return '';
  const resolved = node instanceof PDFRef ? doc.context.lookup(node) : node;
  if (resolved instanceof PDFArray) return resolved.asArray().map((n) => streamText(doc, n)).join('\n');
  if (resolved instanceof PDFRawStream || resolved.contents) return Buffer.from(decodePDFRawStream(resolved).decode()).toString('latin1');
  return '';
}
function shownText(content) {
  let out = '';
  for (const m of content.matchAll(/<([0-9A-Fa-f\s]+)>\s*Tj|\(((?:\\.|[^\\)])*)\)\s*Tj/g)) {
    if (m[1]) { const hex = m[1].replace(/\s/g, ''); for (let i = 0; i < hex.length; i += 2) out += String.fromCharCode(parseInt(hex.substr(i, 2), 16)); }
    else out += m[2];
  }
  return out;
}

(async () => {
  const file = process.argv[2];
  const bytes = fs.readFileSync(file);
  const checks = [];
  const check = (name, ok, detail) => checks.push({ name, ok: !!ok, detail });
  check('file starts with %PDF-', bytes.subarray(0, 5).toString() === '%PDF-', bytes.subarray(0, 8).toString());
  const doc = await PDFDocument.load(bytes, { updateMetadata: false });
  const pages = doc.getPages();
  check('four pages (5 opened - 1 deleted)', pages.length === 4, pages.length);
  const info = pages.map((page) => {
    const text = shownText(streamText(doc, page.node.get(PDFName.of('Contents'))));
    const resources = page.node.Resources();
    const xobjects = resources && resources.lookupMaybe(PDFName.of('XObject'), require('../ui/lib/pdf-lib.min.js').PDFDict);
    return { size: page.getSize(), text, images: xobjects ? xobjects.keys().length : 0 };
  });
  const label = (i) => (/\b([AB][123])\b/.exec(info[i].text) || [])[1] || '';
  console.log(JSON.stringify(info.map((p, i) => ({ page: i + 1, w: Math.round(p.size.width), h: Math.round(p.size.height), label: label(i), images: p.images })), null, 0));
  check('page 1 is A2 (moved to the front)', label(0) === 'A2', label(0));
  check('page 2 is A1', label(1) === 'A1', label(1));
  check('page 3 is the erased B1: image page, original 420x280 size, no text', Math.round(info[2].size.width) === 420 && Math.round(info[2].size.height) === 280 && info[2].images >= 1 && !info[2].text, JSON.stringify({ w: info[2].size.width, h: info[2].size.height, images: info[2].images, text: info[2].text }));
  check('page 4 is B2', label(3) === 'B2', label(3));
  check('A3 was deleted (no page carries it)', !info.some((_, i) => label(i) === 'A3'));
  check('untouched pages keep letter size', [0, 1, 3].every((i) => Math.round(info[i].size.width) === 612 && Math.round(info[i].size.height) === 792));
  check('producer is Delta PDF', doc.getProducer() === 'Delta PDF', doc.getProducer());
  const failed = checks.filter((c) => !c.ok);
  console.log(JSON.stringify({ passed: failed.length === 0, checks }, null, 1));
  process.exit(failed.length ? 1 : 0);
})().catch((e) => { console.error(e); process.exit(2); });
