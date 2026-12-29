import { createHash } from "node:crypto";
import { access, mkdir, readFile, readdir, rm, stat, writeFile } from "node:fs/promises";
import { cpus, platform, release } from "node:os";
import { basename, dirname, join, resolve } from "node:path";
import { spawn } from "node:child_process";
import { verifySetup } from "./setup.mjs";
import { normalizeHtml } from "./html-normalize.mjs";

const benchmarkDir = resolve(dirname(new URL(import.meta.url).pathname), "..");
const root = resolve(benchmarkDir, "..");
const cache = process.env.MAUSMARK_BENCH_CACHE || join(root, ".benchmark-cache");
const buildDir = join(cache, "build");
const resultDir = join(benchmarkDir, "results");
const manifest = JSON.parse(await readFile(join(benchmarkDir, "manifest.json"), "utf8"));

// `capture: "buffer"` keeps stdout as bytes, for length-prefixed HTML records.
function execute(command, args, { cwd = root, capture = false, env = process.env } = {}) {
  return new Promise((resolveRun, reject) => {
    const child = spawn(command, args, { cwd, env, stdio: capture ? ["ignore", "pipe", "pipe"] : "inherit" });
    const chunks = [];
    let stderr = "";
    if (capture) {
      child.stdout.on("data", (chunk) => chunks.push(chunk));
      child.stderr.setEncoding("utf8");
      child.stderr.on("data", (chunk) => stderr += chunk);
    }
    child.on("error", reject);
    child.on("close", (code) => {
      const bytes = Buffer.concat(chunks);
      const stdout = capture === "buffer" ? bytes : bytes.toString("utf8");
      code === 0 ? resolveRun({ stdout, stderr }) : reject(new Error(`${command} ${args.join(" ")} exited ${code}${stderr ? `\n${stderr}` : ""}`));
    });
  });
}

function sha256(data) { return createHash("sha256").update(data).digest("hex"); }

async function sha256File(path) { return sha256(await readFile(path)); }

async function buildNative(setup) {
  await rm(buildDir, { recursive: true, force: true });
  await mkdir(join(buildDir, "generated"), { recursive: true });
  await writeFile(join(buildDir, "generated/cmark_export.h"), "#ifndef CMARK_EXPORT_H\n#define CMARK_EXPORT_H\n#define CMARK_EXPORT\n#define CMARK_NO_EXPORT\n#endif\n");
  await writeFile(join(buildDir, "generated/cmark_version.h"), "#ifndef CMARK_VERSION_H\n#define CMARK_VERSION_H\n#define CMARK_VERSION ((0 << 16) | (31 << 8) | 2)\n#define CMARK_VERSION_STRING \"0.31.2\"\n#endif\n");

  const cc = process.env.CC || "clang";
  const c11 = ["-std=c11", platform() === "linux" ? "-D_DEFAULT_SOURCE" : "-D_DARWIN_C_SOURCE"];
  // Linux's Rust linker needs native objects in libbenchcmark.a. Keep
  // the manifest's LTO settings for timed runs.
  const flags = platform() === "linux" && command === "check"
    ? manifest.build.cFlags.filter(flag => flag !== "-flto") : manifest.build.cFlags;
  const common = [...c11, ...flags, "-DCMARK_STATIC_DEFINE",
    `-I${join(root, "src")}`, `-I${join(benchmarkDir, "native")}`,
    `-I${join(setup.sourcePaths.cmark, "src")}`, `-I${join(buildDir, "generated")}`,
    `-I${join(setup.sourcePaths.md4c, "src")}`];
  const cmarkSources = ["blocks", "buffer", "cmark", "cmark_ctype", "commonmark", "houdini_href_e", "houdini_html_e", "houdini_html_u", "html", "inlines", "iterator", "latex", "man", "node", "references", "render", "scanners", "utf8", "xml"];
  const objects = [];
  for (const name of cmarkSources) {
    const object = join(buildDir, `cmark-${name}.o`);
    await execute(cc, [...common, "-c", join(setup.sourcePaths.cmark, `src/${name}.c`), "-o", object]);
    objects.push(object);
  }
  // md4c-html.c is MD4C's own HTML renderer; entity.c is its entity table.
  for (const name of ["md4c", "md4c-html", "entity"]) {
    const object = join(buildDir, `${name}.o`);
    await execute(cc, [...common, "-Dmd_parse=md4c_parse", "-Dmd_html=md4c_html", "-c", join(setup.sourcePaths.md4c, `src/${name}.c`), "-o", object]);
    objects.push(object);
  }
  for (const name of ["stream", "cmark_adapter", "md4c_adapter", "mausmark_adapter", "runner"]) {
    const object = join(buildDir, `${name}.o`);
    // Only Mausmark's own translation unit gets its shipping -ffreestanding.
    // Under Clang that also implies -fno-builtin, which would stop cmark, MD4C
    // and the shared stream writers from inlining or folding libc calls.
    const own = name === "mausmark_adapter" ? manifest.build.mausmarkCFlags : [];
    await execute(cc, [...common, ...own, "-c", join(benchmarkDir, `native/${name}.c`), "-o", object]);
    objects.push(object);
  }
  const binary = join(buildDir, "native-runner");
  await execute(cc, [...flags, ...objects, "-o", binary]);
  // Keep allocation tracking out of the timed binary, including its code layout.
  const memory = join(buildDir, "arena-probe");
  await execute(cc, [...common, "-DMM_BENCH_ARENA", ...manifest.build.mausmarkCFlags,
    join(benchmarkDir, "native/mausmark_adapter.c"), join(benchmarkDir, "native/runner.c"),
    ...objects.filter(path => !["mausmark_adapter.o", "runner.o"].includes(basename(path))), "-o", memory]);
  const archive = join(buildDir, "libbenchcmark.a");
  // The Rust runners link this: cmark itself, plus the stream writers and cmark's
  // stream producer, so the Rust side writes the same records through the same
  // code and can byte-compare against cmark.
  const rustLinked = new Set(["stream.o", "cmark_adapter.o"]);
  await execute(process.env.AR || "ar", ["rcs", archive,
    ...objects.filter((path) => basename(path).startsWith("cmark-") || rustLinked.has(basename(path)))]);
  const clockProbe = join(buildDir, "clock-probe");
  await execute(cc, [...c11, "-O3", "-march=native", join(benchmarkDir, "native/clock_probe.c"), "-o", clockProbe]);
  return { binary, archive, cc, flags: common, clockProbe, memory };
}

async function buildRust(implementation, test = false) {
  try { await execute(process.env.CARGO || "cargo", ["--version"], { capture: true }); }
  catch { throw new Error("Rust 1.95 or newer is required by benchmark/ only (cargo was not found)"); }
  const cargo = process.env.CARGO || "cargo";
  const cargoHome = join(cache, "cargo");
  const targetDir = join(buildDir, "cargo-target");
  // Optimization/LTO/codegen-units come from Cargo's release profile. Passing
  // LTO through RUSTFLAGS also applies it to build scripts, where Cargo sets
  // embed-bitcode=no and rustc correctly rejects the incompatible pair.
  const rustFlags = ["-C", "target-cpu=native", "-L", `native=${buildDir}`, "-l", "static=benchcmark"].join(" ");
  await execute(cargo, [test ? "test" : "build", ...(command === "run" ? ["--quiet"] : []), "--release", "--locked", "--offline", "--manifest-path", join(benchmarkDir, `native/${implementation}/Cargo.toml`), "--target-dir", targetDir], {
    env: { ...process.env, CARGO_HOME: cargoHome, RUSTFLAGS: rustFlags },
  });
  return join(targetDir, `release/mausmark-${implementation}-benchmark`);
}

function selectedCorpora(args, includeBuckets = false) {
  const requested = args.filter((arg) => arg.startsWith("--corpus=")).map((arg) => arg.slice(9));
  const selected = requested.length
    ? [...new Set(requested.map(name => name === "tldr-small" ? "tldr" : name))]
    : ["curl", "tldr"];
  if (!includeBuckets) return selected;
  return selected.flatMap((name) => manifest.corpora[name]?.buckets
    ? [name, ...Object.entries(manifest.corpora[name].buckets).filter(([, count]) => count > 0).map(([bucket]) => `${name}-${bucket}`)]
    : [name]);
}

function corpusList(name) {
  if (name === "progit-bulk") return join(cache, "corpora/progit/bulk-list.txt");
  if (name === "progit-english") return join(cache, "corpora/progit/english-files.txt");
  const bucket = /^(curl)-(small|medium|large)$/.exec(name);
  if (bucket) return join(cache, `corpora/${bucket[1]}/${bucket[2]}-files.txt`);
  return join(cache, `corpora/${name}/files.txt`);
}

async function ensureBulkList() {
  const path = join(cache, "corpora/progit/bulk-list.txt");
  try { await access(join(cache, "corpora/progit/bulk.md")); }
  catch { return; }
  await writeFile(path, `${join(cache, "corpora/progit/bulk.md")}\n`);
}

async function runImplementation(binaries, implementation, mode, list, targetMs, capture = true) {
  const rust = implementation !== "native" && Boolean(binaries[implementation]);
  const args = rust ? [mode, list] : [implementation, mode, list];
  if (targetMs !== undefined) args.push(String(targetMs));
  return execute(rust ? binaries[implementation] : binaries.native, args, { capture });
}

// Each document's HTML from the runner's `html-dump` mode: decimal length,
// newline, bytes.
async function htmlDump(binaries, implementation, list) {
  const { stdout } = await runImplementation(binaries, implementation, "html-dump", list, undefined, "buffer");
  const documents = [];
  for (let at = 0; at < stdout.length;) {
    const newline = stdout.indexOf(10, at);
    const length = Number(stdout.subarray(at, newline).toString());
    documents.push(stdout.subarray(newline + 1, newline + 1 + length).toString("utf8"));
    at = newline + 1 + length;
  }
  return documents;
}

// HTML correctness gate: every CommonMark example through each parser's own
// renderer, compared with the spec's HTML after normalization (html-normalize.mjs).
// Byte-identical counts are reported too. Misses are pinned in the manifest like
// the stream gate's.
async function checkHtml(binaries, implementations) {
  const list = join(cache, "corpora/commonmark/markdown-files.txt");
  const expectedPaths = (await readFile(join(cache, "corpora/commonmark/expected-files.txt"), "utf8")).trim().split("\n");
  const expected = await Promise.all(expectedPaths.map((path) => readFile(path, "utf8")));
  const normalizedExpected = expected.map(normalizeHtml);
  const cases = JSON.parse(await readFile(join(cache, "corpora/commonmark/spec.json"), "utf8")).map((e) => e.example);
  const results = {};
  for (const implementation of implementations) {
    const html = await htmlDump(binaries, implementation, list);
    if (html.length !== cases.length) throw new Error(`commonmark-html/${implementation}: ${html.length} documents, expected ${cases.length}`);
    const exact = html.filter((value, i) => value === expected[i]).length;
    const misses = cases.filter((_, i) => normalizeHtml(html[i]) !== normalizedExpected[i]);
    const baseline = manifest.correctness[implementation]["commonmark-html"].htmlMisses;
    const added = misses.filter((id) => !baseline.includes(id));
    const resolved = baseline.filter((id) => !misses.includes(id));
    if (command === "check") console.log(`correctness commonmark-html  ${implementation.padEnd(15)} ${cases.length - misses.length}/${cases.length} equivalent, ${exact}/${cases.length} byte-identical`);
    if (added.length || resolved.length)
      throw new Error(`commonmark-html/${implementation} htmlMisses: new [${added}], resolved [${resolved}]; review benchmark/manifest.json`);
    results[implementation] = { total: cases.length, equivalent: cases.length - misses.length, exact, htmlMisses: misses };
  }
  return results;
}

// Per corpus document, whether each parser's HTML is equivalent to cmark's.
// Agreement data, not a claim that cmark's reading is the correct one.
async function htmlAgreement(binaries, corpora, implementations) {
  const agreement = {};
  for (const corpus of corpora) {
    const reference = await htmlDump(binaries, "cmark", corpusList(corpus));
    const normalizedReference = reference.map(normalizeHtml);
    agreement[corpus] = {};
    for (const implementation of implementations) {
      const html = implementation === "cmark" ? reference : await htmlDump(binaries, implementation, corpusList(corpus));
      const exact = html.filter((value, i) => value === reference[i]).length;
      const equivalent = html.filter((value, i) => normalizeHtml(value) === normalizedReference[i]).length;
      agreement[corpus][implementation] = { documents: html.length, exact, equivalent };
      if (command === "check") console.log(`agreement ${corpus.padEnd(15)} ${implementation.padEnd(15)} ${equivalent}/${html.length} documents equivalent to cmark's HTML, ${exact} byte-identical`);
    }
  }
  return agreement;
}

function checkBaseline(suite, implementation, cases, result) {
  const label = `${suite}/${implementation}`;
  if (result.invalid !== 0 || result.total !== cases.length || result.implementation !== implementation)
    throw new Error(`${label}: invalid correctness result: ${JSON.stringify(result)}`);
  const baseline = manifest.correctness[implementation][suite];
  for (const [field, score] of [["htmlMisses", "passed"], ["streamMisses", "identical"]]) {
    const misses = result[field];
    if (!Array.isArray(misses) || result[score] !== cases.length - misses.length ||
        misses.some((id, i) => !Number.isInteger(id) || id < 1 || id > cases.length || (i && id <= misses[i - 1])))
      throw new Error(`${label}: inconsistent ${field}: ${JSON.stringify(result)}`);
    const actual = misses.map(id => cases[id - 1]);
    const expected = baseline[field];
    const added = actual.filter(id => !expected.includes(id));
    const resolved = expected.filter(id => !actual.includes(id));
    if (added.length || resolved.length)
      throw new Error(`${label} ${field}: new [${added}], resolved [${resolved}]; review benchmark/manifest.json`);
  }
}

async function checkAll(binaries, corpora, implementations) {
  const correctness = {};
  for (const suite of ["adapter-fixtures", "commonmark"]) {
    correctness[suite] = {};
    const markdown = join(cache, `corpora/${suite}/markdown-files.txt`);
    const expected = join(cache, `corpora/${suite}/expected-files.txt`);
    const cases = suite === "commonmark"
      ? JSON.parse(await readFile(join(cache, "corpora/commonmark/spec.json"), "utf8")).map(e => e.example)
      : JSON.parse(await readFile(join(benchmarkDir, "fixtures/adapter-cases.json"), "utf8")).map(e => e.name);
    for (const implementation of implementations) {
      const { stdout } = await runImplementation(binaries, implementation, "correctness", markdown, expected);
      const result = JSON.parse(stdout);
      correctness[suite][implementation] = result;
      if (command === "check") console.log(`correctness ${suite.padEnd(16)} ${implementation.padEnd(15)} ${result.passed}/${result.total} html, ${result.identical}/${result.total} identical to cmark${result.invalid ? ` (${result.invalid} invalid)` : ""}`);
      checkBaseline(suite, implementation, cases, result);
    }
  }
  for (const corpus of corpora) {
    for (const implementation of implementations) {
      const { stdout } = await runImplementation(binaries, implementation, "check", corpusList(corpus));
      const result = JSON.parse(stdout);
      if (!result.ok) throw new Error(`${implementation}/${corpus}: correctness preflight failed`);
      if (command === "check") console.log(`check ${implementation.padEnd(8)} ${corpus.padEnd(15)} ${String(result.documents).padStart(5)} documents`);
    }
  }
  const htmlCorrectness = await checkHtml(binaries, implementations);
  return { correctness, htmlCorrectness, htmlAgreement: await htmlAgreement(binaries, corpora, implementations) };
}

function median(values) {
  const sorted = [...values].sort((a, b) => a - b);
  return sorted[Math.floor(sorted.length / 2)];
}

function summarize(samples) {
  const speeds = samples.map((sample) => sample.mibPerSecond);
  const med = median(speeds), min = Math.min(...speeds), max = Math.max(...speeds);
  return { medianMiBPerSecond: med, minMiBPerSecond: min, maxMiBPerSecond: max, spreadPercent: (max - min) / (2 * med) * 100 };
}

// Distribution-free interval for a median from n samples: the k-th smallest and
// k-th largest, with k the largest rank whose two-sided coverage is still at
// least 95% (k = 2 for nine rounds: 96.1%). Below six samples no rank reaches
// 95%, and min..max is used with its actual coverage.
function medianInterval(values) {
  const n = values.length;
  const choose = (k) => { let c = 1; for (let i = 1; i <= k; i++) c = c * (n - i + 1) / i; return c; };
  const coverage = (k) => { let tail = 0; for (let i = 0; i < k; i++) tail += choose(i) / 2 ** n; return 1 - 2 * tail; };
  let rank = 1;
  for (let k = 2; k <= Math.floor(n / 2); k++) if (coverage(k) >= 0.95) rank = k;
  const sorted = [...values].sort((a, b) => a - b);
  return { low: sorted[rank - 1], high: sorted[n - rank], coverage: coverage(rank) };
}

// Each implementation against the Mausmark process of the same round. Within a
// round, one mode's processes for a corpus run back to back, so they share the
// machine's clock state, which drifts between levels over seconds (see ROADMAP:
// process-level throughput shifts). Independent medians carry that drift;
// per-round ratios largely cancel it. The interval is distribution-free (see
// medianInterval). A round is clock-mismatched when the clock read right after
// the two processes differs by more than 3%: their ratio then partly measures
// the machine, not the parsers.
function pairedVsMausmark(samples, mausmark) {
  const ratios = samples.map((sample, round) => sample.mibPerSecond / mausmark[round].mibPerSecond);
  const interval = medianInterval(ratios);
  const clockMismatchedRounds = samples.filter((sample, round) => sample.clockGHz && mausmark[round].clockGHz &&
    Math.abs(sample.clockGHz.after / mausmark[round].clockGHz.after - 1) > 0.03).length;
  return {
    medianPercent: (median(ratios) - 1) * 100,
    lowPercent: (interval.low - 1) * 100,
    highPercent: (interval.high - 1) * 100,
    coverage: interval.coverage,
    clockMismatchedRounds,
  };
}

function summarizeAll(raw, corpora, implementations, paired = true) {
  const summary = {};
  for (const corpus of corpora) {
    summary[corpus] = {};
    for (const implementation of implementations) {
      summary[corpus][implementation] = summarize(raw[corpus][implementation]);
      if (paired && implementation !== "mausmark" && raw[corpus].mausmark)
        summary[corpus][implementation].pairedVsMausmark = pairedVsMausmark(raw[corpus][implementation], raw[corpus].mausmark);
    }
  }
  return summary;
}

async function gitMetadata() {
  const revision = (await execute("git", ["rev-parse", "HEAD"], { capture: true })).stdout.trim();
  const status = (await execute("git", ["status", "--porcelain=v1"], { capture: true })).stdout;
  const diff = (await execute("git", ["diff", "--no-ext-diff", "--binary", "HEAD"], { capture: true })).stdout;
  const sourceFiles = ["src/base.h", "src/parser.h", "src/parser.c", "src/render.c", "src/html_entities.inc", "src/os.h", "src/os.c",
    "benchmark/manifest.json", "benchmark/native/setup.mjs", "benchmark/native/run.mjs",
    "benchmark/native/adapters.h",
    "benchmark/native/stream.h", "benchmark/native/stream.c",
    "benchmark/native/cmark_adapter.c", "benchmark/native/md4c_adapter.c", "benchmark/native/mausmark_adapter.c",
    "benchmark/native/runner.c", "benchmark/native/pulldown/Cargo.toml", "benchmark/native/pulldown/Cargo.lock",
    "benchmark/native/pulldown/src/main.rs", "benchmark/native/comrak/Cargo.toml",
    "benchmark/native/comrak/Cargo.lock", "benchmark/native/comrak/src/main.rs"];
  sourceFiles.push("benchmark/native/arena_runner.rs", "benchmark/native/arena_stream.rs", "benchmark/native/timing.rs",
    "benchmark/native/clock_probe.c", "benchmark/native/html-normalize.mjs");
  for (const engine of ["ox-content", "ferromark"]) {
    for (const file of ["Cargo.toml", "Cargo.lock", "src/main.rs"]) sourceFiles.push(`benchmark/native/${engine}/${file}`);
  }
  const sourceHashes = Object.fromEntries(await Promise.all(sourceFiles.map(async (path) => [path, await sha256File(join(root, path))])));
  return { revision, dirty: Boolean(status), status, contentHash: sha256(diff + JSON.stringify(sourceHashes)), sourceHashes };
}

async function environment(build) {
  const compiler = await execute(build.cc, ["--version"], { capture: true });
  let rustCompiler = "unavailable";
  try { rustCompiler = (await execute("rustc", ["--version"], { capture: true })).stdout.trim(); } catch {}
  return {
    timestamp: new Date().toISOString(),
    os: `${platform()} ${release()}`,
    cpu: cpus()[0]?.model || "unknown",
    logicalCpus: cpus().length,
    node: process.version,
    compiler: compiler.stdout.split("\n")[0],
    rustCompiler,
    cFlags: manifest.build.cFlags,
    target: `${process.arch}-${process.platform}`,
    binarySha256: await sha256File(build.binary),
    arenaProbeSha256: await sha256File(build.memory),
    git: await gitMetadata(),
  };
}

async function clockReading(binaries, warmMs) {
  const { stdout } = await execute(binaries.clockProbe, warmMs ? [String(warmMs)] : [], { capture: true });
  return JSON.parse(stdout).ghz;
}

async function timedSample(binaries, implementation, mode, corpus) {
  const before = await clockReading(binaries);
  const { stdout } = await runImplementation(binaries, implementation, mode, corpusList(corpus), manifest.build.sampleTargetMs);
  const after = await clockReading(binaries);
  return { ...JSON.parse(stdout), clockGHz: { before, after } };
}

async function runBenchmarks(binaries, corpora, implementations, memory) {
  const rounds = manifest.build.samples;
  // Start from a busy cluster: the first process after an idle spell otherwise
  // runs on a clock that is still ramping up.
  await clockReading(binaries, 500);
  const empty = () => Object.fromEntries(corpora.map((corpus) => [corpus, Object.fromEntries(implementations.map((implementation) => [implementation, []]))]));
  const htmlRaw = empty(), raw = empty(), nativeRaw = empty();
  for (let round = 0; round < rounds; round++) {
    const order = implementations.map((_, index) => implementations[(index + round) % implementations.length]);
    if (!process.stderr.isTTY) console.error(`Round ${round + 1}/${rounds}`);
    for (const corpus of corpora) {
      if (process.stderr.isTTY) process.stderr.write(`\rRound ${round + 1}/${rounds}  ${corpus.padEnd(20)}`);
      // One mode at a time across all implementations, so the processes a
      // paired ratio compares run within a couple of seconds of each other.
      for (const implementation of order) {
        const sample = await timedSample(binaries, implementation, "html", corpus);
        htmlRaw[corpus][implementation].push(sample);
      }
      for (const implementation of order) {
        const sample = await timedSample(binaries, implementation, "sample", corpus);
        // Separate invocation, so the headline process is the same amount of
        // work for every implementation whether or not it has a component split.
        if (["mausmark", "cmark", "ox-content", "ferromark"].includes(implementation)) {
          const components = await runImplementation(binaries, implementation, "components", corpusList(corpus), manifest.build.sampleTargetMs);
          const split = JSON.parse(components.stdout);
          Object.assign(sample, {
            instrumentedSeconds: split.instrumentedSeconds, nativeSeconds: split.nativeSeconds,
            conversionSeconds: split.conversionSeconds, componentIterations: split.iterations,
            nativeRecords: split.nativeRecords, nativeChecksum: split.nativeChecksum,
            nativePayloadBytes: split.nativePayloadBytes, teardownSeconds: split.teardownSeconds,
          });
        }
        raw[corpus][implementation].push(sample);
      }
      for (const implementation of order) {
        const nativeResult = await runImplementation(binaries, implementation, "native", corpusList(corpus), manifest.build.sampleTargetMs);
        nativeRaw[corpus][implementation].push({ ...JSON.parse(nativeResult.stdout),
          boundary: ["md4c", "pulldown-cmark"].includes(implementation) ? "event-floor" : "retained-native-ast" });
      }
    }
  }
  if (process.stderr.isTTY) process.stderr.write("\n");
  for (const corpus of corpora) {
    const { stdout } = await execute(memory, ["mausmark", "memory", corpusList(corpus)], { capture: true });
    const { nativeCapacityBytes, nativePeakBytes, streamChecksum } = JSON.parse(stdout);
    for (const sample of raw[corpus].mausmark) {
      if (sample.streamChecksum !== streamChecksum ||
          !(sample.nativePayloadBytes > 0 && sample.nativePayloadBytes <= nativePeakBytes && nativePeakBytes <= nativeCapacityBytes))
        throw new Error(`${corpus}: inconsistent Mausmark arena probe: ${stdout}`);
      Object.assign(sample, { nativeCapacityBytes, nativePeakBytes });
    }
  }
  return {
    htmlRaw, htmlSummary: summarizeAll(htmlRaw, corpora, implementations),
    raw, summary: summarizeAll(raw, corpora, implementations),
    nativeRaw, nativeSummary: summarizeAll(nativeRaw, corpora, implementations, false),
  };
}

const signed = (x) => `${x > 0 ? "+" : ""}${x.toFixed(1)}`;

function table(headers, rows) {
  const widths = headers.map((header, i) => Math.max(header.length, ...rows.map(row => row[i].length)));
  return [headers, ...rows].map(row => row.map((cell, i) =>
    i ? cell.padStart(widths[i]) : cell.padEnd(widths[i])).join("  ")).join("\n");
}

function delta(value) {
  const pair = value.pairedVsMausmark;
  return pair ? `${signed(pair.medianPercent)}%` : "-";
}

function summaryReport(report) {
  const lines = [`Median MiB/s, ${report.methodology.samples} rounds. Paired differences vs Mausmark.`];
  for (const [corpus, agreement] of Object.entries(report.htmlAgreement)) {
    const raw = report.raw[corpus];
    const count = raw.cmark[0].documents;
    lines.push("", `${corpus} (${count} document${count === 1 ? "" : "s"})`);
    lines.push(table(["Parser", "Stream", "vs MM", "HTML", "vs MM", "Stream diff", "HTML diff"],
      report.implementations.map(name => {
        const stream = report.summary[corpus][name], html = report.htmlSummary[corpus][name];
        const differs = raw[name].some((s, i) => s.streamChecksum !== raw.cmark[i].streamChecksum);
        return [name, stream.medianMiBPerSecond.toFixed(1), delta(stream),
          html.medianMiBPerSecond.toFixed(1), delta(html), differs ? "yes" : "no",
          String(agreement[name].documents - agreement[name].equivalent)];
      })));
  }
  lines.push("", "Diff vs cmark: stream byte mismatch (yes/no), HTML mismatches (documents).");
  return lines.join("\n");
}

function timingTable(lines, raw, implementations, details) {
  const rows = [], diagnostics = [];
  for (const [name, value] of Object.entries(implementations)) {
    const samples = raw[name];
    const sample = [...samples].sort((a, b) => a.mibPerSecond - b.mibPerSecond)[Math.floor(samples.length / 2)];
    const paired = value.pairedVsMausmark;
    rows.push([name, value.medianMiBPerSecond.toFixed(1), value.minMiBPerSecond.toFixed(1),
      value.maxMiBPerSecond.toFixed(1), `${value.spreadPercent.toFixed(1)}%`, sample.documentsPerSecond.toFixed(0),
      delta(value),
      paired ? `${signed(paired.lowPercent)}..${signed(paired.highPercent)}` : "-",
      paired ? `${paired.clockMismatchedRounds}/${samples.length}` : "-"]);
    diagnostics.push([name, ...details(name, sample)]);
  }
  lines.push(table(["Parser", "MiB/s", "Min", "Max", "Spread", "Docs/s", "vs MM", "Interval %", "Clock diff"], rows), "");
  return diagnostics;
}

function clockRange(lines, raw) {
  const clocks = Object.values(raw).flat().map((sample) => sample.clockGHz).filter(Boolean);
  if (clocks.length) {
    const span = (values) => `${Math.min(...values).toFixed(2)}..${Math.max(...values).toFixed(2)}`;
    lines.push(`clock probe (GHz): before each process ${span(clocks.map((c) => c.before))}, after ${span(clocks.map((c) => c.after))}`);
  }
  lines.push("");
}

function humanReport(report) {
  const method = report.methodology;
  const coverage = report.summary[report.corpora[0]].cmark.pairedVsMausmark.coverage;
  const lines = [summaryReport(report), "",
    `Paired intervals: ${(coverage * 100).toFixed(1)}% coverage. Clock diff: rounds with post-run probes >3% apart.`, ""];
  lines.push(method.streamTiming, method.streamAllocationPolicy, method.streamLifetime,
    method.mausmarkArenaPolicy, method.rustArenaPolicy,
    "Each process's rate is its median pass; rows are compared with the Mausmark process of the same round.",
    "Stream MiB counts bytes written; Cap MiB counts buffer capacity. DIFFERS marks a mismatch with cmark.",
    "",
    "Parser settings: MD4C on MD_DIALECT_COMMONMARK (which is 0 -- each of its flags either adds an extension or",
    "removes CommonMark behaviour), pulldown-cmark on Options::empty(), Comrak and Ox Content on default parser",
    "options, Ferromark on commonmark() with image_alt_content enabled, and Mausmark on",
    "MM_PARSE_COMMONMARK | MM_PARSE_NO_TABLE. No extension or permissive mode is enabled for any of them.",
    "", "Stream correctness: exact rendered HTML and byte-identical buffers vs cmark");
  // Same buffer, not just the same rendering. The second number is what makes a
  // timing row like-for-like: a producer can render correct HTML from a buffer
  // that still disagrees with cmark's on representation.
  //
  // Read it as adapter fidelity AND parser agreement, never as conformance. A
  // miss can be the parser (a construct read differently), the parser's API (a
  // detail its public interface does not expose), or this harness's adapter for
  // it (a representation choice not matched to cmark's). All three are known to
  // occur here, so a non-zero count is not by itself a finding about the parser.
  for (const [suite, implementations] of Object.entries(report.correctness)) {
    lines.push(table([suite, "HTML", "Buffers"], Object.entries(implementations).map(([name, value]) =>
      [name, `${value.passed}/${value.total}`, `${value.identical}/${value.total}`])), "");
  }
  lines.push("",
    "Known causes of a buffer difference, by implementation, so the number is not read as a conformance score:",
    "  pulldown-cmark  its public events do not expose a list's ')' vs '.' delimiter (3 spec examples)",
    "  comrak          its public AST conflates absent and explicitly empty link titles",
    "  md4c            it delivers a raw HTML tag spanning a newline as fragments; this harness emits each as its",
    "                  own record where cmark has one node. That is the adapter's gap, not MD4C's",
    "  mausmark        flattened image descriptions omit inline formatting; list parsing also differs on some inputs",
    "  ox-content      public AST omits ordered-list delimiter and nested image-alt structure",
    "  ferromark       public AST omits ordered-list delimiter; image-alt children explicitly retained");
  lines.push("");
  for (const [corpus, implementations] of Object.entries(report.summary)) {
    const reference = report.raw[corpus].cmark?.[0]?.streamChecksum;
    lines.push(`${corpus}: source to render stream`);
    const rows = timingTable(lines, report.raw[corpus], implementations, (name, sample) => {
      // Rows that disagree are not timing the same result. Nothing here says
      // cmark's reading is the correct one; it is the reference because it is
      // the representation every adapter targets.
      const agrees = sample.streamChecksum === reference;
      const row = [name === "cmark" ? "ref" : agrees ? "same" : "DIFFERS", String(sample.nodes),
        (sample.retainedBytes / 1048576).toFixed(2), (sample.capacityBytes / 1048576).toFixed(2),
        (sample.traversalSeconds * 1000 / sample.iterations).toFixed(2),
        (sample.destructionSeconds * 1000 / sample.iterations).toFixed(2)];
      if (sample.instrumentedSeconds) {
        // Medians over every round's instrumented process: one process is one
        // draw of the machine's state, so taking the median-throughput sample's
        // split could report a disturbed run.
        const all = report.raw[corpus][name].filter((s) => s.instrumentedSeconds);
        const per = (key) => median(all.map((s) => s[key] * 1000 / (s.componentIterations || s.iterations)));
        const headline = median(all.map(s => s.seconds * 1000 / s.iterations));
        row.push(per("nativeSeconds").toFixed(2), per("conversionSeconds").toFixed(2),
          per("teardownSeconds").toFixed(2), `${signed((per("instrumentedSeconds") / headline - 1) * 100)}%`,
          name === "mausmark" ? (median(all.map(s => s.cleanupSeconds)) * 1000).toFixed(3) : "-");
      } else row.push("-", "-", "-", "-", "-");
      return row;
    });
    lines.push(table(["Parser", "cmark", "Records", "Stream MiB", "Cap MiB", "Walk", "Free", "Parse", "Convert", "Teardown", "Overhead", "Decommit"], rows),
      "ms/batch; overhead compares instrumented and regular batch means. Decommit: ms/sample.");
    const arena = report.raw[corpus].mausmark[0];
    lines.push("", table(["Arena", "Reserved MiB", "Peak KiB", "Post-parse max KiB"],
      [["mausmark", (arena.nativeCapacityBytes / 1048576).toFixed(2), (arena.nativePeakBytes / 1024).toFixed(2),
        (arena.nativePayloadBytes / 1024).toFixed(2)]]));
    clockRange(lines, report.raw[corpus]);
  }
  lines.push(method.htmlTiming, method.htmlAllocationPolicy,
    "Every row is the parser and renderer its users call. CommonMark serialization, raw HTML allowed, extensions",
    "off: Mausmark mm_render_html(MM_HTML_FRAGMENT | MM_HTML_COMMONMARK); cmark cmark_markdown_to_html(CMARK_OPT_UNSAFE);",
    "MD4C md_html(MD_DIALECT_COMMONMARK, MD_HTML_FLAG_XHTML); pulldown-cmark html::push_html; Comrak format_html with",
    "render.unsafe; Ferromark and Ox Content HtmlRenderer with xhtml, `<br />` breaks, and no autolinking, link",
    "targets, heading ids, callouts or fence metadata (Ox Content always adds heading ids).", "",
    "HTML correctness: the 652 CommonMark examples, compared with the spec's HTML after normalization (character",
    "references, attribute order, void-tag spelling, whitespace around block tags; URLs as written)");
  for (const [name, value] of Object.entries(report.htmlCorrectness)) {
    lines.push(`  ${name.padEnd(16)} ${value.equivalent}/${value.total} equivalent, ${value.exact}/${value.total} byte-identical`);
  }
  lines.push("");
  for (const [corpus, implementations] of Object.entries(report.htmlSummary)) {
    lines.push(`${corpus}: source to HTML`);
    const agreement = report.htmlAgreement[corpus];
    const rows = timingTable(lines, report.htmlRaw[corpus], implementations, (name, sample) => {
      const agrees = agreement?.[name];
      return [(sample.htmlBytes / 1048576).toFixed(2), agrees ? `${agrees.equivalent}/${agrees.documents}` : "-",
        agrees ? `${agrees.exact}/${agrees.documents}` : "-"];
    });
    lines.push(table(["Parser", "HTML MiB", "Equivalent to cmark", "Byte-identical"], rows));
    clockRange(lines, report.htmlRaw[corpus]);
  }

  lines.push("Native-output diagnostics (not a cross-parser ranking)", method.nativeTiming, "");
  for (const [corpus, implementations] of Object.entries(report.nativeSummary)) {
    lines.push(corpus, "retained native representation: each engine's own AST (not equivalent output work)");
    for (const name of ["mausmark", "cmark", "comrak", "ox-content", "ferromark"].filter(name => implementations[name])) lines.push(`${name.padEnd(18)} ${implementations[name].medianMiBPerSecond.toFixed(1).padStart(12)} MiB/s`);
    lines.push("event floor: MD4C callbacks and exhausted pulldown-cmark events");
    for (const name of ["md4c", "pulldown-cmark"].filter(name => implementations[name])) lines.push(`${name.padEnd(18)} ${implementations[name].medianMiBPerSecond.toFixed(1).padStart(12)} MiB/s`);
    lines.push("");
  }
  lines.push("Known HTML differences");
  for (const [name, gaps] of Object.entries(report.knownHtmlGaps)) lines.push(`${name}: ${gaps.join("; ")}`);
  lines.push("", "Known stream gaps");
  // An empty list is a result, not a missing row: it says this implementation's
  // representation carries everything the stream asks for, so any `identical`
  // miss above is a parse difference and nothing else.
  for (const [name, gaps] of Object.entries(report.knownGaps)) {
    lines.push(`${name}: ${gaps.length ? gaps.join("; ") : "none — the representation carries every field the stream records"}`);
  }
  lines.push("");
  return `${lines.join("\n")}\n`;
}

function agreementGroups(raw) {
  const groups = {};
  for (const [corpus, implementations] of Object.entries(raw)) {
    const byHash = {};
    for (const [name, samples] of Object.entries(implementations)) {
      const hash = samples[0].streamChecksum;
      (byHash[hash] ||= []).push(name);
    }
    groups[corpus] = Object.entries(byHash).map(([renderChecksum, names]) => ({ renderChecksum, implementations: names }));
  }
  return groups;
}

const [command = "help", ...args] = process.argv.slice(2);
if (command === "setup") {
  const progit = args.includes("--with-progit");
  console.error("Fetching pinned parser sources, curl/tldr corpora, and CommonMark fixtures.");
  if (progit) console.error("Pro Git content is CC BY-NC-SA 3.0; it remains in the local ignored cache.");
  await verifySetup({ download: true, progit });
  console.log(`Benchmark cache ready: ${cache}`);
} else if (command === "check" || command === "run") {
  if (command === "run") console.error("Building runners and checking correctness...");
  await ensureBulkList();
  const checkCorpora = selectedCorpora(args);
  const corpora = command === "run" ? selectedCorpora(args, true) : checkCorpora;
  const needsProgit = checkCorpora.some((name) => name.startsWith("progit"));
  const setup = await verifySetup({ download: false, progit: needsProgit });
  const build = await buildNative(setup);
  const implementations = ["mausmark", "cmark", "md4c", "pulldown-cmark", "ox-content", "ferromark"];
  if (args.includes("--all")) implementations.push("comrak");
  const binaries = { native: build.binary, clockProbe: build.clockProbe };
  for (const name of implementations.filter(name => !["mausmark", "cmark", "md4c"].includes(name))) {
    binaries[name] = await buildRust(name === "pulldown-cmark" ? "pulldown" : name);
  }
  if (command === "check") {
    await execute(process.execPath, ["--test", join(benchmarkDir, "native/html-normalize.test.mjs")]);
    for (const name of ["ox-content", "ferromark"]) await buildRust(name, true);
  }
  const { correctness, htmlCorrectness, htmlAgreement } = await checkAll(binaries, checkCorpora, implementations);
  if (command === "run") {
    const benchmark = await runBenchmarks(binaries, corpora, implementations, build.memory);
    const report = {
      schema: 1,
      methodology: manifest.build,
      dependencies: manifest.dependencies,
      corpusManifest: Object.fromEntries(corpora.map((name) => [name, manifest.corpora[name.split("-")[0]]])),
      environment: { ...await environment(build), rustBinarySha256: Object.fromEntries(
        await Promise.all(Object.entries(binaries).filter(([name]) => !["native", "clockProbe"].includes(name)).map(async ([name, path]) => [name, await sha256File(path)]))
      ) }, corpora, implementations, correctness, htmlCorrectness, htmlAgreement,
      knownGaps: Object.fromEntries(Object.entries(manifest.knownGaps).filter(([name]) => implementations.includes(name))),
      knownHtmlGaps: Object.fromEntries(Object.entries(manifest.knownHtmlGaps).filter(([name]) => implementations.includes(name))),
      agreementGroups: agreementGroups(benchmark.raw),
      ...benchmark,
    };
    await mkdir(resultDir, { recursive: true });
    const stamp = new Date().toISOString().replaceAll(":", "-");
    const jsonPath = join(resultDir, `${stamp}.json`), textPath = join(resultDir, `${stamp}.txt`);
    const text = humanReport(report);
    await writeFile(jsonPath, `${JSON.stringify(report, null, 2)}\n`);
    await writeFile(textPath, text);
    console.log(summaryReport(report));
    console.log(`\nFull report: ${textPath}`);
    console.log(`JSON: ${jsonPath}`);
  }
} else {
  console.error("usage: ./benchmark/bench.sh setup [--with-progit] | check [--corpus=NAME] [--all] | run [--corpus=NAME] [--all]");
  process.exitCode = 2;
}
