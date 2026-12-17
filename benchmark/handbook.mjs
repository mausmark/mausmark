// Original synthetic field manual. Keep runs of related blocks together.
import { mkdirSync, writeFileSync } from 'node:fs';
import { createHash } from 'node:crypto';
import { resolve } from 'node:path';

const root = resolve(process.env.MAUSMARK_BENCH_CACHE || '.benchmark-cache', 'corpora');
const sites = ['North Pier', 'Salt Creek', 'West Dam', 'Old Ferry', 'Willow Bend', 'Mill Pond',
  'South Lock', 'Birch Island', 'Dry Lake', 'East Weir', 'Granite Bay', 'Lower Falls',
  'Reed Bank', 'Sand Point', 'Stone Bridge', 'Long Reach'];
let seed = 19337;
function int(n) {
  seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
  return Math.floor(seed * n / 4294967296);
}
const pick = xs => xs[int(xs.length)];
function wrap(text, width) {
  let col = 0;
  return text.split(' ').map(word => {
    const sep = !col ? '' : col + word.length < width ? ' ' : '\n';
    col = (sep === '\n' ? 0 : col + sep.length) + word.length;
    return sep + word;
  }).join('');
}

const chapters = [], snippets = [], totals = {};
for (const [index, site] of sites.entries()) {
  const id = site.toLowerCase().replace(' ', '-');
  const chapter = [];
  function add(kind, text) {
    const block = text + '\n\n';
    totals[kind] = (totals[kind] || 0) + Buffer.byteLength(block);
    chapter.push(block);
    snippets.push(block);
  }
  function paragraph() {
    const parts = [];
    for (let i = 3 + int(7); i; i--) {
      const sensor = pick(['pressure gauge', 'flow meter', 'rain collector', 'level recorder', 'staff gauge', 'inlet probe']);
      const place = pick(['below the bridge', 'by the landing', 'on the far bank', 'upstream of the gate', 'near the spillway']);
      const time = pick(['at first light', 'after the storm', 'during the night shift', 'before the thaw', 'late in the afternoon']);
      const n = 2 + int(48);
      parts.push(pick([
        `The ${sensor} ${place} was the first instrument we checked ${time}.`,
        `At ${site} the water rose by ${n} centimetres between visits.`,
        `We took a second reading ${place} and waited another ${n} minutes before moving on.`,
        `When the crew returned ${time}, the ${sensor} was still running on its reserve battery.`,
        `A pencil mark ${place} shows where the water stood when the ${sensor} was installed.`,
        `It took ${n} minutes to get a clear signal from the transmitter ${place}.`,
        `The log at ${site} records a short interruption ${time}, just as the wind changed direction.`,
        `Compare the observations made ${time} with the notes from the previous visit to ${site}.`,
        `In winter the path ${place} is often under water, so allow an extra ${n} minutes for the return trip.`,
        `We left the old ${sensor} in place for ${n} days to see whether the two records would drift apart.`,
      ]));
    }
    return parts.join(' ');
  }
  const fields = ['stage_cm', 'flow_rate', 'supply_mv', 'air_temp', 'rain_mm', 'signal_db', 'sample_id'];
  const sections = {
    prose: () => paragraph(),
    wrapped: () => wrap(paragraph(), 64 + int(22)),
    commands() {
      const field = pick(fields);
      const hours = 1 + int(72);
      return pick([
        `- Show the last ${hours} hours of readings:\n\n\`river read ${id} --hours ${hours} --field ${field}\``,
        `Set \`${field}\` in \`stations/${id}.toml\` before running \`river check\`. ${paragraph().split('. ')[0]}.`,
        `### Inspect \`${field}\`\n\nUse \`river tail ${id}\` to check the live feed. A missing value appears as \`null\`; use \`--raw\` to see the original packet.`,
        `${paragraph()} The archive calls this field \`${field}\`.`,
      ]);
    },
    code() {
      const field = pick(fields);
      const lines = [`$ river export ${id} --field ${field} | sort > readings.tsv`, '$ head readings.tsv'];
      for (let j = 0, n = 3 + int(8); j < n; j++)
        lines.push(`2025-0${1 + index % 9}-${10 + int(19)}T${10 + j}:00Z\t${id}\t${int(900)}.${int(10)}`);
      if (int(4) === 0) return '```console\n' + lines.join('\n') + '\n```';
      const indent = int(3) ? '\t' : '    ';
      return `Readings from **${site}**:\n\n` + lines.map(l => indent + l).join('\n');
    },
    links() {
      const key = `${id}-${snippets.length}`;
      const url = `https://water.example.org/${id}`;
      return `See the [daily chart][${key}] and [field notes](${url}/notes_(draft)?day=${int(30)+1}&view=raw). ` +
        `The *dashed line* marks the **last verified reading**. ${wrap(paragraph().split('. ')[0], 70)}.\n\n` +
        (int(3) ? '' : `![Gauge at ${site}](/maps/${key}.png "Station map")\n\n`) +
        `[${key}]: ${url}/charts/${key} "Daily mean"`;
    },
    lists: () => `1. Check the ${pick(fields)} column for gaps.\n2. Record the visit to ${site}.\n` +
      `   - Copy the last ${2 + int(30)} samples.\n   - Save the original file.\n     Keep a second copy on shore.\n3. Sign the shift log.`,
    tables: () => `| Station | Channel | Minimum | Maximum |\n| :--- | --- | ---: | ---: |\n` +
      fields.slice(0, 2 + int(6)).map(f => `| ${site} | ${f} | ${int(20)} | ${25 + int(80)} |`).join('\n'),
    mail: () => `> On ${1 + int(28)} May, the ${site} crew wrote:\n>\n> > ${paragraph().split('. ')[0]}.\n>\n` +
      `> Can you confirm the time?\n\n${wrap(paragraph(), 72)}`,
    html: () => `<details id="visit-${snippets.length}">\n<summary>${site} &amp; tributaries</summary>\n\n` +
      `Last sample: <time>${10 + int(14)}:00</time> &mdash; **provisional**.\n\n</details>`,
    notes: () => `Station ${id}, entry ${snippets.length}: ` + pick([
      'If 0 < x && x < 5, use Q = a_b * h^2. The old label reads `Q* [estimated.',
      '水位が上昇しています。下一次测量：明天上午。 Расход воды — 12 м³/с.',
      'The paper form ends with “**check inlet [before leaving”. The final page is missing.',
      `transfer failed:\n\n\tTraceback (most recent call last):\n\t    File "sync.py", line ${int(200)}, in run\n\t        read(packet)\n\tValueError: expected <timestamp>`,
      'Use `` `unknown` `` for a missing label.  \nKeep \\* and \\[ as written; contact <crew@example.org>.',
    ]),
  };
  add('prose', `# ${index + 1}. Field guide to ${site}`);
  const weights = { prose: 20, wrapped: 15, commands: 15, code: 15, links: 10, lists: 8, tables: 5, mail: 5, html: 3, notes: 4 };
  const order = Object.keys(weights);
  for (let i = order.length - 1; i > 0; i--) {
    const j = int(i + 1);
    [order[i], order[j]] = [order[j], order[i]];
  }
  for (const kind of order) {
    const target = (index + 1) * 32768 * weights[kind] / 100;
    while ((totals[kind] || 0) < target) add(kind, sections[kind]());
  }
  chapters.push(chapter.join(''));
}

const book = chapters.join('');
for (const [name, docs] of [['handbook', [book]], ['handbook-chapters', chapters], ['handbook-snippets', snippets]]) {
  const dir = resolve(root, name);
  mkdirSync(dir, { recursive: true });
  const paths = docs.map((doc, i) => {
    const path = resolve(dir, `${i + 1}.md`);
    writeFileSync(path, doc);
    return path;
  });
  writeFileSync(resolve(dir, 'files.txt'), paths.join('\n') + '\n');
  const hash = createHash('sha256');
  for (const doc of docs) hash.update(doc).update('\0');
  console.log(name, docs.length, 'documents', hash.digest('hex'));
}
console.log(Buffer.byteLength(book), 'bytes', totals);
