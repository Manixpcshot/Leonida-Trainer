// SPDX-License-Identifier: GPL-3.0-or-later
//! Leonida Trainer setup.
//!
//! One page, top to bottom: pick the launcher folder, install the trainer (bundled build or the
//! newest release), install a few community mods, done. The setup also updates itself from this
//! project's releases.
//!
//! The window is built from plain egui widgets (labels, buttons, text fields, groups) on purpose:
//! egui then owns the layout, so nothing can overlap or run under a button at any window size.
#![cfg_attr(all(not(debug_assertions), windows), windows_subsystem = "windows")]

use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::mpsc::{channel, Receiver, Sender};
use std::time::Duration;

use eframe::egui::{
    self, Color32, FontFamily, FontId, RichText, TextStyle, TextureHandle, TextureOptions,
};

// ---------------------------------------------------------------- constants

/// Logo shown next to the title. Optional: the window still works if it cannot be decoded.
const LOGO_BYTES: &[u8] = include_bytes!("../../assets/logo.png");

/// Written next to the payload by the packaging step; empty when built without a payload.
const PAYLOAD: &[u8] = include_bytes!(concat!(env!(
    "OUT_DIR"
), "/payload_leonida.asi"));
const PAYLOAD_VERSION: &str = include_str!(concat!(
    env!("OUT_DIR"),
    "/payload_version.txt"
));

const VERSION: &str = env!("CARGO_PKG_VERSION");

const REPO: &str = "Manixpcshot/Leonida-Trainer";
const REPO_URL: &str = "https://github.com/Manixpcshot/Leonida-Trainer";
const TRAINER_PREFIX: &str = "LeonidaTrainer-v";
const TRAINER_SUFFIX: &str = "-win64.zip";
const SETUP_PREFIX: &str = "LeonidaTrainer-Setup-v";
const SETUP_SUFFIX: &str = ".exe";
const ASI_LOADER_API: &str = "https://api.github.com/repos/ThirteenAG/Ultimate-ASI-Loader/releases/latest";
const VICEHOOK_REPO: &str = "0x000NULL/vicehook";
const VICEHOOK_PREFIX: &str = "ViceHook-";
const VICEHOOK_SUFFIX: &str = "-windows-x64.zip";
const VC_REDIST_URL: &str = "https://aka.ms/vs/17/release/vc_redist.x64.exe";
const VC_REDIST_PAGE: &str = "https://learn.microsoft.com/cpp/windows/latest-supported-vc-redist";
const USER_AGENT: &str = "LeonidaTrainer-Setup";

const ACCENT: Color32 = Color32::from_rgb(88, 150, 255);
const OK: Color32 = Color32::from_rgb(94, 201, 130);
const WARN: Color32 = Color32::from_rgb(226, 176, 74);
const ERR: Color32 = Color32::from_rgb(232, 106, 116);
const DIM: Color32 = Color32::from_rgb(150, 156, 168);

// ---------------------------------------------------------------- releases

#[derive(Clone, Debug)]
struct Release {
    tag: String,
    name: String,
    url: String,
    size: u64,
}

/// Finds the first asset of the newest release that matches `prefix…suffix`.
fn pick_asset(json: &[u8], prefix: &str, suffix: &str) -> Option<Release> {
    let value: serde_json::Value = serde_json::from_slice(json).ok()?;
    let entries = match value {
        serde_json::Value::Array(items) => items,
        other => vec![other],
    };
    for rel in entries {
        if rel["draft"].as_bool().unwrap_or(false) || rel["prerelease"].as_bool().unwrap_or(false) {
            continue;
        }
        let tag = rel["tag_name"].as_str().unwrap_or_default().to_string();
        for asset in rel["assets"].as_array()? {
            let name = asset["name"].as_str().unwrap_or_default();
            if name.starts_with(prefix) && name.ends_with(suffix) {
                return Some(Release {
                    tag: tag.clone(),
                    name: name.to_string(),
                    url: asset["browser_download_url"].as_str().unwrap_or_default().to_string(),
                    size: asset["size"].as_u64().unwrap_or(0),
                });
            }
        }
    }
    None
}

fn fetch_asset(repo: &str, prefix: &str, suffix: &str) -> Result<Release, String> {
    let latest = format!("https://api.github.com/repos/{repo}/releases/latest");
    if let Ok(bytes) = http_get(&latest) {
        if let Some(rel) = pick_asset(&bytes, prefix, suffix) {
            return Ok(rel);
        }
    }
    let list = http_get(&format!("https://api.github.com/repos/{repo}/releases?per_page=20"))?;
    pick_asset(&list, prefix, suffix)
        .ok_or_else(|| format!("no release with a {prefix}…{suffix} file in {repo}"))
}

fn version_tuple(text: &str) -> (u32, u32, u32) {
    let clean = text.trim().trim_start_matches('v');
    let mut parts = clean.split('.').map(|part| {
        part.chars()
            .take_while(|c| c.is_ascii_digit())
            .collect::<String>()
            .parse::<u32>()
            .unwrap_or(0)
    });
    (
        parts.next().unwrap_or(0),
        parts.next().unwrap_or(0),
        parts.next().unwrap_or(0),
    )
}

fn asset_version(asset: &str, prefix: &str, suffix: &str) -> String {
    asset
        .strip_prefix(prefix)
        .and_then(|s| s.strip_suffix(suffix))
        .unwrap_or_default()
        .to_string()
}

/// Keeps a long error message to one short line for the mods table.
fn short(text: &str) -> String {
    let flat = text.replace('\n', " ").replace('\r', " ");
    if flat.chars().count() <= 52 {
        return flat;
    }
    let mut cut: String = flat.chars().take(50).collect();
    cut.push('…');
    cut
}

fn mb(bytes: u64) -> String {
    if bytes >= 1_048_576 {
        format!("{:.0} MB", bytes as f64 / 1_048_576.0)
    } else if bytes > 0 {
        format!("{:.0} KB", bytes as f64 / 1024.0)
    } else {
        "size unknown".to_string()
    }
}

// ---------------------------------------------------------------- mods catalog

#[derive(Clone, Copy, PartialEq, Eq)]
enum ModMode {
    /// Everything under a `mods/` (or `payload/`) folder goes into the launcher's `mods`.
    IntoMods,
    /// The archive carries its own installer: unpack it to a helper folder and open that folder.
    OwnInstaller,
}

#[derive(Clone, Copy)]
struct ModEntry {
    name: &'static str,
    author: &'static str,
    repo: &'static str,
    prefix: &'static str,
    suffix: &'static str,
    mode: ModMode,
    vicehook: bool,
    blurb: &'static str,
    note: &'static str,
    key: &'static str,
}

/// Community mods that publish a ready-made archive on their own GitHub releases. Nothing is
/// bundled here: the setup downloads the official file and unpacks it the way each mod documents,
/// so the authors stay in control of their files and their licenses.
///
/// To add a mod, add one entry here. `prefix`/`suffix` select the asset inside the release.
const MODS: [ModEntry; 4] = [
    ModEntry {
        name: "GrandTheftMenu",
        author: "APOTHEKKER",
        repo: "APOTHEKKER/GrandTheftMenu",
        prefix: "GTM_v",
        suffix: "_PC-XBOX.zip",
        mode: ModMode::IntoMods,
        vicehook: false,
        blurb: "Menu with vehicles, weapons, money and missions for the Xbox 1.0.2.1 build on Vodka.",
        note: "Installs GTM_Host.dll and mods\\GTM\\plugins\\GTM_PC.asi",
        key: "F5",
    },
    ModEntry {
        name: "Leonida Map Tracker",
        author: "Dimouch-Mod",
        repo: "dimouch-design/Leonida-Map-Tracker",
        prefix: "Leonida-Map-Tracker-",
        suffix: ".zip",
        mode: ModMode::IntoMods,
        vicehook: true,
        blurb: "Collectible markers on the map, auto-ticking, with routes to the nearest one.",
        note: "Needs ViceHook 0.10+ in the same mods folder (VISE also works)",
        key: "N",
    },
    ModEntry {
        name: "Real Car Logos",
        author: "robin00795",
        repo: "robin00795/gta6-real-car-logos",
        prefix: "Vrais-Logos-Voitures-",
        suffix: ".zip",
        mode: ModMode::OwnInstaller,
        vicehook: false,
        blurb: "Real badges on cars and steering wheels, plus real vehicle names in 13 languages.",
        note: "~300 MB · needs ~3 GB free · run its own Installer.bat afterwards",
        key: "-",
    },
    ModEntry {
        name: "Persistent Bodyguard",
        author: "affifuddin-hazam",
        repo: "affifuddin-hazam/persistent-bodyguard",
        prefix: "PersistentBodyguard-v",
        suffix: ".zip",
        mode: ModMode::IntoMods,
        vicehook: true,
        blurb: "Hire up to 7 bodyguards that follow you, take orders and stay hired after a reload.",
        note: "Needs ViceHook 0.10+ in the same mods folder",
        key: "F3",
    },
];

#[derive(Clone, Copy, PartialEq, Eq)]
enum Phase {
    Idle,
    Checking,
    Ready,
    Working,
    Done,
    Failed,
}

struct ModUi {
    phase: Phase,
    version: String,
    size: u64,
    message: String,
}

impl ModUi {
    fn new() -> Self {
        Self {
            phase: Phase::Idle,
            version: String::new(),
            size: 0,
            message: String::new(),
        }
    }
}

// ---------------------------------------------------------------- worker messages

enum Msg {
    Log(String),
    Status(String),
    Progress(f32, String),
    Prereq(bool),
    Release(Result<Release, String>),
    Done(String),
    Failed(String),
    Update(Option<Release>),
    UpdateDone(String),
    UpdateFailed(String),
    ModChecked(usize, Result<Release, String>),
    ModsChecked,
    ModDone(usize, Result<String, String>),
}

// ---------------------------------------------------------------- files and paths

#[derive(Clone, Copy)]
struct Target {
    exists: bool,
    loader: Option<&'static str>,
    exes: usize,
}

fn inspect(path: &str) -> Target {
    let mut out = Target {
        exists: false,
        loader: None,
        exes: 0,
    };
    let trimmed = path.trim();
    if trimmed.is_empty() {
        return out;
    }
    let dir = Path::new(trimmed);
    if !dir.is_dir() {
        return out;
    }
    out.exists = true;
    if let Ok(entries) = std::fs::read_dir(dir) {
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().to_string();
            let lower = name.to_ascii_lowercase();
            if matches!(lower.as_str(), "dinput8.dll" | "winmm.dll" | "version.dll") {
                out.loader = Some(match lower.as_str() {
                    "winmm.dll" => "winmm.dll",
                    "version.dll" => "version.dll",
                    _ => "dinput8.dll",
                });
            }
            if lower.ends_with(".exe") {
                out.exes += 1;
            }
        }
    }
    out
}

/// The folder that holds `mods`. Vodka and MiniXS keep it next to the exe, the Larp family next to
/// `bin`, so a folder picked as `…\bin` steps up one level.
fn launcher_root(path: &str) -> PathBuf {
    let picked = PathBuf::from(path.trim());
    let is_bin = picked
        .file_name()
        .map(|n| n.eq_ignore_ascii_case("bin"))
        .unwrap_or(false);
    match (is_bin, picked.parent()) {
        (true, Some(parent)) => parent.to_path_buf(),
        _ => picked,
    }
}

fn mods_dir(path: &str) -> PathBuf {
    launcher_root(path).join("mods")
}

fn vicehook_present(path: &str) -> bool {
    mods_dir(path).join("ViceHook.dll").is_file()
}

fn data_dir() -> PathBuf {
    std::env::var("LOCALAPPDATA")
        .map(|base| PathBuf::from(base).join("Leonida Trainer"))
        .unwrap_or_else(|_| std::env::temp_dir().join("Leonida Trainer"))
}

fn append_log(line: &str) {
    let dir = data_dir();
    let _ = std::fs::create_dir_all(&dir);
    if let Ok(mut file) = std::fs::OpenOptions::new()
        .create(true)
        .append(true)
        .open(dir.join("setup.log"))
    {
        let _ = writeln!(file, "{line}");
    }
}

fn last_folder() -> Option<String> {
    let text = std::fs::read_to_string(data_dir().join("setup-last-folder.txt")).ok()?;
    let text = text.trim().to_string();
    (!text.is_empty()).then_some(text)
}

fn remember_folder(path: &str) {
    let dir = data_dir();
    let _ = std::fs::create_dir_all(&dir);
    let _ = std::fs::write(dir.join("setup-last-folder.txt"), path.trim());
}

// ---------------------------------------------------------------- network

fn http_get(url: &str) -> Result<Vec<u8>, String> {
    http_get_with_timeout(url, 60)
}

fn http_get_with_timeout(url: &str, seconds: u64) -> Result<Vec<u8>, String> {
    let response = ureq::get(url)
        .set("User-Agent", USER_AGENT)
        .set("Accept", "application/vnd.github+json")
        .timeout(Duration::from_secs(seconds))
        .call()
        .map_err(|e| format!("{url}: {e}"))?;
    let mut buf = Vec::new();
    response
        .into_reader()
        .read_to_end(&mut buf)
        .map_err(|e| format!("{url}: {e}"))?;
    Ok(buf)
}

/// Large files (mod archives, the new setup) get a much bigger budget than the JSON calls.
fn http_download(url: &str) -> Result<Vec<u8>, String> {
    http_get_with_timeout(url, 1800)
}

fn send(tx: &Sender<Msg>, msg: Msg) {
    let _ = tx.send(msg);
}

// ---------------------------------------------------------------- archives

fn open_zip(bytes: &[u8]) -> Result<zip::ZipArchive<std::io::Cursor<&[u8]>>, String> {
    zip::ZipArchive::new(std::io::Cursor::new(bytes)).map_err(|e| format!("not a zip file: {e}"))
}

fn asi_from_zip(bytes: &[u8]) -> Result<Vec<u8>, String> {
    let mut archive = open_zip(bytes)?;
    for index in 0..archive.len() {
        let mut file = archive
            .by_index(index)
            .map_err(|e| format!("broken zip entry: {e}"))?;
        if file.name().to_ascii_lowercase().ends_with("leonidatrainer.asi") {
            let mut out = Vec::new();
            file.read_to_end(&mut out)
                .map_err(|e| format!("could not read the .asi: {e}"))?;
            return Ok(out);
        }
    }
    Err("that archive does not contain LeonidaTrainer.asi".to_string())
}

fn file_from_zip(bytes: &[u8], wanted: &str) -> Result<Vec<u8>, String> {
    let mut archive = open_zip(bytes)?;
    for index in 0..archive.len() {
        let mut file = archive
            .by_index(index)
            .map_err(|e| format!("broken zip entry: {e}"))?;
        let name = file.name().replace('\\', "/");
        let base = name.rsplit('/').next().unwrap_or_default().to_ascii_lowercase();
        if base == wanted.to_ascii_lowercase() {
            let mut out = Vec::new();
            file.read_to_end(&mut out)
                .map_err(|e| format!("could not read {wanted}: {e}"))?;
            return Ok(out);
        }
    }
    Err(format!("the archive does not contain {wanted}"))
}

/// Normalises one archive entry into a relative path, or `None` when it is unsafe to write.
fn safe_relative(raw: &str) -> Option<String> {
    let unified = raw.replace('\\', "/");
    let trimmed = unified.trim_start_matches("./");
    if trimmed.is_empty() {
        return None;
    }
    // Reject absolute paths and anything that could climb out of the destination.
    if trimmed.starts_with('/') || trimmed.contains(':') {
        return None;
    }
    if trimmed.split('/').any(|part| part == "..") {
        return None;
    }
    Some(trimmed.to_string())
}

/// Index of the first path segment equal to `needle` (case-insensitive).
fn segment_position(path: &str, needle: &str) -> Option<(usize, usize)> {
    let mut offset = 0usize;
    for part in path.split('/') {
        let start = offset;
        offset += part.len() + 1;
        if part.eq_ignore_ascii_case(needle) {
            return Some((start, start + part.len() + 1));
        }
    }
    None
}

/// Which part of an archive to unpack.
#[derive(Clone, Copy)]
enum Take {
    /// Every file, keeping the folder structure.
    Everything,
    /// Everything inside a folder called `name`, at any depth (a mod's `mods/` or `payload/`).
    Folder(&'static str),
    /// Only files that sit directly in the archive root.
    RootFiles,
}

/// Writes the part of `bytes` selected by `take` into `dest`. Returns how many files were written.
fn unzip_into(bytes: &[u8], take: Take, dest: &Path) -> Result<usize, String> {
    let mut archive = open_zip(bytes)?;
    std::fs::create_dir_all(dest).map_err(|e| format!("{}: {e}", dest.display()))?;
    let mut written = 0usize;
    for index in 0..archive.len() {
        let mut file = match archive.by_index(index) {
            Ok(file) => file,
            Err(_) => continue,
        };
        if file.is_dir() {
            continue;
        }
        let Some(relative) = safe_relative(file.name()) else {
            continue;
        };
        let rest = match take {
            Take::Everything => relative.clone(),
            Take::Folder(name) => match segment_position(&relative, name) {
                Some((_, end)) => relative.get(end..).unwrap_or_default().to_string(),
                None => continue,
            },
            Take::RootFiles => match relative.contains('/') {
                false => relative.clone(),
                true => continue,
            },
        };
        if rest.is_empty() {
            continue;
        }
        let out = dest.join(rest.replace('/', std::path::MAIN_SEPARATOR_STR));
        if let Some(parent) = out.parent() {
            std::fs::create_dir_all(parent).map_err(|e| format!("{}: {e}", parent.display()))?;
        }
        let mut buf = Vec::new();
        file.read_to_end(&mut buf)
            .map_err(|e| format!("{}: {e}", relative))?;
        std::fs::write(&out, buf).map_err(|e| format!("{}: {e}", out.display()))?;
        written += 1;
    }
    Ok(written)
}

/// Tries the documented layout first (`mods/`, then `payload/`), then the files sitting in the
/// archive root. Never unpacks unrelated folders into somebody's game.
fn unzip_for_mod(bytes: &[u8], dest: &Path) -> Result<(usize, &'static str), String> {
    let mut last_error = String::new();
    for (take, label) in [
        (Take::Folder("mods"), "mods/"),
        (Take::Folder("payload"), "payload/"),
        (Take::RootFiles, "the archive root"),
    ] {
        match unzip_into(bytes, take, dest) {
            Ok(0) => {}
            Ok(count) => return Ok((count, label)),
            Err(e) => last_error = e,
        }
    }
    Err(if last_error.is_empty() {
        "nothing installable inside that archive".to_string()
    } else {
        last_error
    })
}

fn write_asi(dir: &Path, bytes: &[u8], version: &str) -> Result<PathBuf, String> {
    if bytes.is_empty() {
        return Err("this setup was built without a trainer to install".to_string());
    }
    std::fs::create_dir_all(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
    let target = dir.join("LeonidaTrainer.asi");
    if target.is_file() {
        let backup = dir.join("LeonidaTrainer.asi.bak");
        std::fs::copy(&target, &backup).map_err(|e| format!("{}: {e}", backup.display()))?;
    }
    std::fs::write(&target, bytes).map_err(|e| format!("{}: {e}", target.display()))?;
    let _ = std::fs::write(
        dir.join("LeonidaTrainer-version.txt"),
        format!("v{version}\r\n"),
    );
    Ok(target)
}

// ---------------------------------------------------------------- prerequisites

fn vc_runtime_present() -> bool {
    let root = std::env::var("SystemRoot").unwrap_or_else(|_| "C:\\Windows".to_string());
    let system32 = Path::new(&root).join("System32");
    ["vcruntime140.dll", "msvcp140.dll"]
        .iter()
        .all(|dll| system32.join(dll).is_file())
}

fn install_vc_runtime(tx: &Sender<Msg>) -> bool {
    if vc_runtime_present() {
        send(tx, Msg::Log("Visual C++ runtime: already installed".into()));
        return true;
    }
    send(tx, Msg::Status("Installing the Visual C++ runtime…".into()));
    let bytes = match http_download(VC_REDIST_URL) {
        Ok(bytes) => bytes,
        Err(e) => {
            send(tx, Msg::Log(format!("VC++ runtime download failed: {e}")));
            return false;
        }
    };
    let installer = std::env::temp_dir().join("vc_redist.x64.exe");
    if let Err(e) = std::fs::write(&installer, &bytes) {
        send(tx, Msg::Log(format!("{}: {e}", installer.display())));
        return false;
    }
    send(tx, Msg::Log("running vc_redist.x64.exe /install /quiet".into()));
    let ok = std::process::Command::new(&installer)
        .args(["/install", "/quiet", "/norestart"])
        .status()
        .map(|status| status.success())
        .unwrap_or(false);
    let _ = std::fs::remove_file(&installer);
    ok && vc_runtime_present()
}

fn open_in_shell(target: &str) {
    let _ = std::process::Command::new("cmd")
        .args(["/C", "start", "", target])
        .spawn();
}

fn reveal(path: &Path) {
    let _ = std::process::Command::new("explorer").arg(path).spawn();
}

// ---------------------------------------------------------------- app

struct App {
    logo: Option<TextureHandle>,
    path: String,
    target: Target,
    prereq: Option<bool>,
    prereq_busy: bool,
    release: Option<Release>,
    release_error: String,
    release_busy: bool,
    update: Option<Release>,
    update_state: String,
    update_busy: bool,
    close_after_update: bool,
    job: Option<String>,
    progress: f32,
    status: String,
    log: Vec<String>,
    mods: Vec<ModUi>,
    mods_checked: bool,
    rx: Receiver<Msg>,
    tx: Sender<Msg>,
}

impl App {
    fn new(cc: &eframe::CreationContext<'_>) -> Self {
        style(&cc.egui_ctx);
        let (tx, rx) = channel();

        let path = std::env::var("LEONIDATRAINER_DIR")
            .ok()
            .or_else(last_folder)
            .unwrap_or_default();

        let mut app = Self {
            logo: load_png(&cc.egui_ctx, LOGO_BYTES),
            target: inspect(&path),
            path,
            prereq: None,
            prereq_busy: false,
            release: None,
            release_error: String::new(),
            release_busy: false,
            update: None,
            update_state: String::new(),
            update_busy: false,
            close_after_update: false,
            job: None,
            progress: 0.0,
            status: "Ready. Point the setup at your Vodka launcher folder.".into(),
            log: Vec::new(),
            mods: MODS.iter().map(|_| ModUi::new()).collect(),
            mods_checked: false,
            rx,
            tx,
        };

        app.push_log(format!(
            "setup v{VERSION} · bundled trainer v{}",
            PAYLOAD_VERSION.trim()
        ));
        if PAYLOAD.is_empty() {
            app.push_log("this setup has no bundled trainer (built without a payload)".into());
        }
        let ctx = cc.egui_ctx.clone();
        app.check_prereq(&ctx);
        app.check_update(&ctx);
        app.check_mods(&ctx);
        app
    }

    // ------------------------------------------------------------ helpers

    fn push_log(&mut self, line: String) {
        append_log(&line);
        self.log.push(line);
        if self.log.len() > 400 {
            self.log.remove(0);
        }
    }

    fn folder(&self) -> Option<PathBuf> {
        let trimmed = self.path.trim();
        if trimmed.is_empty() || !self.target.exists {
            return None;
        }
        Some(PathBuf::from(trimmed))
    }

    fn refresh_target(&mut self) {
        self.target = inspect(&self.path);
    }

    // ------------------------------------------------------------ background work

    fn check_prereq(&mut self, ctx: &egui::Context) {
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        self.prereq_busy = true;
        std::thread::spawn(move || {
            let ok = install_vc_runtime(&tx);
            send(&tx, Msg::Prereq(ok));
            ctx.request_repaint();
        });
    }

    /// Shows a button in the header when a newer setup is published.
    fn check_update(&mut self, ctx: &egui::Context) {
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        std::thread::spawn(move || {
            let found = fetch_asset(REPO, SETUP_PREFIX, SETUP_SUFFIX)
                .ok()
                .filter(|release| {
                    let theirs = asset_version(&release.name, SETUP_PREFIX, SETUP_SUFFIX);
                    version_tuple(&theirs) > version_tuple(VERSION)
                });
            send(&tx, Msg::Update(found));
            ctx.request_repaint();
        });
    }

    fn check_mods(&mut self, ctx: &egui::Context) {
        if self.mods_checked {
            return;
        }
        self.mods_checked = true;
        for state in &mut self.mods {
            if state.phase == Phase::Idle || state.phase == Phase::Failed {
                state.phase = Phase::Checking;
                state.message.clear();
            }
        }
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        std::thread::spawn(move || {
            for (index, entry) in MODS.iter().enumerate() {
                let found = fetch_asset(entry.repo, entry.prefix, entry.suffix);
                send(&tx, Msg::ModChecked(index, found));
            }
            send(&tx, Msg::ModsChecked);
            ctx.request_repaint();
        });
    }

    fn retry_mods(&mut self, ctx: &egui::Context) {
        self.mods_checked = false;
        self.check_mods(ctx);
    }

    fn check_release(&mut self, ctx: &egui::Context) {
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        self.release_busy = true;
        self.release_error.clear();
        self.status = "Checking GitHub for the newest release…".into();
        std::thread::spawn(move || {
            let found = fetch_asset(REPO, TRAINER_PREFIX, TRAINER_SUFFIX);
            send(&tx, Msg::Release(found));
            ctx.request_repaint();
        });
    }

    fn install_offline(&mut self) {
        let Some(folder) = self.folder() else { return };
        match write_asi(&folder, PAYLOAD, PAYLOAD_VERSION.trim()) {
            Ok(path) => {
                self.push_log(format!("installed the bundled build to {}", path.display()));
                self.status = "Bundled trainer installed. Press F7 in game.".into();
                self.refresh_target();
            }
            Err(e) => {
                self.push_log(format!("offline install failed: {e}"));
                self.status = format!("Offline install failed: {e}");
            }
        }
    }

    fn install_online(&mut self, ctx: &egui::Context) {
        let Some(folder) = self.folder() else { return };
        let Some(release) = self.release.clone() else { return };
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        self.job = Some(format!("Downloading {}", release.name));
        self.progress = 0.05;
        self.status = format!("Downloading {} …", release.name);
        std::thread::spawn(move || {
            let result = (|| -> Result<String, String> {
                send(&tx, Msg::Progress(0.1, "downloading".into()));
                let bytes = http_download(&release.url)?;
                send(&tx, Msg::Progress(0.75, "unpacking".into()));
                let asi = asi_from_zip(&bytes)?;
                let version = release.tag.trim_start_matches('v');
                let path = write_asi(&folder, &asi, version)?;
                Ok(format!("{} installed from {}", path.display(), release.tag))
            })();
            match result {
                Ok(line) => send(&tx, Msg::Done(line)),
                Err(e) => send(&tx, Msg::Failed(format!("online install: {e}"))),
            }
            ctx.request_repaint();
        });
    }

    fn install_asi_loader(&mut self, ctx: &egui::Context) {
        let Some(folder) = self.folder() else { return };
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        self.job = Some("Installing the ASI loader".into());
        self.status = "Fetching Ultimate ASI Loader…".into();
        std::thread::spawn(move || {
            let result = (|| -> Result<String, String> {
                let json = http_get(ASI_LOADER_API)?;
                let value: serde_json::Value =
                    serde_json::from_slice(&json).map_err(|e| format!("bad JSON: {e}"))?;
                let assets = value["assets"]
                    .as_array()
                    .ok_or("the ASI loader release has no files")?;
                let asset = assets
                    .iter()
                    .find(|asset| {
                        let name = asset["name"].as_str().unwrap_or_default().to_ascii_lowercase();
                        name.contains("x64") && name.ends_with(".zip")
                    })
                    .ok_or("the ASI loader release has no x64 zip")?;
                let url = asset["browser_download_url"]
                    .as_str()
                    .ok_or("the ASI loader asset has no download link")?;
                let bytes = http_download(url)?;
                let dll = file_from_zip(&bytes, "dinput8.dll")?;
                let target = folder.join("dinput8.dll");
                if target.is_file() {
                    let _ = std::fs::copy(&target, folder.join("dinput8.dll.bak"));
                }
                std::fs::write(&target, dll).map_err(|e| format!("{}: {e}", target.display()))?;
                Ok(format!("{} written", target.display()))
            })();
            match result {
                Ok(line) => send(&tx, Msg::Done(line)),
                Err(e) => send(&tx, Msg::Failed(format!("ASI loader: {e}"))),
            }
            ctx.request_repaint();
        });
    }

    /// Downloads the official Microsoft installer and runs it with a visible progress window.
    /// Runs on a worker thread: a 25 MB download must never freeze the window.
    fn install_vc_manually(&mut self, ctx: &egui::Context) {
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        self.prereq_busy = true;
        self.status = "Downloading the Visual C++ runtime…".into();
        std::thread::spawn(move || {
            match http_download(VC_REDIST_URL) {
                Ok(bytes) => {
                    let installer = std::env::temp_dir().join("vc_redist.x64.exe");
                    if let Err(e) = std::fs::write(&installer, bytes) {
                        send(&tx, Msg::Failed(format!("{}: {e}", installer.display())));
                    } else {
                        send(&tx, Msg::Log("running vc_redist.x64.exe /install /passive".into()));
                        let _ = std::process::Command::new(&installer)
                            .args(["/install", "/passive", "/norestart"])
                            .status();
                        let _ = std::fs::remove_file(&installer);
                        send(&tx, Msg::Prereq(vc_runtime_present()));
                    }
                }
                Err(e) => send(&tx, Msg::Failed(format!("VC++ runtime: {e}"))),
            }
            ctx.request_repaint();
        });
    }

    /// ViceHook is the loader two of the mods below need. It ships as a zip with `bin/ViceHook.dll`
    /// and `bin/ViceMenu.asi`; both go into the launcher's `mods` folder.
    fn install_vicehook(&mut self, ctx: &egui::Context) {
        let Some(_folder) = self.folder() else { return };
        let mods = mods_dir(&self.path);
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        self.job = Some("Installing ViceHook".into());
        self.status = "Fetching ViceHook from GitHub…".into();
        std::thread::spawn(move || {
            let result = (|| -> Result<String, String> {
                let release = fetch_asset(VICEHOOK_REPO, VICEHOOK_PREFIX, VICEHOOK_SUFFIX)?;
                let bytes = http_download(&release.url)?;
                let dll = file_from_zip(&bytes, "ViceHook.dll")?;
                let menu = file_from_zip(&bytes, "ViceMenu.asi")?;
                std::fs::create_dir_all(&mods)
                    .map_err(|e| format!("{}: {e}", mods.display()))?;
                let target = mods.join("ViceHook.dll");
                if target.is_file() {
                    let _ = std::fs::copy(&target, mods.join("ViceHook.dll.bak"));
                }
                std::fs::write(&target, dll)
                    .map_err(|e| format!("{}: {e}", target.display()))?;
                std::fs::write(mods.join("ViceMenu.asi"), menu)
                    .map_err(|e| format!("{}: {e}", mods.join("ViceMenu.asi").display()))?;
                Ok(format!("{} into {}", release.tag, mods.display()))
            })();
            match result {
                Ok(line) => send(&tx, Msg::Done(format!("ViceHook {line}"))),
                Err(e) => send(&tx, Msg::Failed(format!("ViceHook: {e}"))),
            }
            ctx.request_repaint();
        });
    }

    fn install_mod(&mut self, index: usize, ctx: &egui::Context) {
        let Some(entry) = MODS.get(index).copied() else {
            return;
        };
        let Some(folder) = self.folder() else { return };
        let mods = mods_dir(&self.path);

        self.mods[index].phase = Phase::Working;
        self.mods[index].message = "downloading…".into();
        self.status = format!("Installing {}…", entry.name);
        self.job = Some(entry.name.to_string());
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        std::thread::spawn(move || {
            let result = (|| -> Result<String, String> {
                let release = fetch_asset(entry.repo, entry.prefix, entry.suffix)?;
                let bytes = http_download(&release.url)?;
                match entry.mode {
                    ModMode::IntoMods => {
                        let (count, used) = unzip_for_mod(&bytes, &mods)?;
                        Ok(format!(
                            "{count} files into {} (from {}/{})",
                            mods.display(),
                            release.name,
                            used
                        ))
                    }
                    ModMode::OwnInstaller => {
                        let dest = folder.join("LeonidaTrainer-mods").join(entry.name);
                        let count = unzip_into(&bytes, Take::Everything, &dest)?;
                        if count == 0 {
                            return Err("the archive is empty".to_string());
                        }
                        reveal(&dest);
                        Ok(format!(
                            "{count} files unpacked to {} · run its own installer there",
                            dest.display()
                        ))
                    }
                }
            })();
            send(&tx, Msg::ModDone(index, result));
            ctx.request_repaint();
        });
    }

    fn apply_update(&mut self, ctx: &egui::Context) {
        let Some(release) = self.update.clone() else {
            return;
        };
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        self.update_busy = true;
        self.update_state = "downloading the new setup…".into();
        self.status = format!("Updating the setup to {}…", release.tag);
        std::thread::spawn(move || {
            let result = (|| -> Result<String, String> {
                let current = std::env::current_exe().map_err(|e| format!("current exe: {e}"))?;
                let dir = current
                    .parent()
                    .ok_or("the setup has no folder")?
                    .to_path_buf();
                let staged = dir.join("LeonidaTrainer-Setup.new.exe");
                let bytes = http_download(&release.url)?;
                if bytes.len() < 1_048_576 || !bytes.starts_with(b"MZ") {
                    return Err("the downloaded file is not a Windows program".to_string());
                }
                std::fs::write(&staged, bytes).map_err(|e| {
                    format!(
                        "cannot write next to the setup ({}): {e} — download the new setup by hand",
                        staged.display()
                    )
                })?;

                // The running exe cannot replace itself, so a small script waits for this process
                // to exit, swaps the file and starts the new build.
                let script_path = std::env::temp_dir().join("leonida-setup-swap.cmd");
                let script = format!(
                    "@echo off\r\n\
                     setlocal\r\n\
                     set \"new={new}\"\r\n\
                     set \"cur={cur}\"\r\n\
                     set /a tries=0\r\n\
                     :retry\r\n\
                     move /y \"%new%\" \"%cur%\" >nul 2>&1\r\n\
                     if not exist \"%new%\" goto done\r\n\
                     set /a tries+=1\r\n\
                     if %tries% GEQ 60 goto done\r\n\
                     timeout /t 1 /nobreak >nul\r\n\
                     goto retry\r\n\
                     :done\r\n\
                     start \"\" \"%cur%\"\r\n\
                     del \"%~f0\"\r\n",
                    new = staged.display(),
                    cur = current.display()
                );
                std::fs::write(&script_path, script)
                    .map_err(|e| format!("{}: {e}", script_path.display()))?;
                std::process::Command::new("cmd")
                    .arg("/C")
                    .arg(&script_path)
                    .spawn()
                    .map_err(|e| format!("could not start the swap script: {e}"))?;
                Ok(release.tag.clone())
            })();
            match result {
                Ok(tag) => send(&tx, Msg::UpdateDone(tag)),
                Err(e) => send(&tx, Msg::UpdateFailed(e)),
            }
            ctx.request_repaint();
        });
    }

    fn drain(&mut self, ctx: &egui::Context) {
        while let Ok(msg) = self.rx.try_recv() {
            match msg {
                Msg::Log(line) => self.push_log(line),
                Msg::Status(line) => self.status = line,
                Msg::Progress(fraction, line) => {
                    self.progress = fraction;
                    self.status = line;
                }
                Msg::Prereq(ok) => {
                    self.prereq = Some(ok);
                    self.prereq_busy = false;
                    self.push_log(if ok {
                        "Visual C++ runtime: ready".to_string()
                    } else {
                        "Visual C++ runtime: needs a manual install".to_string()
                    });
                }
                Msg::Release(Ok(release)) => {
                    self.push_log(format!(
                        "newest release: {} ({}, {})",
                        release.tag,
                        release.name,
                        mb(release.size)
                    ));
                    self.status = format!("{} is ready to download.", release.tag);
                    self.release = Some(release);
                    self.release_busy = false;
                }
                Msg::Release(Err(e)) => {
                    self.push_log(format!("release lookup failed: {e}"));
                    self.status = "Could not reach GitHub. Check your connection and retry.".into();
                    self.release_error = e;
                    self.release_busy = false;
                }
                Msg::Done(line) => {
                    self.push_log(line.clone());
                    self.status = line;
                    self.job = None;
                    self.progress = 1.0;
                    self.refresh_target();
                }
                Msg::Failed(error) => {
                    self.push_log(format!("error: {error}"));
                    self.status = error;
                    self.job = None;
                    self.progress = 0.0;
                }
                Msg::Update(found) => {
                    if let Some(release) = found {
                        self.push_log(format!("setup update available: {}", release.tag));
                        self.update = Some(release);
                    }
                }
                Msg::UpdateDone(tag) => {
                    self.update_busy = false;
                    self.update_state = format!("{tag} installed, restarting…");
                    self.close_after_update = true;
                }
                Msg::UpdateFailed(error) => {
                    self.update_busy = false;
                    self.update_state = error.clone();
                    self.push_log(format!("setup update failed: {error}"));
                }
                Msg::ModChecked(index, result) => {
                    if let Some(state) = self.mods.get_mut(index) {
                        match result {
                            Ok(release) => {
                                state.phase = Phase::Ready;
                                state.version = release.tag;
                                state.size = release.size;
                                state.message.clear();
                            }
                            Err(e) => {
                                state.phase = Phase::Failed;
                                state.message = e;
                            }
                        }
                    }
                }
                Msg::ModsChecked => {
                    for state in &mut self.mods {
                        if state.phase == Phase::Checking {
                            state.phase = Phase::Failed;
                            state.message = "no answer from GitHub".into();
                        }
                    }
                }
                Msg::ModDone(index, result) => {
                    let name = MODS.get(index).map(|entry| entry.name).unwrap_or("mod");
                    match result {
                        Ok(line) => {
                            if let Some(state) = self.mods.get_mut(index) {
                                state.phase = Phase::Done;
                                state.message = line.clone();
                            }
                            self.push_log(format!("{name}: {line}"));
                            self.status = format!("{name} installed.");
                        }
                        Err(e) => {
                            if let Some(state) = self.mods.get_mut(index) {
                                state.phase = Phase::Failed;
                                state.message = e.clone();
                            }
                            self.push_log(format!("{name} failed: {e}"));
                            self.status = format!("{name}: {e}");
                        }
                    }
                }
            }
        }
        if self.progress > 0.0 && self.progress < 1.0 {
            ctx.request_repaint_after(Duration::from_millis(150));
        }
        if self.close_after_update {
            ctx.send_viewport_cmd(egui::ViewportCommand::Close);
        }
    }
}

// ---------------------------------------------------------------- look

fn style(ctx: &egui::Context) {
    let mut style = (*ctx.style()).clone();
    style.visuals = egui::Visuals::dark();
    style.visuals.panel_fill = Color32::from_rgb(23, 24, 29);
    style.visuals.window_fill = Color32::from_rgb(23, 24, 29);
    style.visuals.faint_bg_color = Color32::from_rgb(31, 33, 40);
    style.visuals.extreme_bg_color = Color32::from_rgb(15, 16, 20);
    style.visuals.selection.bg_fill = ACCENT.gamma_multiply(0.45);
    style.visuals.hyperlink_color = ACCENT;
    style.visuals.widgets.noninteractive.bg_stroke.color = Color32::from_rgb(48, 50, 58);
    style.visuals.widgets.inactive.bg_fill = Color32::from_rgb(42, 45, 54);
    style.visuals.widgets.inactive.weak_bg_fill = Color32::from_rgb(42, 45, 54);
    style.visuals.widgets.hovered.bg_fill = Color32::from_rgb(58, 62, 74);
    style.visuals.widgets.hovered.weak_bg_fill = Color32::from_rgb(58, 62, 74);
    style.visuals.widgets.active.bg_fill = ACCENT.gamma_multiply(0.65);
    style.spacing.item_spacing = egui::vec2(8.0, 8.0);
    style.spacing.button_padding = egui::vec2(12.0, 6.0);
    style.spacing.interact_size.y = 28.0;
    style.text_styles = [
        (TextStyle::Heading, FontId::new(19.0, FontFamily::Proportional)),
        (TextStyle::Body, FontId::new(14.5, FontFamily::Proportional)),
        (TextStyle::Button, FontId::new(14.0, FontFamily::Proportional)),
        (TextStyle::Small, FontId::new(12.0, FontFamily::Proportional)),
        (TextStyle::Monospace, FontId::new(12.5, FontFamily::Monospace)),
    ]
    .into();
    ctx.set_style(style);
}

fn load_png(ctx: &egui::Context, bytes: &[u8]) -> Option<TextureHandle> {
    let image = image::load_from_memory(bytes).ok()?.to_rgba8();
    let size = [image.width() as usize, image.height() as usize];
    let pixels = egui::ColorImage::from_rgba_unmultiplied(size, image.as_raw());
    Some(ctx.load_texture("logo", pixels, TextureOptions::LINEAR))
}

// ---------------------------------------------------------------- ui

impl App {
    fn header(&mut self, ui: &mut egui::Ui) {
        ui.horizontal(|ui| {
            if let Some(logo) = &self.logo {
                ui.add(egui::Image::new(egui::load::SizedTexture::new(
                    logo.id(),
                    egui::vec2(30.0, 30.0),
                )));
            }
            ui.vertical(|ui| {
                ui.label(RichText::new("Leonida Trainer setup").heading());
                ui.label(
                    RichText::new(format!(
                        "trainer v{} · setup v{VERSION}",
                        PAYLOAD_VERSION.trim()
                    ))
                    .small()
                    .color(DIM),
                );
            });
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if let Some(release) = self.update.clone() {
                    let version = asset_version(&release.name, SETUP_PREFIX, SETUP_SUFFIX);
                    let label = if self.update_busy {
                        "Updating…".to_string()
                    } else {
                        format!("Update setup to v{version}")
                    };
                    let button = egui::Button::new(RichText::new(label).color(Color32::BLACK))
                        .fill(WARN);
                    if ui
                        .add_enabled(!self.update_busy, button)
                        .on_hover_text(self.update_state.clone())
                        .clicked()
                    {
                        let ctx = ui.ctx().clone();
                        self.apply_update(&ctx);
                    }
                }
                if ui
                    .button("GitHub")
                    .on_hover_text(REPO)
                    .clicked()
                {
                    open_in_shell(REPO_URL);
                }
            });
        });
    }

    fn folder_section(&mut self, ui: &mut egui::Ui) {
        ui.label(RichText::new("1 · Game folder").heading());
        ui.label(
            RichText::new(
                "The Vodka launcher folder: the one with the game exe and its .asi loader.",
            )
            .color(DIM),
        );
        ui.add_space(2.0);
        ui.horizontal(|ui| {
            let width = (ui.available_width() - 96.0).max(160.0);
            let response = ui.add(
                egui::TextEdit::singleline(&mut self.path)
                    .desired_width(width)
                    .hint_text("C:\\Vodka\\launchers\\…"),
            );
            if response.changed() {
                self.refresh_target();
            }
            if ui.button("Browse…").clicked() {
                if let Some(folder) = rfd::FileDialog::new()
                    .set_title("Vodka launcher folder")
                    .pick_folder()
                {
                    self.path = folder.display().to_string();
                    self.refresh_target();
                    remember_folder(&self.path);
                }
            }
        });

        ui.add_space(2.0);
        ui.horizontal_wrapped(|ui| {
            let loader = self.target.loader;
            match (self.target.exists, loader) {
                (false, _) if self.path.trim().is_empty() => {
                    ui.label(RichText::new("No folder chosen yet.").color(WARN));
                }
                (false, _) => {
                    ui.label(RichText::new("That folder does not exist.").color(ERR));
                }
                (true, Some(name)) => {
                    ui.label(RichText::new(format!("ASI loader: {name}")).color(OK));
                }
                (true, None) => {
                    ui.label(RichText::new("No ASI loader in this folder yet.").color(WARN));
                }
            }
            match self.prereq {
                Some(true) => {
                    ui.label(RichText::new("· Visual C++ runtime ok").color(OK));
                }
                Some(false) => {
                    ui.label(RichText::new("· Visual C++ runtime missing").color(ERR));
                }
                None => {
                    ui.label(
                        RichText::new(if self.prereq_busy {
                            "· checking the Visual C++ runtime…"
                        } else {
                            "· Visual C++ runtime unknown"
                        })
                        .color(DIM),
                    );
                }
            }
            if vicehook_present(&self.path) {
                ui.label(RichText::new("· ViceHook 0.10+ found").color(OK));
            } else {
                ui.label(RichText::new("· ViceHook not found").color(DIM));
            }
        });

        let loader_missing = self.target.exists && self.target.loader.is_none();
        if loader_missing || self.prereq == Some(false) {
            ui.add_space(2.0);
            ui.horizontal_wrapped(|ui| {
                if loader_missing {
                    if ui
                        .button("Install ASI loader")
                        .on_hover_text("Downloads Ultimate ASI Loader and writes dinput8.dll")
                        .clicked()
                    {
                        let ctx = ui.ctx().clone();
                        self.install_asi_loader(&ctx);
                    }
                }
                if self.prereq == Some(false) {
                    if ui
                        .button("Install Visual C++ runtime")
                        .on_hover_text("Downloads the official Microsoft installer")
                        .clicked()
                    {
                        let ctx = ui.ctx().clone();
                        self.install_vc_manually(&ctx);
                    }
                }
            });
        }
        if self.target.exists && self.target.exes == 0 {
            ui.label(
                RichText::new("Careful: there is no .exe in this folder — is it really the launcher?")
                    .small()
                    .color(WARN),
            );
        }
    }

    fn trainer_section(&mut self, ui: &mut egui::Ui) {
        ui.add_space(6.0);
        ui.label(RichText::new("2 · Trainer").heading());
        let ready = self.target.exists;

        ui.horizontal_wrapped(|ui| {
            if ui
                .add_enabled(ready && !PAYLOAD.is_empty(), egui::Button::new("Install bundled build"))
                .on_hover_text(format!(
                    "Writes the trainer v{} that ships inside this setup",
                    PAYLOAD_VERSION.trim()
                ))
                .clicked()
            {
                self.install_offline();
            }
            ui.label(
                RichText::new(if PAYLOAD.is_empty() {
                    "this setup has no bundled build, use the download".to_string()
                } else {
                    format!("v{} inside this exe · works offline", PAYLOAD_VERSION.trim())
                })
                .small()
                .color(DIM),
            );
        });

        ui.horizontal_wrapped(|ui| {
            let latest = self.release.as_ref().map(|release| release.tag.clone());
            let label = match &latest {
                Some(tag) => format!("Download {tag}"),
                None => "Check newest release".to_string(),
            };
            if ui
                .add_enabled(!self.release_busy, egui::Button::new(label))
                .on_hover_text("Downloads the newest release zip from GitHub")
                .clicked()
            {
                let ctx = ui.ctx().clone();
                if self.release.is_some() {
                    self.install_online(&ctx);
                } else {
                    self.check_release(&ctx);
                }
            }
            if self.release.is_some() && ui.button("Re-check").clicked() {
                let ctx = ui.ctx().clone();
                self.check_release(&ctx);
            }
            let hint = match (&self.release, self.release_busy) {
                (_, true) => "asking GitHub…".to_string(),
                (Some(release), _) => format!(
                    "{} · {} · needs internet",
                    release.tag,
                    mb(release.size)
                ),
                (None, false) if !self.release_error.is_empty() => {
                    "could not reach GitHub".to_string()
                }
                (None, false) => "not checked yet".to_string(),
            };
            ui.label(RichText::new(hint).small().color(DIM));
        });

        if let Some(job) = &self.job {
            ui.add(
                egui::ProgressBar::new(self.progress)
                    .show_percentage()
                    .text(job.clone()),
            );
        }
    }

    fn mods_section(&mut self, ui: &mut egui::Ui) {
        ui.add_space(6.0);
        ui.label(RichText::new("3 · Community mods").heading());
        ui.label(
            RichText::new("Downloaded from each author's own GitHub release into mods\\.")
                .color(DIM),
        );

        let hook = vicehook_present(&self.path);
        if !hook {
            ui.horizontal_wrapped(|ui| {
                ui.label(
                    RichText::new("Two of these need ViceHook 0.10+ in the mods folder.")
                        .small()
                        .color(WARN),
                );
                if ui
                    .add_enabled(self.target.exists, egui::Button::new("Install ViceHook"))
                    .on_hover_text("0x000NULL/vicehook → mods\\ViceHook.dll + mods\\ViceMenu.asi")
                    .clicked()
                {
                    let ctx = ui.ctx().clone();
                    self.install_vicehook(&ctx);
                }
            });
        }

        let mut request: Option<usize> = None;
        egui::Grid::new("mods")
            .num_columns(4)
            .spacing([12.0, 6.0])
            .striped(true)
            .show(ui, |ui| {
                for (index, entry) in MODS.iter().enumerate() {
                    let state = &self.mods[index];
                    let phase = state.phase;
                    let version = if state.version.is_empty() {
                        "—".to_string()
                    } else {
                        format!("{} · {}", state.version, mb(state.size))
                    };
                    let blocked = entry.vicehook && !hook;
                    let ready = self.target.exists
                        && matches!(phase, Phase::Ready | Phase::Done | Phase::Failed)
                        && !blocked
                        && phase != Phase::Working;

                    ui.label(RichText::new(entry.name).strong())
                        .on_hover_text(entry.blurb);
                    ui.label(RichText::new(version).small().color(DIM));
                    let (state_text, color) = match phase {
                        Phase::Idle => ("not checked yet".to_string(), DIM),
                        Phase::Checking => ("checking GitHub…".to_string(), DIM),
                        Phase::Ready => (
                            format!(
                                "ready · {}{}",
                                if entry.key == "-" {
                                    "own installer".to_string()
                                } else {
                                    format!("{} opens it", entry.key)
                                },
                                if blocked { " · needs ViceHook" } else { "" }
                            ),
                            if blocked { WARN } else { OK },
                        ),
                        Phase::Working => ("downloading…".to_string(), WARN),
                        Phase::Done => ("installed".to_string(), OK),
                        Phase::Failed => (short(&state.message), ERR),
                    };
                    ui.label(RichText::new(state_text).small().color(color))
                        .on_hover_text(entry.note);
                    let label = match phase {
                        Phase::Done => "Reinstall",
                        Phase::Failed => "Retry",
                        Phase::Working => "Working…",
                        _ => "Install",
                    };
                    if ui.add_enabled(ready, egui::Button::new(label)).clicked() {
                        request = Some(index);
                    }
                    ui.end_row();
                }
            });

        if let Some(index) = request {
            let ctx = ui.ctx().clone();
            self.install_mod(index, &ctx);
        }
        if self.mods.iter().all(|state| state.phase == Phase::Failed) {
            if ui.button("Try the mod checks again").clicked() {
                let ctx = ui.ctx().clone();
                self.retry_mods(&ctx);
            }
        }
        ui.add_space(2.0);
    }

    fn after_section(&mut self, ui: &mut egui::Ui) {
        ui.add_space(6.0);
        ui.label(RichText::new("4 · After installing").heading());
        ui.label("Start the game through Vodka and press F7 to open the trainer.");
        ui.horizontal_wrapped(|ui| {
            let has_folder = self.target.exists;
            if ui
                .add_enabled(has_folder, egui::Button::new("Open game folder"))
                .clicked()
            {
                if let Some(folder) = self.folder() {
                    reveal(&folder);
                }
            }
            if ui
                .button("Open settings folder")
                .on_hover_text("%LOCALAPPDATA%\\Leonida Trainer\\LeonidaTrainer.ini")
                .clicked()
            {
                let dir = data_dir();
                let _ = std::fs::create_dir_all(&dir);
                reveal(&dir);
            }
            if ui.button("Mods folder").clicked() {
                if let Some(folder) = self.folder() {
                    let mods = folder.join("mods");
                    let _ = std::fs::create_dir_all(&mods);
                    reveal(&mods);
                }
            }
        });

        ui.add_space(4.0);
        egui::CollapsingHeader::new(RichText::new("Log").small().color(DIM))
            .default_open(false)
            .show(ui, |ui| {
                egui::ScrollArea::vertical()
                    .max_height(150.0)
                    .stick_to_bottom(true)
                    .show(ui, |ui| {
                        for line in &self.log {
                            ui.label(RichText::new(line).monospace().small().color(DIM));
                        }
                    });
            });
    }
}

impl eframe::App for App {
    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        self.drain(ctx);

        egui::TopBottomPanel::top("header").show(ctx, |ui| {
            ui.add_space(4.0);
            self.header(ui);
            ui.add_space(4.0);
        });

        egui::TopBottomPanel::bottom("status").show(ctx, |ui| {
            ui.horizontal(|ui| {
                ui.label(RichText::new("Leonida Trainer").small().color(DIM));
                ui.separator();
                let bad = self.status.contains("failed") || self.status.contains("Could not");
                ui.add(
                    egui::Label::new(
                        RichText::new(&self.status).color(if bad {
                            ERR
                        } else {
                            Color32::from_rgb(214, 218, 226)
                        }),
                    )
                    .truncate(),
                );
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    ui.label(RichText::new("GPL-3.0").small().color(DIM));
                });
            });
        });

        egui::CentralPanel::default().show(ctx, |ui| {
            egui::ScrollArea::vertical()
                .auto_shrink([false, false])
                .show(ui, |ui| {
                    ui.set_max_width(760.0);
                    self.folder_section(ui);
                    self.trainer_section(ui);
                    self.mods_section(ui);
                    self.after_section(ui);
                    ui.add_space(12.0);
                });
        });
    }
}

// ---------------------------------------------------------------- entry point

fn main() -> eframe::Result {
    std::panic::set_hook(Box::new(|info| {
        append_log(&format!("panic: {info}"));
    }));

    append_log(&format!("--- setup v{VERSION} started ---"));

    let icon = image::load_from_memory(LOGO_BYTES).ok().map(|image| {
        let rgba = image.to_rgba8();
        let (width, height) = rgba.dimensions();
        egui::IconData {
            rgba: rgba.into_raw(),
            width,
            height,
        }
    });
    let mut viewport = egui::ViewportBuilder::default()
        .with_inner_size([840.0, 640.0])
        .with_min_inner_size([520.0, 420.0])
        .with_title("Leonida Trainer setup")
        .with_resizable(true);
    if let Some(icon) = icon {
        viewport = viewport.with_icon(icon);
    }
    eframe::run_native(
        "Leonida Trainer setup",
        eframe::NativeOptions {
            viewport,
            ..Default::default()
        },
        Box::new(|cc| Ok(Box::new(App::new(cc)))),
    )
}
