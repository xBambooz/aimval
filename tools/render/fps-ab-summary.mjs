// Prints median and min..max over runs per config for a fps-ab results JSON.
//   node tools/render/fps-ab-summary.mjs <results.json> [more.json...]
import fs from 'node:fs';

const median = (values) => {
  const sorted = [...values].sort((a, b) => a - b);
  const mid = sorted.length >> 1;
  return sorted.length % 2 ? sorted[mid] : (sorted[mid - 1] + sorted[mid]) / 2;
};
const fmt = (values) => {
  const lo = Math.min(...values);
  const hi = Math.max(...values);
  return `${median(values).toFixed(3)} (${lo.toFixed(3)}..${hi.toFixed(3)})`;
};
for (const file of process.argv.slice(2)) {
  const text = fs.readFileSync(file, 'utf8').replace(/^﻿/, '');
  const parsed = JSON.parse(text);
  const rows = Array.isArray(parsed) ? parsed : [parsed];
  const configs = [...new Set(rows.map((r) => r.config))];
  const metrics = Object.keys(rows[0]).filter((k) => /_(p50|p99|mean)$/.test(k) || k === 'drawn');
  console.log(`\n${file} (${rows.length / configs.length} runs per config)`);
  for (const metric of metrics) {
    const cells = configs.map((c) => {
      const values = rows.filter((r) => r.config === c && r[metric] != null).map((r) => r[metric]);
      return values.length ? fmt(values) : '-';
    });
    console.log(metric.padEnd(16), cells.map((c, i) => `${configs[i]}: ${c}`).join(' | '));
  }
}
