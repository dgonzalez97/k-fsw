// Preserve the table and its headers for desktop, print and non-scripted use.
// Narrow screens repeat the column names beside the values in each record.
for (const table of document.querySelectorAll("table.markdownTable")) {
  const [header, ...rows] = table.rows;
  if (!header || header.cells.length < 3) continue;
  const labels = Array.from(header.cells, cell => cell.textContent.trim());
  if (!labels.every(Boolean) || rows.some(row => row.cells.length !== labels.length)) continue;

  for (const row of rows) {
    for (const cell of row.cells) cell.dataset.label = labels[cell.cellIndex];
  }
  table.classList.add("kfsw-records");
}
