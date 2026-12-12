import { createHash } from "node:crypto";
import { access, mkdir, readFile, readdir, rm, stat, writeFile } from "node:fs/promises";
import { cpus, platform, release } from "node:os";
import { basename, dirname, join, resolve } from "node:path";
import { spawn } from "node:child_process";
import { verifySetup } from "./setup.mjs";

const benchmarkDir = resolve(dirname(new URL(import.meta.url).pathname), "..");
const root = resolve(benchmarkDir, "..");
const cache = process.env.MAUSMARK_BENCH_CACHE || join(root, ".benchmark-cache");
const buildDir = join(cache, "build");
const resultDir = join(benchmarkDir, "results");
const manifest = JSON.parse(await readFile(join(benchmarkDir, "manifest.json"), "utf8"));

function execute(command, args, { cwd = root, capture = false, env = process.env } = {}) {
  return new Promise((resolveRun, reject) => {
    const child = spawn(command, args, { cwd, env, stdio: capture ? ["ignore", "pipe", "pipe"] : "inherit" });
    let stdout = "", stderr = "";
    if (capture) {
      child.stdout.setEncoding("utf8");
      child.stderr.setEncoding("utf8");
      child.stdout.on("data", (chunk) => stdout += chunk);
      child.stderr.on("data", (chunk) => stderr += chunk);
    }
    child.on("error", reject);
    child.on("close", (code) => code === 0 ? resolveRun({ stdout, stderr }) : reject(new Error(`${command} ${args.join(" ")} exited ${code}${stderr ? `\n${stderr}` : ""}`)));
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
  const common = ["-std=c11", ...manifest.build.cFlags, "-DCMARK_STATIC_DEFINE", "-D_DARWIN_C_SOURCE",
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
  const md4cObject = join(buildDir, "md4c.o");
  await execute(cc, [...common, "-Dmd_parse=md4c_parse", "-c", join(setup.sourcePaths.md4c, "src/md4c.c"), "-o", md4cObject]);
  objects.push(md4cObject);
  for (const name of ["stream", "cmark_adapter", "md4c_adapter", "mausmark_adapter", "runner"]) {
    const object = join(buildDir, `${name}.o`);
    await execute(cc, [...common, "-c", join(benchmarkDir, `native/${name}.c`), "-o", object]);
    objects.push(object);
  }
  const binary = join(buildDir, "native-runner");
  await execute(cc, [...manifest.build.cFlags, ...objects, "-o", binary]);
  const archive = join(buildDir, "libbenchcmark.a");
  // The Rust runners link this: cmark itself, plus the stream writers and cmark's
  // stream producer, so the Rust side writes the same records through the same
  // code and can byte-compare against cmark.
  const rustLinked = new Set(["stream.o", "cmark_adapter.o"]);
  await execute(process.env.AR || "ar", ["rcs", archive,
    ...objects.filter((path) => basename(path).startsWith("cmark-") || rustLinked.has(basename(path)))]);
  return { binary, archive, cc, flags: common };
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
  await execute(cargo, [test ? "test" : "build", "--release", "--locked", "--offline", "--manifest-path", join(benchmarkDir, `native/${implementation}/Cargo.toml`), "--target-dir", targetDir], {
    env: { ...process.env, CARGO_HOME: cargoHome, RUSTFLAGS: rustFlags },
  });
  return join(targetDir, `release/mausmark-${implementation}-benchmark`);
}

function selectedCorpora(args, includeBuckets = false) {
  const requested = args.filter((arg) => arg.startsWith("--corpus=")).map((arg) => arg.slice(9));
  const selected = requested.length ? requested : ["curl", "tldr"];
  if (!includeBuckets) return selected;
  return selected.flatMap((name) => manifest.corpora[name]?.buckets
    ? [name, ...Object.entries(manifest.corpora[name].buckets).filter(([, count]) => count > 0).map(([bucket]) => `${name}-${bucket}`)]
    : [name]);
}

function corpusList(name) {
  if (name === "progit-bulk") return join(cache, "corpora/progit/bulk-list.txt");
  if (name === "progit-english") return join(cache, "corpora/progit/english-files.txt");
  const bucket = /^(curl|tldr)-(small|medium|large)$/.exec(name);
  if (bucket) return join(cache, `corpora/${bucket[1]}/${bucket[2]}-files.txt`);
  return join(cache, `corpora/${name}/files.txt`);
}

async function ensureBulkList() {
  const path = join(cache, "corpora/progit/bulk-list.txt");
  try { await access(join(cache, "corpora/progit/bulk.md")); }
  catch { return; }
  await writeFile(path, `${join(cache, "corpora/progit/bulk.md")}\n`);
}

async function runImplementation(binaries, implementation, mode, list, targetMs) {
  const rust = implementation !== "native" && Boolean(binaries[implementation]);
  const args = rust ? [mode, list] : [implementation, mode, list];
  if (targetMs !== undefined) args.push(String(targetMs));
  return execute(rust ? binaries[implementation] : binaries.native, args, { capture: true });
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
      console.log(`correctness ${suite.padEnd(16)} ${implementation.padEnd(15)} ${result.passed}/${result.total} html, ${result.identical}/${result.total} identical to cmark${result.invalid ? ` (${result.invalid} invalid)` : ""}`);
      checkBaseline(suite, implementation, cases, result);
    }
  }
  for (const corpus of corpora) {
    for (const implementation of implementations) {
      const { stdout } = await runImplementation(binaries, implementation, "check", corpusList(corpus));
      const result = JSON.parse(stdout);
      if (!result.ok) throw new Error(`${implementation}/${corpus}: correctness preflight failed`);
      console.log(`check ${implementation.padEnd(8)} ${corpus.padEnd(15)} ${String(result.documents).padStart(5)} documents`);
    }
  }
  return correctness;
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

async function gitMetadata() {
  const revision = (await execute("git", ["rev-parse", "HEAD"], { capture: true })).stdout.trim();
  const status = (await execute("git", ["status", "--porcelain=v1"], { capture: true })).stdout;
  const diff = (await execute("git", ["diff", "--no-ext-diff", "--binary", "HEAD"], { capture: true })).stdout;
  const sourceFiles = ["src/base.h", "src/parser.h", "src/parser.c", "src/render.c", "src/os.h", "src/os.c",
    "benchmark/manifest.json", "benchmark/native/setup.mjs", "benchmark/native/run.mjs",
    "benchmark/native/adapters.h",
    "benchmark/native/stream.h", "benchmark/native/stream.c",
    "benchmark/native/cmark_adapter.c", "benchmark/native/md4c_adapter.c", "benchmark/native/mausmark_adapter.c",
    "benchmark/native/runner.c", "benchmark/native/pulldown/Cargo.toml", "benchmark/native/pulldown/Cargo.lock",
    "benchmark/native/pulldown/src/main.rs", "benchmark/native/comrak/Cargo.toml",
    "benchmark/native/comrak/Cargo.lock", "benchmark/native/comrak/src/main.rs"];
  sourceFiles.push("benchmark/native/arena_runner.rs", "benchmark/native/arena_stream.rs");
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
    git: await gitMetadata(),
  };
}

async function runBenchmarks(binaries, corpora, implementations) {
  const rounds = manifest.build.samples;
  const raw = Object.fromEntries(corpora.map((corpus) => [corpus, Object.fromEntries(implementations.map((implementation) => [implementation, []]))]));
  const nativeRaw = Object.fromEntries(corpora.map((corpus) => [corpus, Object.fromEntries(implementations.map((implementation) => [implementation, []]))]));
  for (let round = 0; round < rounds; round++) {
    const order = implementations.map((_, index) => implementations[(index + round) % implementations.length]);
    for (const corpus of corpora) {
      for (const implementation of order) {
        const { stdout } = await runImplementation(binaries, implementation, "sample", corpusList(corpus), manifest.build.sampleTargetMs);
        const sample = JSON.parse(stdout);
        // Separate invocation, so the headline process is the same amount of
        // work for every implementation whether or not it has a component split.
        if (implementation === "mausmark" || implementation === "cmark") {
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
        console.error(`round ${round + 1}/${rounds} ${corpus} ${implementation}: ${sample.mibPerSecond.toFixed(1)} MiB/s`);
        // Every implementation now gets its own native invocation: the headline
        // no longer builds cmark's tree, so cmark's floor is a measurement like
        // the rest rather than the headline under another name.
        const nativeResult = await runImplementation(binaries, implementation, "native", corpusList(corpus), manifest.build.sampleTargetMs);
        nativeRaw[corpus][implementation].push({ ...JSON.parse(nativeResult.stdout),
          boundary: ["md4c", "pulldown-cmark"].includes(implementation) ? "event-floor" : "retained-native-ast" });
      }
    }
  }
  const summary = {};
  const nativeSummary = {};
  for (const corpus of corpora) {
    summary[corpus] = {};
    nativeSummary[corpus] = {};
    for (const implementation of implementations) {
      summary[corpus][implementation] = summarize(raw[corpus][implementation]);
      nativeSummary[corpus][implementation] = summarize(nativeRaw[corpus][implementation]);
    }
  }
  return { raw, summary, nativeRaw, nativeSummary };
}

function humanReport(report) {
  const lines = ["Mausmark render stream benchmark", "",
    "The timed result is the retained render stream (stream.h): flat records, text already decoded, enough to",
    "render the document without knowing Markdown. No implementation converts into another parser's tree, so no",
    "implementation is measured on its home ground -- every one pays for its own representation plus the write.",
    "Mausmark reuses its arena; sample-end decommit is reported separately. Differences below 8.5% are inconclusive.",
    "A row marked DIFFERS produced a different buffer, so its rate is not a like-for-like ranking.",
    "Bytes are the stream itself: retained is the records written, capacity the reservation every implementation",
    "sizes by the same formula from input length, so the footprint column compares producers rather than allocators.",
    "",
    "Every parser runs on its most CommonMark-favourable setting: MD4C on MD_DIALECT_COMMONMARK (which is 0 --",
    "each of its flags either adds an extension or removes CommonMark behaviour), pulldown-cmark on",
     "Options::empty(), Comrak and Ox Content on default parser options, Ferromark on commonmark()",
     "with image_alt_content enabled, and Mausmark on",
    "MM_PARSE_COMMONMARK | MM_PARSE_NO_TABLE. No extension or permissive mode is enabled",
    "for any of them, so no row is handicapped by a setting this harness chose.",
    "", "Correctness (byte-exact cmark HTML rendered from each implementation's own stream)"];
  for (const [suite, implementations] of Object.entries(report.correctness)) {
    lines.push(`${suite}: ${Object.entries(implementations).map(([name, value]) => `${name} ${value.passed}/${value.total}`).join(", ")}`);
  }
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
    lines.push(`${suite}, buffers identical to cmark: ${Object.entries(implementations).map(([name, value]) => `${name} ${value.identical}/${value.total}`).join(", ")}`);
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
    const mausmark = implementations.mausmark.medianMiBPerSecond;
    const reference = report.raw[corpus].cmark?.[0]?.streamChecksum;
    lines.push(corpus, "implementation       median MiB/s      min..max    spread       docs/s       vs Mausmark");
    for (const [name, value] of Object.entries(implementations)) {
      const sample = [...report.raw[corpus][name]].sort((a, b) => a.mibPerSecond - b.mibPerSecond)[Math.floor(report.raw[corpus][name].length / 2)];
      const delta = (value.medianMiBPerSecond / mausmark - 1) * 100;
      const outcome = name === "mausmark" ? "baseline" : Math.abs(delta) < report.methodology.layoutSensitivityPercent ? "inconclusive" : `${delta > 0 ? "+" : ""}${delta.toFixed(1)}%`;
      lines.push(`${name.padEnd(18)} ${value.medianMiBPerSecond.toFixed(1).padStart(12)} ${`${value.minMiBPerSecond.toFixed(1)}..${value.maxMiBPerSecond.toFixed(1)}`.padStart(14)} ${(`${value.spreadPercent.toFixed(1)}%`).padStart(9)} ${sample.documentsPerSecond.toFixed(0).padStart(12)} ${outcome.padStart(17)}`);
      // Rows that disagree are not timing the same result. Nothing here says
      // cmark's reading is the correct one; it is the reference because it is
      // the representation every adapter targets.
      const agrees = sample.streamChecksum === reference;
      lines.push(`  buffer ${name === "cmark" ? "reference" : agrees ? "identical to cmark" : "DIFFERS from cmark"}, ${sample.nodes} records; stream ${(sample.retainedBytes / 1048576).toFixed(2)} MiB written, ${(sample.capacityBytes / 1048576).toFixed(2)} MiB reserved${sample.nativeCapacityBytes ? `, arena reservation ${(sample.nativeCapacityBytes / 1048576).toFixed(0)} MiB` : ""}`);
      lines.push(`  traversal ${(sample.traversalSeconds * 1000 / sample.iterations).toFixed(2)} ms, free ${(sample.destructionSeconds * 1000 / sample.iterations).toFixed(2)} ms per batch`);
      if (sample.instrumentedSeconds) {
        const rounds = sample.componentIterations || sample.iterations;
        const overhead = ((sample.instrumentedSeconds / rounds) / (sample.seconds / sample.iterations) - 1) * 100;
        lines.push(`  components (separate instrumented pass): native/first-pass ${(sample.nativeSeconds * 1000 / rounds).toFixed(2)} ms, conversion/build ${(sample.conversionSeconds * 1000 / rounds).toFixed(2)} ms per batch; that pass costs ${overhead.toFixed(1)}% over the headline${name === "mausmark" ? `; separate sample-end arena decommit ${((sample.cleanupSeconds || 0) * 1000).toFixed(3)} ms` : ""}${sample.teardownSeconds ? `; scratch teardown ${(sample.teardownSeconds * 1000 / rounds).toFixed(2)} ms of that, inside the build` : ""}`);
      }
    }
    lines.push("");
  }
  lines.push("Native-output diagnostics (not a cross-parser ranking)", "");
  for (const [corpus, implementations] of Object.entries(report.nativeSummary)) {
    lines.push(corpus, "retained native representation: each engine's own AST (not equivalent output work)");
    for (const name of ["mausmark", "cmark", "comrak", "ox-content", "ferromark"].filter(name => implementations[name])) lines.push(`${name.padEnd(18)} ${implementations[name].medianMiBPerSecond.toFixed(1).padStart(12)} MiB/s`);
    lines.push("event floor: MD4C callbacks and exhausted pulldown-cmark events");
    for (const name of ["md4c", "pulldown-cmark"].filter(name => implementations[name])) lines.push(`${name.padEnd(18)} ${implementations[name].medianMiBPerSecond.toFixed(1).padStart(12)} MiB/s`);
    lines.push("");
  }
  lines.push("Known semantic gaps");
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
  await ensureBulkList();
  const checkCorpora = selectedCorpora(args);
  const corpora = command === "run" ? selectedCorpora(args, true) : checkCorpora;
  const needsProgit = checkCorpora.some((name) => name.startsWith("progit"));
  const setup = await verifySetup({ download: false, progit: needsProgit });
  const build = await buildNative(setup);
  const implementations = ["mausmark", "cmark", "md4c", "pulldown-cmark", "ox-content", "ferromark"];
  if (args.includes("--all")) implementations.push("comrak");
  const binaries = { native: build.binary };
  for (const name of implementations.filter(name => !["mausmark", "cmark", "md4c"].includes(name))) {
    binaries[name] = await buildRust(name === "pulldown-cmark" ? "pulldown" : name);
  }
  if (command === "check") {
    for (const name of ["ox-content", "ferromark"]) await buildRust(name, true);
  }
  const correctness = await checkAll(binaries, checkCorpora, implementations);
  if (command === "run") {
    const benchmark = await runBenchmarks(binaries, corpora, implementations);
    const report = {
      schema: 1,
      methodology: manifest.build,
      dependencies: manifest.dependencies,
      corpusManifest: Object.fromEntries(corpora.map((name) => [name, manifest.corpora[name.split("-")[0]]])),
      environment: { ...await environment(build), rustBinarySha256: Object.fromEntries(
        await Promise.all(Object.entries(binaries).filter(([name]) => name !== "native").map(async ([name, path]) => [name, await sha256File(path)]))
      ) }, corpora, implementations, correctness,
      knownGaps: Object.fromEntries(Object.entries(manifest.knownGaps).filter(([name]) => implementations.includes(name))),
      agreementGroups: agreementGroups(benchmark.raw),
      ...benchmark,
    };
    await mkdir(resultDir, { recursive: true });
    const stamp = new Date().toISOString().replaceAll(":", "-");
    const jsonPath = join(resultDir, `${stamp}.json`), textPath = join(resultDir, `${stamp}.txt`);
    const text = humanReport(report);
    await writeFile(jsonPath, `${JSON.stringify(report, null, 2)}\n`);
    await writeFile(textPath, text);
    process.stdout.write(text);
    console.log(`JSON: ${jsonPath}`);
  }
} else {
  console.error("usage: ./benchmark/bench.sh setup [--with-progit] | check [--corpus=NAME] [--all] | run [--corpus=NAME] [--all]");
  process.exitCode = 2;
}
