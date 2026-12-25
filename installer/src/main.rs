// SPDX-License-Identifier: GPL-3.0-or-later
//! Leonida Trainer setup.
//!
//! One window, five steps: find the game folder, see what this PC already has, drop the trainer in,
//! pick a community mod or two if you want them, and read what to press in game.
//!
//! The window is an app bar over a sidebar of steps, one page in the middle and a footer with the
//! status line and the navigation buttons. Every colour comes from one palette (`look`, further
//! down), and the layout is plain egui, so nothing can overlap at any window size. All the actual
//! work — downloading, unpacking, writing — happens on worker threads and reports back through
//! `Msg`, so the window never freezes and never installs anything twice.
#![cfg_attr(all(not(debug_assertions), windows), windows_subsystem = "windows")]

use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::mpsc::{channel, Receiver, Sender};
use std::time::Duration;

use eframe::egui::{
    self, Align2, Color32, FontFamily, FontId, Pos2, Rect, RichText, Stroke, TextStyle,
    TextureHandle, TextureOptions,
};

// ---------------------------------------------------------------- constants

/// Logo shown in the app bar and used as the window icon. Optional: the window still works if it
/// cannot be decoded.
const LOGO_BYTES: &[u8] = include_bytes!("../../assets/logo.png");

/// Written next to the payload by the packaging step; empty when built without a payload.
const PAYLOAD: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/payload_leonida.asi"));
const PAYLOAD_VERSION: &str = include_str!(concat!(env!("OUT_DIR"), "/payload_version.txt"));

const VERSION: &str = env!("CARGO_PKG_VERSION");

const REPO: &str = "Manixpcshot/Leonida-Trainer";
const REPO_URL: &str = "https://github.com/Manixpcshot/Leonida-Trainer";
const RELEASES_URL: &str = "https://github.com/Manixpcshot/Leonida-Trainer/releases";
/// Where the two dependencies that are not on GitHub releases come from.
const SCRIPTHOOK_PAGE: &str = "https://www.dev-c.com/gtav/scripthookv/";
const DOTNET_RELEASES: &str = "https://github.com/scripthookvdotnet/scripthookvdotnet/releases";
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

/// Inter for everything that is read, subset to Latin plus the symbols this window prints. Three
/// static faces, so a heading can be a real weight instead of the same thin default everywhere.
const FONT_REGULAR: &[u8] = include_bytes!("../../tools/fonts/Inter-Regular.ttf");
const FONT_MEDIUM: &[u8] = include_bytes!("../../tools/fonts/Inter-Medium.ttf");
const FONT_SEMIBOLD: &[u8] = include_bytes!("../../tools/fonts/Inter-SemiBold.ttf");
/// Orbitron for the wordmark and the step numbers: the same face the overlay uses for its banner, so
/// the setup and the menu look like one product.
const FONT_DISPLAY: &[u8] = include_bytes!("../../tools/fonts/Orbitron.ttf");


/// One square picture per mod, in `MODS` order: dark navy tiles with the mod's own subject, so the
/// mods step looks right with no internet at all.
const MOD_ART: [&[u8]; 8] = [
    include_bytes!("../../assets/mods/grandtheftmenu.png"),
    include_bytes!("../../assets/mods/leonida-map-tracker.png"),
    include_bytes!("../../assets/mods/menyoo.png"),
    include_bytes!("../../assets/mods/persistent-bodyguard.png"),
    include_bytes!("../../assets/mods/real-car-logos.png"),
    include_bytes!("../../assets/mods/simple-gangwar.png"),
    include_bytes!("../../assets/mods/packfile-limit-adjuster.png"),
    include_bytes!("../../assets/mods/no-boundary-limits.png"),
];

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
    /// Unpacked into `scripts\`, for the ScriptHookVDotNet scripts.
    IntoScripts,
    /// Unpacked next to the game exe: `.asi` plugins and the files they read.
    IntoRoot,
    /// The archive carries its own installer: unpack it to a helper folder and open that folder.
    OwnInstaller,
}

/// What a mod needs before it can run. The setup checks for each one on disk, so a mod that cannot
/// work is shown as such instead of installed and forgotten.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Dep {
    Nothing,
    ViceHook,
    ScriptHookV,
    DotNet,
}

impl Dep {
    fn label(self) -> &'static str {
        match self {
            Dep::Nothing => "",
            Dep::ViceHook => "ViceHook",
            Dep::ScriptHookV => "ScriptHookV",
            Dep::DotNet => "ScriptHookVDotNet",
        }
    }

    fn present(self, path: &str) -> bool {
        let root = launcher_root(path);
        match self {
            Dep::Nothing => true,
            Dep::ViceHook => vicehook_present(path),
            Dep::ScriptHookV => ["ScriptHookV.dll"]
                .iter()
                .any(|name| root.join(name).is_file() || root.join("mods").join(name).is_file()),
            Dep::DotNet => [
                "ScriptHookVDotNet.asi",
                "ScriptHookVDotNet3.asi",
                "ScriptHookVDotNet.dll",
                "ScriptHookVDotNet3.dll",
            ]
            .iter()
            .any(|name| root.join(name).is_file() || root.join("mods").join(name).is_file()),
        }
    }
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
    dep: Dep,
    blurb: &'static str,
    note: &'static str,
    key: &'static str,
}

/// Community mods that publish a ready-made archive on their own GitHub releases. Nothing is
/// bundled here: the setup downloads the official file and unpacks it the way each mod documents,
/// so the authors stay in control of their files and their licenses.
///
/// To add a mod, add one entry here. `prefix`/`suffix` select the asset inside the release, `mode`
/// says where it goes and `dep` what has to be installed for it to work.
const MODS: [ModEntry; 8] = [
    ModEntry {
        name: "GrandTheftMenu",
        author: "APOTHEKKER",
        tint: Color32::from_rgb(88, 150, 255),
        repo: "APOTHEKKER/GrandTheftMenu",
        prefix: "GTM_v",
        suffix: "_PC-XBOX.zip",
        mode: ModMode::IntoMods,
        dep: Dep::Nothing,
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
        dep: Dep::ViceHook,
        blurb: "Collectible markers on the map, auto-ticking, with routes to the nearest one.",
        note: "Needs ViceHook 0.10+ in the same mods folder (VISE also works)",
        key: "N",
    },
    ModEntry {
        name: "Menyoo",
        author: "MAFINS",
        tint: Color32::from_rgb(236, 116, 214),
        repo: "MAFINS/MenyooSP",
        prefix: "MenyooSP",
        suffix: ".zip",
        mode: ModMode::IntoRoot,
        dep: Dep::ScriptHookV,
        blurb: "The veteran single-player trainer: spawner, vehicles, peds, world, teleports.",
        note: "Writes Menyoo.asi and the menyooStuff folder next to the game exe",
        key: "F8",
    },
    ModEntry {
        name: "Persistent Bodyguard",
        author: "affifuddin-hazam",
        tint: Color32::from_rgb(226, 176, 74),
        repo: "affifuddin-hazam/persistent-bodyguard",
        prefix: "PersistentBodyguard-v",
        suffix: ".zip",
        mode: ModMode::IntoMods,
        dep: Dep::ViceHook,
        blurb: "Hire up to 7 bodyguards that follow you, take orders and stay hired after a reload.",
        note: "Needs ViceHook 0.10+ in the same mods folder",
        key: "F3",
    },
    ModEntry {
        name: "Real Car Logos",
        author: "robin00795",
        tint: Color32::from_rgb(176, 140, 255),
        repo: "robin00795/gta6-real-car-logos",
        prefix: "Vrais-Logos-Voitures-",
        suffix: ".zip",
        mode: ModMode::OwnInstaller,
        dep: Dep::Nothing,
        blurb: "Real badges on cars and steering wheels, plus real vehicle names in 13 languages.",
        note: "~300 MB · needs ~3 GB free · run its own Installer.bat afterwards",
        key: "-",
    },
    ModEntry {
        name: "Simple GangWar",
        author: "David-Lor",
        tint: Color32::from_rgb(255, 138, 76),
        repo: "David-Lor/GTAV-SimpleGangWar",
        prefix: "GTAV-SimpleGangWar-",
        suffix: ".zip",
        mode: ModMode::IntoScripts,
        dep: Dep::DotNet,
        blurb: "Point at two spawns and two teams fight it out where you stand.",
        note: "Writes the .cs script into scripts\\ · needs ScriptHookVDotNet",
        key: "B",
    },
    ModEntry {
        name: "Packfile Limit Adjuster",
        author: "Chiheb-Bacha",
        tint: Color32::from_rgb(128, 196, 255),
        repo: "Chiheb-Bacha/PackfileLimitAdjusterEnhanced",
        prefix: "PackFileLimitAdjuster",
        suffix: "Enhanced.zip",
        mode: ModMode::IntoRoot,
        dep: Dep::Nothing,
        blurb: "Raises the packfile limits, so added vehicles, peds and maps stop getting dropped.",
        note: "Writes the adjuster and its .ini next to the game exe",
        key: "-",
    },
    ModEntry {
        name: "No Boundary Limits",
        author: "Chiheb-Bacha",
        tint: Color32::from_rgb(255, 208, 110),
        repo: "Chiheb-Bacha/NoBoundaryLimitsEnhanced",
        prefix: "NoBoundaryLimitsEnhanced",
        suffix: ".zip",
        mode: ModMode::IntoRoot,
        dep: Dep::Nothing,
        blurb: "Takes the invisible wall off the map edge, so you can fly out over the water.",
        note: "Writes the .asi next to the game exe",
        key: "-",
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

/// The five pages, in the order they are meant to be read. One decision per page: a page that asks
/// for two things is a page people skip past.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Step {
    Folder,
    Checks,
    Trainer,
    Mods,
    Finish,
}

impl Step {
    /// The order the sections sit in the panel: Play first, the way a launcher opens, then the wizard
    /// left to right. `FLOW` is the order Continue walks.
    const ORDER: [Step; 5] = [Step::Finish, Step::Folder, Step::Checks, Step::Trainer, Step::Mods];
    const FLOW: [Step; 5] = [Step::Folder, Step::Checks, Step::Trainer, Step::Mods, Step::Finish];

    fn index(self) -> usize {
        match self {
            Step::Folder => 0,
            Step::Checks => 1,
            Step::Trainer => 2,
            Step::Mods => 3,
            Step::Finish => 4,
        }
    }

    fn from_index(index: usize) -> Self {
        match index {
            1 => Step::Checks,
            2 => Step::Trainer,
            3 => Step::Mods,
            4 => Step::Finish,
            _ => Step::Folder,
        }
    }

    fn label(self) -> &'static str {
        match self {
            Step::Folder => "Setup",
            Step::Checks => "Runtimes",
            Step::Trainer => "Trainer",
            Step::Mods => "Mods",
            Step::Finish => "Play",
        }
    }

    fn note(self) -> &'static str {
        match self {
            Step::Folder => "the game folder",
            Step::Checks => "loaders and runtime",
            Step::Trainer => "install or update",
            Step::Mods => "optional extras",
            Step::Finish => "state of the install",
        }
    }

    /// The icon of the section: the same shape the page is about.
    fn icon(self) -> Icon {
        match self {
            Step::Folder => Icon::Folder,
            Step::Checks => Icon::Shield,
            Step::Trainer => Icon::Download,
            Step::Mods => Icon::Grid,
            Step::Finish => Icon::Play,
        }
    }

    /// The colour this page is drawn in: the eyebrow, the hero card and the section badge agree.
    fn accent(self) -> Color32 {
        match self {
            Step::Folder => ORANGE,
            Step::Checks => SUN,
            Step::Trainer => MINT,
            Step::Mods => VIOLET,
            Step::Finish => GREEN_STEP,
        }
    }

    /// The two lines a page opens with: what it is called and what it answers.
    fn heading(self) -> (&'static str, &'static str) {
        match self {
            Step::Folder => (
                "Where is your game?",
                "Point the setup at your launcher folder — the one with the game exe and its ASI \
                 loader. Nothing else on this PC is touched.",
            ),
            Step::Checks => (
                "What this PC needs",
                "Three things, installed once. Whatever is already there is left alone — no \
                 download, no change.",
            ),
            Step::Trainer => (
                "Install the trainer",
                "One file goes into the folder you picked. Take the build baked into this setup, or \
                 the newest release from GitHub.",
            ),
            Step::Mods => (
                "Community mods",
                "Optional. Each one comes from its author's own GitHub release, into the launcher's \
                 mods folder. Nothing is bundled here.",
            ),
            Step::Finish => (
                "Ready to play",
                "Read from the disk just now — not remembered from an earlier page. Start the game \
                 through your launcher and press F7.",
            ),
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
    /// Everything, with the one folder the archive wraps it in removed.
    AllButFirstSegment,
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
            Take::AllButFirstSegment => match relative.find('/') {
                Some(index) => relative.get(index + 1..).unwrap_or_default().to_string(),
                None => relative.clone(),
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

/// Unpacks a mod straight into `dest`: the game folder for an `.asi`, `scripts\` for a
/// ScriptHookVDotNet script. A flat archive lands as it is, a zip that wraps everything in one folder
/// loses that folder, and anything else keeps its structure — including the `menyooStuff` folder a
/// plugin reads next to its `.asi`.
fn unzip_flat(bytes: &[u8], dest: &Path) -> Result<usize, String> {
    let flat = is_flat(bytes);
    let wrapped = !flat && wrapped_in_one_folder(bytes);
    back_up_overwrites(bytes, dest, wrapped);
    if flat {
        unzip_into(bytes, Take::RootFiles, dest)
    } else if wrapped {
        unzip_into(bytes, Take::AllButFirstSegment, dest)
    } else {
        unzip_into(bytes, Take::Everything, dest)
    }
}

/// True when every file in the archive sits directly in it, with no folders at all.
fn is_flat(bytes: &[u8]) -> bool {
    let Ok(mut archive) = open_zip(bytes) else {
        return false;
    };
    let mut found = false;
    for index in 0..archive.len() {
        let Ok(file) = archive.by_index(index) else {
            continue;
        };
        if file.is_dir() {
            continue;
        }
        found = true;
        if file.name().contains('/') {
            return false;
        }
    }
    found
}

/// True when every file in the archive sits inside the same single top-level folder.
fn wrapped_in_one_folder(bytes: &[u8]) -> bool {
    let Ok(mut archive) = open_zip(bytes) else {
        return false;
    };
    let mut root: Option<String> = None;
    for index in 0..archive.len() {
        let Ok(file) = archive.by_index(index) else {
            continue;
        };
        if file.is_dir() {
            continue;
        }
        let Some(relative) = safe_relative(file.name()) else {
            continue;
        };
        let Some((first, _)) = relative.split_once('/') else {
            return false;
        };
        match &root {
            None => root = Some(first.to_string()),
            Some(name) if name != first => return false,
            Some(_) => {}
        }
    }
    root.is_some()
}

/// Anything the mod would replace next to the game exe is copied to `<name>.bak` first, the same
/// courtesy the setup gives its own `LeonidaTrainer.asi`. `wrapped` strips the archive's wrapper
/// folder, so the check looks where the files will actually land.
fn back_up_overwrites(bytes: &[u8], dest: &Path, wrapped: bool) {
    let Ok(mut archive) = open_zip(bytes) else {
        return;
    };
    let mut names = Vec::new();
    for index in 0..archive.len() {
        if let Ok(file) = archive.by_index(index) {
            if !file.is_dir() {
                names.push(file.name().to_string());
            }
        }
    }
    for name in names {
        let Some(relative) = safe_relative(&name) else {
            continue;
        };
        let relative = match (wrapped, relative.split_once('/')) {
            (true, Some((_, rest))) if !rest.is_empty() => rest.to_string(),
            _ => relative,
        };
        let target = dest.join(relative.replace('/', std::path::MAIN_SEPARATOR_STR));
        if target.is_file() {
            let mut backup = target.clone().into_os_string();
            backup.push(".bak");
            let _ = std::fs::copy(&target, PathBuf::from(backup));
        }
    }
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

/// Looks for a launcher folder by itself, so step 1 is usually already filled in. Bounded on
/// purpose: a list of the places a launcher is ever unpacked to, three levels deep, a few hundred
/// folders per run. It never walks the whole disk and never opens a file it finds.
fn autodetect() -> Option<String> {
    let mut roots: Vec<PathBuf> = Vec::new();
    for var in [
        "LOCALAPPDATA",
        "PROGRAMFILES",
        "PROGRAMFILES(X86)",
        "USERPROFILE",
    ] {
        if let Ok(value) = std::env::var(var) {
            roots.push(PathBuf::from(value));
        }
    }
    if let Ok(home) = std::env::var("USERPROFILE") {
        for sub in ["Desktop", "Downloads", "Documents"] {
            roots.push(PathBuf::from(&home).join(sub));
        }
    }
    for letter in ["C", "D", "E", "F", "G"] {
        roots.push(PathBuf::from(format!("{letter}:\\")));
    }

    let mut best: Option<(u32, String)> = None;
    let mut budget = 900usize;
    for root in roots {
        if budget == 0 {
            break;
        }
        scan_for_launcher(&root, 0, &mut best, &mut budget);
    }
    best.map(|(_, path)| path)
}

/// Scores one folder tree: a loader, an exe and a launcher-shaped name each add to the score, and the
/// best-scoring folder wins (the shorter path wins a tie).
fn scan_for_launcher(
    dir: &Path,
    depth: usize,
    best: &mut Option<(u32, String)>,
    budget: &mut usize,
) {
    if *budget == 0 || depth > 2 {
        return;
    }
    let Ok(entries) = std::fs::read_dir(dir) else {
        return;
    };
    for entry in entries.flatten() {
        if *budget == 0 {
            return;
        }
        *budget -= 1;
        let path = entry.path();
        if !path.is_dir() {
            continue;
        }
        let name = path
            .file_name()
            .map(|name| name.to_string_lossy().to_ascii_lowercase())
            .unwrap_or_default();
        if matches!(
            name.as_str(),
            "windows"
                | "system32"
                | "winsxs"
                | "programdata"
                | "$recycle.bin"
                | "node_modules"
                | "appdata"
                | "microsoft"
                | "packages"
                | "installer"
                | "temp"
        ) {
            continue;
        }
        let (mut loader, mut exes) = (None, 0);
        scan_folder(&path, &mut loader, &mut exes);
        let mut score = 0;
        if loader.is_some() {
            score += 4;
        }
        if exes > 0 {
            score += 3;
        }
        if ["vodka", "vise", "minixs", "larp"]
            .iter()
            .any(|needle| name.contains(needle))
        {
            score += 4;
        }
        if score >= 6 {
            let replace = match best {
                None => true,
                Some((best_score, best_path)) => {
                    score > *best_score
                        || (score == *best_score && path.as_os_str().len() < best_path.len())
                }
            };
            if replace {
                *best = Some((score, path.display().to_string()));
            }
        }
        scan_for_launcher(&path, depth + 1, best, budget);
    }
}

// ---------------------------------------------------------------- look

// The palette is one flat list, so the whole launcher can be re-skinned in one place. Names are the
// job the colour does, not the colour it is: the sidebar, the cards and the footer all pull from
// here and nothing below picks a colour of its own.
const INK: Color32 = Color32::from_rgb(9, 9, 10);
const INK_TOP: Color32 = Color32::from_rgb(13, 13, 14);
const PANEL: Color32 = Color32::from_rgb(14, 14, 15);
const CARD: Color32 = Color32::from_rgb(21, 21, 23);
const CARD_HI: Color32 = Color32::from_rgb(31, 31, 35);
const LINE: Color32 = Color32::from_rgb(39, 39, 44);
const TEXT: Color32 = Color32::from_rgb(245, 245, 246);
const BODY: Color32 = Color32::from_rgb(168, 168, 175);
const DIM: Color32 = Color32::from_rgb(117, 117, 123);
/// The one accent the window leans on: the main action, the active section, the live link.
const ORANGE: Color32 = Color32::from_rgb(255, 118, 38);
const HOT: Color32 = Color32::from_rgb(255, 77, 126);
const SUN: Color32 = Color32::from_rgb(255, 168, 76);
const MINT: Color32 = Color32::from_rgb(72, 210, 130);
const VIOLET: Color32 = Color32::from_rgb(139, 110, 255);
const BLUE: Color32 = Color32::from_rgb(56, 132, 255);
const OK: Color32 = Color32::from_rgb(95, 214, 149);
/// The green of the Play page: the same one the overlay uses for a ready state.
const GREEN_STEP: Color32 = Color32::from_rgb(72, 210, 130);
const WARN: Color32 = Color32::from_rgb(240, 178, 74);
const ERR: Color32 = Color32::from_rgb(235, 90, 95);

/// The ink a filled orange button writes in: dark, not white, so the ramp stays legible.
const ON_ORANGE: Color32 = Color32::from_rgb(22, 13, 6);

// Geometry of the shell: a section panel down the left, the page column beside it, a status strip
// and the bottom bar under both.
const SIDE_W: f32 = 236.0;
const FOOT_H: f32 = 64.0;
const STRIP_H: f32 = 30.0;
const PAGE_PAD: f32 = 34.0;
const CARD_R: f32 = 12.0;
const GAP: f32 = 14.0;
const ROW_H: f32 = 64.0;

fn lerp_u8(a: u8, b: u8, t: f32) -> u8 {
    (a as f32 + (b as f32 - a as f32) * t.clamp(0.0, 1.0)).round() as u8
}

/// Blends two opaque colours. Keeps the palette above as named values while the drawing code can ask
/// for "a card tinted like the accent" without a second constant for every combination.
fn mix(a: Color32, b: Color32, t: f32) -> Color32 {
    Color32::from_rgb(
        lerp_u8(a.r(), b.r(), t),
        lerp_u8(a.g(), b.g(), t),
        lerp_u8(a.b(), b.b(), t),
    )
}

fn display(text: impl Into<String>, size: f32) -> RichText {
    RichText::new(text.into()).font(FontId::new(size, FontFamily::Name("display".into())))
}

fn semibold(text: impl Into<String>, size: f32) -> RichText {
    RichText::new(text.into()).font(FontId::new(size, FontFamily::Name("semibold".into())))
}

fn medium(text: impl Into<String>, size: f32) -> RichText {
    RichText::new(text.into()).font(FontId::new(size, FontFamily::Name("medium".into())))
}

fn body(text: impl Into<String>, size: f32) -> RichText {
    RichText::new(text.into()).font(FontId::new(size, FontFamily::Proportional))
}

/// Deep navy at the top, near-black at the bottom, two soft light sources and one slow breath, so the
/// window does not look like a flat rectangle of colour behind the cards.
fn paint_background(ctx: &egui::Context, time: f64) {
    let rect = ctx.screen_rect();
    let painter = ctx.layer_painter(egui::LayerId::background());
    // Two lights and a flat base: a launcher is a dark room with one warm lamp in it, not a gradient.
    let bands = 40;
    for band in 0..bands {
        let t0 = band as f32 / bands as f32;
        let t1 = (band + 1) as f32 / bands as f32;
        painter.rect_filled(
            egui::Rect::from_min_max(
                egui::pos2(rect.left(), rect.top() + rect.height() * t0),
                egui::pos2(rect.right(), rect.top() + rect.height() * t1 + 1.0),
            ),
            0.0,
            mix(INK_TOP, INK, t0),
        );
    }
    let breathe = ((time * 0.35).sin() as f32 * 0.5 + 0.5) * 4.0;
    for (center, radius, color, peak) in [
        (
            egui::pos2(rect.left() + SIDE_W + (rect.width() - SIDE_W) * 0.62, rect.top() - 150.0),
            560.0,
            ORANGE,
            13.0 + breathe,
        ),
        (
            egui::pos2(rect.left() + 40.0, rect.bottom() + 80.0),
            320.0,
            HOT,
            7.0,
        ),
    ] {
        let rings = 22;
        for index in (1..=rings).rev() {
            let t = index as f32 / rings as f32;
            let alpha = (peak * (1.0 - t).powi(2)) as u8;
            if alpha == 0 {
                continue;
            }
            painter.circle_filled(center, radius * t, color.gamma_multiply(alpha as f32 / 255.0));
        }
    }
}

fn fonts(ctx: &egui::Context) {
    let mut defs = egui::FontDefinitions::default();
    for (name, bytes) in [
        ("inter", FONT_REGULAR),
        ("inter-medium", FONT_MEDIUM),
        ("inter-semibold", FONT_SEMIBOLD),
        ("orbitron", FONT_DISPLAY),
    ] {
        defs.font_data
            .insert(name.to_owned(), egui::FontData::from_static(bytes));
    }
    // Inter first, the built-in faces behind it: any glyph Inter does not carry still renders.
    let proportional = defs
        .families
        .entry(FontFamily::Proportional)
        .or_default();
    proportional.insert(0, "inter".to_owned());
    for (family, face) in [
        ("medium", "inter-medium"),
        ("semibold", "inter-semibold"),
        ("display", "orbitron"),
    ] {
        defs.families
            .entry(FontFamily::Name(family.into()))
            .or_default()
            .push(face.to_owned());
    }
    ctx.set_fonts(defs);
}

fn style(ctx: &egui::Context) {
    let mut style = (*ctx.style()).clone();
    style.visuals = egui::Visuals::dark();
    style.visuals.panel_fill = Color32::TRANSPARENT;
    style.visuals.window_fill = PANEL;
    style.visuals.extreme_bg_color = INK;
    style.visuals.faint_bg_color = CARD;
    style.visuals.selection.bg_fill = HOT.gamma_multiply(0.45);
    style.visuals.selection.stroke = Stroke::new(1.0_f32, TEXT);
    style.visuals.hyperlink_color = MINT;
    style.visuals.override_text_color = Some(TEXT);
    // Widget defaults only matter for the text field and the scrollbar: every button in this window
    // is drawn by hand further down.
    let widgets = &mut style.visuals.widgets;
    widgets.noninteractive.bg_fill = Color32::TRANSPARENT;
    widgets.noninteractive.bg_stroke = Stroke::new(1.0_f32, LINE);
    widgets.noninteractive.fg_stroke = Stroke::new(1.0_f32, TEXT);
    widgets.noninteractive.rounding = egui::Rounding::same(10.0);
    for (visual, fill, border) in [
        (&mut widgets.inactive, INK, LINE),
        (&mut widgets.hovered, CARD, mix(LINE, HOT, 0.5)),
        (&mut widgets.active, CARD_HI, HOT),
        (&mut widgets.open, CARD, LINE),
    ] {
        visual.bg_fill = fill;
        visual.weak_bg_fill = fill;
        visual.bg_stroke = Stroke::new(1.0_f32, border);
        visual.fg_stroke = Stroke::new(1.0_f32, TEXT);
        visual.rounding = egui::Rounding::same(10.0);
    }
    style.spacing.item_spacing = egui::vec2(8.0, 8.0);
    style.spacing.button_padding = egui::vec2(14.0, 7.0);
    style.spacing.interact_size.y = 30.0;
    style.spacing.scroll.bar_width = 8.0;
    style.text_styles = [
        (TextStyle::Heading, FontId::new(26.0, FontFamily::Name("semibold".into()))),
        (TextStyle::Body, FontId::new(13.5, FontFamily::Proportional)),
        (TextStyle::Button, FontId::new(13.0, FontFamily::Name("medium".into()))),
        (TextStyle::Small, FontId::new(12.0, FontFamily::Proportional)),
        (TextStyle::Monospace, FontId::new(12.5, FontFamily::Monospace)),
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
/// and only ever drawn at 60 px, so the texture stays tiny.
fn load_tile(ctx: &egui::Context, bytes: &[u8], name: &str) -> Option<TextureHandle> {
    let image = image::load_from_memory(bytes).ok()?;
    let square = image.resize_to_fill(96, 96, image::imageops::FilterType::Triangle);
    let rgba = square.to_rgba8();
    let pixels = egui::ColorImage::from_rgba_unmultiplied([96, 96], rgba.as_raw());
    Some(ctx.load_texture(name, pixels, TextureOptions::LINEAR))
}

// ---------------------------------------------------------------- drawn widgets

/// Buttons are painted instead of themed, because the setup wants a gradient fill, a hairline
/// highlight and a hover state that egui's flat `Button` visual cannot give. Every one of them has an
/// explicit enabled flag: a button that does nothing is never drawn as if it would.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Btn {
    Primary,
    Ghost,
    Quiet,
    Warn,
}

fn text_width(ui: &egui::Ui, text: &str, font: FontId) -> f32 {
    ui.fonts(|fonts| fonts.layout_no_wrap(text.to_owned(), font, Color32::WHITE).size().x)
}

fn button(
    ui: &mut egui::Ui,
    label: &str,
    kind: Btn,
    enabled: bool,
    min_width: f32,
    height: f32,
) -> egui::Response {
    let font = FontId::new(13.0, FontFamily::Name("semibold".into()));
    let width = (text_width(ui, label, font) + 30.0).max(min_width).max(26.0);
    let sense = if enabled {
        egui::Sense::click()
    } else {
        egui::Sense::hover()
    };
    let (rect, response) = ui.allocate_exact_size(egui::vec2(width, height), sense);
    let hovered = enabled && response.hovered();
    // A 90 ms fade instead of a hard swap: the pointer moving across a row of buttons no longer makes
    // them blink. The id follows the position, so two buttons with the same label keep their own fade.
    let fade = ui.ctx().animate_bool_with_time(
        egui::Id::new(("btn-fade", label, rect.left() as i32, rect.top() as i32)),
        hovered,
        0.09,
    );
    paint_button(ui.painter(), rect, label, kind, enabled, fade);
    if enabled && response.is_pointer_button_down_on() {
        ui.painter()
            .rect_filled(rect, (rect.height() * 0.28).min(9.0), Color32::from_black_alpha(34));
    }
    if hovered {
        ui.ctx().set_cursor_icon(egui::CursorIcon::PointingHand);
    }
    response
}

/// Paints a button into a rect the caller owns. `button()` and the row actions share it, so a button
/// inside a row, one in a footer and one in a notice cannot drift apart.
fn paint_button(
    painter: &egui::Painter,
    rect: Rect,
    label: &str,
    kind: Btn,
    enabled: bool,
    hover: f32,
) {
    let radius = (rect.height() * 0.28).min(9.0);
    let font = FontId::new(13.0, FontFamily::Name("semibold".into()));
    match (kind, enabled) {
        (Btn::Primary, true) => {
            painter.rect_filled(rect, radius, mix(ORANGE, Color32::from_rgb(255, 150, 78), hover));
            painter.text(rect.center(), Align2::CENTER_CENTER, label, font, ON_ORANGE);
        }
        (Btn::Quiet, true) => {
            if hover > 0.01 {
                painter.rect_filled(rect, radius, Color32::from_white_alpha((9.0 * hover) as u8));
            }
            painter.rect_stroke(rect, radius, Stroke::new(1.0_f32, LINE));
            painter.text(rect.center(), Align2::CENTER_CENTER, label, font, BODY);
        }
        _ => {
            let (base, hot, border, ink) = match (kind, enabled) {
                (Btn::Ghost, true) => (CARD_HI, mix(CARD_HI, TEXT, 0.10), LINE, TEXT),
                (Btn::Warn, true) => (
                    mix(CARD, WARN, 0.22),
                    mix(CARD, WARN, 0.34),
                    mix(LINE, WARN, 0.55),
                    mix(TEXT, WARN, 0.5),
                ),
                // Primary with enabled == false falls through here on purpose.
                _ => (CARD, CARD, LINE, DIM),
            };
            painter.rect_filled(rect, radius, mix(base, hot, hover));
            painter.rect_stroke(rect, radius, Stroke::new(1.0_f32, border));
            painter.text(rect.center(), Align2::CENTER_CENTER, label, font, ink);
        }
    }
}

/// A button painted into a rect that another widget already owns: the action end of a row, the action
/// in a notice. Returns true on the frame it is clicked.
fn action_button(ui: &mut egui::Ui, rect: Rect, label: &str, enabled: bool) -> bool {
    let sense = if enabled {
        egui::Sense::click()
    } else {
        egui::Sense::hover()
    };
    let response = ui.interact(
        rect,
        egui::Id::new(("row-btn", rect.left() as i32, rect.top() as i32)),
        sense,
    );
    let hovered = enabled && response.hovered();
    let fade = ui.ctx().animate_bool_with_time(
        egui::Id::new(("btn-fade", label, rect.left() as i32, rect.top() as i32)),
        hovered,
        0.09,
    );
    paint_button(ui.painter(), rect, label, Btn::Ghost, enabled, fade);
    if hovered {
        ui.ctx().set_cursor_icon(egui::CursorIcon::PointingHand);
    }
    enabled && response.clicked()
}

/// A small status pill: a dot and a word, tinted with the state it reports.
fn chip(ui: &mut egui::Ui, label: &str, color: Color32, dot: bool, height: f32) {
    let font = FontId::new(12.0, FontFamily::Name("medium".into()));
    let width = text_width(ui, label, font.clone()) + if dot { 32.0 } else { 20.0 };
    let (rect, _) = ui.allocate_exact_size(egui::vec2(width, height), egui::Sense::hover());
    let painter = ui.painter();
    painter.rect_filled(rect, height * 0.5, mix(CARD, color, 0.16));
    painter.rect_stroke(
        rect,
        height * 0.5,
        Stroke::new(1.0_f32, mix(CARD, color, 0.5)),
    );
    if dot {
        painter.circle_filled(
            egui::pos2(rect.left() + 11.0, rect.center().y),
            3.0,
            color,
        );
    }
    painter.text(
        egui::pos2(rect.left() + if dot { 20.0 } else { 10.0 }, rect.center().y),
        Align2::LEFT_CENTER,
        label,
        font,
        color,
    );
}

/// The eyebrow above a card: small, uppercase, letter-spaced and quiet, so it does not compete with
/// the heading. Drawn glyph by glyph because egui has no tracking on a text run.
fn caps(ui: &mut egui::Ui, label: &str, color: Color32) {
    let font = FontId::new(10.5, FontFamily::Name("semibold".into()));
    let tracking = 1.1;
    let widths: Vec<f32> = label
        .chars()
        .map(|glyph| ui.fonts(|fonts| fonts.glyph_width(&font, glyph)))
        .collect();
    let total = widths.iter().sum::<f32>() + tracking * widths.len().saturating_sub(1) as f32;
    let (rect, _) = ui.allocate_exact_size(egui::vec2(total.ceil(), 14.0), egui::Sense::hover());
    let painter = ui.painter();
    let mut x = rect.left();
    for (glyph, width) in label.chars().zip(widths.iter()) {
        painter.text(
            egui::pos2(x, rect.center().y),
            Align2::LEFT_CENTER,
            glyph,
            font.clone(),
            color,
        );
        x += width + tracking;
    }
}

/// A dashed frame, for the "drop something here" state.
fn dashed_rect(painter: &egui::Painter, rect: Rect, color: Color32) {
    let stroke = Stroke::new(2.0_f32, color);
    let (dash, gap) = (12.0, 8.0);
    let mut x = rect.left();
    while x < rect.right() {
        let end = (x + dash).min(rect.right());
        painter.line_segment([egui::pos2(x, rect.top()), egui::pos2(end, rect.top())], stroke);
        painter.line_segment(
            [egui::pos2(x, rect.bottom()), egui::pos2(end, rect.bottom())],
            stroke,
        );
        x += dash + gap;
    }
    let mut y = rect.top();
    while y < rect.bottom() {
        let end = (y + dash).min(rect.bottom());
        painter.line_segment([egui::pos2(rect.left(), y), egui::pos2(rect.left(), end)], stroke);
        painter.line_segment(
            [egui::pos2(rect.right(), y), egui::pos2(rect.right(), end)],
            stroke,
        );
        y += dash + gap;
    }
}

/// A card: rounded glass with a hairline and a lighter top edge. `min_height` is what keeps two cards
/// in a row the same height and lets a button sit at the bottom of each.
fn card<R>(
    ui: &mut egui::Ui,
    accent: Option<Color32>,
    min_height: f32,
    add: impl FnOnce(&mut egui::Ui) -> R,
) -> R {
    let width = ui.available_width();
    let margin = 20.0;
    let stroke = match accent {
        Some(color) => mix(LINE, color, 0.5),
        None => LINE,
    };
    let mut out = None;
    egui::Frame::none()
        .fill(CARD)
        .stroke(Stroke::new(1.0_f32, stroke))
        .rounding(egui::Rounding::same(CARD_R))
        .inner_margin(egui::Margin::same(margin))
        .show(ui, |ui| {
            ui.set_width((width - margin * 2.0).max(80.0));
            ui.set_min_height((min_height - margin * 2.0).max(0.0));
            out = Some(add(ui));
        });
    out.expect("card content")
}

fn hairline(ui: &mut egui::Ui, color: Color32) {
    let width = ui.available_width();
    let (rect, _) = ui.allocate_exact_size(egui::vec2(width, 1.0), egui::Sense::hover());
    ui.painter().rect_filled(rect, 0.0, color);
}

/// A key cap for the in-game shortcuts: monospace inside a small dark well.
fn keycap(ui: &mut egui::Ui, key: &str) {
    let font = FontId::new(11.5, FontFamily::Name("medium".into()));
    let width = text_width(ui, key, font.clone()) + 16.0;
    let (rect, _) = ui.allocate_exact_size(egui::vec2(width, 22.0), egui::Sense::hover());
    let painter = ui.painter();
    painter.rect_filled(rect, 6.0, INK);
    painter.rect_stroke(rect, 6.0, Stroke::new(1.0_f32, LINE));
    painter.text(rect.center(), Align2::CENTER_CENTER, key, font, TEXT);
}

/// A status mark: a ring with a tick, or a ring with an exclamation mark. Drawn, so it stays crisp at
/// every scale and needs no icon font.
fn status_mark(painter: &egui::Painter, center: Pos2, radius: f32, color: Color32, ready: bool) {
    painter.circle_filled(center, radius, mix(CARD, color, 0.18));
    painter.circle_stroke(center, radius, Stroke::new(1.2_f32, mix(color, CARD, 0.35)));
    if ready {
        painter.line_segment(
            [
                egui::pos2(center.x - radius * 0.42, center.y),
                egui::pos2(center.x - radius * 0.1, center.y + radius * 0.36),
            ],
            Stroke::new(2.0_f32, color),
        );
        painter.line_segment(
            [
                egui::pos2(center.x - radius * 0.1, center.y + radius * 0.36),
                egui::pos2(center.x + radius * 0.48, center.y - radius * 0.4),
            ],
            Stroke::new(2.0_f32, color),
        );
    } else {
        painter.text(
            center,
            Align2::CENTER_CENTER,
            "!",
            FontId::new(radius * 0.95, FontFamily::Name("semibold".into())),
            color,
        );
    }
}

/// A progress bar: an 8 px track with the filled part in the same ramp as the primary button.
fn progress(ui: &mut egui::Ui, fraction: f32) {
    let width = ui.available_width();
    let (rect, _) = ui.allocate_exact_size(egui::vec2(width, 8.0), egui::Sense::hover());
    let painter = ui.painter();
    painter.rect_filled(rect, 4.0, INK);
    let clamped = fraction.clamp(0.0, 1.0);
    if clamped > 0.001 {
        let filled = egui::Rect::from_min_max(
            rect.min,
            egui::pos2(rect.left() + rect.width() * clamped, rect.bottom()),
        );
        let bands = 12;
        for band in 0..bands {
            let t0 = band as f32 / bands as f32;
            let t1 = (band + 1) as f32 / bands as f32;
            painter.rect_filled(
                egui::Rect::from_min_max(
                    egui::pos2(filled.left() + filled.width() * t0, filled.top()),
                    egui::pos2(filled.left() + filled.width() * t1 + 1.0, filled.bottom()),
                ),
                4.0,
                mix(HOT, SUN, t0 * 0.85),
            );
        }
    }
}

/// The tile at the head of a row: a number, a tick, a bang, a cross, or the mod's own artwork.
#[derive(Clone, Copy)]
enum Tile<'a> {
    Num(&'a str),
    Tick,
    Bang,
    Cross,
    Art {
        name: &'a str,
        texture: Option<&'a TextureHandle>,
    },
}

fn draw_tile(painter: &egui::Painter, rect: Rect, color: Color32, tile: Tile<'_>) {
    match tile {
        Tile::Art { name, texture } => paint_tile(painter, rect, name, color, texture),
        Tile::Num(text) => {
            painter.rect_filled(rect, 8.0, mix(CARD, color, 0.16));
            painter.rect_stroke(rect, 8.0, Stroke::new(1.0_f32, mix(LINE, color, 0.45)));
            painter.text(
                rect.center(),
                Align2::CENTER_CENTER,
                text,
                FontId::new(13.0, FontFamily::Name("semibold".into())),
                color,
            );
        }
        Tile::Tick | Tile::Bang | Tile::Cross => {
            painter.rect_filled(rect, 8.0, mix(CARD, color, 0.16));
            painter.rect_stroke(rect, 8.0, Stroke::new(1.0_f32, mix(LINE, color, 0.45)));
            let center = rect.center();
            let stroke = Stroke::new(2.0_f32, color);
            match tile {
                Tile::Tick => {
                    painter.line_segment(
                        [
                            egui::pos2(center.x - 6.0, center.y),
                            egui::pos2(center.x - 1.5, center.y + 5.0),
                        ],
                        stroke,
                    );
                    painter.line_segment(
                        [
                            egui::pos2(center.x - 1.5, center.y + 5.0),
                            egui::pos2(center.x + 6.5, center.y - 5.5),
                        ],
                        stroke,
                    );
                }
                Tile::Cross => {
                    let arm = 5.0;
                    painter.line_segment(
                        [
                            egui::pos2(center.x - arm, center.y - arm),
                            egui::pos2(center.x + arm, center.y + arm),
                        ],
                        stroke,
                    );
                    painter.line_segment(
                        [
                            egui::pos2(center.x - arm, center.y + arm),
                            egui::pos2(center.x + arm, center.y - arm),
                        ],
                        stroke,
                    );
                }
                _ => {
                    painter.text(
                        center,
                        Align2::CENTER_CENTER,
                        "!",
                        FontId::new(15.0, FontFamily::Name("semibold".into())),
                        color,
                    );
                }
            }
        }
    }
}

/// What a row offers at its right edge. Everything here is reachable without nesting a second `Ui`
/// inside a laid-out row: the action is painted into a rect and the click is read back.
enum RowRight<'a> {
    None,
    Chip(&'a str),
    Button { label: &'a str, enabled: bool },
    /// A state chip and the action beside it: what a mod row needs.
    ChipAnd {
        chip: &'a str,
        label: &'a str,
        enabled: bool,
    },
}

/// The font a row's state chip uses, and the one its button uses; both are measured before the text
/// is drawn so nothing overlaps.
fn chip_font() -> FontId {
    FontId::new(11.5, FontFamily::Name("medium".into()))
}

fn button_font() -> FontId {
    FontId::new(12.0, FontFamily::Name("semibold".into()))
}

/// Cuts `text` to an ellipsis when it is wider than `width`: a row never draws its note under a
/// button or a chip.
fn ellipsize(ui: &egui::Ui, text: &str, font: &FontId, width: f32) -> String {
    if width <= 0.0 {
        return String::new();
    }
    if text_width(ui, text, font.clone()) <= width {
        return text.to_string();
    }
    let chars: Vec<char> = text.chars().collect();
    let (mut low, mut high) = (0usize, chars.len());
    while low < high {
        let mid = (low + high + 1) / 2;
        let candidate: String = chars[..mid].iter().collect::<String>() + "…";
        if text_width(ui, &candidate, font.clone()) <= width {
            low = mid;
        } else {
            high = mid - 1;
        }
    }
    chars[..low].iter().collect::<String>() + "…"
}

/// One row: a 32 px tile, a title, a note, and one thing to do about it. The unit the whole setup is
/// built from — a section is a card of these, separated by hairlines.
fn row(
    ui: &mut egui::Ui,
    color: Color32,
    tile: Tile<'_>,
    title: &str,
    note: &str,
    right: RowRight<'_>,
) -> bool {
    let width = ui.available_width();
    let (rect, _) = ui.allocate_exact_size(egui::vec2(width, ROW_H), egui::Sense::hover());
    let painter = ui.painter().clone();
    draw_tile(
        &painter,
        Rect::from_min_size(egui::pos2(rect.left() + 2.0, rect.top() + 16.0), egui::vec2(32.0, 32.0)),
        color,
        tile,
    );
    // What the right edge will take, so the two lines of text stop before they run under it.
    let reserved = match &right {
        RowRight::None => 0.0,
        RowRight::Chip(text) => text_width(ui, text, chip_font()) + 46.0,
        RowRight::Button { label, .. } => (text_width(ui, label, button_font()) + 30.0).max(96.0) + 16.0,
        RowRight::ChipAnd { chip, label, .. } => {
            (text_width(ui, label, button_font()) + 30.0).max(96.0)
                + 16.0
                + 10.0
                + text_width(ui, chip, chip_font())
                + 30.0
        }
    };
    let text_width_here = (rect.width() - 50.0 - reserved).max(0.0);
    let title_font = FontId::new(13.5, FontFamily::Name("medium".into()));
    let note_font = FontId::new(11.5, FontFamily::Proportional);
    painter.text(
        egui::pos2(rect.left() + 50.0, rect.top() + 25.0),
        Align2::LEFT_CENTER,
        ellipsize(ui, title, &title_font, text_width_here),
        title_font,
        TEXT,
    );
    painter.text(
        egui::pos2(rect.left() + 50.0, rect.top() + 43.0),
        Align2::LEFT_CENTER,
        ellipsize(ui, note, &note_font, text_width_here),
        note_font,
        DIM,
    );
    match right {
        RowRight::None => false,
        RowRight::Chip(text) => {
            let font = FontId::new(11.5, FontFamily::Name("medium".into()));
            let width = text_width(ui, text, font) + 30.0;
            paint_chip(
                &painter,
                Rect::from_min_size(
                    egui::pos2(rect.right() - width, rect.center().y - 11.0),
                    egui::vec2(width, 22.0),
                ),
                text,
                color,
            );
            false
        }
        RowRight::Button { label, enabled } => {
            let font = FontId::new(12.0, FontFamily::Name("semibold".into()));
            let width = (text_width(ui, label, font) + 30.0).max(96.0);
            action_button(
                ui,
                Rect::from_min_size(
                    egui::pos2(rect.right() - width, rect.center().y - 16.0),
                    egui::vec2(width, 32.0),
                ),
                label,
                enabled,
            )
        }
        RowRight::ChipAnd {
            chip,
            label,
            enabled,
        } => {
            let font = FontId::new(12.0, FontFamily::Name("semibold".into()));
            let width = (text_width(ui, label, font) + 30.0).max(96.0);
            let clicked = action_button(
                ui,
                Rect::from_min_size(
                    egui::pos2(rect.right() - width, rect.center().y - 16.0),
                    egui::vec2(width, 32.0),
                ),
                label,
                enabled,
            );
            let chip_font = FontId::new(11.5, FontFamily::Name("medium".into()));
            let chip_width = text_width(ui, chip, chip_font) + 30.0;
            paint_chip(
                &painter,
                Rect::from_min_size(
                    egui::pos2(
                        rect.right() - width - 10.0 - chip_width,
                        rect.center().y - 11.0,
                    ),
                    egui::vec2(chip_width, 22.0),
                ),
                chip,
                color,
            );
            clicked
        }
    }
}

/// The one banner a page shows when something is missing, in the colour of the thing that is wrong.
/// Returns (the action was pressed, the banner was closed).
fn notice(ui: &mut egui::Ui, text: &str, action: Option<&str>, closable: bool) -> (bool, bool) {
    let width = ui.available_width();
    let (rect, _) = ui.allocate_exact_size(egui::vec2(width, 54.0), egui::Sense::hover());
    let painter = ui.painter().clone();
    let mut acted = false;
    let mut closed = false;
    painter.rect_filled(rect, 10.0, mix(CARD, HOT, 0.10));
    painter.rect_stroke(rect, 10.0, Stroke::new(1.0_f32, mix(LINE, HOT, 0.5)));
    let center = egui::pos2(rect.left() + 28.0, rect.center().y);
    painter.circle_filled(center, 10.0, mix(CARD, HOT, 0.3));
    painter.circle_stroke(center, 10.0, Stroke::new(1.0_f32, HOT));
    painter.text(
        center,
        Align2::CENTER_CENTER,
        "!",
        FontId::new(12.0, FontFamily::Name("semibold".into())),
        HOT,
    );
    painter.text(
        egui::pos2(rect.left() + 50.0, rect.center().y),
        Align2::LEFT_CENTER,
        text,
        FontId::new(12.5, FontFamily::Proportional),
        mix(TEXT, HOT, 0.14),
    );

    let mut right = rect.right() - 14.0;
    if closable {
        let size = 26.0;
        let close = Rect::from_min_size(
            egui::pos2(right - size, rect.center().y - size / 2.0),
            egui::vec2(size, size),
        );
        let response = ui.interact(
            close,
            egui::Id::new(("notice-close", rect.left() as i32, rect.top() as i32)),
            egui::Sense::click(),
        );
        let ink = if response.hovered() { TEXT } else { DIM };
        let arm = 5.0;
        let stroke = Stroke::new(1.6_f32, ink);
        painter.line_segment(
            [
                egui::pos2(close.center().x - arm, close.center().y - arm),
                egui::pos2(close.center().x + arm, close.center().y + arm),
            ],
            stroke,
        );
        painter.line_segment(
            [
                egui::pos2(close.center().x - arm, close.center().y + arm),
                egui::pos2(close.center().x + arm, close.center().y - arm),
            ],
            stroke,
        );
        if response.hovered() {
            ui.ctx().set_cursor_icon(egui::CursorIcon::PointingHand);
        }
        closed = response.clicked();
        right -= size + 4.0;
    }
    if let Some(label) = action {
        let font = FontId::new(12.0, FontFamily::Name("semibold".into()));
        let width = text_width(ui, label, font) + 30.0;
        acted = action_button(
            ui,
            Rect::from_min_size(
                egui::pos2(right - width, rect.center().y - 15.0),
                egui::vec2(width, 30.0),
            ),
            label,
            true,
        );
    }
    (acted, closed)
}

/// A pill painted into a rect another widget owns.
fn paint_chip(painter: &egui::Painter, rect: Rect, label: &str, color: Color32) {
    painter.rect_filled(rect, rect.height() * 0.5, mix(CARD, color, 0.14));
    painter.rect_stroke(
        rect,
        rect.height() * 0.5,
        Stroke::new(1.0_f32, mix(LINE, color, 0.45)),
    );
    painter.circle_filled(
        egui::pos2(rect.left() + 11.0, rect.center().y),
        3.0,
        color,
    );
    painter.text(
        egui::pos2(rect.left() + 19.0, rect.center().y),
        Align2::LEFT_CENTER,
        label,
        FontId::new(11.5, FontFamily::Name("medium".into())),
        color,
    );
}

/// The line icons of the section panel: drawn from segments, so they stay crisp at any scale and
/// need no icon font in the binary.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Icon {
    Play,
    Folder,
    Shield,
    Download,
    Grid,
    Console,
}

fn paint_icon(painter: &egui::Painter, rect: Rect, icon: Icon, color: Color32) {
    let size = rect.width();
    let at = |x: f32, y: f32| rect.min + egui::vec2(x * size, y * size);
    let stroke = Stroke::new(1.6_f32, color);
    let seg = |a: (f32, f32), b: (f32, f32)| {
        painter.line_segment([at(a.0, a.1), at(b.0, b.1)], stroke);
    };
    match icon {
        Icon::Play => {
            painter.add(egui::Shape::convex_polygon(
                vec![at(0.24, 0.16), at(0.84, 0.5), at(0.24, 0.84)],
                color,
                Stroke::NONE,
            ));
        }
        Icon::Folder => {
            seg((0.16, 0.30), (0.44, 0.30));
            seg((0.44, 0.30), (0.44, 0.42));
            seg((0.44, 0.42), (0.84, 0.42));
            seg((0.84, 0.42), (0.84, 0.76));
            seg((0.84, 0.76), (0.16, 0.76));
            seg((0.16, 0.76), (0.16, 0.30));
        }
        Icon::Shield => {
            seg((0.5, 0.16), (0.82, 0.30));
            seg((0.5, 0.16), (0.18, 0.30));
            seg((0.18, 0.30), (0.20, 0.62));
            seg((0.82, 0.30), (0.80, 0.62));
            seg((0.20, 0.62), (0.50, 0.86));
            seg((0.80, 0.62), (0.50, 0.86));
        }
        Icon::Download => {
            seg((0.5, 0.16), (0.5, 0.62));
            seg((0.32, 0.46), (0.5, 0.64));
            seg((0.68, 0.46), (0.5, 0.64));
            seg((0.18, 0.80), (0.82, 0.80));
        }
        Icon::Grid => {
            for (x, y) in [(0.16, 0.16), (0.54, 0.16), (0.16, 0.54), (0.54, 0.54)] {
                painter.rect_stroke(
                    Rect::from_min_size(at(x, y), egui::vec2(0.30 * size, 0.30 * size)),
                    2.0,
                    Stroke::new(1.4_f32, color),
                );
            }
        }
        Icon::Console => {
            seg((0.20, 0.34), (0.46, 0.50));
            seg((0.46, 0.50), (0.20, 0.66));
            seg((0.54, 0.68), (0.82, 0.68));
        }
    }
}

// ---------------------------------------------------------------- app

/// One toast: a short confirmation of something that just happened, gone in a few seconds. The log
/// keeps the long version.
struct Toast {
    text: String,
    note: String,
    color: Color32,
    born: f64,
}

/// Where a step stands, for the dot in the sidebar.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Dot {
    Done,
    Part,
    Active,
    Todo,
}

impl Dot {
    fn color(self) -> Color32 {
        match self {
            Dot::Done => MINT,
            Dot::Part => WARN,
            Dot::Active => ORANGE,
            Dot::Todo => DIM,
        }
    }
}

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
    /// Set when the notice on Setup has been closed; a new folder brings it back.
    notice_hidden: bool,
    toasts: Vec<Toast>,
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

        // A folder remembered from the last run wins; otherwise the setup looks for one itself, so
        // the first page is already filled in for most people.
        let (path, found) = match std::env::var("LEONIDATRAINER_DIR").ok().or_else(last_folder) {
            Some(saved) => (saved, false),
            None => match autodetect() {
                Some(folder) => (folder, true),
                None => (String::new(), false),
            },
        };

        let mut app = Self {
            logo: load_png(&cc.egui_ctx, LOGO_BYTES, "logo"),
            step: Step::Folder,
            show_log: false,
            target: inspect(&path),
            path,
            prereq: Some(vc_runtime_present()),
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
            status: "Ready — choose your launcher folder under Setup.".into(),
            log: Vec::new(),
            mods: MODS.iter().map(|_| ModUi::new()).collect(),
            art,
            fix_busy: false,
            mods_checked: false,
            release_asked: false,
            centred: false,
            crashed: None,
            notice_hidden: false,
            toasts: Vec::new(),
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
        if found {
            app.push_log(format!("found a launcher folder by itself: {}", app.path));
            app.status = "Found a launcher folder — check it under Setup.".into();
        }
        // Land on Play when the trainer is already installed: the window opens on the page that has
        // the button people came for.
        if installed_version(&app.path).is_some() {
            app.step = Step::Finish;
        }
        // The Visual C++ runtime is *checked* at startup, never installed: an installer that writes
        // to the system before the first click is not what anybody expects from opening a window.
        app.push_log(match app.prereq {
            Some(true) => "Visual C++ runtime: already installed".to_string(),
            _ => "Visual C++ runtime: missing (Runtimes installs it on request)".to_string(),
        });
        let ctx = cc.egui_ctx.clone();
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

    fn toast(&mut self, ctx: &egui::Context, text: impl Into<String>, note: impl Into<String>, color: Color32) {
        let born = ctx.input(|i| i.time);
        self.toasts.push(Toast {
            text: text.into(),
            note: note.into(),
            color,
            born,
        });
        if self.toasts.len() > 4 {
            self.toasts.remove(0);
        }
    }

    /// True while a background job owns the installer: every install button is disabled until it is
    /// done, so a double click cannot start the same download twice.
    fn busy(&self) -> bool {
        self.job.is_some() || self.fix_busy || self.update_busy
    }

    /// The folder the setup writes the loader into: the picked one, or the subfolder that holds the
    /// game exe. Re-read from disk every time, so a folder that only became valid while the window was
    /// open cannot make the first click fail and the second one work.
    fn folder(&mut self) -> Option<PathBuf> {
        self.refresh_target();
        let trimmed = self.path.trim().to_string();
        if trimmed.is_empty() {
            self.status = "Choose your launcher folder under Setup first.".into();
            self.push_log("install skipped: no launcher folder yet".into());
            return None;
        }
        if !self.target.exists {
            self.status = format!("{trimmed} is not a folder any more — pick it again under Setup.");
            self.push_log(format!("install skipped: {trimmed} is not a folder"));
            return None;
        }
        let picked = PathBuf::from(&trimmed);
        Some(match (&self.target.child, self.target.exes) {
            (Some(child), 0) => picked.join(child),
            _ => picked,
        })
    }

    /// How many of the three prerequisites are ready, for the sidebar and the checks page.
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

    /// Any step is reachable once a folder is known: the flow is a suggestion, not a lock. Before
    /// that, only the first page makes sense.
    fn reachable(&self, step: Step) -> bool {
        self.target.exists || step == Step::Folder
    }

    fn step_dot(&self, step: Step) -> Dot {
        if step == self.step {
            return Dot::Active;
        }
        let (ready, total) = self.prereq_ready();
        match step {
            Step::Folder => {
                if self.target.exists {
                    Dot::Done
                } else {
                    Dot::Todo
                }
            }
            Step::Checks => {
                if ready == total && self.target.exists {
                    Dot::Done
                } else if ready > 0 {
                    Dot::Part
                } else {
                    Dot::Todo
                }
            }
            Step::Trainer => {
                if installed_version(&self.path).is_some() {
                    Dot::Done
                } else {
                    Dot::Todo
                }
            }
            Step::Mods => {
                if self.mods.iter().any(|state| state.phase == Phase::Done) {
                    Dot::Done
                } else {
                    Dot::Todo
                }
            }
            Step::Finish => {
                if installed_version(&self.path).is_some() && self.target.exists {
                    Dot::Done
                } else {
                    Dot::Todo
                }
            }
        }
    }

    fn update_label(&self) -> Option<String> {
        self.update.as_ref().map(|release| {
            format!(
                "Update setup to v{}",
                asset_version(&release.name, SETUP_PREFIX, SETUP_SUFFIX)
            )
        })
    }

    /// Sets the folder from one place, so the target, the remembered path and the status line can
    /// never disagree.
    fn set_folder(&mut self, path: String, from: &str) {
        self.path = path.trim().to_string();
        self.notice_hidden = false;
        self.refresh_target();
        if self.target.exists {
            remember_folder(&self.path);
            let (family, _) = launcher_family(&self.path);
            self.push_log(format!("folder set ({from}): {} · {family}", self.path));
            self.status = format!("{family} folder ready.");
        } else {
            self.push_log(format!("folder set ({from}) but not found: {}", self.path));
            self.status = "That folder does not exist any more.".into();
        }
    }

    /// Looks for a launcher folder on this machine and fills step 1 in with what it finds.
    fn autodetect_folder(&mut self, ctx: &egui::Context) {
        self.status = "Looking for a launcher folder…".into();
        match autodetect() {
            Some(folder) => {
                self.set_folder(folder.clone(), "auto-detect");
                self.toast(ctx, "Folder found", short(&folder), MINT);
            }
            None => {
                self.push_log("auto-detect: nothing that looks like a launcher folder".into());
                self.status = "Nothing found — pick the folder by hand under Setup.".into();
                self.toast(
                    ctx,
                    "No launcher folder found",
                    "Pick it by hand with Browse…",
                    WARN,
                );
            }
        }
    }

    // ------------------------------------------------------------ background work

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
        if self.release_busy {
            return;
        }
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        self.release_busy = true;
        self.release_error.clear();
        self.status = "Asking GitHub for the newest release…".into();
        std::thread::spawn(move || {
            let found = fetch_asset(REPO, TRAINER_PREFIX, TRAINER_SUFFIX);
            send(&tx, Msg::Release(found));
            ctx.request_repaint();
        });
    }

    fn install_offline(&mut self, ctx: &egui::Context) {
        if self.busy() {
            return;
        }
        let Some(folder) = self.folder() else {
            self.toast(ctx, "No folder yet", "Choose the folder under Setup", WARN);
            return;
        };
        match write_asi(&folder, PAYLOAD, PAYLOAD_VERSION.trim()) {
            Ok(path) => {
                let size = std::fs::metadata(&path).map(|meta| meta.len()).unwrap_or(0);
                self.push_log(format!("installed the bundled build to {}", path.display()));
                self.status = "Bundled trainer installed. Press F7 in game.".into();
                self.toast(
                    ctx,
                    "Offline build installed",
                    format!("LeonidaTrainer.asi v{} · {}", PAYLOAD_VERSION.trim(), mb(size)),
                    OK,
                );
                self.refresh_target();
            }
            Err(error) => {
                self.push_log(format!("offline install failed: {error}"));
                self.status = format!("Offline install failed: {error}");
                self.toast(ctx, "Install failed", short(&error), ERR);
            }
        }
    }

    fn install_online(&mut self, ctx: &egui::Context) {
        if self.busy() {
            return;
        }
        let Some(folder) = self.folder() else {
            self.toast(ctx, "No folder yet", "Choose the folder under Setup", WARN);
            return;
        };
        let Some(release) = self.release.clone() else {
            return;
        };
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        self.job = Some(format!("Downloading {}", release.name));
        self.progress = 0.05;
        self.status = format!("Downloading {}…", release.name);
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
        if self.busy() {
            return;
        }
        let Some(folder) = self.folder() else {
            self.toast(ctx, "No folder yet", "Choose the folder under Setup", WARN);
            return;
        };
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
        if self.busy() {
            return;
        }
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
        if self.busy() {
            return;
        }
        let Some(folder) = self.folder() else {
            self.toast(ctx, "No folder yet", "Choose the folder under Setup", WARN);
            return;
        };
        let mods = mods_dir(&self.path);
        let want_loader = self.target.loader.is_none();
        let want_hook = !vicehook_present(&self.path);
        let want_vc = self.prereq != Some(true) && !vc_runtime_present();
        if !want_loader && !want_hook && !want_vc {
            self.status = "Every prerequisite is already in place.".into();
            self.toast(ctx, "All good", "Nothing is missing", OK);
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
        if self.busy() {
            return;
        }
        if self.folder().is_none() {
            self.toast(ctx, "No folder yet", "Choose the folder under Setup", WARN);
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
        if self.busy() {
            return;
        }
        let Some(entry) = MODS.get(index).copied() else {
            return;
        };
        if self.folder().is_none() {
            self.toast(ctx, "No folder yet", "Choose the folder under Setup", WARN);
            return;
        }
        if entry.dep != Dep::Nothing && !entry.dep.present(&self.path) {
            let what = entry.dep.label().to_string();
            self.toast(
                ctx,
                format!("{what} is not installed"),
                format!("Install {what} from the banner above, then press Install again."),
                WARN,
            );
            self.status = format!("{} needs {what} first.", entry.name);
            self.push_log(format!("{}: not installed, {what} is missing", entry.name));
            return;
        }
        let mods = mods_dir(&self.path);
        let root = launcher_root(&self.path);
        self.push_log(format!("{}: {}", entry.name, entry.note));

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
                    ModMode::IntoScripts => {
                        let scripts = root.join("scripts");
                        let count = unzip_flat(&bytes, &scripts)?;
                        Ok(format!(
                            "{count} files into {}, from {}",
                            scripts.display(),
                            release.name
                        ))
                    }
                    ModMode::IntoRoot => {
                        let count = unzip_flat(&bytes, &root)?;
                        Ok(format!(
                            "{count} files into the game folder, from {}",
                            release.name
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
        if self.update_busy {
            return;
        }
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
                    self.toast(
                        ctx,
                        if ok {
                            "Runtime ready"
                        } else {
                            "Runtime still missing"
                        },
                        "Visual C++ 2015-2022 x64",
                        if ok { OK } else { WARN },
                    );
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
                    self.status = "Could not reach GitHub. Check the connection and retry.".into();
                    self.release_error = e;
                    self.release_busy = false;
                }
                Msg::Done(line) => {
                    self.push_log(line.clone());
                    self.status = line.clone();
                    self.job = None;
                    self.progress = 1.0;
                    self.refresh_target();
                    self.toast(ctx, "Done", short(&line), OK);
                }
                Msg::Failed(error) => {
                    self.push_log(format!("error: {error}"));
                    self.status = error.clone();
                    self.job = None;
                    self.progress = 0.0;
                    self.toast(ctx, "That did not work", short(&error), ERR);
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
                    self.toast(ctx, "Update failed", short(&error), ERR);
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
                    self.push_log(summary.clone());
                    let color = if summary.starts_with("Every") || summary.starts_with("Installed:") {
                        OK
                    } else {
                        WARN
                    };
                    self.toast(ctx, "Checks finished", summary, color);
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
                            self.toast(ctx, format!("{name} installed"), short(&line), OK);
                        }
                        Err(e) => {
                            if let Some(state) = self.mods.get_mut(index) {
                                state.phase = Phase::Failed;
                                state.message = e.clone();
                            }
                            self.push_log(format!("{name} failed: {e}"));
                            self.status = format!("{name}: {e}");
                            self.toast(ctx, format!("{name} failed"), short(&e), ERR);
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

// ---------------------------------------------------------------- window frame

impl App {
    /// One frame: background, section panel, page column, status strip, bottom bar, toasts.
    fn drive(&mut self, ctx: &egui::Context) {
        if !self.centred {
            self.centred = true;
            // egui cannot centre the window for us; ask for the position once the monitor size is known.
            if let Some(size) = ctx.input(|i| i.viewport().monitor_size) {
                let window = egui::vec2(1180.0, 760.0);
                let x = ((size.x - window.x) * 0.5).max(0.0);
                let y = ((size.y - window.y) * 0.5).max(0.0);
                ctx.send_viewport_cmd(egui::ViewportCommand::OuterPosition(egui::pos2(x, y)));
            }
        }
        let time = ctx.input(|i| i.time);
        paint_background(ctx, time);
        if ctx.input(|i| i.focused) {
            // Only while the window is in front: the background breathes, and a setup left open in
            // the background must not keep a core busy.
            ctx.request_repaint_after(Duration::from_millis(60));
        }
        self.take_dropped(ctx);
        self.shortcuts(ctx);

        // The bottom bar runs the whole width, the way a launcher's does; the section panel and the
        // page stand on top of it, and the status strip belongs to the page column only.
        egui::TopBottomPanel::bottom("foot")
            .exact_height(FOOT_H)
            .frame(egui::Frame::none().fill(PANEL))
            .show(ctx, |ui| self.footer(ui));

        egui::SidePanel::left("side")
            .exact_width(SIDE_W)
            .resizable(false)
            .frame(
                egui::Frame::none()
                    .fill(PANEL)
                    .inner_margin(egui::Margin::symmetric(10.0, 0.0)),
            )
            .show(ctx, |ui| self.sidebar(ui));

        egui::TopBottomPanel::bottom("strip")
            .exact_height(STRIP_H)
            .frame(
                egui::Frame::none()
                    .fill(INK)
                    .inner_margin(egui::Margin::symmetric(PAGE_PAD, 0.0)),
            )
            .show(ctx, |ui| self.status_strip(ui));

        egui::CentralPanel::default()
            .frame(
                egui::Frame::none()
                    .inner_margin(egui::Margin::symmetric(PAGE_PAD, 0.0)),
            )
            .show(ctx, |ui| {
                egui::ScrollArea::vertical()
                    .auto_shrink([false, false])
                    .show(ui, |ui| {
                        ui.add_space(28.0);
                        self.page(ui);
                        ui.add_space(18.0);
                    });
            });

        self.paint_drop_hint(ctx);
        self.paint_toasts(ctx);
    }

    /// While something is being dragged over the window, say what dropping it will do. The overlay
    /// sits above everything and costs nothing when no drag is in flight.
    fn paint_drop_hint(&self, ctx: &egui::Context) {
        if ctx.input(|i| i.raw.hovered_files.is_empty()) {
            return;
        }
        let rect = ctx.screen_rect().shrink(12.0);
        let painter = ctx.layer_painter(egui::LayerId::new(
            egui::Order::Foreground,
            egui::Id::new("drop-hint"),
        ));
        painter.rect_filled(
            rect,
            14.0,
            Color32::from_rgba_unmultiplied(10, 12, 20, 214),
        );
        dashed_rect(&painter, rect, MINT);
        painter.text(
            rect.center() - egui::vec2(0.0, 12.0),
            Align2::CENTER_CENTER,
            "Drop the launcher folder",
            FontId::new(20.0, FontFamily::Name("semibold".into())),
            TEXT,
        );
        painter.text(
            rect.center() + egui::vec2(0.0, 14.0),
            Align2::CENTER_CENTER,
            "the one with the game exe and its ASI loader",
            FontId::new(12.5, FontFamily::Proportional),
            DIM,
        );
    }

    /// A folder dropped on the window is the same as picking it.
    fn take_dropped(&mut self, ctx: &egui::Context) {
        let dropped: Vec<PathBuf> = ctx.input(|i| {
            i.raw
                .dropped_files
                .iter()
                .filter_map(|file| file.path.clone())
                .collect()
        });
        for path in dropped {
            if path.is_dir() {
                let folder = path.display().to_string();
                self.set_folder(folder, "drag & drop");
                self.toast(ctx, "Folder dropped in", self.path.clone(), MINT);
                break;
            }
        }
    }

    fn shortcuts(&mut self, ctx: &egui::Context) {
        let keys = [
            egui::Key::Num1,
            egui::Key::Num2,
            egui::Key::Num3,
            egui::Key::Num4,
            egui::Key::Num5,
        ];
        let (jump, log) = ctx.input(|i| {
            let mut jump = None;
            if i.modifiers.command || i.modifiers.ctrl {
                for (index, key) in keys.iter().enumerate() {
                    if i.key_pressed(*key) {
                        jump = Some(index);
                    }
                }
            }
            (jump, i.key_pressed(egui::Key::F1))
        });
        if log {
            self.show_log = !self.show_log;
        }
        if let Some(index) = jump {
            let step = Step::from_index(index);
            if self.reachable(step) {
                self.step = step;
            }
        }
    }

    // ------------------------------------------------------------ section panel

    fn sidebar(&mut self, ui: &mut egui::Ui) {
        ui.add_space(18.0);
        ui.horizontal(|ui| {
            ui.label(
                RichText::new("LEONIDA")
                    .font(FontId::new(21.0, FontFamily::Name("display".into())))
                    .color(TEXT),
            );
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if let Some(logo) = self.logo.clone() {
                    ui.add(egui::Image::new(egui::load::SizedTexture::new(
                        logo.id(),
                        egui::vec2(26.0, 26.0),
                    )));
                }
            });
        });
        ui.add_space(2.0);
        caps(ui, "TRAINER", ORANGE);
        ui.add_space(9.0);
        chip(ui, &format!("SETUP v{VERSION}"), ORANGE, false, 18.0);
        ui.add_space(18.0);

        let mut jump = None;
        let mut console = false;
        for step in Step::ORDER {
            let reachable = self.reachable(step);
            let active = !self.show_log && step == self.step;
            let dot = self.step_dot(step);
            let badge = self.section_badge(step);
            if nav_item(
                ui,
                step.icon(),
                step.label(),
                step.note(),
                active,
                reachable,
                dot,
                badge,
            ) {
                jump = Some(step);
            }
            ui.add_space(2.0);
        }
        // The console closes the list, the way a launcher parks its log at the bottom of the sections.
        let console_dot = if self.show_log { Dot::Active } else { Dot::Todo };
        if nav_item(
            ui,
            Icon::Console,
            "Console",
            "what the setup did",
            self.show_log,
            true,
            console_dot,
            None,
        ) {
            console = true;
        }
        if let Some(step) = jump {
            self.step = step;
            self.show_log = false;
        }
        if console {
            self.show_log = !self.show_log;
        }

        // Community cards and the version card, pinned to the floor of the panel.
        let stack = 48.0 + 8.0 + 48.0 + 8.0 + 46.0 + 14.0;
        let spare = ui.available_height() - stack;
        if spare > 0.0 {
            ui.add_space(spare);
        }
        if promo_card(ui, "Star on GitHub", "source, issues, ideas", VIOLET) {
            open_in_shell(REPO_URL);
        }
        ui.add_space(8.0);
        if promo_card(ui, "All releases", "changelog and old builds", BLUE) {
            open_in_shell(RELEASES_URL);
        }
        ui.add_space(8.0);
        self.version_card(ui);
    }

    /// How many things in a section still need doing, for the badge in the panel.
    fn section_badge(&self, step: Step) -> Option<usize> {
        let (ready, total) = self.prereq_ready();
        match step {
            Step::Checks if ready < total => Some(total - ready),
            _ => None,
        }
    }

    /// The version card: the build in hand, and the one thing you can do about it.
    fn version_card(&mut self, ui: &mut egui::Ui) {
        let width = ui.available_width();
        let (rect, _) = ui.allocate_exact_size(egui::vec2(width, 46.0), egui::Sense::hover());
        let painter = ui.painter().clone();
        painter.rect_filled(rect, 11.0, INK);
        painter.rect_stroke(rect, 11.0, Stroke::new(1.0_f32, LINE));
        painter.text(
            egui::pos2(rect.left() + 12.0, rect.center().y),
            Align2::LEFT_CENTER,
            format!("v{VERSION}"),
            FontId::new(12.0, FontFamily::Name("semibold".into())),
            TEXT,
        );
        let (label, hover) = match self.update_label() {
            Some(label) => ("Update".to_string(), label),
            None if self.update_busy => ("Checking…".to_string(), String::new()),
            None => ("Check updates".to_string(), String::new()),
        };
        let font = FontId::new(11.0, FontFamily::Name("semibold".into()));
        let button_width = text_width(ui, &label, font) + 24.0;
        let button_rect = Rect::from_min_size(
            egui::pos2(rect.right() - 8.0 - button_width, rect.center().y - 14.0),
            egui::vec2(button_width, 28.0),
        );
        let accent = self.update.is_some();
        let clicked = painted_text_button(ui, button_rect, &label, accent);
        if clicked {
            let ctx = ui.ctx().clone();
            if accent {
                self.apply_update(&ctx);
            } else if !self.update_busy {
                self.check_update(&ctx);
            }
        }
        if !hover.is_empty() {
            let _ = hover;
        }
    }

    // ------------------------------------------------------------ status strip

    fn status_strip(&self, ui: &mut egui::Ui) {
        let width = ui.available_width();
        let (rect, _) = ui.allocate_exact_size(egui::vec2(width, STRIP_H), egui::Sense::hover());
        let painter = ui.painter().clone();
        painter.line_segment(
            [rect.left_top(), rect.right_top()],
            Stroke::new(1.0_f32, LINE),
        );
        let installed = installed_version(&self.path);
        let (ready, total) = self.prereq_ready();
        let items: Vec<(String, Color32)> = vec![
            (format!("setup v{VERSION}"), MINT),
            (
                if self.target.exists {
                    "folder set".to_string()
                } else {
                    "no folder".to_string()
                },
                if self.target.exists { MINT } else { DIM },
            ),
            (
                format!("{ready} of {total} runtimes"),
                if ready == total { MINT } else { WARN },
            ),
            (
                match &installed {
                    Some(version) if !version.is_empty() => format!("trainer v{version}"),
                    _ => "trainer not installed".to_string(),
                },
                if installed.is_some() { MINT } else { DIM },
            ),
        ];
        let mut x = rect.left();
        for (label, color) in &items {
            painter.circle_filled(egui::pos2(x + 3.0, rect.center().y), 3.0, *color);
            x += 12.0;
            let text_width = painter
                .layout_no_wrap(
                    label.clone(),
                    FontId::new(11.0, FontFamily::Proportional),
                    mix(DIM, TEXT, 0.35),
                )
                .size()
                .x;
            painter.text(
                egui::pos2(x, rect.center().y),
                Align2::LEFT_CENTER,
                label,
                FontId::new(11.0, FontFamily::Proportional),
                mix(DIM, TEXT, 0.35),
            );
            x += text_width + 18.0;
        }
        painter.text(
            egui::pos2(rect.right(), rect.center().y),
            Align2::RIGHT_CENTER,
            "single-player · offline",
            FontId::new(11.0, FontFamily::Proportional),
            mix(DIM, TEXT, 0.2),
        );
    }

    // ------------------------------------------------------------ bottom bar

    /// The bottom bar: one line of state on the left, the page's main action on the right.
    fn footer(&mut self, ui: &mut egui::Ui) {
        ui.horizontal_centered(|ui| {
            ui.add_space(10.0);
            let color = if self.crashed.is_some() {
                ERR
            } else if self.busy() {
                WARN
            } else {
                ORANGE
            };
            let (dot, _) = ui.allocate_exact_size(egui::vec2(8.0, 8.0), egui::Sense::hover());
            ui.painter().circle_filled(dot.center(), 4.0, color);
            ui.add_space(2.0);
            let status = self.status.clone();
            ui.add(egui::Label::new(body(&status, 12.5).color(BODY)).truncate())
                .on_hover_text(status);

            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                ui.add_space(12.0);
                let (label, enabled) = self.cta();
                if button(ui, label, Btn::Primary, enabled, 132.0, 40.0).clicked() {
                    let ctx = ui.ctx().clone();
                    self.advance(&ctx);
                }
                if !self.show_log && self.step != Step::Folder {
                    ui.add_space(10.0);
                    if button(ui, "Back", Btn::Ghost, true, 84.0, 40.0).clicked() {
                        self.step = Step::from_index(self.step.index().saturating_sub(1));
                    }
                }
                ui.add_space(18.0);
                let log = data_dir().join("setup.log");
                if button(ui, "Setup log", Btn::Quiet, true, 96.0, 40.0)
                    .on_hover_text("Open the log file this window writes")
                    .clicked()
                {
                    reveal(&log);
                }
            });
        });
    }

    /// The main action of the page, and whether it can be pressed.
    fn cta(&self) -> (&'static str, bool) {
        if self.show_log {
            return ("Continue", true);
        }
        match self.step {
            Step::Folder => ("Continue", self.target.exists),
            Step::Checks | Step::Trainer | Step::Mods => ("Continue", true),
            Step::Finish => ("Play", self.target.exists),
        }
    }

    /// What the orange button does, page by page.
    fn advance(&mut self, ctx: &egui::Context) {
        if self.show_log {
            self.show_log = false;
            self.step = Step::Finish;
            return;
        }
        let mut forward = false;
        match self.step {
            Step::Folder => {
                remember_folder(&self.path);
                self.step = Step::Checks;
                forward = true;
            }
            Step::Finish => self.launch_game(ctx),
            step => {
                self.step = Step::from_index(step.index() + 1);
                forward = true;
            }
        }
        if forward && self.step.index() >= Step::Trainer.index() && !self.release_asked {
            self.release_asked = true;
            self.check_release(ctx);
        }
    }

    /// The Play button: start the game through the launcher exe in this folder, and say so if there
    /// is not one to start — a button that silently does nothing is worse than no button.
    fn launch_game(&mut self, ctx: &egui::Context) {
        let dir = PathBuf::from(self.path.trim());
        match launcher_exe(&dir) {
            Some(exe) => {
                open_in_shell(&dir.join(&exe).display().to_string());
                self.status = format!("Started {exe}.");
                self.push_log(format!("started {exe}"));
                self.toast(ctx, "Started the game", exe, MINT);
            }
            None => {
                reveal(&dir);
                self.status = "No launcher exe here — opened the folder instead.".to_string();
                self.push_log("no launcher exe found; opened the folder".to_string());
                self.toast(ctx, "No launcher exe here", "Opened the folder instead", WARN);
            }
        }
    }

    // ------------------------------------------------------------ console

    fn page_console(&mut self, ui: &mut egui::Ui) {
        caps(ui, "CONSOLE", mix(DIM, SUN, 0.55));
        ui.add_space(4.0);
        ui.label(
            RichText::new("What the setup did")
                .font(FontId::new(25.0, FontFamily::Name("semibold".into())))
                .color(TEXT),
        );
        ui.add_space(6.0);
        ui.label(
            body(
                "Every action, in the order it happened. The same lines are written to setup.log \
                 next to the trainer's settings.",
                13.5,
            )
            .color(BODY),
        );
        ui.add_space(16.0);

        let mut open_dir = false;
        let mut open_log = false;
        card(ui, None, 0.0, |ui| {
            ui.horizontal(|ui| {
                caps(ui, "OUTPUT", DIM);
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if button(ui, "Setup log file", Btn::Quiet, true, 0.0, 26.0).clicked() {
                        open_log = true;
                    }
                    if button(ui, "Folders", Btn::Quiet, true, 0.0, 26.0).clicked() {
                        open_dir = true;
                    }
                });
            });
            ui.add_space(10.0);
            let lines: Vec<String> = self.log.iter().rev().take(18).rev().cloned().collect();
            if lines.is_empty() {
                ui.label(body("Nothing yet — the first line arrives with the window.", 12.0).color(DIM));
            }
            for line in &lines {
                ui.horizontal(|ui| {
                    let lower = line.to_ascii_lowercase();
                    let color = if lower.contains("error") || lower.contains("failed") || lower.contains("missing") {
                        WARN
                    } else if lower.contains("installed") || lower.contains("ready") || lower.contains("found") {
                        MINT
                    } else {
                        DIM
                    };
                    let (dot, _) = ui.allocate_exact_size(egui::vec2(8.0, 8.0), egui::Sense::hover());
                    ui.painter().circle_filled(dot.center(), 3.0, color);
                    ui.add_space(4.0);
                    ui.label(
                        RichText::new(line.clone())
                            .font(FontId::new(12.0, FontFamily::Monospace))
                            .color(mix(color, TEXT, 0.55)),
                    );
                });
            }
        });
        if open_dir {
            let dir = data_dir();
            let _ = std::fs::create_dir_all(&dir);
            reveal(&dir);
        }
        if open_log {
            reveal(&data_dir().join("setup.log"));
        }
    }

    fn paint_toasts(&mut self, ctx: &egui::Context) {
        if self.toasts.is_empty() {
            return;
        }
        let now = ctx.input(|i| i.time);
        let screen = ctx.screen_rect();
        let life = 6.0;
        self.toasts.retain(|toast| now - toast.born < life);
        for (index, toast) in self.toasts.iter().rev().enumerate() {
            let age = now - toast.born;
            let fade = ((life - age) / 0.9).clamp(0.0, 1.0) as f32;
            // Slide in from the right edge over 160 ms, easing out, and fade at the end of its life.
            let enter = (age / 0.16).clamp(0.0, 1.0) as f32;
            let slide = (1.0 - enter).powi(3) * 28.0;
            let size = egui::vec2(302.0, 62.0);
            let pos = egui::pos2(
                screen.right() - 26.0 - size.x + slide,
                screen.bottom() - FOOT_H - STRIP_H - 22.0 - size.y - index as f32 * (size.y + 8.0),
            );
            let area = egui::Area::new(egui::Id::new(("toast", index)))
                .order(egui::Order::Foreground)
                .fixed_pos(pos)
                .interactable(false);
            area.show(ctx, |ui| {
                let (rect, _) = ui.allocate_exact_size(size, egui::Sense::hover());
                let painter = ui.painter();
                let alpha = |color: Color32| {
                    Color32::from_rgba_unmultiplied(
                        color.r(),
                        color.g(),
                        color.b(),
                        (255.0 * fade) as u8,
                    )
                };
                painter.rect_filled(rect, 13.0, alpha(mix(CARD, toast.color, 0.10)));
                painter.rect_stroke(
                    rect,
                    13.0,
                    Stroke::new(1.0_f32, alpha(mix(LINE, toast.color, 0.5))),
                );
                // A 3 px spine in the state colour, so the kind of news reads before the words do.
                painter.rect_filled(
                    egui::Rect::from_min_size(rect.min, egui::vec2(3.0, rect.height())),
                    2.0,
                    alpha(toast.color),
                );
                status_mark(
                    painter,
                    egui::pos2(rect.left() + 28.0, rect.center().y),
                    9.0,
                    alpha(toast.color),
                    toast.color != ERR,
                );
                painter.text(
                    egui::pos2(rect.left() + 44.0, rect.top() + 22.0),
                    Align2::LEFT_CENTER,
                    &toast.text,
                    FontId::new(12.5, FontFamily::Name("medium".into())),
                    alpha(TEXT),
                );
                painter.text(
                    egui::pos2(rect.left() + 44.0, rect.top() + 40.0),
                    Align2::LEFT_CENTER,
                    &toast.note,
                    FontId::new(11.5, FontFamily::Proportional),
                    alpha(DIM),
                );
            });
        }
        ctx.request_repaint_after(Duration::from_millis(80));
    }

    // ------------------------------------------------------------ pages

    fn page(&mut self, ui: &mut egui::Ui) {
        if self.show_log {
            self.page_console(ui);
            return;
        }
        match self.step {
            Step::Folder => self.page_folder(ui),
            Step::Checks => self.page_checks(ui),
            Step::Trainer => self.page_trainer(ui),
            Step::Mods => self.page_mods(ui),
            Step::Finish => self.page_play(ui),
        }
    }

    /// Every page opens the same way: an eyebrow in the page's colour, the question it answers, one
    /// line of context, and at most one action on the title line.
    fn page_head(&mut self, ui: &mut egui::Ui, action: Option<&str>) {
        let step = self.step;
        let (title, intro) = step.heading();
        caps(
            ui,
            &step.label().to_uppercase(),
            mix(DIM, step.accent(), 0.55),
        );
        ui.add_space(4.0);
        let busy = self.busy();
        let mut clicked = false;
        ui.horizontal(|ui| {
            ui.label(
                RichText::new(title)
                    .font(FontId::new(25.0, FontFamily::Name("semibold".into())))
                    .color(TEXT),
            );
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if let Some(label) = action {
                    clicked = button(ui, label, Btn::Ghost, !busy, 0.0, 32.0).clicked();
                }
            });
        });
        ui.add_space(6.0);
        ui.label(body(intro, 13.5).color(BODY));
        ui.add_space(16.0);
        if clicked {
            let ctx = ui.ctx().clone();
            match action {
                Some("Refresh") => self.retry_mods(&ctx),
                Some("Auto-detect") => self.autodetect_folder(&ctx),
                Some("Open log file") => reveal(&data_dir().join("setup.log")),
                _ => {}
            }
        }
    }

    // ------------------------------------------------------------ page: play

    fn page_play(&mut self, ui: &mut egui::Ui) {
        self.page_head(ui, None);

        let installed = installed_version(&self.path);
        let asi = Path::new(self.path.trim()).join("LeonidaTrainer.asi");
        let size = std::fs::metadata(&asi).map(|meta| meta.len()).unwrap_or(0);
        // A real .asi is hundreds of kilobytes; anything smaller is a failed or empty write.
        let trainer_ready = size > 50_000;
        let loader = self.target.loader;
        let hook = vicehook_present(&self.path);
        let (pc_ready, pc_total) = self.prereq_ready();
        let exe = launcher_exe(Path::new(self.path.trim()))
            .or_else(|| launcher_exe(&launcher_root(&self.path)));
        let mods_done = self
            .mods
            .iter()
            .filter(|state| state.phase == Phase::Done)
            .count();
        let accent = if trainer_ready { GREEN_STEP } else { HOT };

        let mut play = false;
        let mut open_folder = false;
        card(ui, Some(accent), 176.0, |ui| {
            ui.horizontal_top(|ui| {
                let (mark, _) =
                    ui.allocate_exact_size(egui::vec2(122.0, 122.0), egui::Sense::hover());
                paint_halo(ui.painter(), mark.center(), accent, trainer_ready);
                ui.add_space(4.0);
                ui.vertical(|ui| {
                    ui.add_space(4.0);
                    let (title, note) = match &installed {
                        Some(version) if !version.is_empty() => (
                            format!("LeonidaTrainer.asi v{version}"),
                            format!("{} · installed just now", mb(size)),
                        ),
                        _ => (
                            "The trainer is not installed yet".to_string(),
                            "Install it from the Trainer page — the bundled build needs no internet."
                                .to_string(),
                        ),
                    };
                    ui.label(semibold(title, 18.0).color(TEXT));
                    ui.add_space(2.0);
                    ui.label(body(note, 11.5).color(DIM));
                    ui.add_space(12.0);
                    egui::Grid::new("play-checks")
                        .num_columns(2)
                        .spacing(egui::vec2(26.0, 9.0))
                        .show(ui, |ui| {
                            let trainer_text = match &installed {
                                Some(version) if !version.is_empty() => format!("v{version}"),
                                _ => "missing".to_string(),
                            };
                            ui.horizontal(|ui| {
                                state_item(ui, "Trainer", &trainer_text, trainer_ready)
                            });
                            ui.horizontal(|ui| {
                                state_item(
                                    ui,
                                    "ASI loader",
                                    loader.unwrap_or("missing"),
                                    loader.is_some(),
                                )
                            });
                            ui.end_row();
                            ui.horizontal(|ui| {
                                state_item(
                                    ui,
                                    "Visual C++",
                                    if pc_ready == pc_total { "ready" } else { "missing" },
                                    pc_ready == pc_total,
                                )
                            });
                            ui.horizontal(|ui| {
                                state_item(
                                    ui,
                                    "ViceHook",
                                    if hook { "found" } else { "optional" },
                                    hook,
                                )
                            });
                            ui.end_row();
                            ui.horizontal(|ui| {
                                state_item(
                                    ui,
                                    "Game exe",
                                    exe.as_deref().unwrap_or("missing"),
                                    exe.is_some(),
                                )
                            });
                            ui.horizontal(|ui| {
                                let text = if mods_done == 0 {
                                    "none yet".to_string()
                                } else {
                                    format!("{mods_done} installed")
                                };
                                state_item(ui, "Mods", &text, mods_done > 0)
                            });
                            ui.end_row();
                        });
                });
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Min), |ui| {
                    ui.vertical(|ui| {
                        play = button(ui, "Play", Btn::Primary, self.target.exists, 166.0, 44.0)
                            .clicked();
                        ui.add_space(8.0);
                        open_folder = button(
                            ui,
                            "Game folder",
                            Btn::Ghost,
                            self.target.exists,
                            166.0,
                            34.0,
                        )
                        .clicked();
                        ui.add_space(4.0);
                        ui.label(body("or press F7 in game", 10.5).color(DIM));
                    });
                });
            });
        });

        let ctx = ui.ctx().clone();
        if play {
            self.launch_game(&ctx);
        }
        if open_folder {
            if let Some(folder) = self.folder() {
                reveal(&folder);
            }
        }

        ui.add_space(GAP);
        card(ui, None, 0.0, |ui| {
            caps(ui, "IN GAME", DIM);
            ui.add_space(10.0);
            ui.horizontal(|ui| {
                for (key, what) in [
                    ("F7", "open the menu"),
                    ("F3", "search it"),
                    ("Ctrl+Shift+N", "noclip"),
                    ("Esc", "back one page"),
                    ("F1", "toggle the log"),
                ] {
                    keycap(ui, key);
                    ui.label(body(what, 11.0).color(DIM));
                    ui.add_space(10.0);
                }
            });
        });

        ui.add_space(GAP);
        let mut releases = false;
        card(ui, None, 0.0, |ui| {
            ui.horizontal(|ui| {
                caps(ui, "KEEP IT CURRENT", DIM);
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    releases = button(ui, "Releases", Btn::Quiet, true, 0.0, 30.0).clicked();
                });
            });
            ui.add_space(8.0);
            ui.label(
                body(
                    "The setup reads this project's releases when it opens and offers an update in \
                     the version card.",
                    12.0,
                )
                .color(BODY),
            );
            ui.add_space(2.0);
            ui.label(
                body(
                    "The trainer redraws its menu from LeonidaTrainer.ini — a settings change \
                     needs no re-install.",
                    11.0,
                )
                .color(DIM),
            );
        });
        if releases {
            open_in_shell(RELEASES_URL);
        }

        ui.add_space(GAP);
        card(ui, None, 0.0, |ui| {
            ui.horizontal(|ui| {
                caps(ui, "WHAT IS NEW", DIM);
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    chip(ui, &format!("v{VERSION}"), MINT, true, 20.0);
                });
            });
            ui.add_space(8.0);
            ui.label(
                body(
                    "Eight community mods, and each one says what it needs before it can run.",
                    12.0,
                )
                .color(BODY),
            );
            ui.add_space(2.0);
            ui.label(
                body(
                    "Menyoo, Simple GangWar, Packfile Limit Adjuster and No Boundary Limits are new. \
                     Setup points at the game exe now, copies the path, and its notice can be closed.",
                    11.0,
                )
                .color(DIM),
            );
        });

        ui.add_space(GAP);
        let mut pressed: Option<&str> = None;
        ui.horizontal(|ui| {
            for (name, label) in [
                ("game", "Game folder"),
                ("settings", "Settings folder"),
                ("mods", "Mods folder"),
                ("report", "Probe report"),
                ("log", "Setup log"),
            ] {
                if button(ui, label, Btn::Quiet, true, 0.0, 32.0).clicked() {
                    pressed = Some(name);
                }
            }
        });
        match pressed {
            Some("game") => {
                if let Some(folder) = self.folder() {
                    reveal(&folder);
                }
            }
            Some("settings") => reveal(&data_dir()),
            Some("mods") => reveal(&mods_dir(&self.path)),
            Some("report") => reveal(&probe_report()),
            Some(_) => reveal(&data_dir().join("setup.log")),
            None => {}
        }
    }

    // ------------------------------------------------------------ page: setup

    fn page_folder(&mut self, ui: &mut egui::Ui) {
        self.page_head(ui, Some("Auto-detect"));

        let mut choose = false;
        if !self.target.exists && !self.notice_hidden {
            let (acted, closed) = notice(
                ui,
                "Select the folder containing the game exe.",
                Some("Choose folder"),
                true,
            );
            choose = acted;
            if closed {
                self.notice_hidden = true;
            }
            ui.add_space(GAP);
        }

        let mut browse = false;
        let mut copy = false;
        let mut changed = false;
        card(ui, None, 0.0, |ui| {
            caps(ui, "GAME FOLDER", DIM);
            ui.add_space(10.0);
            ui.horizontal(|ui| {
                let browse_width = 96.0;
                let copy_width = 66.0;
                let field = (ui.available_width() - browse_width - copy_width - 18.0).max(120.0);
                let response = ui.add_sized(
                    egui::vec2(field, 38.0),
                    egui::TextEdit::singleline(&mut self.path)
                        .hint_text("C:\\Vodka\\launchers\\…")
                        .font(FontId::new(13.5, FontFamily::Proportional)),
                );
                if response.changed() {
                    changed = true;
                }
                if button(ui, "Browse…", Btn::Ghost, true, browse_width, 38.0).clicked() {
                    browse = true;
                }
                if button(
                    ui,
                    "Copy",
                    Btn::Quiet,
                    !self.path.trim().is_empty(),
                    copy_width,
                    38.0,
                )
                .on_hover_text("Copy this path")
                .clicked()
                {
                    copy = true;
                }
            });
            ui.add_space(8.0);
            ui.label(
                body("…or drop the folder anywhere on this window.", 11.0).color(mix(DIM, MINT, 0.5)),
            );
        });

        ui.add_space(GAP);
        let mut want_loader = false;
        let mut detect = false;
        let busy = self.busy();
        card(ui, None, 0.0, |ui| {
            caps(ui, "THIS FOLDER", DIM);
            ui.add_space(8.0);
            if !self.target.exists {
                if row(
                    ui,
                    WARN,
                    Tile::Bang,
                    "No folder yet",
                    "Pick or drop the folder that holds the game exe.",
                    RowRight::Button {
                        label: "Auto-detect",
                        enabled: true,
                    },
                ) {
                    detect = true;
                }
            } else {
                let (family, detail) = launcher_family(&self.path);
                row(
                    ui,
                    GREEN_STEP,
                    Tile::Tick,
                    "Folder ready",
                    self.path.trim(),
                    RowRight::Chip("folder found"),
                );
                hairline(ui, LINE);
                let note = if detail.is_empty() {
                    "Vodka, Vise, MiniXS, Larp or a plain ASI folder all work.".to_string()
                } else {
                    format!("reading {detail}")
                };
                row(
                    ui,
                    ORANGE,
                    Tile::Num("1"),
                    "Launcher family",
                    &note,
                    RowRight::Chip(family),
                );
                hairline(ui, LINE);
                match self.target.loader {
                    Some(name) => {
                        row(
                            ui,
                            ORANGE,
                            Tile::Num("2"),
                            "ASI loader",
                            &format!("{name} next to the game exe"),
                            RowRight::Chip("found"),
                        );
                    }
                    None => {
                        if row(
                            ui,
                            WARN,
                            Tile::Num("2"),
                            "ASI loader",
                            "dinput8.dll next to the game exe · lets the game load .asi plugins",
                            RowRight::Button {
                                label: "Install",
                                enabled: !busy && self.target.exists,
                            },
                        ) {
                            want_loader = true;
                        }
                    }
                }
                if self.target.exists {
                    hairline(ui, LINE);
                    match launcher_exe(Path::new(self.path.trim()))
                        .or_else(|| launcher_exe(&launcher_root(&self.path)))
                    {
                        Some(exe) => {
                            row(
                                ui,
                                ORANGE,
                                Tile::Num("3"),
                                "Game exe",
                                &format!("Play starts {exe} from this folder"),
                                RowRight::Chip("found"),
                            );
                        }
                        None => {
                            row(
                                ui,
                                WARN,
                                Tile::Bang,
                                "Game exe",
                                "No .exe in this folder — pick the folder your launcher starts the \
                                 game from.",
                                RowRight::None,
                            );
                        }
                    }
                }
            }
            ui.add_space(4.0);
            ui.label(
                body(
                    "Everything below is read from this folder, never from what an earlier page \
                     said.",
                    11.5,
                )
                .color(DIM),
            );
        });

        ui.add_space(GAP);
        card(ui, None, 0.0, |ui| {
            caps(ui, "WHERE TO LOOK", DIM);
            ui.add_space(10.0);
            for (name, note) in [
                ("Vodka", "the folder you pointed Vodka at; it holds the game exe"),
                (
                    "Vise",
                    "the folder with vise_core64.dll — mods still go in mods\\",
                ),
                (
                    "MiniXS · Larp · plain ASI",
                    "the folder with the game exe and dinput8.dll",
                ),
            ] {
                ui.horizontal(|ui| {
                    let (dot, _) =
                        ui.allocate_exact_size(egui::vec2(8.0, 8.0), egui::Sense::hover());
                    ui.painter()
                        .circle_filled(dot.center(), 3.0, mix(LINE, ORANGE, 0.7));
                    ui.add_space(4.0);
                    ui.label(medium(name, 11.5).color(TEXT));
                    ui.label(body(format!("— {note}"), 11.5).color(DIM));
                });
                ui.add_space(2.0);
            }
        });

        if copy {
            let path = self.path.trim().to_string();
            if !path.is_empty() {
                ui.ctx().output_mut(|out| out.copied_text = path.clone());
                self.toast(ui.ctx(), "Path copied", path, MINT);
            }
        }
        if changed {
            self.refresh_target();
        }
        if detect {
            let ctx = ui.ctx().clone();
            self.autodetect_folder(&ctx);
        }
        if browse || choose {
            if let Some(folder) = rfd::FileDialog::new()
                .set_title("Game folder")
                .pick_folder()
            {
                self.set_folder(folder.display().to_string(), "browse");
            }
        }
        if want_loader {
            let ctx = ui.ctx().clone();
            self.install_asi_loader(&ctx);
        }

        // A subfolder that holds the exe but was not the one picked.
        if self.target.exists && self.target.exes == 0 {
            if let Some(child) = self.target.child.clone() {
                ui.add_space(GAP);
                let mut use_child = false;
                card(ui, Some(WARN), 0.0, |ui| {
                    ui.horizontal(|ui| {
                        ui.label(
                            body(
                                format!("The game exe looks like it is in \"{child}\"."),
                                12.5,
                            )
                            .color(mix(TEXT, WARN, 0.3)),
                        );
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                            use_child = button(ui, &format!("Use {child}"), Btn::Ghost, true, 0.0, 32.0)
                                .clicked();
                        });
                    });
                });
                if use_child {
                    let joined = Path::new(self.path.trim()).join(&child);
                    self.set_folder(joined.display().to_string(), "subfolder");
                }
            }
        }
    }

    // ------------------------------------------------------------ page: runtimes

    fn page_checks(&mut self, ui: &mut egui::Ui) {
        self.page_head(ui, None);

        let loader = self.target.loader;
        let hook = vicehook_present(&self.path);
        let vc = self.prereq;
        let busy = self.busy();
        let ready = self.target.exists;
        let (done, total) = self.prereq_ready();
        let mut want_loader = false;
        let mut want_vc = false;
        let mut want_hook = false;

        card(ui, None, 0.0, |ui| {
            caps(ui, "THIS PC", DIM);
            ui.add_space(8.0);
            match loader {
                Some(name) => {
                    row(
                        ui,
                        GREEN_STEP,
                        Tile::Tick,
                        "ASI loader",
                        &format!("{name} next to the game exe · lets the game load .asi plugins"),
                        RowRight::Chip("found"),
                    );
                }
                None => {
                    if row(
                        ui,
                        WARN,
                        Tile::Bang,
                        "ASI loader",
                        "dinput8.dll next to the game exe · lets the game load .asi plugins",
                        RowRight::Button {
                            label: "Install",
                            enabled: ready && !busy,
                        },
                    ) {
                        want_loader = true;
                    }
                }
            }
            hairline(ui, LINE);
            if vc == Some(true) {
                row(
                    ui,
                    GREEN_STEP,
                    Tile::Tick,
                    "Visual C++ runtime",
                    "vcruntime140 + msvcp140 · the trainer links against it",
                    RowRight::Chip(if self.prereq_busy { "installing…" } else { "ready" }),
                );
            } else if row(
                ui,
                WARN,
                Tile::Bang,
                "Visual C++ runtime",
                "vcruntime140 + msvcp140 · the trainer links against it",
                RowRight::Button {
                    label: if self.prereq_busy { "Installing…" } else { "Install" },
                    enabled: !busy,
                },
            ) {
                want_vc = true;
            }
            hairline(ui, LINE);
            if hook {
                row(
                    ui,
                    GREEN_STEP,
                    Tile::Tick,
                    "ViceHook 0.10+",
                    "optional · two of the community mods on the Mods page need it",
                    RowRight::Chip("found"),
                );
            } else if row(
                ui,
                WARN,
                Tile::Bang,
                "ViceHook 0.10+",
                "optional · two of the community mods on the Mods page need it",
                RowRight::Button {
                    label: "Install",
                    enabled: ready && !busy,
                },
            ) {
                want_hook = true;
            }
        });

        ui.add_space(GAP);
        let missing = total.saturating_sub(done);
        let mut install_all = false;
        let mut recheck = false;
        ui.horizontal(|ui| {
            let label = if missing == 0 {
                "Everything is in place".to_string()
            } else {
                format!("Install the {missing} missing")
            };
            install_all = button(
                ui,
                &label,
                Btn::Primary,
                missing > 0 && ready && !busy,
                236.0,
                40.0,
            )
            .clicked();
            if button(ui, "Re-check this PC", Btn::Quiet, !busy, 168.0, 40.0)
                .on_hover_text("Read the three again from this PC")
                .clicked()
            {
                recheck = true;
            }
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                ui.label(
                    body(format!("{done} of {total} ready"), 11.5)
                        .color(if done == total { MINT } else { DIM }),
                );
            });
        });

        ui.add_space(GAP);
        card(ui, None, 0.0, |ui| {
            caps(ui, "LAUNCHER SUPPORT", DIM);
            ui.add_space(8.0);
            ui.label(
                body(
                    "Vodka, Vise, MiniXS, Larp and standalone ASI folders all work — the trainer \
                     only needs an .asi loader.",
                    12.0,
                )
                .color(BODY),
            );
            ui.add_space(2.0);
            ui.label(
                body(
                    "Other game builds: drop a build profile into profiles\\ next to the .asi, no \
                     new release needed.",
                    11.0,
                )
                .color(DIM),
            );
        });

        let ctx = ui.ctx().clone();
        if want_loader {
            self.install_asi_loader(&ctx);
        }
        if want_vc {
            self.install_vc_manually(&ctx);
        }
        if want_hook {
            self.install_vicehook(&ctx);
        }
        if install_all {
            self.fix_missing(&ctx);
        }
        if recheck {
            self.refresh_target();
            self.prereq = Some(vc_runtime_present());
            self.status = "Re-read the prerequisites from this PC.".into();
        }
    }

    // ------------------------------------------------------------ page: trainer

    fn page_trainer(&mut self, ui: &mut egui::Ui) {
        self.page_head(ui, None);

        let ready = self.target.exists;
        let busy = self.busy();
        let mut offline = false;
        let mut online = false;
        let bundled = format!("trainer v{} · inside this setup", PAYLOAD_VERSION.trim());
        let latest = match (&self.release, self.release_busy) {
            (Some(release), _) => format!("{} · {}", release.tag, mb(release.size)),
            (None, true) => "asking GitHub…".to_string(),
            (None, false) => "not checked yet".to_string(),
        };
        let online_label = match (&self.release, self.release_busy) {
            (Some(_), _) => "Download & install",
            (None, true) => "Checking…",
            (None, false) => "Check newest release",
        };

        ui.horizontal_top(|ui| {
            let width = ((ui.available_width() - GAP) / 2.0).max(220.0);
            for (index, (color, eyebrow, title, meta, blurb, label, primary)) in [
                (
                    MINT,
                    "BUNDLED · NO INTERNET",
                    "Offline build",
                    bundled.clone(),
                    "No download. The same build this setup was tested with.",
                    "Install offline build",
                    true,
                ),
                (
                    SUN,
                    "NEWEST · FROM GITHUB",
                    "From GitHub",
                    latest.clone(),
                    "Asks the release list and unpacks the .asi for you.",
                    online_label,
                    false,
                ),
            ]
            .into_iter()
            .enumerate()
            {
                if index > 0 {
                    ui.add_space(GAP);
                }
                ui.allocate_ui_with_layout(
                    egui::vec2(width, 194.0),
                    egui::Layout::top_down(egui::Align::Min),
                    |ui| {
                        card(ui, Some(color), 194.0, |ui| {
                            chip(ui, eyebrow, color, false, 20.0);
                            ui.add_space(10.0);
                            ui.label(semibold(title, 17.0).color(TEXT));
                            ui.add_space(2.0);
                            ui.label(body(meta, 11.5).color(DIM));
                            ui.add_space(12.0);
                            ui.label(body(blurb, 12.0).color(BODY));
                            ui.add_space(14.0);
                            let clicked = button(
                                ui,
                                label,
                                if primary { Btn::Primary } else { Btn::Ghost },
                                ready && !busy && !PAYLOAD.is_empty(),
                                ui.available_width(),
                                42.0,
                            )
                            .clicked();
                            if primary {
                                offline = clicked;
                            } else {
                                online = clicked;
                            }
                        });
                    },
                );
            }
        });

        if offline {
            let ctx = ui.ctx().clone();
            self.install_offline(&ctx);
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
            ui.add_space(GAP);
            card(ui, Some(WARN), 0.0, |ui| {
                ui.horizontal(|ui| {
                    ui.add(egui::Spinner::new().size(15.0).color(WARN));
                    ui.add_space(4.0);
                    ui.label(medium(job, 13.0).color(TEXT));
                });
                ui.add_space(10.0);
                progress(ui, self.progress);
            });
        }

        ui.add_space(GAP);
        let installed = installed_version(&self.path);
        let size = std::fs::metadata(Path::new(self.path.trim()).join("LeonidaTrainer.asi"))
            .map(|meta| meta.len())
            .unwrap_or(0);
        let mut reveal_folder = false;
        card(ui, None, 0.0, |ui| {
            caps(ui, "IN THIS FOLDER", DIM);
            ui.add_space(8.0);
            match &installed {
                Some(version) if !version.is_empty() => {
                    row(
                        ui,
                        GREEN_STEP,
                        Tile::Tick,
                        &format!("LeonidaTrainer.asi v{version}"),
                        &format!("{} · in {}", mb(size), self.path.trim()),
                        RowRight::Chip("installed"),
                    );
                }
                _ => {
                    if row(
                        ui,
                        HOT,
                        Tile::Cross,
                        "LeonidaTrainer.asi is not there yet",
                        "The install writes the .asi and LeonidaTrainer-version.txt.",
                        RowRight::Button {
                            label: "Folder",
                            enabled: ready,
                        },
                    ) {
                        reveal_folder = true;
                    }
                }
            }
            hairline(ui, LINE);
            row(
                ui,
                ORANGE,
                Tile::Num("i"),
                "Settings file",
                "LeonidaTrainer.ini lives in %LOCALAPPDATA%\\Leonida Trainer\\.",
                RowRight::Chip("on first run"),
            );
        });
        if reveal_folder {
            if let Some(folder) = self.folder() {
                reveal(&folder);
            }
        }

        ui.add_space(GAP);
        card(ui, None, 0.0, |ui| {
            caps(ui, "WHAT GETS WRITTEN", DIM);
            ui.add_space(10.0);
            for (file, note) in [
                ("LeonidaTrainer.asi", "the trainer itself, 400 KB or so"),
                (
                    "LeonidaTrainer-version.txt",
                    "the build in place, read back by the Play page",
                ),
                ("LeonidaTrainer.asi.bak", "only when an older copy is replaced"),
            ] {
                ui.horizontal(|ui| {
                    ui.label(medium(file, 11.5).color(TEXT));
                    ui.label(body(format!("· {note}"), 11.0).color(DIM));
                });
                ui.add_space(2.0);
            }
        });
    }

    // ------------------------------------------------------------ page: mods

    fn page_mods(&mut self, ui: &mut egui::Ui) {
        self.page_head(ui, Some("Refresh"));

        let ready = self.target.exists;
        let busy = self.busy();
        let mut request: Option<usize> = None;
        let installed = self
            .mods
            .iter()
            .filter(|state| state.phase == Phase::Done)
            .count();

        ui.horizontal(|ui| {
            chip(
                ui,
                &format!("{installed} of {} installed", MODS.len()),
                if installed == 0 { DIM } else { MINT },
                true,
                22.0,
            );
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                let dir = mods_dir(&self.path);
                ui.label(body(format!("mods folder: {}", dir.display()), 11.0).color(DIM));
            });
        });
        ui.add_space(6.0);
        ui.label(
            body(
                "Next to the game exe, into mods\\ or into scripts\\ — wherever each author says. \
                 Every download comes from the author's own GitHub release.",
                11.0,
            )
            .color(DIM),
        );
        ui.add_space(GAP);
        let mut install_hook = false;
        let mut get_shv = false;
        let mut get_dn = false;
        for dep in [Dep::ViceHook, Dep::ScriptHookV, Dep::DotNet] {
            if dep.present(&self.path) {
                continue;
            }
            let count = MODS.iter().filter(|entry| entry.dep == dep).count();
            if count == 0 {
                continue;
            }
            let label = dep.label();
            let text = if count == 1 {
                format!("One mod needs {label} before it can run.")
            } else {
                format!("{count} mods need {label} before they can run.")
            };
            card(ui, Some(ORANGE), 0.0, |ui| {
                ui.horizontal(|ui| {
                    ui.label(body(text, 12.0).color(mix(TEXT, ORANGE, 0.25)));
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        match dep {
                            Dep::ViceHook => {
                                install_hook = button(
                                    ui,
                                    "Install ViceHook",
                                    Btn::Ghost,
                                    ready && !busy,
                                    0.0,
                                    32.0,
                                )
                                .clicked();
                            }
                            Dep::ScriptHookV => {
                                get_shv = button(ui, "Get ScriptHookV", Btn::Ghost, true, 0.0, 32.0)
                                    .clicked();
                            }
                            _ => {
                                get_dn = button(
                                    ui,
                                    "Get ScriptHookVDotNet",
                                    Btn::Ghost,
                                    true,
                                    0.0,
                                    32.0,
                                )
                                .clicked();
                            }
                        }
                    });
                });
            });
            ui.add_space(8.0);
        }
        ui.add_space(GAP);

        card(ui, None, 0.0, |ui| {
            for (index, entry) in MODS.iter().enumerate() {
                let state = &self.mods[index];
                let phase = state.phase;
                let blocked = entry.dep != Dep::Nothing && !entry.dep.present(&self.path);
                let enabled = ready
                    && !busy
                    && phase != Phase::Working
                    && matches!(phase, Phase::Ready | Phase::Done | Phase::Failed);
                let (state_text, color) = match phase {
                    Phase::Idle => ("not checked yet".to_string(), DIM),
                    Phase::Checking => ("asking GitHub…".to_string(), DIM),
                    Phase::Ready => (
                        format!(
                            "{}{}",
                            if entry.key == "-" {
                                "ready · own installer".to_string()
                            } else {
                                format!("ready · {} opens it", entry.key)
                            },
                            if blocked {
                                format!(" · needs {}", entry.dep.label())
                            } else {
                                String::new()
                            }
                        ),
                        if blocked { WARN } else { MINT },
                    ),
                    Phase::Working => ("downloading…".to_string(), WARN),
                    Phase::Done => {
                        let mut text = String::from("installed");
                        if !state.version.is_empty() {
                            text.push_str(" · ");
                            text.push_str(&state.version);
                        }
                        if state.size > 0 {
                            text.push_str(" · ");
                            text.push_str(&mb(state.size));
                        }
                        (text, MINT)
                    }
                    Phase::Failed => (short(&state.message), ERR),
                };
                let label = match phase {
                    Phase::Done => "Reinstall",
                    Phase::Failed => "Retry",
                    Phase::Working => "Working…",
                    _ => "Install",
                };
                let note = format!("by {} · {}", entry.author, entry.blurb);
                let texture = self.art.get(index).and_then(|slot| slot.as_ref());
                if row(
                    ui,
                    entry.tint,
                    Tile::Art {
                        name: entry.name,
                        texture,
                    },
                    entry.name,
                    &note,
                    RowRight::ChipAnd {
                        chip: state_text.as_str(),
                        label,
                        enabled,
                    },
                ) {
                    request = Some(index);
                }
                if index + 1 < MODS.len() {
                    hairline(ui, LINE);
                }
            }
        });

        let ctx = ui.ctx().clone();
        if let Some(index) = request {
            self.install_mod(index, &ctx);
        }
        if install_hook {
            self.install_vicehook(&ctx);
        }
        if get_shv {
            open_in_shell(SCRIPTHOOK_PAGE);
        }
        if get_dn {
            open_in_shell(DOTNET_RELEASES);
        }
    }

    fn crashed_panel(&mut self, ctx: &egui::Context) {
        paint_background(ctx, 0.0);
        egui::CentralPanel::default()
            .frame(
                egui::Frame::none()
                    .fill(PANEL)
                    .inner_margin(egui::Margin::symmetric(40.0, 32.0)),
            )
            .show(ctx, |ui| {
                ui.label(semibold("The setup hit an error", 24.0).color(ERR));
                ui.add_space(6.0);
                ui.label(
                    body(
                        "The window is still open, and nothing was written to your game folder by \
                         this frame. The full text is in setup.log.",
                        13.0,
                    )
                    .color(BODY),
                );
                if let Some(message) = self.crashed.clone() {
                    ui.add_space(12.0);
                    card(ui, None, 80.0, |ui| {
                        ui.label(RichText::new(message).monospace().color(DIM));
                    });
                }
                ui.add_space(16.0);
                ui.horizontal(|ui| {
                    if button(ui, "Open setup log", Btn::Ghost, true, 0.0, 36.0).clicked() {
                        reveal(&data_dir().join("setup.log"));
                    }
                    if button(ui, "Open data folder", Btn::Ghost, true, 0.0, 36.0).clicked() {
                        let dir = data_dir();
                        let _ = std::fs::create_dir_all(&dir);
                        reveal(&dir);
                    }
                    if button(ui, "Close", Btn::Primary, true, 118.0, 36.0).clicked() {
                        ui.ctx().send_viewport_cmd(egui::ViewportCommand::Close);
                    }
                });
            });
    }
}

/// A section of the left panel: icon, label, one-line note, and either a badge saying how much is
/// left to do or a dot saying whether it is done. Returns true when it is clicked.
fn nav_item(
    ui: &mut egui::Ui,
    icon: Icon,
    title: &str,
    note: &str,
    active: bool,
    reachable: bool,
    dot: Dot,
    badge: Option<usize>,
) -> bool {
    let width = ui.available_width();
    let sense = if reachable {
        egui::Sense::click()
    } else {
        egui::Sense::hover()
    };
    let (rect, response) = ui.allocate_exact_size(egui::vec2(width, 46.0), sense);
    let painter = ui.painter().clone();
    if active {
        painter.rect_filled(rect, 10.0, mix(CARD, TEXT, 0.06));
        painter.rect_filled(
            egui::Rect::from_min_max(
                egui::pos2(rect.left(), rect.top() + 13.0),
                egui::pos2(rect.left() + 2.5, rect.bottom() - 13.0),
            ),
            2.0,
            ORANGE,
        );
    } else if reachable && response.hovered() {
        painter.rect_filled(rect, 10.0, Color32::from_white_alpha(6));
    }
    let ink = if !reachable {
        mix(DIM, INK, 0.3)
    } else if active {
        TEXT
    } else {
        BODY
    };
    paint_icon(
        &painter,
        egui::Rect::from_min_size(
            egui::pos2(rect.left() + 16.0, rect.top() + 13.0),
            egui::vec2(20.0, 20.0),
        ),
        icon,
        if active { ORANGE } else { DIM },
    );
    painter.text(
        egui::pos2(rect.left() + 46.0, rect.top() + 17.0),
        Align2::LEFT_CENTER,
        title,
        FontId::new(13.5, FontFamily::Name("semibold".into())),
        ink,
    );
    painter.text(
        egui::pos2(rect.left() + 46.0, rect.top() + 33.0),
        Align2::LEFT_CENTER,
        note,
        FontId::new(10.5, FontFamily::Proportional),
        if active { mix(DIM, TEXT, 0.4) } else { DIM },
    );
    match badge {
        Some(count) => {
            let marker = egui::Rect::from_min_size(
                egui::pos2(rect.right() - 26.0, rect.top() + 13.0),
                egui::vec2(20.0, 20.0),
            );
            painter.rect_filled(marker, 9.0, mix(CARD, ORANGE, 0.22));
            painter.rect_stroke(marker, 9.0, Stroke::new(1.0_f32, mix(LINE, ORANGE, 0.5)));
            painter.text(
                marker.center(),
                Align2::CENTER_CENTER,
                count.to_string(),
                FontId::new(10.5, FontFamily::Name("semibold".into())),
                ORANGE,
            );
        }
        None => {
            if !active && dot != Dot::Todo {
                painter.circle_filled(
                    egui::pos2(rect.right() - 16.0, rect.center().y),
                    3.5,
                    dot.color(),
                );
            }
        }
    }
    if reachable && response.hovered() {
        ui.ctx().set_cursor_icon(egui::CursorIcon::PointingHand);
    }
    reachable && response.clicked()
}

/// One of the two community cards at the floor of the panel: a colour, a name and what it is for.
fn promo_card(ui: &mut egui::Ui, title: &str, note: &str, color: Color32) -> bool {
    let width = ui.available_width();
    let (rect, response) = ui.allocate_exact_size(egui::vec2(width, 48.0), egui::Sense::click());
    let painter = ui.painter();
    painter.rect_filled(rect, 11.0, mix(color, INK, 0.22));
    painter.rect_stroke(
        rect,
        11.0,
        Stroke::new(1.0_f32, mix(color, TEXT, 0.22)),
    );
    painter.line_segment(
        [
            egui::pos2(rect.left() + 10.0, rect.top() + 1.0),
            egui::pos2(rect.right() - 10.0, rect.top() + 1.0),
        ],
        Stroke::new(1.0_f32, Color32::from_white_alpha(40)),
    );
    painter.text(
        egui::pos2(rect.left() + 12.0, rect.top() + 18.0),
        Align2::LEFT_CENTER,
        title,
        FontId::new(12.0, FontFamily::Name("semibold".into())),
        Color32::WHITE,
    );
    painter.text(
        egui::pos2(rect.left() + 12.0, rect.top() + 34.0),
        Align2::LEFT_CENTER,
        note,
        FontId::new(10.5, FontFamily::Proportional),
        mix(color, Color32::WHITE, 0.72),
    );
    if response.hovered() {
        ui.ctx().set_cursor_icon(egui::CursorIcon::PointingHand);
    }
    response.clicked()
}

/// A bare text button, painted into a rect the caller owns: the version card's one action.
fn painted_text_button(ui: &mut egui::Ui, rect: Rect, label: &str, accent: bool) -> bool {
    let response = ui.interact(
        rect,
        egui::Id::new(("text-btn", rect.left() as i32, rect.top() as i32)),
        egui::Sense::click(),
    );
    let hot = response.hovered();
    let painter = ui.painter();
    if hot {
        painter.rect_filled(rect, 7.0, Color32::from_white_alpha(8));
    }
    painter.text(
        rect.center(),
        Align2::CENTER_CENTER,
        label,
        FontId::new(11.0, FontFamily::Name("semibold".into())),
        if accent {
            ORANGE
        } else if hot {
            TEXT
        } else {
            BODY
        },
    );
    if hot {
        ui.ctx().set_cursor_icon(egui::CursorIcon::PointingHand);
    }
    response.clicked()
}

/// The big state mark of the Play page: a ring of haloes with a tick in the middle, the same shape
/// the overlay gives a selected row.
fn paint_halo(painter: &egui::Painter, center: Pos2, color: Color32, ready: bool) {
    for ring in 1..=3 {
        painter.circle_stroke(
            center,
            30.0 + ring as f32 * 7.0,
            Stroke::new(1.0_f32, color.gamma_multiply(0.24)),
        );
    }
    painter.circle_filled(center, 30.0, mix(CARD, color, 0.16));
    painter.circle_stroke(center, 30.0, Stroke::new(2.0_f32, mix(color, CARD, 0.3)));
    if ready {
        painter.line_segment(
            [
                egui::pos2(center.x - 12.0, center.y + 1.0),
                egui::pos2(center.x - 2.0, center.y + 11.0),
            ],
            Stroke::new(4.0_f32, color),
        );
        painter.line_segment(
            [
                egui::pos2(center.x - 2.0, center.y + 11.0),
                egui::pos2(center.x + 14.0, center.y - 11.0),
            ],
            Stroke::new(4.0_f32, color),
        );
    } else {
        painter.text(
            center,
            Align2::CENTER_CENTER,
            "!",
            FontId::new(30.0, FontFamily::Name("semibold".into())),
            color,
        );
    }
}

/// One fact in the Play page's summary: a ring, a name and where it stands.
fn state_item(ui: &mut egui::Ui, label: &str, value: &str, ok: bool) {
    let color = if ok { GREEN_STEP } else { WARN };
    let (dot, _) = ui.allocate_exact_size(egui::vec2(10.0, 10.0), egui::Sense::hover());
    ui.painter()
        .circle_filled(dot.center(), 4.0, mix(color, CARD, 0.2));
    ui.painter()
        .circle_stroke(dot.center(), 4.0, Stroke::new(1.0_f32, color));
    ui.add_space(2.0);
    ui.label(medium(label, 11.5).color(BODY));
    ui.label(body(value, 11.5).color(if ok { DIM } else { mix(DIM, WARN, 0.5) }));
}

/// The executable the Play button should start: the launcher by name when it is there, otherwise the
/// one exe in the folder that is not an uninstaller.
fn launcher_exe(dir: &Path) -> Option<String> {
    const WANTED: [&str; 6] = [
        "vodka.exe",
        "playgtav.exe",
        "gta5.exe",
        "larp.exe",
        "minixs.exe",
        "vise.exe",
    ];
    const NEVER: [&str; 5] = ["unins000.exe", "setup.exe", "install.exe", "dxsetup.exe", "vcredist.exe"];
    let entries = std::fs::read_dir(dir).ok()?;
    let mut candidates: Vec<String> = entries
        .flatten()
        .map(|entry| entry.file_name().to_string_lossy().to_string())
        .filter(|name| name.to_ascii_lowercase().ends_with(".exe"))
        .collect();
    candidates.sort();
    for wanted in WANTED {
        if let Some(found) = candidates
            .iter()
            .find(|name| name.eq_ignore_ascii_case(wanted))
        {
            return Some(found.clone());
        }
    }
    candidates.into_iter().find(|name| {
        let lower = name.to_ascii_lowercase();
        !NEVER.contains(&lower.as_str())
    })
}

/// Thin glass strip, used for the step bar and other full-width rows.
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
    painter.rect_filled(rect, 13.0, mix(CARD, accent, 0.30));
    match texture {
        Some(texture) => {
            painter.image(
                texture.id(),
                rect.shrink(2.0),
                Rect::from_min_max(Pos2::ZERO, Pos2::new(1.0, 1.0)),
                Color32::WHITE,
            );
        }
        None => {
            painter.text(
                rect.center(),
                Align2::CENTER_CENTER,
                initials(name),
                FontId::new(16.0, FontFamily::Name("semibold".into())),
                TEXT,
            );
        }
    }
    painter.rect_stroke(rect, 13.0, Stroke::new(1.0_f32, mix(LINE, accent, 0.5)));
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
        [
            INK.r() as f32 / 255.0,
            INK.g() as f32 / 255.0,
            INK.b() as f32 / 255.0,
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
        .with_inner_size([1180.0, 760.0])
        .with_min_inner_size([900.0, 620.0])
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
