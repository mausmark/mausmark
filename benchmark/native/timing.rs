// Pass timing shared by the Rust runners; the C runner mirrors it in runner.c.
//
// Warm-up runs whole passes until at least WARM_SECONDS of timed work, so the
// CPU cluster has ramped to its sustained clock and caches and predictors are
// warm before calibration. One pass of a small corpus takes well under 1 ms.
const WARM_SECONDS: f64 = 0.05;

struct Passes {
    iterations: usize,
    sum: f64,
    p10: f64,
    median: f64,
    p90: f64,
}

// `pass(timed)` runs one pass and returns its timed seconds; `timed` is false
// during warm-up, so callers accumulate side results only for timed passes.
fn timed_passes(target: f64, mut pass: impl FnMut(bool) -> Result<f64, String>) -> Result<Passes, String> {
    let (mut warm, mut warm_passes) = (0.0, 0usize);
    while warm_passes == 0 || warm < WARM_SECONDS {
        warm += pass(false)?;
        warm_passes += 1;
    }
    let per_pass = warm / warm_passes as f64;
    let iterations = if per_pass > 0.0 { (target / per_pass).floor() as usize + 1 } else { 1 };
    let mut seconds = Vec::with_capacity(iterations);
    for _ in 0..iterations {
        seconds.push(pass(true)?);
    }
    let sum = seconds.iter().sum();
    seconds.sort_by(f64::total_cmp);
    let at = |q: f64| seconds[((seconds.len() - 1) as f64 * q).round() as usize];
    Ok(Passes { iterations, sum, p10: at(0.1), median: at(0.5), p90: at(0.9) })
}

// A process's throughput comes from its median pass, which a one-off
// interruption inside the process cannot move; the mean stays alongside it.
fn throughput_json(passes: &Passes, bytes: usize, documents: usize) -> String {
    let mib = bytes as f64 / 1048576.0;
    format!(
        "\"seconds\":{:.9},\"mibPerSecond\":{:.3},\"meanMiBPerSecond\":{:.3},\"documentsPerSecond\":{:.3},\"passSeconds\":{{\"p10\":{:.9},\"median\":{:.9},\"p90\":{:.9}}}",
        passes.sum, mib / passes.median, mib * passes.iterations as f64 / passes.sum,
        documents as f64 / passes.median, passes.p10, passes.median, passes.p90
    )
}

// One record of the `html-dump` mode: decimal length, newline, bytes.
fn write_html_record(out: &mut impl std::io::Write, html: &str) -> Result<(), String> {
    write!(out, "{}\n", html.len()).and_then(|_| out.write_all(html.as_bytes())).map_err(|e| e.to_string())
}
