// Generates the self-test inputs with the pdf-lib that ships in ui\lib:
//   A.pdf = A1, A2, A3 (letter) ; B.pdf = B1 (small landscape page with a black "image" block), B2 (letter)
//   notes.txt = a non-PDF argument the host must skip with a message.
// Usage: node tests/make-pdfs.cjs <outdir>
const fs = require('fs');
const path = require('path');
const { PDFDocument, StandardFonts, rgb } = require('../ui/lib/pdf-lib.min.js');

async function build(file, pages) {
  const doc = await PDFDocument.create();
  const font = await doc.embedFont(StandardFonts.HelveticaBold);   // standard font: pdf.js needs its standard_fonts data
  for (const p of pages) {
    const page = doc.addPage([p.w, p.h]);
    if (p.block) page.drawRectangle({ x: 100, y: p.h - 90, width: 220, height: 70, color: rgb(0, 0, 0) });   // the "image" to erase
    page.drawText(p.label, { x: p.label.length ? 20 : 0, y: p.small ? 20 : p.h / 2 - 50, size: p.small ? 48 : 150, font, color: rgb(0.1, 0.1, 0.1) });
    page.drawText(`Delta PDF self-test page ${p.label}`, { x: 20, y: p.h - (p.small ? 120 : 40), size: 14, font, color: rgb(0.2, 0.2, 0.2) });
  }
  doc.setTitle(path.basename(file));
  fs.writeFileSync(file, await doc.save());
}

(async () => {
  const out = path.resolve(process.argv[2] || 'tests/out');
  fs.mkdirSync(out, { recursive: true });
  const letter = { w: 612, h: 792 };
  await build(path.join(out, 'A.pdf'), ['A1', 'A2', 'A3'].map((label) => ({ ...letter, label })));
  await build(path.join(out, 'B.pdf'), [{ w: 420, h: 280, label: 'B1', block: true, small: true }, { ...letter, label: 'B2' }]);
  fs.writeFileSync(path.join(out, 'notes.txt'), 'not a pdf\n');
  console.log('wrote A.pdf, B.pdf, notes.txt to', out);
})().catch((e) => { console.error(e); process.exit(1); });
