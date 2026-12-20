// SPDX-License-Identifier: GPL-3.0-or-later
//! Leonida Trainer setup.
//!
//! Flow: point it at your Vodka launcher folder, then install the trainer either from the build
//! bundled inside this exe (offline) or by downloading the newest release from GitHub (online).
//! A second tab installs a few well-known community mods from their own GitHub releases, and the
//! setup updates itself from this project's releases.
#![cfg_attr(all(not(debug_assertions), windows), windows_subsystem = "windows")]

use std::io::Read;
use std::path::{Path, PathBuf};
use std::sync::mpsc::{channel, Receiver, Sender};
use std::time::Duration;

use eframe::egui::{
    self, Align2, Color32, FontData, FontDefinitions, FontFamily, FontId, Painter, Pos2, Rect, Sense,
    Stroke, TextureHandle, TextureOptions, Vec2,
};

// ---------------------------------------------------------------- embedded assets

const BG_BYTES: &[u8] = include_bytes!("../assets/background.png");
const LOGO_BYTES: &[u8] = include_bytes!("../../assets/logo.png");
const FONT_DISPLAY: &[u8] = include_bytes!("../../tools/fonts/Audiowide.ttf");
const FONT_MONO: &[u8] = include_bytes!("../../tools/fonts/ShareTechMono.ttf");

/// Written next to the exe by the packaging step; empty when built without a payload.
const PAYLOAD: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/payload_leonida.asi"));
const PAYLOAD_VERSION: &str = include_str!(concat!(env!("OUT_DIR"), "/payload_version.txt"));

const REPO: &str = "Manixpcshot/Leonida-Trainer";
const RELEASES_API: &str = "https://api.github.com/repos/Manixpcshot/Leonida-Trainer/releases";
const VC_REDIST_URL: &str = "https://aka.ms/vs/17/release/vc_redist.x64.exe";
const ASI_LOADER_API: &str = "https://api.github.com/repos/ThirteenAG/Ultimate-ASI-Loader/releases/latest";
const USER_AGENT: &str = "LeonidaTrainer-Setup";
const SETUP_ASSET_PREFIX: &str = "LeonidaTrainer-Setup-v";
const SETUP_ASSET_SUFFIX: &str = ".exe";

// ---------------------------------------------------------------- palette

const PINK: Color32 = Color32::from_rgb(255, 42, 133);
const CYAN: Color32 = Color32::from_rgb(65, 200, 255);
const AMBER: Color32 = Color32::from_rgb(255, 196, 77);
const GOOD: Color32 = Color32::from_rgb(126, 236, 176);
const BAD: Color32 = Color32::from_rgb(255, 126, 146);
const TEXT: Color32 = Color32::from_rgb(241, 239, 249);
const DIM: Color32 = Color32::from_rgb(178, 171, 200);
const FAINT: Color32 = Color32::from_rgb(140, 133, 164);

fn display_family() -> FontFamily {
    FontFamily::Name("display".into())
}

fn mono_family() -> FontFamily {
    FontFamily::Name("mono".into())
}

fn display(size: f32) -> FontId {
    FontId::new(size, display_family())
}

fn mono(size: f32) -> FontId {
    FontId::new(size, mono_family())
}

fn body(size: f32) -> FontId {
    FontId::proportional(size)
}

// ---------------------------------------------------------------- release helpers

#[derive(Clone, Debug)]
struct Release {
    tag: String,
    asset_name: String,
    asset_url: String,
    size: u64,
}

fn pick_asset(json: &[u8], prefix: &str, suffix: &str) -> Option<Release> {
    let value: serde_json::Value = serde_json::from_slice(json).ok()?;
    let entries = match value {
        serde_json::Value::Array(items) => items,
        other => vec![other],
    };
    for rel in entries {
        if rel["draft"].as_bool().unwrap_or(false) {
            continue;
        }
        let tag = rel["tag_name"].as_str().unwrap_or_default().to_string();
        if let Some(assets) = rel["assets"].as_array() {
            for asset in assets {
                let name = asset["name"].as_str().unwrap_or_default();
                if name.starts_with(prefix) && name.ends_with(suffix) {
                    return Some(Release {
                        tag: tag.clone(),
                        asset_name: name.to_string(),
                        asset_url: asset["browser_download_url"].as_str().unwrap_or_default().to_string(),
                        size: asset["size"].as_u64().unwrap_or(0),
                    });
                }
            }
        }
    }
    None
}

/// Newest stable release of `repo` that carries an asset matching `prefix…suffix`.
fn fetch_asset(repo: &str, prefix: &str, suffix: &str) -> Result<Release, String> {
    let latest = http_get(&format!("https://api.github.com/repos/{repo}/releases/latest"));
    if let Ok(bytes) = latest {
        if let Some(rel) = pick_asset(&bytes, prefix, suffix) {
            return Ok(rel);
        }
    }
    let list = http_get(&format!("https://api.github.com/repos/{repo}/releases?per_page=20"))?;
    pick_asset(&list, prefix, suffix).ok_or_else(|| format!("no matching asset in {repo}"))
}

fn version_tuple(text: &str) -> (u32, u32, u32) {
    let clean = text.trim_start_matches('v');
    let mut parts = clean.split('.').map(|p| {
        p.chars()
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

// ---------------------------------------------------------------- mods catalog

#[derive(Clone, Copy, PartialEq, Eq)]
enum ModMode {
    /// Entries under `mods/` in the zip go straight into the launcher's `mods` folder.
    ModsFolder,
    /// Entries under `payload/` go into the launcher's `mods` folder (GTM PC package).
    PayloadFolder,
    /// The zip carries its own installer; unpack it into a helper folder and open it.
    ManualInstaller,
}

struct ModEntry {
    name: &'static str,
    author: &'static str,
    repo: &'static str,
    asset_prefix: &'static str,
    asset_suffix: &'static str,
    mode: ModMode,
    blurb: &'static str,
    note: &'static str,
    key: &'static str,
}

/// Community mods that ship a ready-made archive on their own GitHub releases. Nothing is
/// bundled here: the setup downloads the official asset and unpacks it the way each mod
/// documents, so the authors keep control of their files and licenses.
const MODS: [ModEntry; 4] = [
    ModEntry {
        name: "GrandTheftMenu",
        author: "APOTHEKKER",
        repo: "APOTHEKKER/GrandTheftMenu",
        asset_prefix: "GTM_v",
        asset_suffix: "_PC-XBOX.zip",
        mode: ModMode::PayloadFolder,
        blurb: "Full menu for the Xbox 1.0.2.1 build on Vodka/Larp: 325 vehicles, 111 weapons, money, models, missions.",
        note: "Installs GTM_Host.dll + mods\\GTM\\plugins\\GTM_PC.asi",
        key: "F5",
    },
    ModEntry {
        name: "Leonida Map Tracker",
        author: "Dimouch-Mod",
        repo: "dimouch-design/Leonida-Map-Tracker",
        asset_prefix: "Leonida-Map-Tracker-",
        asset_suffix: ".zip",
        mode: ModMode::ModsFolder,
        blurb: "4,000+ collectible markers on the game map, auto-ticks what you find, nearest-item GPS routes.",
        note: "Needs ViceHook 0.10+ (or VISE) in the same mods folder",
        key: "N",
    },
    ModEntry {
        name: "Real Car Logos",
        author: "robin00795",
        repo: "robin00795/gta6-real-car-logos",
        asset_prefix: "Vrais-Logos-Voitures-",
        asset_suffix: ".zip",
        mode: ModMode::ManualInstaller,
        blurb: "Real badges on cars and steering wheels plus 149 real vehicle names in 13 languages.",
        note: "245 MB zip · runs its own Installer.bat · needs ~3 GB free",
        key: "Installer.bat",
    },
    ModEntry {
        name: "Persistent Bodyguard",
        author: "affifuddin-hazam",
        repo: "affifuddin-hazam/persistent-bodyguard",
        asset_prefix: "PersistentBodyguard-v",
        asset_suffix: ".zip",
        mode: ModMode::ModsFolder,
        blurb: "Hire up to 7 bodyguards that follow you, take orders and come back after a reload.",
        note: "Needs ViceHook 0.10+ in the same mods folder",
        key: "F3",
    },
];

impl ModEntry {
    /// Mods that carry their own installer: the setup unpacks them and opens the folder.
    fn manual_install(&self) -> bool {
        matches!(self.mode, ModMode::ManualInstaller)
    }
}

#[derive(Clone, PartialEq, Eq)]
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
    url: String,
}

impl ModUi {
    fn new() -> Self {
        Self {
            phase: Phase::Idle,
            version: String::new(),
            size: 0,
            message: String::new(),
            url: String::new(),
        }
    }
}

// ---------------------------------------------------------------- messages from workers

enum Msg {
    Log(String),
    Status(String),
    Progress(f32, String),
    Prereq(bool),
    Remote(Release),
    Done(String),
    Failed(String),
    Update(Option<Release>),
    UpdateDone(String),
    UpdateFailed(String),
    ModChecked(usize, Result<(String, u64, String), String>),
    ModDone(usize, Result<String, String>),
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Step {
    Pick,
    Install,
    Mods,
}

struct Target {
    exists: bool,
    loader: Option<String>,
    exes: usize,
}

fn inspect(path: &str) -> Target {
    let p = Path::new(path);
    let mut out = Target { exists: p.is_dir(), loader: None, exes: 0 };
    if !out.exists {
        return out;
    }
    if let Ok(entries) = std::fs::read_dir(p) {
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().to_string();
            let lower = name.to_ascii_lowercase();
            if matches!(lower.as_str(), "dinput8.dll" | "winmm.dll" | "version.dll") {
                out.loader = Some(name);
            }
            if lower.ends_with(".exe") {
                out.exes += 1;
            }
        }
    }
    out
}

/// The folder a runner keeps its `mods` folder in. Vodka/MiniXS keep it next to the exe, the
/// LarpCity family next to `bin`, so a pick that lands inside `bin` steps up one level.
fn launcher_root(path: &Path) -> PathBuf {
    let is_bin = path
        .file_name()
        .map(|n| n.eq_ignore_ascii_case("bin"))
        .unwrap_or(false);
    if is_bin {
        if let Some(parent) = path.parent() {
            return parent.to_path_buf();
        }
    }
    path.to_path_buf()
}

fn mods_dir(root: &Path) -> PathBuf {
    root.join("mods")
}

fn vicehook_present(root: &Path) -> bool {
    mods_dir(root).join("ViceHook.dll").is_file()
}

// ---------------------------------------------------------------- networking helpers

fn http_get(url: &str) -> Result<Vec<u8>, String> {
    let response = ureq::get(url)
        .set("User-Agent", USER_AGENT)
        .set("Accept", "application/vnd.github+json")
        .call()
        .map_err(|e| format!("{url}: {e}"))?;
    let mut buf = Vec::new();
    response
        .into_reader()
        .read_to_end(&mut buf)
        .map_err(|e| format!("{url}: {e}"))?;
    Ok(buf)
}

fn send(tx: &Sender<Msg>, msg: Msg) {
    let _ = tx.send(msg);
}

fn asi_from_zip(bytes: &[u8]) -> Result<Vec<u8>, String> {
    let mut archive =
        zip::ZipArchive::new(std::io::Cursor::new(bytes)).map_err(|e| format!("bad zip: {e}"))?;
    for i in 0..archive.len() {
        let mut file = archive.by_index(i).map_err(|e| format!("bad zip entry: {e}"))?;
        let name = file.name().to_ascii_lowercase();
        if name.ends_with("leonidatrainer.asi") {
            let mut out = Vec::new();
            file.read_to_end(&mut out).map_err(|e| format!("read .asi: {e}"))?;
            return Ok(out);
        }
    }
    Err("the archive has no LeonidaTrainer.asi inside".to_string())
}

fn write_asi(dir: &Path, bytes: &[u8], version: &str) -> Result<PathBuf, String> {
    if bytes.is_empty() {
        return Err("the payload is empty".to_string());
    }
    std::fs::create_dir_all(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
    let target = dir.join("LeonidaTrainer.asi");
    if target.exists() {
        let _ = std::fs::copy(&target, dir.join("LeonidaTrainer.asi.bak"));
    }
    std::fs::write(&target, bytes).map_err(|e| format!("{}: {e}", target.display()))?;
    let _ = std::fs::write(dir.join("LeonidaTrainer-version.txt"), format!("v{version}\n"));
    Ok(target)
}

/// Unpacks the entries of `zip_bytes` that live under `strip` (case-insensitive, "" = all) into
/// `dest`, keeping the folder structure. Returns the number of files written.
fn unzip_into(zip_bytes: &[u8], strip: &str, dest: &Path) -> Result<usize, String> {
    let mut archive =
        zip::ZipArchive::new(std::io::Cursor::new(zip_bytes)).map_err(|e| format!("bad zip: {e}"))?;
    std::fs::create_dir_all(dest).map_err(|e| format!("{}: {e}", dest.display()))?;
    let strip = strip.to_ascii_lowercase();
    let mut written = 0usize;
    for i in 0..archive.len() {
        let mut file = match archive.by_index(i) {
            Ok(f) => f,
            Err(_) => continue,
        };
        if file.is_dir() {
            continue;
        }
        let raw = file.name().replace('\\', "/");
        let lower = raw.to_ascii_lowercase();
        let rel = if strip.is_empty() {
            raw.clone()
        } else if lower.starts_with(&strip) {
            raw[strip.len()..].to_string()
        } else {
            continue;
        };
        if rel.is_empty() || rel.contains("..") {
            continue;
        }
        let out = dest.join(rel.replace('/', std::path::MAIN_SEPARATOR_STR));
        if let Some(parent) = out.parent() {
            std::fs::create_dir_all(parent).map_err(|e| format!("{}: {e}", parent.display()))?;
        }
        let mut buf = Vec::new();
        file.read_to_end(&mut buf).map_err(|e| format!("{}: {e}", raw))?;
        std::fs::write(&out, buf).map_err(|e| format!("{}: {e}", out.display()))?;
        written += 1;
    }
    Ok(written)
}

fn vc_runtime_present() -> bool {
    let root = std::env::var("SystemRoot").unwrap_or_else(|_| "C:\\Windows".to_string());
    let sys = Path::new(&root).join("System32");
    ["vcruntime140.dll", "msvcp140.dll"].iter().all(|f| sys.join(f).is_file())
}

fn install_vc_runtime(tx: &Sender<Msg>) -> bool {
    if vc_runtime_present() {
        return true;
    }
    send(tx, Msg::Status("Installing the Visual C++ runtime…".into()));
    let temp = std::env::temp_dir().join("vc_redist.x64.exe");
    let bytes = match http_get(VC_REDIST_URL) {
        Ok(b) => b,
        Err(e) => {
            send(tx, Msg::Log(format!("could not download the VC++ runtime: {e}")));
            return false;
        }
    };
    if let Err(e) = std::fs::write(&temp, &bytes) {
        send(tx, Msg::Log(format!("could not write {}: {e}", temp.display())));
        return false;
    }
    send(tx, Msg::Log("running vc_redist.x64.exe /install /quiet".into()));
    let ok = std::process::Command::new(&temp)
        .args(["/install", "/quiet", "/norestart"])
        .status()
        .map(|s| s.success())
        .unwrap_or(false);
    let _ = std::fs::remove_file(&temp);
    ok && vc_runtime_present()
}

// ---------------------------------------------------------------- app

struct App {
    bg: Option<TextureHandle>,
    logo: Option<TextureHandle>,
    step: Step,
    path: String,
    target: Target,
    prereq: Option<bool>,
    prereq_running: bool,
    release: Option<Release>,
    release_state: &'static str,
    busy: bool,
    progress: f32,
    status: String,
    log: Vec<String>,
    mods: Vec<ModUi>,
    mods_checked: bool,
    update: Option<Release>,
    update_busy: bool,
    update_message: String,
    close_after_update: bool,
    rx: Receiver<Msg>,
    tx: Sender<Msg>,
}

impl App {
    fn new(cc: &eframe::CreationContext<'_>) -> Self {
        install_fonts(&cc.egui_ctx);
        let mut style = (*cc.egui_ctx.style()).clone();
        style.visuals.dark_mode = true;
        style.visuals.override_text_color = Some(TEXT);
        cc.egui_ctx.set_style(style);

        let (tx, rx) = channel();
        let bg = load_png(&cc.egui_ctx, BG_BYTES, "bg");
        let logo = load_png(&cc.egui_ctx, LOGO_BYTES, "logo");

        let mut app = Self {
            bg,
            logo,
            step: Step::Pick,
            path: std::env::var("LEONIDATRAINER_DIR").unwrap_or_default(),
            target: Target { exists: false, loader: None, exes: 0 },
            prereq: None,
            prereq_running: false,
            release: None,
            release_state: "not checked",
            busy: false,
            progress: 0.0,
            status: "Point the setup at your Vodka launcher folder.".into(),
            log: Vec::new(),
            mods: MODS.iter().map(|_| ModUi::new()).collect(),
            mods_checked: false,
            update: None,
            update_busy: false,
            update_message: String::new(),
            close_after_update: false,
            rx,
            tx,
        };
        app.target = inspect(&app.path);
        app.push_log(format!(
            "setup {} · offline payload v{}",
            env!("CARGO_PKG_VERSION"),
            PAYLOAD_VERSION.trim()
        ));
        if PAYLOAD.is_empty() {
            app.push_log("this exe carries no offline payload (built without one)".into());
        }
        app.check_prereq(&cc.egui_ctx);
        app.check_self_update(&cc.egui_ctx);
        app
    }

    fn push_log(&mut self, line: String) {
        self.log.push(line);
        if self.log.len() > 200 {
            self.log.remove(0);
        }
    }

    fn check_prereq(&mut self, ctx: &egui::Context) {
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        self.prereq_running = true;
        std::thread::spawn(move || {
            if vc_runtime_present() {
                send(&tx, Msg::Log("Visual C++ runtime: already installed".into()));
                send(&tx, Msg::Prereq(true));
            } else {
                send(&tx, Msg::Log("Visual C++ runtime: missing, fetching it".into()));
                let ok = install_vc_runtime(&tx);
                send(&tx, Msg::Prereq(ok));
            }
            ctx.request_repaint();
        });
    }

    /// Looks for a newer setup exe in this project's releases. Silent when up to date.
    fn check_self_update(&mut self, ctx: &egui::Context) {
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        std::thread::spawn(move || {
            let found = fetch_asset(REPO, SETUP_ASSET_PREFIX, SETUP_ASSET_SUFFIX)
                .ok()
                .filter(|rel| {
                    version_tuple(&asset_version(&rel.asset_name, SETUP_ASSET_PREFIX, SETUP_ASSET_SUFFIX))
                        > version_tuple(env!("CARGO_PKG_VERSION"))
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
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        std::thread::spawn(move || {
            for (index, entry) in MODS.iter().enumerate() {
                send(&tx, Msg::ModChecked(index, Ok((String::new(), 0, String::new()))));
                let result = fetch_asset(entry.repo, entry.asset_prefix, entry.asset_suffix)
                    .map(|rel| (rel.tag, rel.size, rel.asset_url));
                send(&tx, Msg::ModChecked(index, result));
                ctx.request_repaint();
            }
        });
    }

    fn check_online(&mut self, ctx: &egui::Context) {
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        self.busy = true;
        self.release_state = "checking GitHub…";
        send(&self.tx, Msg::Status("Checking GitHub for the latest release…".into()));
        std::thread::spawn(move || {
            match fetch_asset(REPO, "LeonidaTrainer-v", "-win64.zip") {
                Ok(rel) => send(&tx, Msg::Remote(rel)),
                Err(e) => send(&tx, Msg::Failed(format!("release lookup failed: {e}"))),
            }
            ctx.request_repaint();
        });
    }

    fn install_offline(&mut self) {
        let dir = PathBuf::from(self.path.trim());
        match write_asi(&dir, PAYLOAD, PAYLOAD_VERSION.trim()) {
            Ok(path) => {
                self.push_log(format!("offline build installed: {}", path.display()));
                self.status = "Offline build installed.".into();
            }
            Err(e) => {
                self.push_log(format!("offline install failed: {e}"));
                self.status = "Offline install failed.".into();
            }
        }
    }

    fn install_online(&mut self, ctx: &egui::Context) {
        let Some(rel) = self.release.clone() else { return };
        let dir = PathBuf::from(self.path.trim());
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        self.busy = true;
        send(&self.tx, Msg::Status(format!("Downloading {} …", rel.asset_name)));
        std::thread::spawn(move || {
            send(&tx, Msg::Progress(0.15, "downloading release".into()));
            let zip_bytes = match http_get(&rel.asset_url) {
                Ok(b) => b,
                Err(e) => {
                    send(&tx, Msg::Failed(format!("download failed: {e}")));
                    ctx.request_repaint();
                    return;
                }
            };
            send(&tx, Msg::Progress(0.7, "unpacking".into()));
            match asi_from_zip(&zip_bytes) {
                Ok(asi) => {
                    let version = rel.tag.trim_start_matches('v').to_string();
                    match write_asi(&dir, &asi, &version) {
                        Ok(path) => {
                            send(&tx, Msg::Progress(1.0, "installed".into()));
                            send(&tx, Msg::Done(format!("{} installed from {}", path.display(), rel.tag)));
                        }
                        Err(e) => send(&tx, Msg::Failed(e)),
                    }
                }
                Err(e) => send(&tx, Msg::Failed(e)),
            }
            ctx.request_repaint();
        });
    }

    fn install_loader(&mut self, ctx: &egui::Context) {
        let dir = PathBuf::from(self.path.trim());
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        self.busy = true;
        send(&self.tx, Msg::Status("Fetching Ultimate ASI Loader…".into()));
        std::thread::spawn(move || {
            let result = (|| -> Result<String, String> {
                let json = http_get(ASI_LOADER_API)?;
                let value: serde_json::Value =
                    serde_json::from_slice(&json).map_err(|e| format!("bad JSON: {e}"))?;
                let assets = value["assets"].as_array().ok_or("no assets in the ASI loader release")?;
                let asset = assets
                    .iter()
                    .find(|a| {
                        let n = a["name"].as_str().unwrap_or_default().to_ascii_lowercase();
                        n.contains("x64") && n.ends_with(".zip")
                    })
                    .ok_or("no x64 zip in the ASI loader release")?;
                let url = asset["browser_download_url"].as_str().unwrap_or_default();
                let bytes = http_get(url)?;
                let mut archive =
                    zip::ZipArchive::new(std::io::Cursor::new(bytes)).map_err(|e| format!("bad zip: {e}"))?;
                for i in 0..archive.len() {
                    if let Ok(mut file) = archive.by_index(i) {
                        let name = file.name().to_ascii_lowercase();
                        if name.ends_with("dinput8.dll") {
                            let mut out = Vec::new();
                            file.read_to_end(&mut out).map_err(|e| e.to_string())?;
                            std::fs::write(dir.join("dinput8.dll"), out)
                                .map_err(|e| format!("write dinput8.dll: {e}"))?;
                            return Ok("dinput8.dll installed".to_string());
                        }
                    }
                }
                Err("no dinput8.dll inside the ASI loader archive".to_string())
            })();
            match result {
                Ok(line) => send(&tx, Msg::Done(line)),
                Err(e) => send(&tx, Msg::Failed(format!("ASI loader: {e}"))),
            }
            ctx.request_repaint();
        });
    }

    fn install_mod(&mut self, index: usize, ctx: &egui::Context) {
        let Some(entry) = MODS.get(index) else { return };
        let root = launcher_root(Path::new(self.path.trim()));
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        let repo = entry.repo;
        let prefix = entry.asset_prefix;
        let suffix = entry.asset_suffix;
        let mode = entry.mode;
        let name = entry.name;
        self.mods[index].phase = Phase::Working;
        self.mods[index].message = "downloading…".into();
        self.status = format!("Installing {name}…");
        std::thread::spawn(move || {
            let result = (|| -> Result<String, String> {
                let rel = fetch_asset(repo, prefix, suffix)?;
                let zip_bytes = http_get(&rel.asset_url)?;
                match mode {
                    ModMode::ModsFolder => {
                        let dest = mods_dir(&root);
                        let count = unzip_into(&zip_bytes, "mods/", &dest)?;
                        if count == 0 {
                            return Err("the archive has no mods/ folder inside".to_string());
                        }
                        Ok(format!("{} files into {}", count, dest.display()))
                    }
                    ModMode::PayloadFolder => {
                        let dest = mods_dir(&root);
                        let count = unzip_into(&zip_bytes, "payload/", &dest)?;
                        if count == 0 {
                            return Err("the archive has no payload/ folder inside".to_string());
                        }
                        Ok(format!("{} files into {}", count, dest.display()))
                    }
                    ModMode::ManualInstaller => {
                        let dest = root.join("LeonidaTrainer-mods").join("RealCarLogos");
                        let count = unzip_into(&zip_bytes, "", &dest)?;
                        let _ = std::process::Command::new("explorer").arg(&dest).spawn();
                        Ok(format!(
                            "{} files unpacked · run Installer.bat in {}",
                            count,
                            dest.display()
                        ))
                    }
                }
            })();
            send(&tx, Msg::ModDone(index, result));
            ctx.request_repaint();
        });
    }

    fn apply_self_update(&mut self, ctx: &egui::Context) {
        let Some(rel) = self.update.clone() else { return };
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        self.update_busy = true;
        self.update_message = "downloading the new setup…".into();
        std::thread::spawn(move || {
            let result = (|| -> Result<String, String> {
                let current = std::env::current_exe().map_err(|e| format!("current exe: {e}"))?;
                let dir = current.parent().ok_or("no folder for the setup exe")?.to_path_buf();
                let staged = dir.join("LeonidaTrainer-Setup.new.exe");
                let bytes = http_get(&rel.asset_url)?;
                std::fs::write(&staged, bytes).map_err(|e| format!("{}: {e}", staged.display()))?;
                // Wait for this process to exit, swap the file, then start the new build.
                let script = format!(
                    "timeout /t 2 /nobreak >nul & move /y \"{}\" \"{}\" & start \"\" \"{}\"",
                    staged.display(),
                    current.display(),
                    current.display()
                );
                std::process::Command::new("cmd")
                    .args(["/C", &script])
                    .spawn()
                    .map_err(|e| format!("restart: {e}"))?;
                Ok(rel.tag.clone())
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
                    self.prereq_running = false;
                    self.push_log(if ok {
                        "prerequisites: ready".to_string()
                    } else {
                        "prerequisites: could not be installed automatically".to_string()
                    });
                }
                Msg::Remote(rel) => {
                    self.release_state = "checked";
                    self.push_log(format!("latest release: {} ({})", rel.tag, rel.asset_name));
                    self.release = Some(rel);
                    self.busy = false;
                    self.status = "Latest release found. Press Download & install.".into();
                }
                Msg::Done(line) => {
                    self.push_log(line.clone());
                    self.status = line;
                    self.busy = false;
                    self.progress = 1.0;
                }
                Msg::Failed(err) => {
                    self.push_log(format!("error: {err}"));
                    self.status = err;
                    self.busy = false;
                    self.progress = 0.0;
                }
                Msg::Update(found) => {
                    if let Some(rel) = found {
                        self.push_log(format!("setup update available: {}", rel.tag));
                        self.update = Some(rel);
                    }
                }
                Msg::UpdateDone(tag) => {
                    self.update_busy = false;
                    self.update_message = format!("installed {tag}, restarting…");
                    self.close_after_update = true;
                }
                Msg::UpdateFailed(err) => {
                    self.update_busy = false;
                    self.update_message = err.clone();
                    self.push_log(format!("update failed: {err}"));
                }
                Msg::ModChecked(index, result) => {
                    if index >= self.mods.len() {
                        continue;
                    }
                    match result {
                        Ok((tag, size, url)) if !url.is_empty() => {
                            self.mods[index].phase = Phase::Ready;
                            self.mods[index].version = tag;
                            self.mods[index].size = size;
                            self.mods[index].url = url;
                        }
                        Ok(_) => {
                            if self.mods[index].phase == Phase::Idle {
                                self.mods[index].phase = Phase::Checking;
                            }
                        }
                        Err(e) => {
                            self.mods[index].phase = Phase::Failed;
                            self.mods[index].message = e;
                        }
                    }
                }
                Msg::ModDone(index, result) => {
                    if index >= self.mods.len() {
                        continue;
                    }
                    match result {
                        Ok(line) => {
                            self.mods[index].phase = Phase::Done;
                            self.mods[index].message = line.clone();
                            self.push_log(format!("{}: {line}", MODS[index].name));
                            self.status = format!("{} installed", MODS[index].name);
                        }
                        Err(e) => {
                            self.mods[index].phase = Phase::Failed;
                            self.mods[index].message = e.clone();
                            self.push_log(format!("{} failed: {e}", MODS[index].name));
                            self.status = format!("{} failed: {e}", MODS[index].name);
                        }
                    }
                }
            }
        }
        if self.progress > 0.0 && self.progress < 1.0 {
            ctx.request_repaint_after(Duration::from_millis(120));
        }
        if self.close_after_update {
            ctx.send_viewport_cmd(egui::ViewportCommand::Close);
        }
    }
}

// ---------------------------------------------------------------- text helpers

/// One line of text, vertically centred on `cy` (rows stay aligned whatever the font).
fn line_at(p: &Painter, x: f32, cy: f32, text: &str, font: FontId, color: Color32) {
    p.text(Pos2::new(x, cy), Align2::LEFT_CENTER, text, font, color);
}

fn line_right(p: &Painter, x: f32, cy: f32, text: &str, font: FontId, color: Color32) {
    p.text(Pos2::new(x, cy), Align2::RIGHT_CENTER, text, font, color);
}

fn measure_one(p: &Painter, text: &str, font: &FontId) -> f32 {
    p.layout(text.to_owned(), font.clone(), Color32::WHITE, f32::INFINITY)
        .size()
        .x
}

/// Largest size (down to `min`) that keeps `text` on one line inside `max_w`.
fn fit_font(p: &Painter, text: &str, family: FontFamily, size: f32, min: f32, max_w: f32) -> FontId {
    let mut current = size;
    loop {
        let font = FontId::new(current, family.clone());
        if measure_one(p, text, &font) <= max_w || current <= min {
            return font;
        }
        current = (current - 0.5).max(min);
    }
}

/// Wrapped paragraph trimmed to `max_h`, drawn from the top-left corner. Returns its height.
fn paragraph(
    p: &Painter,
    x: f32,
    top: f32,
    text: &str,
    font: FontId,
    color: Color32,
    width: f32,
    max_h: f32,
) -> f32 {
    let mut current = text.to_owned();
    loop {
        let galley = p.layout(current.clone(), font.clone(), color, width.max(40.0));
        let height = galley.size().y;
        if height <= max_h || current.chars().count() < 14 {
            p.galley(Pos2::new(x, top), galley, color);
            return height;
        }
        match current.rfind(' ') {
            Some(idx) => current.truncate(idx),
            None => current.truncate(current.len().saturating_sub(4)),
        }
        current.push('…');
    }
}

// ---------------------------------------------------------------- drawing

const HEADER_H: f32 = 96.0;
const TABBAR_H: f32 = 52.0;
const FOOTER_H: f32 = 50.0;
const PAD: f32 = 28.0;

fn uv_full() -> Rect {
    Rect::from_min_max(Pos2::ZERO, Pos2::new(1.0, 1.0))
}

fn card(p: &Painter, rect: Rect, accent: Color32) {
    let radius = 16.0;
    p.rect_filled(
        rect.translate(Vec2::new(0.0, 8.0)).expand(1.0),
        radius,
        Color32::from_black_alpha(70),
    );
    p.rect_filled(rect, radius, Color32::from_rgba_unmultiplied(19, 13, 32, 210));
    p.rect_filled(
        Rect::from_min_size(rect.min, Vec2::new(rect.width(), 38.0)),
        radius,
        Color32::from_white_alpha(10),
    );
    p.rect_stroke(rect, radius, Stroke::new(1.0, Color32::from_white_alpha(38)));
    p.rect_stroke(
        rect.expand(1.0),
        radius + 1.0,
        Stroke::new(1.0, accent.gamma_multiply(0.24)),
    );
}

fn chip(p: &Painter, right: f32, center_y: f32, text: &str, accent: Color32) {
    let font = mono(11.5);
    let width = measure_one(p, text, &font) + 22.0;
    let rect = Rect::from_min_size(Pos2::new(right - width, center_y - 11.0), Vec2::new(width, 22.0));
    p.rect_filled(rect, 8.0, Color32::from_white_alpha(16));
    p.rect_stroke(rect, 8.0, Stroke::new(1.0, accent.gamma_multiply(0.45)));
    p.text(rect.center(), Align2::CENTER_CENTER, text, font, accent);
}

fn button(
    ui: &mut egui::Ui,
    rect: Rect,
    label: &str,
    accent: Color32,
    enabled: bool,
    primary: bool,
) -> bool {
    let id = ui.id().with(("btn", label));
    let response = ui.interact(rect, id, Sense::click());
    let hovered = enabled && response.hovered();
    if hovered {
        ui.ctx().set_cursor_icon(egui::CursorIcon::PointingHand);
    }
    let p = ui.painter();
    let radius = 11.0;
    if hovered {
        p.rect_stroke(
            rect.expand(2.0),
            radius + 2.0,
            Stroke::new(4.0, accent.gamma_multiply(0.16)),
        );
    }
    let fill = if !enabled {
        Color32::from_white_alpha(9)
    } else if primary {
        accent.gamma_multiply(if hovered { 0.6 } else { 0.38 })
    } else if hovered {
        Color32::from_white_alpha(40)
    } else {
        Color32::from_white_alpha(22)
    };
    p.rect_filled(rect, radius, fill);
    p.rect_filled(
        Rect::from_min_size(rect.min, Vec2::new(rect.width(), rect.height() * 0.5))
            .shrink2(Vec2::new(1.0, 1.0)),
        radius,
        Color32::from_white_alpha(if enabled { 9 } else { 3 }),
    );
    let border = if !enabled {
        Color32::from_white_alpha(22)
    } else if primary {
        accent.gamma_multiply(0.9)
    } else if hovered {
        accent.gamma_multiply(0.75)
    } else {
        accent.gamma_multiply(0.4)
    };
    p.rect_stroke(rect, radius, Stroke::new(1.0, border));
    let label_font = fit_font(&p, label, display_family(), 12.5, 8.5, rect.width() - 24.0);
    p.text(
        rect.center(),
        Align2::CENTER_CENTER,
        label,
        label_font,
        if enabled { Color32::WHITE } else { Color32::from_white_alpha(110) },
    );
    enabled && response.clicked()
}

fn field(ui: &mut egui::Ui, rect: Rect, text: &mut String) {
    {
        let p = ui.painter();
        p.rect_filled(rect, 11.0, Color32::from_rgba_unmultiplied(8, 5, 14, 225));
        p.rect_stroke(rect, 11.0, Stroke::new(1.0, CYAN.gamma_multiply(0.45)));
    }
    ui.scope(|ui| {
        ui.visuals_mut().extreme_bg_color = Color32::TRANSPARENT;
        ui.visuals_mut().selection.bg_fill = PINK.gamma_multiply(0.6);
        ui.put(
            Rect::from_min_max(rect.min + Vec2::new(14.0, 11.0), rect.max - Vec2::new(14.0, 11.0)),
            egui::TextEdit::singleline(text)
                .frame(false)
                .vertical_align(egui::Align::Center)
                .margin(Vec2::ZERO)
                .hint_text("C:\\Vodka\\launchers\\…")
                .font(mono(15.0)),
        );
    });
}

impl App {
    fn header(&self, ui: &egui::Ui, rect: Rect) {
        let p = ui.painter();
        p.rect_filled(
            Rect::from_min_size(rect.min, Vec2::new(rect.width(), HEADER_H)),
            0.0,
            Color32::from_rgba_unmultiplied(10, 6, 18, 175),
        );
        p.line_segment(
            [Pos2::new(rect.left(), HEADER_H), Pos2::new(rect.right(), HEADER_H)],
            Stroke::new(1.0, PINK.gamma_multiply(0.4)),
        );
        if let Some(logo) = &self.logo {
            let box_ = Rect::from_min_size(Pos2::new(rect.left() + PAD, 18.0), Vec2::splat(60.0));
            p.image(logo.id(), box_, uv_full(), Color32::WHITE);
        }
        line_at(&p, rect.left() + PAD + 76.0, 36.0, "LEONIDA TRAINER", display(26.0), Color32::WHITE);
        line_at(&p, rect.left() + PAD + 76.0, 64.0, "setup · trainer + community mods", mono(13.0), CYAN);
        line_right(
            &p,
            rect.right() - PAD,
            36.0,
            &format!("v{}", env!("CARGO_PKG_VERSION")),
            mono(13.0),
            AMBER,
        );
        line_right(&p, rect.right() - PAD, 64.0, REPO, mono(11.5), FAINT);
    }

    fn tabbar(&mut self, ui: &mut egui::Ui, rect: Rect, top: f32) {
        let y = top + 8.0;
        let tab_w = 168.0;
        let h = 36.0;
        let install = Rect::from_min_size(Pos2::new(rect.left() + PAD, y), Vec2::new(tab_w, h));
        let mods = Rect::from_min_size(
            Pos2::new(install.right() + 10.0, y),
            Vec2::new(tab_w, h),
        );
        let active = self.step;
        if button(ui, install, "INSTALL", CYAN, active != Step::Install, active == Step::Install) {
            self.step = Step::Install;
        }
        if button(ui, mods, "MODS", PINK, active != Step::Mods, active == Step::Mods) {
            self.step = Step::Mods;
            let ctx = ui.ctx().clone();
            self.check_mods(&ctx);
        }

        if let Some(rel) = self.update.clone() {
            let version = asset_version(&rel.asset_name, SETUP_ASSET_PREFIX, SETUP_ASSET_SUFFIX);
            let update = Rect::from_min_size(
                Pos2::new(rect.right() - PAD - 200.0, y),
                Vec2::new(200.0, h),
            );
            let label = if self.update_busy { "UPDATING…".to_string() } else { format!("UPDATE v{version}") };
            if button(ui, update, &label, AMBER, !self.update_busy, true) {
                self.apply_self_update(ui.ctx());
            }
        }
    }

    fn footer(&self, ui: &egui::Ui, rect: Rect) {
        let p = ui.painter();
        let cy = rect.bottom() - 24.0;
        p.line_segment(
            [Pos2::new(rect.left() + PAD, cy - 16.0), Pos2::new(rect.right() - PAD, cy - 16.0)],
            Stroke::new(1.0, Color32::from_white_alpha(16)),
        );
        let credit = "GPL-3.0 · design based on PEVsufferer's VImenu";
        let credit_font = mono(11.5);
        let credit_w = measure_one(&p, credit, &credit_font);
        line_right(&p, rect.right() - PAD, cy, credit, credit_font, FAINT);
        let room = (rect.width() - PAD * 2.0 - credit_w - 24.0).max(80.0);
        let font = fit_font(&p, &self.status, mono_family(), 13.0, 9.5, room);
        line_at(&p, rect.left() + PAD, cy, &self.status, font, TEXT);
    }

    fn path_caption(&self) -> (String, Color32) {
        if self.path.trim().is_empty() {
            return ("Choose the folder to continue.".to_string(), DIM);
        }
        if !self.target.exists {
            return ("That folder does not exist.".to_string(), BAD);
        }
        let (mut text, mut color) = match &self.target.loader {
            Some(loader) => (format!("Folder ok · ASI loader: {loader}"), GOOD),
            None => (
                "Folder ok · no ASI loader yet (the install tab can add one)".to_string(),
                AMBER,
            ),
        };
        if self.target.exes == 0 {
            text.push_str(" · no .exe found here");
            color = AMBER;
        }
        (text, color)
    }

    // ------------------------------------------------------------ pick

    fn pick_screen(&mut self, ui: &mut egui::Ui, area: Rect) {
        const HINT: &str = "Pick the folder that holds the game and its .asi loader (dinput8.dll, \
                            winmm.dll or version.dll). The trainer and any mod you tick are copied \
                            there; nothing else is touched.";
        let card_w = area.width().min(820.0).max(360.0);
        let inner_w = card_w - 64.0;
        self.target = inspect(&self.path);
        let (caption, caption_color) = self.path_caption();
        let hint_font = body(15.0);
        let caption_font = mono(12.5);
        let title_text = "Where is your Vodka launcher?";
        let title_font;
        let hint_h;
        let caption_h;
        {
            let p = ui.painter();
            title_font = fit_font(&p, title_text, display_family(), 21.0, 13.0, inner_w);
            hint_h = p
                .layout(HINT.to_owned(), hint_font.clone(), DIM, inner_w)
                .size()
                .y;
            caption_h = p
                .layout(caption.clone(), caption_font.clone(), caption_color, inner_w)
                .size()
                .y;
        }
        let button_h = 48.0;
        let card_h = 30.0 + 28.0 + 14.0 + hint_h + 22.0 + 48.0 + 12.0 + caption_h + 26.0 + button_h + 30.0;
        let card_rect = Rect::from_center_size(area.center(), Vec2::new(card_w, card_h.min(area.height())));
        let inner = Rect::from_min_max(
            card_rect.min + Vec2::new(32.0, 30.0),
            card_rect.max - Vec2::new(32.0, 30.0),
        );
        {
            let p = ui.painter();
            card(&p, card_rect, PINK);
            line_at(&p, inner.left(), inner.top() + 14.0, title_text, title_font, Color32::WHITE);
        }
        let mut y = inner.top() + 28.0 + 14.0;
        {
            let p = ui.painter();
            y += paragraph(&p, inner.left(), y, HINT, hint_font, DIM, inner.width(), 200.0);
        }
        y += 22.0;
        let field_rect = Rect::from_min_size(Pos2::new(inner.left(), y), Vec2::new(inner.width(), 48.0));
        field(ui, field_rect, &mut self.path);
        self.target = inspect(&self.path);
        y += 48.0 + 12.0;
        {
            let p = ui.painter();
            let (caption, color) = self.path_caption();
            paragraph(&p, inner.left(), y, &caption, caption_font, color, inner.width(), caption_h + 4.0);
        }
        y += caption_h + 26.0;
        let cont = Rect::from_min_size(Pos2::new(inner.right() - 210.0, y), Vec2::new(210.0, button_h));
        let browse = Rect::from_min_size(Pos2::new(cont.left() - 12.0 - 148.0, y), Vec2::new(148.0, button_h));
        if button(ui, browse, "BROWSE", CYAN, true, false) {
            if let Some(dir) = rfd::FileDialog::new()
                .set_title("Vodka launcher folder")
                .pick_folder()
            {
                self.path = dir.display().to_string();
                self.target = inspect(&self.path);
            }
        }
        let ready = self.target.exists;
        if button(ui, cont, "CONTINUE", PINK, ready, true) && ready {
            self.step = Step::Install;
            self.status = "Choose offline or online install.".into();
            self.push_log(format!("install target: {}", self.path.trim()));
        }
        if ready && ui.input(|i| i.key_pressed(egui::Key::Enter)) {
            self.step = Step::Install;
        }
    }

    // ------------------------------------------------------------ install tab

    fn install_tab(&mut self, ui: &mut egui::Ui, area: Rect) {
        let gap = 18.0;
        let left_w = (area.width() * 0.36).clamp(330.0, 430.0);
        let left = Rect::from_min_size(area.min, Vec2::new(left_w, area.height()));
        let right = Rect::from_min_max(
            Pos2::new(left.right() + gap, area.top()),
            Pos2::new(area.right(), area.bottom()),
        );
        self.target_card(ui, left);

        let mut offline_h = 172.0;
        let mut online_h = 186.0;
        let mut next_h = right.height() - gap * 2.0 - offline_h - online_h;
        if next_h < 116.0 {
            let available = (right.height() - gap).max(240.0);
            offline_h = available * 0.46;
            online_h = available - offline_h;
            next_h = 0.0;
        }
        let offline = Rect::from_min_size(right.min, Vec2::new(right.width(), offline_h));
        let online = Rect::from_min_size(
            Pos2::new(right.left(), offline.bottom() + gap),
            Vec2::new(right.width(), online_h),
        );
        self.offline_card(ui, offline);
        self.online_card(ui, online);
        if next_h > 0.0 {
            let next = Rect::from_min_max(
                Pos2::new(right.left(), online.bottom() + gap),
                Pos2::new(right.right(), online.bottom() + gap + next_h),
            );
            self.next_card(ui, next);
        }
    }

    fn target_card(&mut self, ui: &mut egui::Ui, rect: Rect) {
        let inner = rect.shrink2(Vec2::new(24.0, 22.0));
        let mut y = inner.top() + 8.0;
        {
            let p = ui.painter();
            card(&p, rect, CYAN);
            line_at(&p, inner.left(), y, "INSTALL TARGET", display(12.5), CYAN);
        }
        y += 28.0;

        let path_text = if self.path.trim().is_empty() {
            "—".to_string()
        } else {
            self.path.trim().to_string()
        };
        {
            let p = ui.painter();
            y += paragraph(&p, inner.left(), y, &path_text, mono(13.0), TEXT, inner.width(), 56.0);
        }
        y += 16.0;

        let loader = match &self.target.loader {
            Some(name) => (name.clone(), GOOD),
            None => ("missing".to_string(), AMBER),
        };
        let runtime = match (self.prereq, self.prereq_running) {
            (Some(true), _) => ("ready".to_string(), GOOD),
            (Some(false), _) => ("manual install needed".to_string(), BAD),
            (None, true) => ("installing…".to_string(), AMBER),
            (None, false) => ("unknown".to_string(), DIM),
        };
        {
            let p = ui.painter();
            y = status_row(&p, inner.left(), y, inner.width(), "ASI loader", &loader.0, loader.1);
            y = status_row(&p, inner.left(), y, inner.width(), "VC++ runtime", &runtime.0, runtime.1);
            let hook = vicehook_present(&launcher_root(Path::new(self.path.trim())));
            y = status_row(
                &p,
                inner.left(),
                y,
                inner.width(),
                "ViceHook",
                if hook { "present" } else { "not found" },
                if hook { GOOD } else { FAINT },
            );
        }
        y += 12.0;

        if self.target.loader.is_none() {
            let install = Rect::from_min_size(Pos2::new(inner.left(), y), Vec2::new(inner.width(), 38.0));
            if button(ui, install, "INSTALL ASI LOADER", AMBER, !self.busy, false) {
                self.install_loader(ui.ctx());
            }
            y += 38.0 + 10.0;
        }
        let change = Rect::from_min_size(Pos2::new(inner.left(), y), Vec2::new(inner.width(), 36.0));
        if button(ui, change, "CHANGE FOLDER", DIM, !self.busy, false) {
            self.step = Step::Pick;
            self.status = "Pick the launcher folder.".into();
        }
        y += 36.0 + 18.0;

        {
            let p = ui.painter();
            p.line_segment(
                [Pos2::new(inner.left(), y), Pos2::new(inner.right(), y)],
                Stroke::new(1.0, Color32::from_white_alpha(18)),
            );
        }
        y += 16.0;

        if inner.bottom() - y > 58.0 {
            let p = ui.painter();
            line_at(&p, inner.left(), y + 4.0, "LOG", display(11.0), FAINT);
            let lines_top = y + 22.0;
            let line_h = 16.0;
            let max_lines = (((inner.bottom() - lines_top) / line_h).floor() as usize).max(1);
            let clip = p.with_clip_rect(Rect::from_min_max(
                Pos2::new(inner.left(), lines_top),
                Pos2::new(inner.right(), inner.bottom()),
            ));
            let shown: Vec<&String> = self.log.iter().rev().take(max_lines).collect();
            let mut ly =
                inner.bottom() - line_h * (shown.len() as f32 - 0.5).max(0.0);
            for line in shown.iter().rev() {
                let text: &str = line.as_str();
                let font = fit_font(&clip, text, mono_family(), 11.5, 8.5, inner.width());
                clip.text(Pos2::new(inner.left(), ly), Align2::LEFT_CENTER, text, font, FAINT);
                ly += line_h;
            }
        }
    }

    fn offline_card(&mut self, ui: &mut egui::Ui, rect: Rect) {
        const HINT: &str = "Installs the build baked into this exe. No internet needed, and it works \
                            with whatever launcher version you run.";
        let inner = rect.shrink2(Vec2::new(24.0, 20.0));
        let button_h = 46.0;
        let btn = Rect::from_min_size(
            Pos2::new(inner.left(), inner.bottom() - button_h),
            Vec2::new(inner.width(), button_h),
        );
        {
            let p = ui.painter();
            card(&p, rect, PINK);
            line_at(&p, inner.left(), inner.top() + 12.0, "OFFLINE INSTALL", display(15.5), Color32::WHITE);
            chip(&p, inner.right(), inner.top() + 12.0, &format!("payload v{}", PAYLOAD_VERSION.trim()), CYAN);
        }
        let mut y = inner.top() + 34.0;
        {
            let p = ui.painter();
            let room = (btn.top() - 12.0 - y).max(0.0);
            y += paragraph(&p, inner.left(), y, HINT, body(13.5), DIM, inner.width(), room);
            let room = (btn.top() - 12.0 - y).max(0.0);
            if room > 22.0 {
                paragraph(
                    &p,
                    inner.left(),
                    y + 8.0,
                    if PAYLOAD.is_empty() {
                        "This exe was built without a payload, use the online install."
                    } else {
                        "A previous copy is kept as LeonidaTrainer.asi.bak."
                    },
                    mono(11.5),
                    if PAYLOAD.is_empty() { BAD } else { AMBER },
                    inner.width(),
                    room - 8.0,
                );
            }
        }
        let enabled = !PAYLOAD.is_empty() && !self.busy;
        if button(ui, btn, "INSTALL OFFLINE BUILD", PINK, enabled, true) {
            self.install_offline();
        }
    }

    fn online_card(&mut self, ui: &mut egui::Ui, rect: Rect) {
        const HINT: &str = "Downloads the newest release zip from GitHub, pulls the .asi out of it \
                            and installs it exactly like the offline build.";
        let inner = rect.shrink2(Vec2::new(24.0, 20.0));
        let button_h = 46.0;
        let btn_y = inner.bottom() - button_h;
        {
            let p = ui.painter();
            card(&p, rect, CYAN);
            line_at(&p, inner.left(), inner.top() + 12.0, "ONLINE INSTALL", display(15.5), Color32::WHITE);
            let state = match &self.release {
                Some(rel) => format!("{} · {:.1} MB", rel.tag, rel.size as f64 / 1_048_576.0),
                None => format!("not checked ({})", self.release_state),
            };
            chip(&p, inner.right(), inner.top() + 12.0, &state, AMBER);
        }
        let mut y = inner.top() + 34.0;
        {
            let p = ui.painter();
            let room = (btn_y - 26.0 - y).max(0.0);
            paragraph(&p, inner.left(), y, HINT, body(13.5), DIM, inner.width(), room);
        }
        if self.progress > 0.0 {
            let p = ui.painter();
            let bar = Rect::from_min_size(Pos2::new(inner.left(), btn_y - 18.0), Vec2::new(inner.width(), 5.0));
            p.rect_filled(bar, 3.0, Color32::from_white_alpha(26));
            let filled = Rect::from_min_size(
                bar.min,
                Vec2::new(bar.width() * self.progress.clamp(0.0, 1.0), bar.height()),
            );
            p.rect_filled(filled, 3.0, CYAN);
        }
        let check = Rect::from_min_size(Pos2::new(inner.left(), btn_y), Vec2::new(172.0, button_h));
        let go = Rect::from_min_size(
            Pos2::new(check.right() + 12.0, btn_y),
            Vec2::new((inner.right() - (check.right() + 12.0)).max(120.0), button_h),
        );
        if button(ui, check, "CHECK GITHUB", CYAN, !self.busy, false) {
            self.check_online(ui.ctx());
        }
        let can_install = self.release.is_some() && !self.busy;
        if button(ui, go, "DOWNLOAD & INSTALL", PINK, can_install, true) {
            self.install_online(ui.ctx());
        }
    }

    fn next_card(&mut self, ui: &mut egui::Ui, rect: Rect) {
        let inner = rect.shrink2(Vec2::new(24.0, 20.0));
        let open = Rect::from_min_size(
            Pos2::new(inner.right() - 168.0, inner.top()),
            Vec2::new(168.0, 32.0),
        );
        {
            let p = ui.painter();
            card(&p, rect, GOOD);
            line_at(
                &p,
                inner.left(),
                inner.top() + 16.0,
                "AFTER INSTALL",
                display(13.0),
                Color32::WHITE,
            );
        }
        if button(ui, open, "OPEN FOLDER", CYAN, !self.path.trim().is_empty(), false) {
            let _ = std::process::Command::new("explorer").arg(self.path.trim()).spawn();
        }
        let steps = [
            "1   start the game through Vodka",
            "2   press F7 in game to open the trainer",
            "3   settings: %LOCALAPPDATA%\\Leonida Trainer\\",
        ];
        let mut y = inner.top() + 44.0;
        let p = ui.painter();
        for step in steps {
            let room = inner.bottom() - y;
            if room < 16.0 {
                break;
            }
            y += paragraph(&p, inner.left(), y, step, mono(12.0), DIM, inner.width(), room) + 7.0;
        }
    }

    // ------------------------------------------------------------ mods tab

    fn mods_tab(&mut self, ui: &mut egui::Ui, area: Rect) {
        let gap = 16.0;
        let card_w = (area.width() - gap) * 0.5;
        let card_h = (area.height() - gap) * 0.5;
        let root = launcher_root(Path::new(self.path.trim()));
        let hook = vicehook_present(&root);
        let mut install_request = None;
        for (index, entry) in MODS.iter().enumerate() {
            let col = index % 2;
            let row = index / 2;
            let rect = Rect::from_min_size(
                Pos2::new(area.left() + col as f32 * (card_w + gap), area.top() + row as f32 * (card_h + gap)),
                Vec2::new(card_w, card_h),
            );
            let state = &self.mods[index];
            let accent = match state.phase {
                Phase::Done => GOOD,
                Phase::Failed => BAD,
                Phase::Working | Phase::Checking => AMBER,
                _ => CYAN,
            };
            let inner = rect.shrink2(Vec2::new(24.0, 20.0));
            {
                let p = ui.painter();
                card(&p, rect, accent);
                line_at(&p, inner.left(), inner.top() + 12.0, entry.name, display(15.0), Color32::WHITE);
                let version = if state.version.is_empty() {
                    "latest".to_string()
                } else {
                    format!(
                        "{} · {:.0} MB",
                        state.version,
                        state.size as f64 / 1_048_576.0
                    )
                };
                chip(&p, inner.right(), inner.top() + 12.0, &version, accent);
                line_at(
                    &p,
                    inner.left(),
                    inner.top() + 34.0,
                    &format!("by {} · {}", entry.author, entry.repo),
                    mono(11.5),
                    FAINT,
                );
            }
            let mut y = inner.top() + 50.0;
            {
                let p = ui.painter();
                let room = (inner.bottom() - 96.0 - y).max(0.0);
                y += paragraph(&p, inner.left(), y, entry.blurb, body(14.0), DIM, inner.width(), room) + 9.0;
                let room = (inner.bottom() - 92.0 - y).max(0.0);
                if room > 18.0 {
                    paragraph(&p, inner.left(), y, entry.note, mono(12.0), FAINT, inner.width(), room);
                }
                p.line_segment(
                    [
                        Pos2::new(inner.left(), inner.bottom() - 54.0),
                        Pos2::new(inner.right(), inner.bottom() - 54.0),
                    ],
                    Stroke::new(1.0, Color32::from_white_alpha(18)),
                );
            }
            // status line + actions
            let status_font = mono(11.5);
            let btn = Rect::from_min_size(
                Pos2::new(inner.right() - 160.0, inner.bottom() - 40.0),
                Vec2::new(160.0, 40.0),
            );
            {
                let p = ui.painter();
                let (text, color) = match state.phase {
                    Phase::Idle => ("waiting…".to_string(), FAINT),
                    Phase::Checking => ("checking GitHub…".to_string(), AMBER),
                    Phase::Ready => (
                        if entry.manual_install() {
                            "ready · unpacks and opens its installer".to_string()
                        } else {
                            format!("ready to install · {} opens it", entry.key)
                        },
                        GOOD,
                    ),
                    Phase::Done if entry.manual_install() => {
                        ("unpacked · run its installer".to_string(), GOOD)
                    }
                    Phase::Working => ("downloading…".to_string(), AMBER),
                    Phase::Done => ("installed".to_string(), GOOD),
                    Phase::Failed => (state.message.clone(), BAD),
                };
                let room = (inner.right() - btn.left() - 20.0 - inner.left()).max(80.0);
                let font = fit_font(&p, &text, mono_family(), 11.5, 9.0, room);
                line_at(&p, inner.left(), inner.bottom() - 20.0, &text, font, color);
            }
            let needs_hook = matches!(
                entry.repo,
                "dimouch-design/Leonida-Map-Tracker" | "affifuddin-hazam/persistent-bodyguard"
            );
            let ready = matches!(state.phase, Phase::Ready | Phase::Done) && !(needs_hook && !hook);
            let label = match state.phase {
                Phase::Done => "REINSTALL",
                Phase::Failed => "RETRY",
                _ => "INSTALL",
            };
            if button(ui, btn, label, accent, ready || state.phase == Phase::Failed, true) {
                install_request = Some(index);
            }
        }
        if let Some(index) = install_request {
            self.install_mod(index, ui.ctx());
        }
    }
}

impl eframe::App for App {
    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        self.drain(ctx);
        egui::CentralPanel::default()
            .frame(egui::Frame::none())
            .show(ctx, |ui| {
                let rect = ui.max_rect();
                if let Some(bg) = &self.bg {
                    ui.painter().image(bg.id(), rect, uv_full(), Color32::WHITE);
                }
                ui.painter()
                    .rect_filled(rect, 0.0, Color32::from_rgba_unmultiplied(8, 4, 16, 138));
                self.header(ui, rect);
                if self.step != Step::Pick {
                    self.tabbar(ui, rect, HEADER_H);
                }
                let body_top = if self.step == Step::Pick {
                    HEADER_H + 24.0
                } else {
                    HEADER_H + TABBAR_H + 8.0
                };
                let area = Rect::from_min_max(
                    Pos2::new(rect.left() + PAD, body_top),
                    Pos2::new(rect.right() - PAD, rect.bottom() - FOOTER_H),
                );
                match self.step {
                    Step::Pick => self.pick_screen(ui, area),
                    Step::Install => self.install_tab(ui, area),
                    Step::Mods => self.mods_tab(ui, area),
                }
                self.footer(ui, rect);
            });
    }
}

// ---------------------------------------------------------------- small helpers

fn status_row(
    p: &Painter,
    x: f32,
    y: f32,
    width: f32,
    label: &str,
    value: &str,
    color: Color32,
) -> f32 {
    let cy = y + 11.0;
    p.circle_filled(Pos2::new(x + 4.0, cy), 4.0, color);
    line_at(p, x + 16.0, cy, label, mono(12.5), DIM);
    let value_font = fit_font(p, value, mono_family(), 12.5, 9.0, (width * 0.5).max(60.0));
    line_right(p, x + width, cy, value, value_font, color);
    y + 24.0
}

fn install_fonts(ctx: &egui::Context) {
    let mut fonts = FontDefinitions::default();
    fonts
        .font_data
        .insert("display".to_owned(), FontData::from_static(FONT_DISPLAY).into());
    fonts
        .font_data
        .insert("mono".to_owned(), FontData::from_static(FONT_MONO).into());
    fonts
        .families
        .entry(display_family())
        .or_default()
        .push("display".to_owned());
    fonts
        .families
        .entry(mono_family())
        .or_default()
        .push("mono".to_owned());
    ctx.set_fonts(fonts);
}

fn load_png(ctx: &egui::Context, bytes: &[u8], name: &str) -> Option<TextureHandle> {
    let image = image::load_from_memory(bytes).ok()?.to_rgba8();
    let size = [image.width() as usize, image.height() as usize];
    let color = egui::ColorImage::from_rgba_unmultiplied(size, image.as_raw());
    Some(ctx.load_texture(name, color, TextureOptions::LINEAR))
}

// ---------------------------------------------------------------- entry point

fn main() -> eframe::Result {
    let icon = image::load_from_memory(LOGO_BYTES).ok().map(|img| {
        let rgba = img.to_rgba8();
        let (w, h) = rgba.dimensions();
        egui::IconData {
            rgba: rgba.into_raw(),
            width: w,
            height: h,
        }
    });
    let mut viewport = egui::ViewportBuilder::default()
        .with_inner_size([1140.0, 760.0])
        .with_min_inner_size([1020.0, 700.0])
        .with_title("Leonida Trainer Setup")
        .with_resizable(true);
    if let Some(icon) = icon {
        viewport = viewport.with_icon(icon);
    }
    let options = eframe::NativeOptions {
        viewport,
        ..Default::default()
    };
    eframe::run_native(
        "Leonida Trainer Setup",
        options,
        Box::new(|cc| Ok(Box::new(App::new(cc)))),
    )
}
