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
    self, Align2, Color32, FontFamily, FontId, Pos2, Rect, RichText, TextStyle, TextureHandle,
    TextureOptions,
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

/// The UI typeface: Inter, subset to Latin + the symbols the setup prints. Three static faces, so
/// headings and buttons can be a real weight instead of the same thin default everywhere.
const FONT_REGULAR: &[u8] = include_bytes!("../../tools/fonts/Inter-Regular.ttf");
const FONT_MEDIUM: &[u8] = include_bytes!("../../tools/fonts/Inter-Medium.ttf");
const FONT_SEMIBOLD: &[u8] = include_bytes!("../../tools/fonts/Inter-SemiBold.ttf");

/// One square picture per mod, in `MODS` order: dark navy tiles with the mod's own subject, so the
/// mods step looks right with no internet at all.
const MOD_ART: [&[u8]; 4] = [
    include_bytes!("../../assets/mods/grandtheftmenu.png"),
    include_bytes!("../../assets/mods/leonida-map-tracker.png"),
    include_bytes!("../../assets/mods/real-car-logos.png"),
    include_bytes!("../../assets/mods/persistent-bodyguard.png"),
];

const ACCENT: Color32 = Color32::from_rgb(96, 156, 255);
const PRIMARY: Color32 = Color32::from_rgb(46, 98, 222);
const PRIMARY_HOVER: Color32 = Color32::from_rgb(62, 118, 240);
const OK: Color32 = Color32::from_rgb(104, 214, 142);
const WARN: Color32 = Color32::from_rgb(238, 186, 88);
const ERR: Color32 = Color32::from_rgb(240, 118, 128);
const TEXT: Color32 = Color32::from_rgb(240, 243, 250);
const BODY: Color32 = Color32::from_rgb(190, 197, 212);
const DIM: Color32 = Color32::from_rgb(164, 172, 188);
const SLATE: Color32 = Color32::from_rgb(40, 47, 67);
const SLATE_HOVER: Color32 = Color32::from_rgb(56, 66, 94);
const SLATE_ACTIVE: Color32 = Color32::from_rgb(70, 84, 120);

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
    tint: Color32,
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
        tint: Color32::from_rgb(88, 150, 255),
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
        tint: Color32::from_rgb(96, 208, 184),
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
        tint: Color32::from_rgb(176, 140, 255),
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
        tint: Color32::from_rgb(226, 176, 74),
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

/// Thumbnail for one mod row: the picture when it could be fetched, otherwise the caller draws the
/// author's initials on a coloured tile, so a row never looks broken.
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
    FixLine(String),
    FixDone(String),
}

// ---------------------------------------------------------------- files and paths

/// The pages of the wizard, in order. One decision per page: a page that asks for two things is a
/// page people skip past.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Step {
    Folder,
    Checks,
    Trainer,
    Mods,
    Done,
}

impl Step {
    const ALL: [Step; 5] = [Step::Folder, Step::Checks, Step::Trainer, Step::Mods, Step::Done];

    fn index(self) -> usize {
        match self {
            Step::Folder => 0,
            Step::Checks => 1,
            Step::Trainer => 2,
            Step::Mods => 3,
            Step::Done => 4,
        }
    }

    fn from_index(index: usize) -> Self {
        match index {
            1 => Step::Checks,
            2 => Step::Trainer,
            3 => Step::Mods,
            4 => Step::Done,
            _ => Step::Folder,
        }
    }

    fn label(self) -> &'static str {
        match self {
            Step::Folder => "Folder",
            Step::Checks => "Checks",
            Step::Trainer => "Trainer",
            Step::Mods => "Mods",
            Step::Done => "Done",
        }
    }
}

#[derive(Clone)]
struct Target {
    exists: bool,
    loader: Option<&'static str>,
    exes: usize,
    /// A subfolder that holds a `.exe` while the picked folder has none: some launchers keep
    /// everything in `bin\` or in one named launcher folder.
    child: Option<String>,
}

fn scan_folder(dir: &Path, loader: &mut Option<&'static str>, exes: &mut usize) {
    let Ok(entries) = std::fs::read_dir(dir) else {
        return;
    };
    for entry in entries.flatten() {
        let name = entry.file_name().to_string_lossy().to_string();
        let lower = name.to_ascii_lowercase();
        if matches!(lower.as_str(), "dinput8.dll" | "winmm.dll" | "version.dll") {
            *loader = Some(match lower.as_str() {
                "winmm.dll" => "winmm.dll",
                "version.dll" => "version.dll",
                _ => "dinput8.dll",
            });
        }
        if lower.ends_with(".exe") {
            *exes += 1;
        }
    }
}

fn inspect(path: &str) -> Target {
    let mut out = Target {
        exists: false,
        loader: None,
        exes: 0,
        child: None,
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
    scan_folder(dir, &mut out.loader, &mut out.exes);
    if out.exes == 0 {
        let Ok(entries) = std::fs::read_dir(dir) else {
            return out;
        };
        let mut folders: Vec<PathBuf> = entries
            .flatten()
            .map(|entry| entry.path())
            .filter(|path| path.is_dir())
            .collect();
        // `bin` first: part of the family keeps the game there.
        folders.sort_by_key(|path| {
            let name = path
                .file_name()
                .map(|name| name.to_string_lossy().to_ascii_lowercase())
                .unwrap_or_default();
            (name != "bin", name)
        });
        for folder in folders {
            let (mut exes, mut loader) = (0, None);
            scan_folder(&folder, &mut loader, &mut exes);
            if exes > 0 {
                if out.loader.is_none() {
                    out.loader = loader;
                }
                out.child = folder
                    .file_name()
                    .map(|name| name.to_string_lossy().to_string());
                break;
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

/// Which launcher owns this folder, judged from what is in it. The trainer answers the same question
/// at runtime (src/launcher.cpp); both agree on the same names.
fn launcher_family(path: &str) -> (&'static str, &'static str) {
    let root = launcher_root(path);
    let entries: Vec<String> = std::fs::read_dir(&root)
        .map(|dir| {
            dir.flatten()
                .map(|entry| entry.file_name().to_string_lossy().to_ascii_lowercase())
                .collect()
        })
        .unwrap_or_default();
    let any = |needle: &str| entries.iter().any(|name| name.contains(needle));

    if any("vise_core") || any("visehook") || root.join("mods").join("VISE").is_dir() {
        return ("VISE", "VISE drives the trainer itself; mods still go in mods\\");
    }
    if any("vodka") {
        return ("Vodka", "the mods folder sits next to the launcher exe");
    }
    if any("minixs") {
        return ("MiniXS", "the mods folder sits next to the launcher exe");
    }
    if any("larp") {
        return ("Larp", "the mods folder sits next to bin\\");
    }
    if inspect(path).loader.is_some() {
        return ("Standalone ASI", "any ASI loader works; mods go in mods\\");
    }
    ("Unknown launcher", "the setup writes mods\\ next to the game exe")
}

/// The trainer writes this when a build has no profile, and on demand from its Settings page.
fn probe_report() -> PathBuf {
    data_dir().join("probe.txt")
}

fn vicehook_present(path: &str) -> bool {
    let root = launcher_root(path);
    root.join("mods").join("ViceHook.dll").is_file()
        || root.join("plugins").join("ViceHook.dll").is_file()
}

fn data_dir() -> PathBuf {
    std::env::var("LOCALAPPDATA")
        .map(|base| PathBuf::from(base).join("Leonida Trainer"))
        .unwrap_or_else(|_| std::env::temp_dir().join("Leonida Trainer"))
}

fn append_log(line: &str) {
    let dir = data_dir();
    let _ = std::fs::create_dir_all(&dir);
    let path = dir.join("setup.log");
    if std::fs::metadata(&path).map(|meta| meta.len() > 262_144).unwrap_or(false) {
        let _ = std::fs::remove_file(&path);
    }
    let _ = std::fs::create_dir_all(&dir);
    if let Ok(mut file) = std::fs::OpenOptions::new().create(true).append(true).open(path) {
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
    if !ok {
        send(tx, Msg::Log("vc_redist returned an error (it needs administrator rights)".into()));
    }
    // The runtime registers its files while the installer is still closing, so a fresh install used
    // to look like a failure on the first click and work on the second: wait for it instead.
    for _ in 0..20 {
        if vc_runtime_present() {
            return true;
        }
        std::thread::sleep(Duration::from_secs(1));
    }
    false
}

/// Latitude for the writer: a read-only game folder explains most failed writes, so say so.
fn write_error(path: &Path, error: &std::io::Error) -> String {
    let hint = match error.kind() {
        std::io::ErrorKind::PermissionDenied => {
            " — right-click the setup and choose \"Run as administrator\""
        }
        _ => "",
    };
    format!("{}: {error}{hint}", path.display())
}

/// Ultimate ASI Loader: `dinput8.dll`, next to the game exe. Shared by the button and the one-click
/// "install what is missing" run, so both behave the same.
fn write_asi_loader(folder: &Path) -> Result<String, String> {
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
    std::fs::write(&target, dll).map_err(|e| write_error(&target, &e))?;
    Ok(format!("{} written", target.display()))
}

/// ViceHook: `ViceHook.dll` and `ViceMenu.asi` into the launcher's `mods` folder.
fn write_vicehook(mods: &Path) -> Result<String, String> {
    let release = fetch_asset(VICEHOOK_REPO, VICEHOOK_PREFIX, VICEHOOK_SUFFIX)?;
    let bytes = http_download(&release.url)?;
    let dll = file_from_zip(&bytes, "ViceHook.dll")?;
    let menu = file_from_zip(&bytes, "ViceMenu.asi")?;
    std::fs::create_dir_all(mods).map_err(|e| format!("{}: {e}", mods.display()))?;
    let target = mods.join("ViceHook.dll");
    if target.is_file() {
        let _ = std::fs::copy(&target, mods.join("ViceHook.dll.bak"));
    }
    std::fs::write(&target, dll).map_err(|e| write_error(&target, &e))?;
    let menu_path = mods.join("ViceMenu.asi");
    std::fs::write(&menu_path, menu).map_err(|e| write_error(&menu_path, &e))?;
    Ok(format!("{} into {}", release.tag, mods.display()))
}

/// Opens a link or a file with whatever the machine has. Vodka runs the game through Wine/Proton, so a
/// Windows-only "cmd start" would look like a dead button there; each step falls back to the next.
fn open_in_shell(target: &str) {
    let attempts: [(&str, &[&str]); 4] = [
        ("cmd", &["/C", "start", "", target]),
        ("explorer", &[target]),
        ("xdg-open", &[target]),
        ("open", &[target]),
    ];
    for (program, args) in attempts {
        if std::process::Command::new(program)
            .args(args)
            .spawn()
            .is_ok()
        {
            return;
        }
    }
    append_log(&format!("could not open {target} with anything on this system"));
}

/// Shows a folder in the file manager, with the same fallbacks as `open_in_shell`.
fn reveal(path: &Path) {
    let text = path.display().to_string();
    let attempts: [(&str, Vec<String>); 4] = [
        ("explorer", vec![text.clone()]),
        ("xdg-open", vec![text.clone()]),
        ("open", vec![text.clone()]),
        ("cmd", vec!["/C".into(), "start".into(), String::new(), text.clone()]),
    ];
    for (program, args) in attempts {
        if std::process::Command::new(program).args(args).spawn().is_ok() {
            return;
        }
    }
    append_log(&format!("could not open {text} with anything on this system"));
}

// ---------------------------------------------------------------- app

struct App {
    logo: Option<TextureHandle>,
    step: Step,
    show_log: bool,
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
    art: Vec<Option<TextureHandle>>,
    fix_busy: bool,
    mods_checked: bool,
    release_asked: bool,
    /// Set once the window has been centred on the monitor, so it only happens on the first frame.
    centred: bool,
    /// A panic inside the UI: the window stays open and shows this instead of closing without a word.
    crashed: Option<String>,
    /// Empty height left under the last page, used to sit short pages in the middle of the window.
    slack: f32,
    rx: Receiver<Msg>,
    tx: Sender<Msg>,
}

impl App {
    fn new(cc: &eframe::CreationContext<'_>) -> Self {
        fonts(&cc.egui_ctx);
        style(&cc.egui_ctx);
        let (tx, rx) = channel();
        let art: Vec<Option<TextureHandle>> = MOD_ART
            .iter()
            .enumerate()
            .map(|(index, bytes)| load_tile(&cc.egui_ctx, bytes, &format!("mod-art-{index}")))
            .collect();

        let path = std::env::var("LEONIDATRAINER_DIR")
            .ok()
            .or_else(last_folder)
            .unwrap_or_default();

        let mut app = Self {
            logo: load_png(&cc.egui_ctx, LOGO_BYTES, "logo"),
            step: Step::Folder,
            show_log: false,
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
            art,
            fix_busy: false,
            mods_checked: false,
            release_asked: false,
            centred: false,
            crashed: None,
            slack: 0.0,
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

    /// The folder the setup writes the loader into: the picked one, or the subfolder that holds the
    /// game exe. Re-read from disk every time, so a folder that only became valid while the window was
    /// open cannot make the first click fail and the second one work.
    fn folder(&mut self) -> Option<PathBuf> {
        self.refresh_target();
        let trimmed = self.path.trim().to_string();
        if trimmed.is_empty() {
            self.status = "Pick the launcher folder on step 1 first.".into();
            self.push_log("install skipped: no launcher folder yet".into());
            return None;
        }
        if !self.target.exists {
            self.status = format!("{trimmed} is not a folder any more — pick it again on step 1.");
            self.push_log(format!("install skipped: {trimmed} is not a folder"));
            return None;
        }
        let picked = PathBuf::from(&trimmed);
        Some(match (&self.target.child, self.target.exes) {
            (Some(child), 0) => picked.join(child),
            _ => picked,
        })
    }

    /// How many of the three prerequisites are ready, for the summary line.
    fn prereq_ready(&self) -> (usize, usize) {
        let loader = self.target.loader.is_some();
        let vc = self.prereq == Some(true);
        let hook = vicehook_present(&self.path);
        (
            [loader, vc, hook].iter().filter(|ready| **ready).count(),
            3,
        )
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
            match write_asi_loader(&folder) {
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
            let ok = install_vc_runtime(&tx);
            send(&tx, Msg::Prereq(ok));
            ctx.request_repaint();
        });
    }

    /// Installs whatever is still missing, one thing after another, and says what happened.
    fn fix_missing(&mut self, ctx: &egui::Context) {
        let Some(folder) = self.folder() else { return };
        let mods = mods_dir(&self.path);
        let want_loader = self.target.loader.is_none();
        let want_hook = !vicehook_present(&self.path);
        let want_vc = self.prereq != Some(true) && !vc_runtime_present();
        if !want_loader && !want_hook && !want_vc {
            self.status = "Every prerequisite is already in place.".into();
            return;
        }
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        self.fix_busy = true;
        self.prereq_busy = want_vc;
        self.status = "Installing the missing prerequisites…".into();
        std::thread::spawn(move || {
            let mut done: Vec<&str> = Vec::new();
            let mut problems: Vec<String> = Vec::new();
            if want_loader {
                send(&tx, Msg::FixLine("ASI loader: downloading…".into()));
                match write_asi_loader(&folder) {
                    Ok(line) => {
                        send(&tx, Msg::Log(format!("ASI loader: {line}")));
                        done.push("ASI loader");
                    }
                    Err(e) => problems.push(format!("ASI loader: {e}")),
                }
            }
            if want_vc {
                if install_vc_runtime(&tx) {
                    done.push("Visual C++ runtime");
                } else {
                    problems.push("Visual C++ runtime: needs a manual install".into());
                }
            }
            if want_hook {
                send(&tx, Msg::FixLine("ViceHook: downloading…".into()));
                match write_vicehook(&mods) {
                    Ok(line) => {
                        send(&tx, Msg::Log(format!("ViceHook: {line}")));
                        done.push("ViceHook");
                    }
                    Err(e) => problems.push(format!("ViceHook: {e}")),
                }
            }
            let summary = match (done.is_empty(), problems.is_empty()) {
                (true, true) => "Every prerequisite is already in place.".to_string(),
                (false, true) => format!("Installed: {}.", done.join(", ")),
                (true, false) => format!("Could not install {}.", problems.join("; ")),
                (false, false) => format!(
                    "Installed {} — still open: {}.",
                    done.join(", "),
                    problems.join("; ")
                ),
            };
            send(&tx, Msg::FixDone(summary));
            ctx.request_repaint();
        });
    }

    /// ViceHook is the loader two of the mods below need. It ships as a zip with `bin/ViceHook.dll`
    /// and `bin/ViceMenu.asi`; both go into the launcher's `mods` folder.
    fn install_vicehook(&mut self, ctx: &egui::Context) {
        if self.folder().is_none() {
            return;
        }
        let mods = mods_dir(&self.path);
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        self.job = Some("Installing ViceHook".into());
        self.status = "Fetching ViceHook from GitHub…".into();
        std::thread::spawn(move || {
            match write_vicehook(&mods) {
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
        if self.folder().is_none() {
            return;
        }
        let mods = mods_dir(&self.path);
        let root = launcher_root(&self.path);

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
                        let dest = root.join("LeonidaTrainer-mods").join(entry.name);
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
                    self.status = format!("Setup update failed: {error}");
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
                Msg::FixLine(line) => {
                    self.push_log(line.clone());
                    self.status = line;
                }
                Msg::FixDone(summary) => {
                    self.fix_busy = false;
                    self.prereq_busy = false;
                    self.refresh_target();
                    self.prereq = Some(vc_runtime_present());
                    self.status = summary.clone();
                    self.push_log(summary);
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
                    self.job = None;
                    self.progress = 0.0;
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

// ---------------------------------------------------------------- layout

/// Width of the wizard column. Wide windows keep this and centre it, so the page never stretches into
/// one very long line, and narrow ones use whatever is there.
const COLUMN: f32 = 920.0;

/// Every band of the window (header, page, footer) goes through here, so they all share one axis.
fn column(ui: &mut egui::Ui, add: impl FnOnce(&mut egui::Ui)) {
    let available = ui.available_width();
    let width = available.min(COLUMN);
    let pad = ((available - width) * 0.5).max(0.0);
    ui.horizontal_top(|ui| {
        ui.add_space(pad);
        ui.vertical(|ui| {
            ui.set_width(width);
            add(ui);
        });
    });
}

/// The message of a caught panic, whatever type it was raised with.
fn panic_text(payload: &(dyn std::any::Any + Send)) -> String {
    if let Some(text) = payload.downcast_ref::<&str>() {
        (*text).to_string()
    } else if let Some(text) = payload.downcast_ref::<String>() {
        text.clone()
    } else {
        "a page panicked without a message".to_string()
    }
}

// ---------------------------------------------------------------- look

/// Deep navy → near black, with two soft accent glows so the glass panels have something to sit on.
fn paint_background(ctx: &egui::Context) {
    let rect = ctx.screen_rect();
    let painter = ctx.layer_painter(egui::LayerId::background());
    let top = Color32::from_rgb(28, 33, 51);
    let bottom = Color32::from_rgb(11, 12, 17);
    let bands = 40;
    for band in 0..bands {
        let t0 = band as f32 / bands as f32;
        let t1 = (band + 1) as f32 / bands as f32;
        let color = Color32::from_rgb(
            lerp_u8(top.r(), bottom.r(), t0),
            lerp_u8(top.g(), bottom.g(), t0),
            lerp_u8(top.b(), bottom.b(), t0),
        );
        painter.rect_filled(
            egui::Rect::from_min_max(
                egui::pos2(rect.left(), rect.top() + rect.height() * t0),
                egui::pos2(rect.right(), rect.top() + rect.height() * t1 + 1.0),
            ),
            0.0,
            color,
        );
    }
    // two quiet glows: accent behind the header, warm pink low on the right
    painter.circle_filled(
        egui::pos2(rect.left() + rect.width() * 0.18, rect.top() - 40.0),
        rect.width() * 0.45,
        Color32::from_rgba_unmultiplied(ACCENT.r(), ACCENT.g(), ACCENT.b(), 22),
    );
    painter.circle_filled(
        egui::pos2(rect.right() - 40.0, rect.bottom() + 60.0),
        rect.width() * 0.35,
        Color32::from_rgba_unmultiplied(214, 92, 150, 20),
    );
}

fn lerp_u8(a: u8, b: u8, t: f32) -> u8 {
    (a as f32 + (b as f32 - a as f32) * t.clamp(0.0, 1.0)) as u8
}

fn glass(alpha: u8) -> Color32 {
    Color32::from_rgba_unmultiplied(255, 255, 255, alpha)
}

/// Translucent panel with a bright hairline: the "glass" every section sits in.
fn glass_frame(accent: Option<Color32>, alpha: u8, margin: f32) -> egui::Frame {
    let stroke = match accent {
        Some(color) => egui::Stroke::new(1.0_f32, color.gamma_multiply(0.55)),
        None => egui::Stroke::new(1.0_f32, glass(34)),
    };
    egui::Frame::none()
        .fill(Color32::from_rgba_unmultiplied(255, 255, 255, alpha))
        .stroke(stroke)
        .rounding(egui::Rounding::same(14.0))
        .inner_margin(egui::Margin::same(margin))
}

/// Registers the brand font as a second family and uses it for headings only, so body text keeps a
/// font that stays readable at 15 px.
fn fonts(ctx: &egui::Context) {
    let mut defs = egui::FontDefinitions::default();
    for (name, bytes) in [
        ("inter", FONT_REGULAR),
        ("inter-medium", FONT_MEDIUM),
        ("inter-semibold", FONT_SEMIBOLD),
    ] {
        defs.font_data
            .insert(name.to_owned(), egui::FontData::from_static(bytes));
    }
    // Inter first, the built-in fonts after it: any glyph Inter does not carry (emoji, symbols from
    // a mod name) still renders instead of showing a box.
    let proportional = defs
        .families
        .entry(FontFamily::Proportional)
        .or_default();
    proportional.insert(0, "inter".to_owned());
    for (family, face) in [
        ("medium", "inter-medium"),
        ("semibold", "inter-semibold"),
    ] {
        defs.families
            .entry(FontFamily::Name(family.into()))
            .or_default()
            .push(face.to_owned());
    }
    ctx.set_fonts(defs);
}

/// Semibold text (headings, card titles, mod names) at `size`.
fn strong(text: impl Into<String>, size: f32) -> RichText {
    RichText::new(text.into()).font(FontId::new(size, FontFamily::Name("semibold".into())))
}

/// Medium text (buttons, labels next to a value) at `size`.
fn medium(text: impl Into<String>, size: f32) -> RichText {
    RichText::new(text.into()).font(FontId::new(size, FontFamily::Name("medium".into())))
}

fn style(ctx: &egui::Context) {
    let mut style = (*ctx.style()).clone();
    style.visuals = egui::Visuals::dark();
    style.visuals.panel_fill = Color32::TRANSPARENT;
    style.visuals.window_fill = Color32::from_rgb(20, 23, 33);
    style.visuals.faint_bg_color = Color32::from_rgb(30, 35, 48);
    style.visuals.extreme_bg_color = Color32::from_rgb(16, 19, 27);
    style.visuals.selection.bg_fill = ACCENT.gamma_multiply(0.55);
    style.visuals.hyperlink_color = ACCENT;
    style.visuals.override_text_color = Some(TEXT);

    // Buttons and fields are solid slate, never translucent white: light text on white glass is what
    // made the old look unreadable.
    let widgets = &mut style.visuals.widgets;
    widgets.noninteractive.bg_fill = Color32::TRANSPARENT;
    widgets.noninteractive.bg_stroke = egui::Stroke::new(1.0_f32, glass(40));
    widgets.noninteractive.fg_stroke = egui::Stroke::new(1.0_f32, TEXT);
    widgets.noninteractive.rounding = egui::Rounding::same(10.0);
    for (visual, fill, border, text) in [
        (&mut widgets.inactive, SLATE, glass(64), TEXT),
        (&mut widgets.hovered, SLATE_HOVER, ACCENT, Color32::WHITE),
        (&mut widgets.active, SLATE_ACTIVE, ACCENT, Color32::WHITE),
        (&mut widgets.open, SLATE_HOVER, glass(80), TEXT),
    ] {
        visual.bg_fill = fill;
        visual.weak_bg_fill = fill;
        visual.bg_stroke = egui::Stroke::new(1.0_f32, border);
        visual.fg_stroke = egui::Stroke::new(1.0_f32, text);
        visual.rounding = egui::Rounding::same(10.0);
    }
    style.spacing.item_spacing = egui::vec2(8.0, 8.0);
    style.spacing.button_padding = egui::vec2(15.0, 8.0);
    style.spacing.interact_size.y = 32.0;
    style.text_styles = [
        (TextStyle::Heading, FontId::new(21.0, FontFamily::Name("semibold".into()))),
        (TextStyle::Body, FontId::new(15.0, FontFamily::Proportional)),
        (TextStyle::Button, FontId::new(14.5, FontFamily::Name("medium".into()))),
        (TextStyle::Small, FontId::new(12.5, FontFamily::Proportional)),
        (TextStyle::Monospace, FontId::new(13.0, FontFamily::Monospace)),
    ]
    .into();
    ctx.set_style(style);
}

fn load_png(ctx: &egui::Context, bytes: &[u8], name: &str) -> Option<TextureHandle> {
    let image = image::load_from_memory(bytes).ok()?.to_rgba8();
    let size = [image.width() as usize, image.height() as usize];
    let pixels = egui::ColorImage::from_rgba_unmultiplied(size, image.as_raw());
    Some(ctx.load_texture(name, pixels, TextureOptions::LINEAR))
}

/// Mod thumbnails arrive as wide social cards or square avatars; both are cropped to a 96 px square
/// and only ever drawn at 48 px, so the texture stays tiny.
fn load_tile(ctx: &egui::Context, bytes: &[u8], name: &str) -> Option<TextureHandle> {
    let image = image::load_from_memory(bytes).ok()?;
    let square = image.resize_to_fill(96, 96, image::imageops::FilterType::Triangle);
    let rgba = square.to_rgba8();
    let pixels = egui::ColorImage::from_rgba_unmultiplied([96, 96], rgba.as_raw());
    Some(ctx.load_texture(name, pixels, TextureOptions::LINEAR))
}

// ---------------------------------------------------------------- ui helpers

const OK_MARK: &str = "●";

fn coloured(dot: bool, text: impl Into<String>, color: Color32, small: bool) -> RichText {
    let text: String = text.into();
    let mut rich = RichText::new(if dot {
        format!("{OK_MARK} {text}")
    } else {
        text
    })
    .color(color);
    if small {
        rich = rich.small();
    }
    rich
}

/// White on a dark fill, near-black on a light one (the amber "update" button): whichever the fill,
/// the label stays readable.
fn readable_on(fill: Color32) -> Color32 {
    let luma = 0.299 * fill.r() as f32 + 0.587 * fill.g() as f32 + 0.114 * fill.b() as f32;
    if luma > 150.0 {
        Color32::from_rgb(16, 19, 28)
    } else {
        Color32::WHITE
    }
}

/// A tall button used for the actions of a step. The primary variant is a solid accent fill with
/// white text, the plain one slate with light text, and a disabled one a flat dark slate.
fn glass_button(ui: &mut egui::Ui, label: &str, accent: Option<Color32>, enabled: bool) -> bool {
    let mut clicked = false;
    ui.scope(|ui| {
        let base = accent.map(|color| if color == ACCENT { PRIMARY } else { color });
        let widgets = &mut ui.visuals_mut().widgets;
        if let Some(base) = base {
            for visual in [&mut widgets.inactive, &mut widgets.open] {
                visual.bg_fill = base;
                visual.weak_bg_fill = base;
                visual.bg_stroke = egui::Stroke::new(1.0_f32, base.gamma_multiply(0.7));
                visual.fg_stroke = egui::Stroke::new(1.0_f32, readable_on(base));
            }
            for visual in [&mut widgets.hovered, &mut widgets.active] {
                visual.bg_fill = base.gamma_multiply(1.25);
                visual.weak_bg_fill = base.gamma_multiply(1.25);
                visual.bg_stroke = egui::Stroke::new(1.0_f32, Color32::WHITE.gamma_multiply(0.6));
            }
        }
        if !enabled {
            let disabled = Color32::from_rgb(36, 41, 54);
            for visual in [
                &mut widgets.inactive,
                &mut widgets.hovered,
                &mut widgets.active,
                &mut widgets.open,
            ] {
                visual.bg_fill = disabled;
                visual.weak_bg_fill = disabled;
                visual.bg_stroke = egui::Stroke::new(1.0_f32, glass(28));
            }
        }
        let text = match (base, enabled) {
            (Some(fill), true) => readable_on(fill),
            (None, true) => TEXT,
            (_, false) => DIM,
        };
        clicked = ui
            .add_enabled(
                enabled,
                egui::Button::new(medium(label, 14.5).color(text))
                    .min_size(egui::vec2(0.0, 38.0))
                    .rounding(12.0),
            )
            .clicked();
    });
    clicked
}

impl App {
    fn update_label(&self) -> Option<String> {
        self.update.as_ref().map(|release| {
            format!(
                "Update setup to v{}",
                asset_version(&release.name, SETUP_PREFIX, SETUP_SUFFIX)
            )
        })
    }

    /// Which steps may be opened from the step bar: everything already passed, plus the next one
    /// when the folder is set.
    fn step_reachable(&self, step: Step) -> bool {
        if step.index() <= self.step.index() {
            return true;
        }
        self.target.exists && step.index() <= self.step.index() + 1
    }

    // ------------------------------------------------------------ header + steps

    fn header(&mut self, ui: &mut egui::Ui) {
        ui.horizontal(|ui| {
            if let Some(logo) = &self.logo {
                ui.add(egui::Image::new(egui::load::SizedTexture::new(
                    logo.id(),
                    egui::vec2(34.0, 34.0),
                )));
            }
            ui.vertical(|ui| {
                ui.label(RichText::new("Leonida Trainer").heading());
                ui.label(
                    RichText::new(format!("setup v{VERSION}"))
                        .small()
                        .color(DIM),
                );
            });
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if let Some(label) = self.update_label() {
                    if glass_button(ui, &label, Some(WARN), !self.update_busy) {
                        let ctx = ui.ctx().clone();
                        self.apply_update(&ctx);
                    }
                }
                if ui.button("GitHub").on_hover_text(REPO).clicked() {
                    open_in_shell(REPO_URL);
                }
                if ui
                    .button(if self.show_log { "Hide log" } else { "Log" })
                    .clicked()
                {
                    self.show_log = !self.show_log;
                }
            });
        });
    }

    fn step_bar(&mut self, ui: &mut egui::Ui) {
        let steps = Step::ALL;
        let mut jump = None;
        glass_row(ui, |ui| {
            ui.horizontal(|ui| {
                for (index, step) in steps.iter().enumerate() {
                    if index > 0 {
                        let done = step.index() <= self.step.index();
                        ui.add_space(2.0);
                        ui.label(
                            RichText::new("—")
                                .color(if done { ACCENT.gamma_multiply(0.8) } else { glass(40) }),
                        );
                        ui.add_space(2.0);
                    }
                    let active = *step == self.step;
                    let passed = step.index() < self.step.index();
                    let reachable = self.step_reachable(*step);
                    let color = if active {
                        ACCENT
                    } else if passed {
                        OK
                    } else {
                        DIM
                    };
                    let text = format!("{}  {}", step.index() + 1, step.label());
                    let mut button = egui::Button::new(RichText::new(text).color(color));
                    if active {
                        button = button
                            .fill(ACCENT.gamma_multiply(0.28))
                            .stroke(egui::Stroke::new(1.0_f32, ACCENT.gamma_multiply(0.8)));
                    }
                    if ui.add_enabled(reachable, button).clicked() && !active {
                        jump = Some(*step);
                    }
                }
            });
            // A thin progress line under the pills: how far through the wizard this run is.
            ui.add_space(7.0);
            let width = ui.available_width();
            let (rect, _) = ui.allocate_exact_size(egui::vec2(width, 3.0), egui::Sense::hover());
            let span = (steps.len() - 1).max(1) as f32;
            let done = self.step.index() as f32 / span;
            let painter = ui.painter();
            painter.rect_filled(rect, 2.0, glass(26));
            painter.rect_filled(
                egui::Rect::from_min_max(rect.min, egui::pos2(rect.left() + rect.width() * done, rect.max.y)),
                2.0,
                ACCENT.gamma_multiply(0.8),
            );
        });
        if let Some(step) = jump {
            self.step = step;
        }
    }

    // ------------------------------------------------------------ pages

    /// Every page starts the same way: one heading, one line of context, then the content.
    fn page_head(ui: &mut egui::Ui, title: &str, intro: &str) {
        ui.label(RichText::new(title).heading());
        ui.label(RichText::new(intro).color(BODY));
        ui.add_space(8.0);
    }

    // ------------------------------------------------------------ step 1: folder

    fn step_folder(&mut self, ui: &mut egui::Ui) {
        Self::page_head(
            ui,
            "Where is your game?",
            "Point the setup at the launcher folder — the one with the game exe and its .asi loader. \
             Nothing else on your PC is touched.",
        );

        glass_frame(None, 14, 16.0).show(ui, |ui| {
            ui.horizontal(|ui| {
                let browse = 104.0;
                let width = (ui.available_width() - browse - 8.0).max(150.0);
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
                        .set_title("Game folder")
                        .pick_folder()
                    {
                        self.path = folder.display().to_string();
                        self.refresh_target();
                        remember_folder(&self.path);
                    }
                }
            });
            ui.add_space(6.0);
            match (self.target.exists, self.target.loader) {
                (false, _) if self.path.trim().is_empty() => {
                    ui.label(coloured(false, "No folder chosen yet.", WARN, false));
                }
                (false, _) => {
                    ui.label(coloured(false, "That folder does not exist.", ERR, false));
                }
                (true, Some(name)) => {
                    ui.label(coloured(true, format!("ASI loader ready: {name}"), OK, false));
                }
                (true, None) => {
                    ui.label(coloured(true, "No ASI loader in this folder yet", WARN, false));
                }
            }
            if self.target.exists {
                let (family, note) = launcher_family(&self.path);
                ui.horizontal_wrapped(|ui| {
                    ui.label(RichText::new("Launcher").small().color(DIM));
                    ui.label(medium(family, 13.5).color(OK));
                    ui.label(RichText::new(note).small().color(DIM));
                });
            }
        });

        if self.target.exists && self.target.exes == 0 {
            ui.add_space(8.0);
            match self.target.child.clone() {
                Some(child) => {
                    ui.horizontal(|ui| {
                        ui.label(coloured(
                            false,
                            format!("The game exe looks like it is in \"{child}\""),
                            WARN,
                            true,
                        ));
                        if ui.button(format!("Use {child}")).clicked() {
                            let joined = Path::new(self.path.trim()).join(&child);
                            self.path = joined.display().to_string();
                            self.refresh_target();
                            remember_folder(&self.path);
                        }
                    });
                }
                None => {
                    ui.label(coloured(
                        false,
                        "No .exe in this folder — pick the folder that holds the launcher exe.",
                        WARN,
                        true,
                    ));
                }
            }
        }

        if !self.target.exists {
            ui.add_space(10.0);
            glass_frame(None, 10, 14.0).show(ui, |ui| {
                ui.label(strong("Where to look", 14.0));
                for line in [
                    "Vodka — the folder you pointed Vodka at; it holds the game exe.",
                    "Vise — the Vise folder, the one with vise_core*.dll.",
                    "MiniXS, Larp or a plain ASI setup — the folder with dinput8.dll next to the exe.",
                ] {
                    ui.label(RichText::new(line).small().color(BODY));
                }
            });
        }

        ui.add_space(12.0);
        glass_frame(None, 10, 14.0).show(ui, |ui| {
            ui.label(strong("What happens next", 14.0));
            for line in [
                "1 · Checks — loaders and runtimes the mods need, installed once.",
                "2 · Trainer — LeonidaTrainer.asi goes into this folder.",
                "3 · Mods — optional community mods, each from its own author.",
            ] {
                ui.label(RichText::new(line).small().color(BODY));
            }
        });
    }

    // ------------------------------------------------------------ step 2: checks

    fn step_checks(&mut self, ui: &mut egui::Ui) {
        Self::page_head(
            ui,
            "What this PC needs",
            "Three things, installed once. Anything that is already there is left alone, and you can \
             skip a page you do not want to change.",
        );

        let loader = self.target.loader;
        let hook = vicehook_present(&self.path);
        glass_frame(None, 12, 14.0).show(ui, |ui| {
            egui::Grid::new("checks")
                .num_columns(3)
                .spacing([14.0, 10.0])
                .show(ui, |ui| {
                    ui.label("ASI loader");
                    match loader {
                        Some(name) => {
                            ui.label(coloured(true, name, OK, false));
                        }
                        None => {
                            ui.label(coloured(false, "missing", WARN, false));
                        }
                    }
                    if loader.is_none() {
                        if glass_button(ui, "Install", None, self.target.exists) {
                            let ctx = ui.ctx().clone();
                            self.install_asi_loader(&ctx);
                        }
                    } else {
                        ui.label("");
                    }
                    ui.end_row();

                    ui.label("Visual C++ runtime");
                    match self.prereq {
                        Some(true) => {
                            ui.label(coloured(true, "ready", OK, false));
                        }
                        Some(false) => {
                            ui.label(coloured(false, "missing", ERR, false));
                        }
                        None => {
                            ui.label(coloured(
                                false,
                                if self.prereq_busy { "installing…" } else { "checking…" },
                                DIM,
                                false,
                            ));
                        }
                    }
                    if self.prereq == Some(false) {
                        if glass_button(ui, "Install", None, !self.prereq_busy) {
                            let ctx = ui.ctx().clone();
                            self.install_vc_manually(&ctx);
                        }
                    } else {
                        ui.label("");
                    }
                    ui.end_row();

                    ui.label("ViceHook");
                    if hook {
                        ui.label(coloured(true, "found", OK, false));
                    } else {
                        ui.label(coloured(false, "not found", DIM, false));
                    }
                    if !hook {
                        if glass_button(ui, "Install", None, self.target.exists) {
                            let ctx = ui.ctx().clone();
                            self.install_vicehook(&ctx);
                        }
                    } else {
                        ui.label("");
                    }
                    ui.end_row();
                });
        });

        ui.add_space(12.0);
        let (ready, total) = self.prereq_ready();
        ui.horizontal(|ui| {
            let missing = self.target.exists && ready < total && !self.fix_busy;
            if glass_button(ui, "Install what is missing", Some(ACCENT), missing) {
                let ctx = ui.ctx().clone();
                self.fix_missing(&ctx);
            }
            if self.fix_busy {
                ui.add(egui::Spinner::new().size(16.0));
                ui.label(RichText::new("working…").small().color(DIM));
            }
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                ui.label(
                    RichText::new(format!("{ready} of {total} ready"))
                        .small()
                        .color(if ready == total { OK } else { DIM }),
                );
            });
        });

        ui.add_space(10.0);
        glass_frame(None, 10, 14.0).show(ui, |ui| {
            ui.label(strong("Launcher support", 14.0));
            ui.label(
                RichText::new(
                    "Vodka, Vise, MiniXS, Larp and standalone ASI folders all work — the trainer \
                     only needs an .asi loader.",
                )
                .small()
                .color(BODY),
            );
            ui.label(
                RichText::new(
                    "ViceHook is optional; two of the community mods use it. Other game builds: \
                     drop a build profile into profiles\\ next to the .asi.",
                )
                .small()
                .color(DIM),
            );
        });
    }

    // ------------------------------------------------------------ step 3: trainer

    fn step_trainer(&mut self, ui: &mut egui::Ui) {
        Self::page_head(
            ui,
            "Install the trainer",
            "Two ways to drop LeonidaTrainer.asi into the folder you picked — pick one.",
        );

        let gap = 12.0;
        let card_w = ((ui.available_width() - gap) / 2.0).max(220.0);
        let mut offline = false;
        let mut online = false;

        ui.horizontal_top(|ui| {
            ui.vertical(|ui| {
                ui.set_width(card_w);
                glass_frame(Some(ACCENT), 14, 16.0).show(ui, |ui| {
                    ui.set_width(card_w - 32.0);
                    ui.set_min_height(150.0);
                    ui.label(strong("Offline", 16.0));
                    ui.label(
                        RichText::new(format!("trainer v{} inside this setup", PAYLOAD_VERSION.trim()))
                            .small()
                            .color(DIM),
                    );
                    ui.add_space(4.0);
                    ui.label(
                        RichText::new(
                            "No internet needed and it works with whatever launcher version you run.",
                        )
                        .color(BODY),
                    );
                    ui.add_space(8.0);
                    offline = glass_button(
                        ui,
                        "Install offline build",
                        Some(ACCENT),
                        self.target.exists && !PAYLOAD.is_empty(),
                    );
                });
            });
            ui.add_space(gap);
            ui.vertical(|ui| {
                ui.set_width(card_w);
                glass_frame(Some(Color32::from_rgb(120, 220, 200)), 14, 16.0).show(ui, |ui| {
                    ui.set_width(card_w - 32.0);
                    ui.set_min_height(150.0);
                    ui.label(strong("Online", 16.0));
                    let latest = self.release.as_ref().map(|release| {
                        format!("{} · {}", release.tag, mb(release.size))
                    });
                    ui.label(
                        RichText::new(latest.unwrap_or_else(|| "newest GitHub release".into()))
                            .small()
                            .color(DIM),
                    );
                    ui.add_space(4.0);
                    ui.label(
                        RichText::new(
                            "Downloads the newest release zip from GitHub and unpacks the .asi for you.",
                        )
                        .color(BODY),
                    );
                    ui.add_space(8.0);
                    let label = match (&self.release, self.release_busy) {
                        (_, true) => "Checking…".to_string(),
                        (Some(_), _) => "Download & install".to_string(),
                        (None, false) => "Check newest release".to_string(),
                    };
                    online = glass_button(
                        ui,
                        &label,
                        Some(Color32::from_rgb(120, 220, 200)),
                        self.target.exists && !self.release_busy,
                    );
                });
            });
        });

        if offline {
            self.install_offline();
        }
        if online {
            let ctx = ui.ctx().clone();
            if self.release.is_some() {
                self.install_online(&ctx);
            } else {
                self.check_release(&ctx);
            }
        }

        if let Some(job) = self.job.clone() {
            ui.add_space(10.0);
            ui.add(
                egui::ProgressBar::new(self.progress)
                    .show_percentage()
                    .text(job),
            );
        }

        ui.add_space(10.0);
        let installed = installed_version(&self.path);
        glass_frame(None, 10, 14.0).show(ui, |ui| {
            match installed {
                Some(version) if !version.is_empty() => {
                    ui.label(coloured(
                        true,
                        format!("LeonidaTrainer.asi v{version} is in this folder"),
                        OK,
                        false,
                    ));
                }
                _ => {
                    ui.label(coloured(
                        false,
                        "LeonidaTrainer.asi is not in this folder yet",
                        DIM,
                        false,
                    ));
                }
            }
        });
        ui.add_space(6.0);
        ui.label(
            RichText::new("In game: F7 opens the menu, F3 searches it, Ctrl+Shift+N toggles noclip.")
                .small()
                .color(DIM),
        );
    }

    // ------------------------------------------------------------ step 4: mods

    fn step_mods(&mut self, ui: &mut egui::Ui) {
        ui.horizontal(|ui| {
            ui.label(RichText::new("Community mods").heading());
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if ui
                    .button("Refresh")
                    .on_hover_text("Ask GitHub again for every mod")
                    .clicked()
                {
                    let ctx = ui.ctx().clone();
                    self.retry_mods(&ctx);
                }
            });
        });
        ui.label(
            RichText::new(
                "Optional. Each one is downloaded from its author's own GitHub release into the \
                 launcher's mods folder.",
            )
            .color(BODY),
        );
        ui.add_space(6.0);

        let hook = vicehook_present(&self.path);
        let mut request: Option<usize> = None;
        let mut get_hook = false;

        for (index, entry) in MODS.iter().enumerate() {
            let state = &self.mods[index];
            let phase = state.phase;
            let blocked = entry.vicehook && !hook;
            let ready = self.target.exists
                && matches!(phase, Phase::Ready | Phase::Done | Phase::Failed)
                && !blocked
                && phase != Phase::Working;
            let (state_text, color) = match phase {
                Phase::Idle => ("not checked yet".to_string(), DIM),
                Phase::Checking => (
                    "checking GitHub…".to_string(),
                    DIM,
                ),
                Phase::Ready => (
                    format!(
                        "{}{}",
                        if entry.key == "-" {
                            "ready · runs its own installer".to_string()
                        } else {
                            format!("ready · {} opens it", entry.key)
                        },
                        if blocked { " · needs ViceHook" } else { "" }
                    ),
                    if blocked { WARN } else { OK },
                ),
                Phase::Working => ("downloading…".to_string(), WARN),
                Phase::Done => ("installed".to_string(), OK),
                Phase::Failed => (short(&state.message), ERR),
            };
            let label = match phase {
                Phase::Done => "Reinstall",
                Phase::Failed => "Retry",
                Phase::Working => "Working…",
                _ => "Install",
            };
            let version = if state.version.is_empty() {
                String::new()
            } else {
                format!("{} · {}", state.version, mb(state.size))
            };
            let texture = self.art.get(index).and_then(|slot| slot.clone());

            glass_frame(None, 12, 12.0).show(ui, |ui| {
                ui.horizontal(|ui| {
                    let (rect, _) =
                        ui.allocate_exact_size(egui::vec2(52.0, 52.0), egui::Sense::hover());
                    paint_tile(ui.painter(), rect, entry.name, entry.tint, texture.as_ref());
                    ui.add_space(2.0);

                    ui.vertical(|ui| {
                        ui.horizontal(|ui| {
                            ui.label(strong(entry.name, 15.0))
                                .on_hover_text(entry.blurb);
                            ui.label(
                                RichText::new(format!("by {}", entry.author))
                                    .small()
                                    .color(DIM),
                            );
                            if !version.is_empty() {
                                ui.label(
                                    RichText::new(version.clone())
                                        .small()
                                        .color(DIM),
                                );
                            }
                        });
                        ui.label(RichText::new(state_text).small().color(color))
                            .on_hover_text(entry.note);
                    });

                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        if ui
                            .add_enabled(ready, egui::Button::new(label))
                            .on_hover_text(entry.note)
                            .clicked()
                        {
                            request = Some(index);
                        }
                    });
                });
            });
            ui.add_space(6.0);
        }

        if !hook {
            ui.add_space(2.0);
            ui.horizontal_wrapped(|ui| {
                ui.label(
                    RichText::new("Two of these need ViceHook 0.10+ in the mods folder.")
                        .small()
                        .color(WARN),
                );
                if glass_button(ui, "Install ViceHook", None, self.target.exists) {
                    get_hook = true;
                }
            });
        } else if self.target.exists {
            let mods = mods_dir(&self.path);
            ui.add_space(2.0);
            ui.label(
                RichText::new(format!("Installs into {}", mods.display()))
                    .small()
                    .color(DIM),
            );
        }
        ui.add_space(2.0);
        ui.label(
            RichText::new("Skip this page if you only want the trainer — nothing here is required.")
                .small()
                .color(DIM),
        );

        if let Some(index) = request {
            let ctx = ui.ctx().clone();
            self.install_mod(index, &ctx);
        }
        if get_hook {
            let ctx = ui.ctx().clone();
            self.install_vicehook(&ctx);
        }
    }

    // ------------------------------------------------------------ step 5: done

    fn step_done(&mut self, ui: &mut egui::Ui) {
        let trainer = installed_version(&self.path);
        let asi = Path::new(self.path.trim()).join("LeonidaTrainer.asi");
        let asi_size = std::fs::metadata(&asi).map(|meta| meta.len()).unwrap_or(0);
        // A real .asi is hundreds of kilobytes; anything smaller is a failed or empty write.
        let trainer_ready = asi_size > 50_000;
        let loader = self.target.loader;
        let hook = vicehook_present(&self.path);
        let installed_mods = self
            .mods
            .iter()
            .zip(MODS.iter())
            .filter(|(state, _)| state.phase == Phase::Done)
            .count();

        Self::page_head(
            ui,
            if trainer_ready { "You are ready" } else { "Almost there" },
            if trainer_ready {
                "Checked on disk just now, not remembered from an earlier page."
            } else {
                "The trainer is not in the folder yet — step 3 installs it."
            },
        );

        glass_frame(None, 12, 16.0).show(ui, |ui| {
            egui::Grid::new("final-check")
                .num_columns(2)
                .spacing([18.0, 9.0])
                .show(ui, |ui| {
                    let row = |ui: &mut egui::Ui, label: &str, ok: bool, text: String| {
                        ui.label(label);
                        ui.label(coloured(ok, text, if ok { OK } else { WARN }, false));
                        ui.end_row();
                    };
                    row(
                        ui,
                        "Trainer",
                        trainer_ready,
                        match (&trainer, trainer_ready) {
                            (Some(version), true) if !version.is_empty() => format!(
                                "LeonidaTrainer.asi v{version} · {}",
                                mb(asi_size)
                            ),
                            (_, true) => format!("LeonidaTrainer.asi · {}", mb(asi_size)),
                            _ => "not installed yet · step 3".to_string(),
                        },
                    );
                    row(
                        ui,
                        "ASI loader",
                        loader.is_some(),
                        match loader {
                            Some(name) => name.to_string(),
                            None => "missing · step 2".to_string(),
                        },
                    );
                    row(
                        ui,
                        "Visual C++ runtime",
                        self.prereq == Some(true),
                        match self.prereq {
                            Some(true) => "ready".to_string(),
                            Some(false) => "missing · step 2".to_string(),
                            None => "not checked".to_string(),
                        },
                    );
                    row(
                        ui,
                        "ViceHook",
                        hook,
                        if hook {
                            "found".to_string()
                        } else {
                            "not found · only two mods need it".to_string()
                        },
                    );
                    row(
                        ui,
                        "Community mods",
                        true,
                        match installed_mods {
                            0 => "none installed · optional".to_string(),
                            1 => "1 installed".to_string(),
                            count => format!("{count} installed"),
                        },
                    );
                });
        });

        ui.add_space(10.0);
        glass_frame(Some(OK), 12, 16.0).show(ui, |ui| {
            ui.label(strong("In game", 15.0));
            ui.label("Start the game through Vodka, then press F7 to open the trainer.");
            ui.label(
                RichText::new("F3 searches the menu · Ctrl+Shift+N toggles noclip")
                    .small()
                    .color(BODY),
            );
            ui.label(
                RichText::new("Settings: %LOCALAPPDATA%\\Leonida Trainer\\LeonidaTrainer.ini")
                    .small()
                    .color(DIM),
            );
        });

        ui.add_space(10.0);
        ui.horizontal_wrapped(|ui| {
            let has_folder = self.target.exists;
            if glass_button(ui, "Game folder", None, has_folder) {
                if let Some(folder) = self.folder() {
                    reveal(&folder);
                }
            }
            if glass_button(ui, "Settings folder", None, true) {
                let dir = data_dir();
                let _ = std::fs::create_dir_all(&dir);
                reveal(&dir);
            }
            if glass_button(ui, "Mods folder", None, has_folder) {
                if let Some(folder) = self.folder() {
                    let mods = folder.join("mods");
                    let _ = std::fs::create_dir_all(&mods);
                    reveal(&mods);
                }
            }
            let report = probe_report();
            let has_report = report.is_file();
            if glass_button(ui, "Probe report", None, has_report) {
                reveal(&report);
            }
            if glass_button(ui, "Setup log", None, true) {
                reveal(&data_dir().join("setup.log"));
            }
        });
    }

    // ------------------------------------------------------------ footer

    fn nav_bar(&mut self, ui: &mut egui::Ui) {
        ui.horizontal(|ui| {
            let bad = self.status.contains("failed") || self.status.contains("Could not");
            ui.add(
                egui::Label::new(
                    RichText::new(&self.status)
                        .small()
                        .color(if bad { ERR } else { Color32::from_rgb(186, 192, 205) }),
                )
                .truncate(),
            );
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                let next_label = match self.step {
                    Step::Done => "Close",
                    _ => "Next  →",
                };
                let can_next = match self.step {
                    Step::Folder => self.target.exists,
                    _ => true,
                };
                if glass_button(ui, next_label, Some(ACCENT), can_next) {
                    if self.step == Step::Folder {
                        remember_folder(&self.path);
                    }
                    match self.step {
                        Step::Done => ui.ctx().send_viewport_cmd(egui::ViewportCommand::Close),
                        step => {
                            self.step = Step::from_index(step.index() + 1);
                            if self.step.index() >= Step::Trainer.index() && !self.release_asked {
                                self.release_asked = true;
                                let ctx = ui.ctx().clone();
                                self.check_release(&ctx);
                            }
                        }
                    }
                }
                if self.step != Step::Folder && glass_button(ui, "←  Back", None, true) {
                    self.step = Step::from_index(self.step.index().saturating_sub(1));
                }
                if self.step == Step::Folder && !self.target.exists {
                    ui.label(
                        RichText::new("choose a folder to continue")
                            .small()
                            .color(DIM),
                    );
                }
            });
        });
    }

    fn log_panel(&mut self, ui: &mut egui::Ui) {
        glass_frame(None, 10, 10.0).show(ui, |ui| {
            egui::ScrollArea::vertical()
                .max_height(110.0)
                .stick_to_bottom(true)
                .show(ui, |ui| {
                    for line in &self.log {
                        ui.label(
                            RichText::new(line)
                                .monospace()
                                .small()
                                .color(Color32::from_rgb(160, 167, 182)),
                        );
                    }
                });
        });
    }
}

/// Thin glass strip, used for the step bar and other full-width rows.
fn glass_row(ui: &mut egui::Ui, add: impl FnOnce(&mut egui::Ui)) {
    glass_frame(None, 10, 8.0).show(ui, add);
}

/// Two letters that stand in for a mod while its picture is missing.
fn initials(name: &str) -> String {
    let mut out = String::new();
    for word in name.split_whitespace() {
        if let Some(first) = word.chars().next() {
            out.extend(first.to_uppercase());
        }
        if out.chars().count() == 2 {
            break;
        }
    }
    if out.is_empty() {
        "?".to_string()
    } else {
        out
    }
}

/// The thumbnail of a mod row: the picture when it arrived, otherwise initials on an accent tile.
fn paint_tile(
    painter: &egui::Painter,
    rect: Rect,
    name: &str,
    accent: Color32,
    texture: Option<&TextureHandle>,
) {
    painter.rect_filled(rect, 12.0, accent.gamma_multiply(0.30));
    match texture {
        Some(texture) => {
            painter.image(
                texture.id(),
                rect.shrink(3.0),
                Rect::from_min_max(Pos2::ZERO, Pos2::new(1.0, 1.0)),
                Color32::WHITE,
            );
        }
        None => {
            painter.text(
                rect.center(),
                Align2::CENTER_CENTER,
                initials(name),
                FontId::proportional(17.0),
                TEXT,
            );
        }
    }
    painter.rect_stroke(rect, 12.0, egui::Stroke::new(1.0_f32, accent.gamma_multiply(0.55)));
}

/// Reads the version the setup wrote next to the trainer.
fn installed_version(path: &str) -> Option<String> {
    let dir = PathBuf::from(path.trim());
    if !dir.join("LeonidaTrainer.asi").is_file() {
        return None;
    }
    let text = std::fs::read_to_string(dir.join("LeonidaTrainer-version.txt")).ok()?;
    Some(text.trim().trim_start_matches('v').to_string())
}

impl eframe::App for App {
    fn clear_color(&self, _visuals: &egui::Visuals) -> [f32; 4] {
        let base = Color32::from_rgb(12, 14, 20);
        [
            base.r() as f32 / 255.0,
            base.g() as f32 / 255.0,
            base.b() as f32 / 255.0,
            1.0,
        ]
    }

    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        self.drain(ctx);
        if self.crashed.is_some() {
            self.crashed_panel(ctx);
            return;
        }
        // A panic in one page used to take the whole window down without a word (release builds abort).
        // Now it is caught, written to setup.log and shown, and the window stays open.
        let outcome = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| self.drive(ctx)));
        if let Err(payload) = outcome {
            let text = panic_text(payload.as_ref());
            append_log(&format!("ui panic: {text}"));
            self.crashed = Some(text);
            ctx.request_repaint();
        }
    }
}

impl App {
    /// One frame of the wizard: background, header, page, footer.
    fn drive(&mut self, ctx: &egui::Context) {
        if !self.centred {
            self.centred = true;
            // egui cannot centre the window for us; ask for the position once the monitor size is known.
            if let Some(size) = ctx.input(|i| i.viewport().monitor_size) {
                let window = egui::vec2(1010.0, 700.0);
                let x = ((size.x - window.x) * 0.5).max(0.0);
                let y = ((size.y - window.y) * 0.5).max(0.0);
                ctx.send_viewport_cmd(egui::ViewportCommand::OuterPosition(egui::pos2(x, y)));
            }
        }
        paint_background(ctx);

        egui::TopBottomPanel::top("header")
            .frame(egui::Frame::none().inner_margin(egui::Margin::symmetric(20.0, 12.0)))
            .show(ctx, |ui| {
                column(ui, |ui| {
                    self.header(ui);
                    ui.add_space(8.0);
                    self.step_bar(ui);
                });
            });

        egui::TopBottomPanel::bottom("nav")
            .frame(egui::Frame::none().inner_margin(egui::Margin::symmetric(20.0, 10.0)))
            .show(ctx, |ui| column(ui, |ui| self.nav_bar(ui)));

        if self.show_log {
            egui::TopBottomPanel::bottom("log")
                .frame(egui::Frame::none().inner_margin(egui::Margin::symmetric(20.0, 6.0)))
                .show(ctx, |ui| column(ui, |ui| self.log_panel(ui)));
        }

        egui::CentralPanel::default()
            .frame(egui::Frame::none().inner_margin(egui::Margin::symmetric(20.0, 14.0)))
            .show(ctx, |ui| {
                egui::ScrollArea::vertical()
                    .auto_shrink([false, false])
                    .show(ui, |ui| {
                        column(ui, |ui| {
                            self.page(ui);
                            ui.add_space(12.0);
                        });
                    });
            });
    }

    /// Draws the current page. A page that is shorter than the window is nudged towards the middle
    /// instead of clinging to the top with a hand's width of empty window under it.
    fn page(&mut self, ui: &mut egui::Ui) {
        let available = ui.available_height();
        let offset = (self.slack * 0.35).clamp(0.0, 120.0);
        if offset > 0.5 {
            ui.add_space(offset);
        }
        let start = ui.cursor().top();
        match self.step {
            Step::Folder => self.step_folder(ui),
            Step::Checks => self.step_checks(ui),
            Step::Trainer => self.step_trainer(ui),
            Step::Mods => self.step_mods(ui),
            Step::Done => self.step_done(ui),
        }
        self.slack = available - offset - (ui.cursor().top() - start);
    }

    /// Shown instead of the wizard when a page panicked: the window stays open, the log has the details.
    fn crashed_panel(&mut self, ctx: &egui::Context) {
        egui::CentralPanel::default()
            .frame(egui::Frame::none().inner_margin(egui::Margin::symmetric(20.0, 18.0)))
            .show(ctx, |ui| {
                column(ui, |ui| {
                    ui.add_space(6.0);
                    ui.label(RichText::new("The setup hit an error").heading().color(ERR));
                    ui.label(
                        RichText::new(
                            "The window is still open and nothing was written to your game folder by this \
                             frame. The full text is in setup.log.",
                        )
                        .color(BODY),
                    );
                    if let Some(message) = self.crashed.clone() {
                        ui.add_space(6.0);
                        glass_frame(None, 12, 12.0).show(ui, |ui| {
                            ui.label(RichText::new(message).monospace().small().color(DIM));
                        });
                    }
                    ui.add_space(12.0);
                    ui.horizontal(|ui| {
                        if glass_button(ui, "Open setup log", None, true) {
                            reveal(&data_dir().join("setup.log"));
                        }
                        if glass_button(ui, "Open data folder", None, true) {
                            let dir = data_dir();
                            let _ = std::fs::create_dir_all(&dir);
                            reveal(&dir);
                        }
                        if glass_button(ui, "Close", Some(ACCENT), true) {
                            ui.ctx().send_viewport_cmd(egui::ViewportCommand::Close);
                        }
                    });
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
        .with_inner_size([1010.0, 700.0])
        .with_min_inner_size([780.0, 560.0])
        .with_title("Leonida Trainer setup")
        .with_resizable(true);
    if let Some(icon) = icon {
        viewport = viewport.with_icon(icon);
    }
    append_log("opening the window");
    let result = eframe::run_native(
        "Leonida Trainer setup",
        eframe::NativeOptions {
            viewport,
            ..Default::default()
        },
        Box::new(|cc| Ok(Box::new(App::new(cc)))),
    );
    if let Err(error) = &result {
        append_log(&format!("the window could not open: {error}"));
        show_error(
            "Leonida Trainer setup could not open its window",
            &format!(
                "{error}\n\nThis usually means the graphics driver does not give the setup an OpenGL 3 \
                 context. The log has the details:\n{}",
                data_dir().join("setup.log").display()
            ),
        );
    }
    result
}

/// A blocking message box. The setup has no console (`windows_subsystem = "windows"`), so without this a
/// failure before the first frame would look like a file that does not run at all.
#[cfg(windows)]
#[link(name = "user32")]
extern "system" {
    fn MessageBoxW(
        hwnd: *mut core::ffi::c_void,
        text: *const u16,
        caption: *const u16,
        kind: u32,
    ) -> i32;
}

fn show_error(title: &str, text: &str) {
    append_log(&format!("{title}: {text}"));
    #[cfg(windows)]
    {
        use std::os::windows::ffi::OsStrExt;
        let wide = |value: &str| -> Vec<u16> {
            std::ffi::OsStr::new(value)
                .encode_wide()
                .chain(std::iter::once(0))
                .collect()
        };
        let (text, title) = (wide(text), wide(title));
        // 0x10 = MB_ICONERROR, 0x0 = MB_OK
        unsafe {
            MessageBoxW(std::ptr::null_mut(), text.as_ptr(), title.as_ptr(), 0x10);
        }
    }
    #[cfg(not(windows))]
    {
        eprintln!("{title}: {text}");
    }
}
