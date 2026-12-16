import { createHash } from "node:crypto";
import { createReadStream } from "node:fs";
import { mkdir, readFile, readdir, rename, rm, stat, writeFile } from "node:fs/promises";
import { dirname, join, relative, resolve, sep } from "node:path";
import { pipeline } from "node:stream/promises";
import { Readable } from "node:stream";
import { spawn } from "node:child_process";

const root = resolve(dirname(new URL(import.meta.url).pathname), "../..");
const cache = process.env.MAUSMARK_BENCH_CACHE || join(root, ".benchmark-cache");
const manifest = JSON.parse(await readFile(join(root, "benchmark/manifest.json"), "utf8"));

function sha256Bytes(bytes) {
  return createHash("sha256").update(bytes).digest("hex");
}

async function sha256File(path) {
  const hash = createHash("sha256");
  await pipeline(createReadStream(path), hash);
  return hash.digest("hex");
}

function run(command, args, options = {}) {
  return new Promise((resolveRun, reject) => {
    const child = spawn(command, args, { stdio: "inherit", ...options });
    child.on("error", reject);
    child.on("exit", (code) => code === 0 ? resolveRun() : reject(new Error(`${command} exited ${code}`)));
  });
}

async function fetchVerified(name, item, extension = "tar.gz", allowDownload = true) {
  const downloads = join(cache, "downloads");
  await mkdir(downloads, { recursive: true });
  const target = join(downloads, `${name}-${item.commit || item.version}.${extension}`);
  try {
    if (await sha256File(target) === item.sha256) return target;
  } catch {}
  if (!allowDownload) throw new Error(`${name}: verified download is absent; run ./benchmark/bench.sh setup`);
  const response = await fetch(item.url, { redirect: "follow" });
  if (!response.ok || !response.body) throw new Error(`${item.url}: HTTP ${response.status}`);
  const temporary = `${target}.partial-${process.pid}`;
  await pipeline(Readable.fromWeb(response.body), await import("node:fs").then((fs) => fs.createWriteStream(temporary)));
  const actual = await sha256File(temporary);
  if (actual !== item.sha256) {
    await rm(temporary, { force: true });
    throw new Error(`${name}: archive SHA-256 ${actual}, expected ${item.sha256}`);
  }
  await rename(temporary, target);
  return target;
}

async function extractVerified(name, item, allowDownload) {
  const archive = await fetchVerified(name, item, item.url.endsWith(".crate") ? "crate" : "tar.gz", allowDownload);
  const sources = join(cache, "sources");
  const target = join(sources, item.root);
  const marker = join(target, ".mausmark-verified");
  try {
    if ((await readFile(marker, "utf8")).trim() === item.sha256) return target;
  } catch {}
  await mkdir(sources, { recursive: true });
  const listing = await new Promise((resolveList, reject) => {
    let output = "";
    const child = spawn("tar", ["-tzf", archive], { stdio: ["ignore", "pipe", "inherit"] });
    child.stdout.setEncoding("utf8");
    child.stdout.on("data", (chunk) => output += chunk);
    child.on("error", reject);
    child.on("exit", (code) => code === 0 ? resolveList(output.split("\n").filter(Boolean)) : reject(new Error(`tar exited ${code}`)));
  });
  if (!listing.length || listing.some((path) => path.startsWith("/") || path.split("/").includes("..") || path.split("/")[0] !== item.root)) {
    throw new Error(`${name}: unsafe or unexpected archive layout`);
  }
  await rm(target, { recursive: true, force: true });
  await run("tar", ["-xzf", archive, "-C", sources]);
  await writeFile(marker, `${item.sha256}\n`);
  return target;
}

async function regularFiles(base, accept, at = base) {
  const output = [];
  for (const entry of await readdir(at, { withFileTypes: true })) {
    const path = join(at, entry.name);
    if (entry.isDirectory()) output.push(...await regularFiles(base, accept, path));
    else if (entry.isFile() && accept(path)) output.push(relative(base, path).split(sep).join("/"));
  }
  return output;
}

async function fileManifest(base, paths, sort = true) {
  const records = [];
  let bytes = 0;
  const sorted = sort ? [...paths].sort((a, b) => Buffer.from(a).compare(Buffer.from(b))) : [...paths];
  for (const path of sorted) {
    const data = await readFile(join(base, path));
    bytes += data.length;
    records.push(`${sha256Bytes(data)}  ${data.length}  ${path}\n`);
  }
  const text = records.join("");
  return { paths: sorted, text, bytes, sha256: sha256Bytes(text) };
}

function assertEqual(name, actual, expected) {
  if (actual !== expected) throw new Error(`${name}: ${actual}, expected ${expected}`);
}

async function verifySourceFiles(name, item, source) {
  for (const [path, expected] of Object.entries(item.files || {})) {
    assertEqual(`${name}/${path} SHA-256`, await sha256File(join(source, path)), expected);
  }
}

async function verifyCheckedManifest(name, text) {
  const expected = await readFile(join(root, `benchmark/manifests/${name}.txt`), "utf8");
  if (text !== expected) throw new Error(`${name}: selected files differ from checked-in manifest`);
}

async function prepareCorpus(name, item, source, subdir) {
  const files = await regularFiles(source, (path) => {
    const selected = relative(source, path);
    return selected.endsWith(".md") && selected.startsWith(`${subdir}${sep}`);
  });
  const selected = await fileManifest(source, files);
  assertEqual(`${name} files`, files.length, item.fileCount);
  assertEqual(`${name} bytes`, selected.bytes, item.bytes);
  assertEqual(`${name} manifest SHA-256`, selected.sha256, item.manifestSha256);
  await verifyCheckedManifest(name, selected.text);
  const out = join(cache, "corpora", name);
  await mkdir(out, { recursive: true });
  await writeFile(join(out, "files.txt"), selected.paths.map((path) => `${join(source, path)}\n`).join(""));
  await writeFile(join(out, "manifest.txt"), selected.text);
  if (!item.buckets) return;
  const buckets = { small: [], medium: [], large: [] };
  for (const path of selected.paths) {
    const size = (await stat(join(source, path))).size;
    buckets[size <= 4096 ? "small" : size <= 32768 ? "medium" : "large"].push(join(source, path));
  }
  for (const [bucket, paths] of Object.entries(buckets)) {
    assertEqual(`${name} ${bucket} bucket files`, paths.length, item.buckets[bucket]);
    await writeFile(join(out, `${bucket}-files.txt`), paths.map((path) => `${path}\n`).join(""));
  }
}

async function prepareProgit(item, source) {
  const languages = "ar az be ca cs de en eo es es-ni fa fi fr hi hu id it ja ko mk nl no-nb pl pt-br ro ru sr th tr uk vi zh zh-tw".split(" ");
  const all = [];
  for (const language of languages) {
    const paths = await regularFiles(source, (path) => {
      const parts = relative(source, path).split(sep);
      return parts.length === 3 && parts[0] === language && path.endsWith(".markdown");
    });
    all.push(...paths.sort((a, b) => Buffer.from(a).compare(Buffer.from(b))));
  }
  const selected = await fileManifest(source, all, false);
  assertEqual("progit files", all.length, item.fileCount);
  assertEqual("progit source bytes", selected.bytes, item.sourceBytes);
  assertEqual("progit manifest SHA-256", selected.sha256, item.manifestSha256);
  await verifyCheckedManifest("progit", selected.text);
  const output = [Buffer.from("\n")];
  let previousLanguage;
  for (const path of all) {
    const language = path.split("/")[0];
    if (previousLanguage && language !== previousLanguage) {
      const previous = output.at(-1);
      let trailing = 0;
      while (trailing < 3 && previous[previous.length - 1 - trailing] === 10) trailing++;
      if (trailing < 3) output.push(Buffer.from("\n".repeat(3 - trailing)));
    }
    output.push(await readFile(join(source, path)));
    previousLanguage = language;
  }
  const bulk = Buffer.concat(output);
  assertEqual("progit concatenation bytes", bulk.length, item.bytes);
  assertEqual("progit concatenation SHA-256", sha256Bytes(bulk), item.concatenatedSha256);
  const english = all.filter((path) => path.startsWith("en/"));
  const englishManifest = await fileManifest(source, english);
  assertEqual("progit English files", english.length, item.englishFileCount);
  assertEqual("progit English bytes", englishManifest.bytes, item.englishBytes);
  assertEqual("progit English manifest SHA-256", englishManifest.sha256, item.englishManifestSha256);
  const out = join(cache, "corpora/progit");
  await mkdir(out, { recursive: true });
  await writeFile(join(out, "bulk.md"), bulk);
  await writeFile(join(out, "bulk-files.txt"), all.map((path) => `${join(source, path)}\n`).join(""));
  await writeFile(join(out, "english-files.txt"), english.map((path) => `${join(source, path)}\n`).join(""));
  await writeFile(join(out, "manifest.txt"), selected.text);
}

async function prepareRustCrates(download) {
  const vendor = join(cache, "cargo/vendor");
  await mkdir(vendor, { recursive: true });
  const crates = {};
  for (const engine of ["pulldown", "comrak", "ox-content", "ferromark"]) {
    const lock = await readFile(join(root, `benchmark/native/${engine}/Cargo.lock`), "utf8");
    for (const block of lock.split("[[package]]").slice(1)) {
      const field = (name) => new RegExp(`^${name} = "([^"]+)"$`, "m").exec(block)?.[1];
      const source = field("source");
      if (!source) continue;
      const name = field("name"), version = field("version"), checksum = field("checksum");
      if (source !== "registry+https://github.com/rust-lang/crates.io-index" || !name || !version || !/^[a-f0-9]{64}$/.test(checksum || ""))
        throw new Error(`${engine}: unsupported or incomplete Cargo lock entry`);
      const key = `${name}-${version}`;
      if (crates[key] && crates[key].sha256 !== checksum) throw new Error(`${key}: conflicting checksum`);
      crates[key] = { url: `https://static.crates.io/crates/${name}/${key}.crate`, sha256: checksum, root: key };
    }
  }
  for (const [name, item] of Object.entries(crates)) {
    const archive = await fetchVerified(name, {...item, version: name}, "crate", download);
    const target = join(vendor, item.root);
    await rm(target, { recursive: true, force: true });
    await run("tar", ["-xzf", archive, "-C", vendor]);
    await writeFile(join(target, ".cargo-checksum.json"), `${JSON.stringify({ files: {}, package: item.sha256 })}\n`);
  }
  const config = join(cache, "cargo/config.toml");
  await mkdir(dirname(config), { recursive: true });
  await writeFile(config, `[source.crates-io]\nreplace-with = "mausmark-vendor"\n\n[source.mausmark-vendor]\ndirectory = "${vendor.replaceAll("\\", "\\\\")}"\n\n[net]\noffline = true\n`);
}

async function prepareAdapterFixtures() {
  const fixtures = JSON.parse(await readFile(join(root, "benchmark/fixtures/adapter-cases.json"), "utf8"));
  const fixtureDir = join(cache, "corpora/adapter-fixtures");
  await mkdir(fixtureDir, { recursive: true });
  const markdownPaths = [], expectedPaths = [];
  for (let index = 0; index < fixtures.length; index++) {
    const markdown = join(fixtureDir, `${index + 1}-${fixtures[index].name}.md`);
    const expected = join(fixtureDir, `${index + 1}-${fixtures[index].name}.html`);
    await writeFile(markdown, fixtures[index].markdown);
    await writeFile(expected, fixtures[index].html);
    markdownPaths.push(markdown);
    expectedPaths.push(expected);
  }
  await writeFile(join(fixtureDir, "markdown-files.txt"), `${markdownPaths.join("\n")}\n`);
  await writeFile(join(fixtureDir, "expected-files.txt"), `${expectedPaths.join("\n")}\n`);
}

export async function verifySetup({ download = false, progit = false } = {}) {
  if (download) await mkdir(cache, { recursive: true });
  const sourcePaths = {};
  for (const [name, item] of Object.entries(manifest.dependencies)) {
    sourcePaths[name] = await extractVerified(name, item, download);
    await verifySourceFiles(name, item, sourcePaths[name]);
  }
  for (const name of ["curl", "tldr"]) {
    const item = manifest.corpora[name];
    const source = await extractVerified(name, item, download);
    await prepareCorpus(name, item, source, name === "curl" ? "docs" : "pages");
  }
  if (progit) {
    const item = manifest.corpora.progit;
    await prepareProgit(item, await extractVerified("progit", item, download));
  }
  const spec = manifest.corpora.commonmark;
  const specPath = await fetchVerified("commonmark", spec, "json", download);
  const examples = JSON.parse(await readFile(specPath, "utf8"));
  assertEqual("CommonMark examples", examples.length, spec.examples);
  const commonmark = join(cache, "corpora/commonmark");
  const exampleDir = join(commonmark, "examples");
  await mkdir(exampleDir, { recursive: true });
  const markdownPaths = [], expectedPaths = [];
  for (const example of examples) {
    const markdown = join(exampleDir, `${example.example}.md`);
    const expected = join(exampleDir, `${example.example}.html`);
    await writeFile(markdown, example.markdown);
    await writeFile(expected, example.html);
    markdownPaths.push(markdown);
    expectedPaths.push(expected);
  }
  await writeFile(join(commonmark, "markdown-files.txt"), `${markdownPaths.join("\n")}\n`);
  await writeFile(join(commonmark, "expected-files.txt"), `${expectedPaths.join("\n")}\n`);
  await writeFile(join(commonmark, "spec.json"), await readFile(specPath));
  await prepareAdapterFixtures();
  await prepareRustCrates(download);
  return { root, cache, manifest, sourcePaths };
}

if (process.argv[1] && resolve(process.argv[1]) === resolve(new URL(import.meta.url).pathname)) {
  const progit = process.argv.includes("--with-progit");
  console.error("Fetching pinned benchmark sources and permissively licensed corpora.");
  if (progit) console.error("Pro Git is CC BY-NC-SA 3.0 and is fetched only for local benchmark use.");
  await verifySetup({ download: true, progit });
  console.log(`Benchmark cache ready: ${cache}`);
}
