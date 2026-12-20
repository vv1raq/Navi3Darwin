//! Lightweight trace/dump recorder for HW bring-up debugging.
//!
//! Records PM4 submissions and firmware load metadata as JSON Lines (one object per line).
//! The format is intentionally simple and dependency-free so it works in bring-up builds.

use std::fs::{File, OpenOptions};
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::sync::{Mutex, OnceLock};
use std::time::{SystemTime, UNIX_EPOCH};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TraceKind {
    Submit,
    Firmware,
    RingWait,
    Event,
    Error,
}

impl TraceKind {
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Submit => "submit",
            Self::Firmware => "firmware",
            Self::RingWait => "ring_wait",
            Self::Event => "event",
            Self::Error => "error",
        }
    }
}

#[derive(Clone, Debug)]
pub struct TraceRecord {
    pub kind: TraceKind,
    pub message: String,
    pub fields: Vec<(String, String)>,
}

impl TraceRecord {
    pub fn new(kind: TraceKind, message: impl Into<String>) -> Self {
        Self { kind, message: message.into(), fields: Vec::new() }
    }
    pub fn field(mut self, k: impl Into<String>, v: impl ToString) -> Self {
        self.fields.push((k.into(), v.to_string()));
        self
    }
}

pub struct TraceSink {
    path: PathBuf,
    file: Mutex<File>,
}

impl TraceSink {
    pub fn open(path: impl AsRef<Path>) -> io::Result<Self> {
        let path = path.as_ref().to_path_buf();
        let file = OpenOptions::new().create(true).append(true).open(&path)?;
        Ok(Self { path, file: Mutex::new(file) })
    }

    pub fn path(&self) -> &Path { &self.path }

    pub fn record(&self, rec: &TraceRecord) -> io::Result<()> {
        let ts_ms = SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_millis();
        let mut line = String::new();
        line.push('{');
        push_json_str(&mut line, "ts_ms");
        line.push(':');
        line.push_str(&ts_ms.to_string());
        line.push(',');
        push_json_str(&mut line, "kind");
        line.push(':');
        push_json_str(&mut line, rec.kind.as_str());
        line.push(',');
        push_json_str(&mut line, "msg");
        line.push(':');
        push_json_str(&mut line, &rec.message);
        for (k, v) in &rec.fields {
            line.push(',');
            push_json_str(&mut line, k);
            line.push(':');
            push_json_str(&mut line, v);
        }
        line.push_str("}\n");
        let mut f = self.file.lock().unwrap_or_else(|e| e.into_inner());
        f.write_all(line.as_bytes())?;
        f.flush()
    }
}

fn push_json_str(out: &mut String, s: &str) {
    out.push('"');
    for c in s.chars() {
        match c {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if c.is_control() => out.push_str(&format!("\\u{:04x}", c as u32)),
            c => out.push(c),
        }
    }
    out.push('"');
}

static GLOBAL_TRACE: OnceLock<Option<TraceSink>> = OnceLock::new();

/// Install a global trace sink from `RDNA3_TRACE` env var (path). No-op if unset/invalid.
pub fn init_from_env() {
    let _ = GLOBAL_TRACE.get_or_init(|| {
        let path = std::env::var_os("RDNA3_TRACE")?;
        match TraceSink::open(PathBuf::from(path)) {
            Ok(s) => Some(s),
            Err(_) => None,
        }
    });
}

/// Record to the global trace sink if configured.
pub fn record(rec: TraceRecord) {
    init_from_env();
    if let Some(Some(sink)) = GLOBAL_TRACE.get() {
        let _ = sink.record(&rec);
    }
}

/// Dump PM4 dwords as a hex string (compact, for trace fields).
pub fn pm4_hex(dw: &[u32]) -> String {
    let mut out = String::with_capacity(dw.len() * 9);
    for (i, w) in dw.iter().enumerate() {
        if i > 0 { out.push(' '); }
        out.push_str(&format!("{w:08x}"));
    }
    out
}

/// Dump bytes as hex (truncated).
pub fn bytes_hex(bytes: &[u8], max: usize) -> String {
    let n = bytes.len().min(max);
    let mut out = String::with_capacity(n * 2 + 16);
    for b in &bytes[..n] { out.push_str(&format!("{b:02x}")); }
    if bytes.len() > n { out.push_str("..."); }
    out
}

/// Write a binary PM4 dump file (raw dwords, little-endian).
pub fn write_pm4_dump(path: impl AsRef<Path>, dwords: &[u32]) -> io::Result<()> {
    let mut f = File::create(path)?;
    for &dw in dwords {
        f.write_all(&dw.to_le_bytes())?;
    }
    Ok(())
}

/// Write a PM4 text dump (one dword per line with index).
pub fn write_pm4_text_dump(path: impl AsRef<Path>, dwords: &[u32]) -> io::Result<()> {
    let mut f = File::create(path)?;
    for (i, &dw) in dwords.iter().enumerate() {
        writeln!(f, "{i:04}: 0x{dw:08x}")?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pm4_hex_formats() {
        assert_eq!(pm4_hex(&[0xC0001000, 0xdeadbeef]), "c0001000 deadbeef");
    }

    #[test]
    fn bytes_hex_truncates() {
        assert_eq!(bytes_hex(&[1, 2, 3, 4], 3), "010203...");
    }

    #[test]
    fn record_json_lines() {
        let dir = std::env::temp_dir();
        let path = dir.join(format!("rdna3-trace-test-{}.jsonl", std::process::id()));
        let sink = TraceSink::open(&path).unwrap();
        sink.record(&TraceRecord::new(TraceKind::Submit, "submit pm4").field("ring", 0u32).field("dwords", 8u32)).unwrap();
        let s = std::fs::read_to_string(&path).unwrap();
        assert!(s.contains("\"kind\":\"submit\""));
        assert!(s.contains("\"ring\":\"0\""));
        assert!(s.contains("\"msg\":\"submit pm4\""));
        let _ = std::fs::remove_file(path);
    }
}
