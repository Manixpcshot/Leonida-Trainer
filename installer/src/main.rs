// SPDX-License-Identifier: GPL-3.0-or-later
//! Leonida Trainer setup.
//!
//! Flow: point it at your Vodka launcher folder, then install the trainer either from the build
//! bundled inside this exe (offline) or by downloading the newest release from GitHub (online).
//! Missing runtime prerequisites are fetched before you even get to that screen, and nothing is
//! installed silently: every step lands in the log.
#![cfg_attr(all(not(debug_assertions), windows), windows_subsystem = "windows")]

use std::io::Read;
use std::path::{Path, PathBuf};
use std::sync::mpsc::{channel, Receiver, Sender};
use std::time::Duration;

use eframe::egui::{
    self, Align2, Color32, FontData, FontDefinitions, FontFamily, FontId, Pos2, Rect, Response, Sense, Stroke,
    TextureHandle, TextureOptions, Vec2,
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

// ---------------------------------------------------------------- palette

const PINK: Color32 = Color32::from_rgb(255, 42, 133);
const CYAN: Color32 = Color32::from_rgb(65, 200, 255);
const AMBER: Color32 = Color32::from_rgb(255, 196, 77);
const GOOD: Color32 = Color32::from_rgb(120, 235, 170);
const BAD: Color32 = Color32::from_rgb(255, 120, 140);
const INK: Color32 = Color32::from_rgb(10, 6, 18);
const TEXT: Color32 = Color32::from_rgb(238, 236, 248);
const DIM: Color32 = Color32::from_rgb(168, 160, 190);

fn display(size: f32) -> FontId {
    FontId::new(size, FontFamily::Name("display".into()))
}

fn mono(size: f32) -> FontId {
    FontId::new(size, FontFamily::Name("mono".into()))
}

fn body(size: f32) -> FontId {
    FontId::proportional(size)
}

// ---------------------------------------------------------------- messages from workers

#[derive(Clone, Debug)]
struct Release {
    tag: String,
    asset_name: String,
    asset_url: String,
    size: u64,
}

enum Msg {
    Log(String),
    Status(String),
    Progress(f32, String),
    Busy(bool),
    Prereq(bool),
    Remote(Release),
    Done(String),
    Failed(String),
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Step {
    Pick,
    Ready,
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

fn pick_release(json: &[u8]) -> Option<Release> {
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
        if let Some(assets) = rel["assets"].as_array() {
            for asset in assets {
                let name = asset["name"].as_str().unwrap_or_default();
                if name.starts_with("LeonidaTrainer-v") && name.ends_with("-win64.zip") {
                    return Some(Release {
                        tag,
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

fn fetch_release() -> Result<Release, String> {
    // Newest stable release first; if that one has no installer zip yet, walk the list.
    if let Ok(bytes) = http_get(&format!("{RELEASES_API}/latest")) {
        if let Some(rel) = pick_release(&bytes) {
            return Ok(rel);
        }
    }
    let list = http_get(&format!("{RELEASES_API}?per_page=20"))?;
    pick_release(&list).ok_or_else(|| "no release with a win64 zip yet".to_string())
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
            rx,
            tx,
        };
        app.target = inspect(&app.path);
        app.push_log(format!("setup started · offline payload: v{}", PAYLOAD_VERSION.trim()));
        if PAYLOAD.is_empty() {
            app.push_log("this exe carries no offline payload (built without one)".into());
        }
        app.check_prereq(&cc.egui_ctx);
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

    fn check_online(&mut self, ctx: &egui::Context) {
        let tx = self.tx.clone();
        let ctx = ctx.clone();
        self.busy = true;
        self.release_state = "checking GitHub…";
        send(&self.tx, Msg::Status("Checking GitHub for the latest release…".into()));
        std::thread::spawn(move || {
            match fetch_release() {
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

    fn drain(&mut self, ctx: &egui::Context) {
        while let Ok(msg) = self.rx.try_recv() {
            match msg {
                Msg::Log(line) => self.push_log(line),
                Msg::Status(line) => self.status = line,
                Msg::Progress(fraction, line) => {
                    self.progress = fraction;
                    self.status = line;
                }
                Msg::Busy(flag) => self.busy = flag,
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
                    self.release_state = "up to date check done";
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
            }
        }
        if self.progress > 0.0 && self.progress < 1.0 {
            ctx.request_repaint_after(Duration::from_millis(120));
        }
    }

    // ------------------------------------------------------------ drawing

    fn header(&self, ui: &egui::Ui) {
        let p = ui.painter();
        let rect = ui.max_rect();
        p.rect_filled(
            Rect::from_min_size(rect.min, Vec2::new(rect.width(), 104.0)),
            0.0,
            Color32::from_rgba_unmultiplied(10, 6, 18, 150),
        );
        p.line_segment(
            [Pos2::new(rect.min.x, 104.0), Pos2::new(rect.max.x, 104.0)],
            Stroke::new(1.0, PINK.gamma_multiply(0.5)),
        );
        if let Some(logo) = &self.logo {
            let box_ = Rect::from_min_size(Pos2::new(rect.min.x + 28.0, 20.0), Vec2::splat(64.0));
            p.image(logo.id(), box_, uv_full(), Color32::WHITE);
        }
        p.text(
            Pos2::new(rect.min.x + 108.0, 30.0),
            Align2::LEFT_CENTER,
            "LEONIDA TRAINER",
            display(26.0),
            Color32::WHITE,
        );
        p.text(
            Pos2::new(rect.min.x + 108.0, 60.0),
            Align2::LEFT_CENTER,
            "setup · offline + online · synthwave sandbox",
            mono(15.0),
            CYAN,
        );
        p.text(
            Pos2::new(rect.max.x - 28.0, 34.0),
            Align2::RIGHT_CENTER,
            format!("v{}", env!("CARGO_PKG_VERSION")),
            mono(15.0),
            AMBER,
        );
        p.text(
            Pos2::new(rect.max.x - 28.0, 58.0),
            Align2::RIGHT_CENTER,
            format!("github.com/{REPO}"),
            mono(13.0),
            DIM,
        );
    }

    fn footer(&self, ui: &egui::Ui) {
        let p = ui.painter();
        let rect = ui.max_rect();
        p.text(
            Pos2::new(rect.min.x + 28.0, rect.max.y - 22.0),
            Align2::LEFT_CENTER,
            &self.status,
            mono(14.0),
            TEXT,
        );
        p.text(
            Pos2::new(rect.max.x - 28.0, rect.max.y - 22.0),
            Align2::RIGHT_CENTER,
            "GPL-3.0 · original design by PEVsufferer (VImenu)",
            mono(12.0),
            DIM,
        );
    }

    fn pick_screen(&mut self, ui: &mut egui::Ui) {
        let rect = ui.max_rect();
        let card = Rect::from_center_size(
            Pos2::new(rect.center().x, rect.center().y - 10.0),
            Vec2::new(760.0, 340.0),
        );
        glass(ui.painter(), card, PINK);
        let p = ui.painter();
        p.text(
            Pos2::new(card.min.x + 32.0, card.min.y + 34.0),
            Align2::LEFT_CENTER,
            "Where is your Vodka launcher?",
            display(21.0),
            Color32::WHITE,
        );
        let hint = "Pick the folder that holds the game and your .asi loader (dinput8.dll, winmm.dll or \
                    version.dll). The trainer is copied there and nothing else is touched.";
        let galley = p.layout(hint.to_string(), body(15.0), DIM, card.width() - 64.0);
        p.galley(Pos2::new(card.min.x + 32.0, card.min.y + 60.0), galley, DIM);

        let field = Rect::from_min_size(
            Pos2::new(card.min.x + 32.0, card.min.y + 132.0),
            Vec2::new(card.width() - 64.0, 44.0),
        );
        ui.scope(|ui| {
            ui.visuals_mut().extreme_bg_color = INK;
            ui.visuals_mut().widgets.inactive.bg_stroke = Stroke::new(1.0, CYAN.gamma_multiply(0.5));
            ui.put(
                field,
                egui::TextEdit::singleline(&mut self.path)
                    .hint_text("C:\\Vodka\\launchers\\…")
                    .font(mono(16.0))
                    .margin(Vec2::new(12.0, 12.0)),
            );
        });
        self.target = inspect(&self.path);

        let browse = Rect::from_min_size(Pos2::new(field.max.x - 118.0, field.max.y + 12.0), Vec2::new(118.0, 38.0));
        if glass_button(ui, browse, "BROWSE", CYAN, true) {
            if let Some(dir) = rfd::FileDialog::new().set_title("Vodka launcher folder").pick_folder() {
                self.path = dir.display().to_string();
                self.target = inspect(&self.path);
            }
        }

        let mut line = if self.path.trim().is_empty() {
            ("Choose the launcher folder to continue.".to_string(), DIM)
        } else if self.target.exists {
            match &self.target.loader {
                Some(loader) => (format!("folder ok · ASI loader: {loader}"), GOOD),
                None => (
                    "folder ok · no ASI loader found (install it from the next screen)".to_string(),
                    AMBER,
                ),
            }
        } else {
            ("that folder does not exist".to_string(), BAD)
        };
        if self.target.exists && self.target.exes == 0 {
            line = (format!("{} · no .exe here, is this the right folder?", line.0), AMBER);
        }
        ui.painter().text(
            Pos2::new(card.min.x + 32.0, field.max.y + 31.0),
            Align2::LEFT_CENTER,
            line.0,
            mono(13.5),
            line.1,
        );

        let cont = Rect::from_min_size(Pos2::new(card.max.x - 224.0, card.max.y - 66.0), Vec2::new(192.0, 44.0));
        let enabled = self.target.exists;
        if glass_button(ui, cont, "CONTINUE", PINK, enabled) && enabled {
            self.step = Step::Ready;
            self.status = "Choose offline or online.".into();
            self.push_log(format!("install target: {}", self.path));
        }
        let enter = ui.input(|i| i.key_pressed(egui::Key::Enter));
        if enter && enabled {
            self.step = Step::Ready;
        }

        ui.painter().text(
            Pos2::new(card.min.x + 32.0, card.max.y - 44.0),
            Align2::LEFT_CENTER,
            "Tip: drag the folder into the box, or press Enter when the path is right.",
            mono(12.5),
            DIM,
        );
    }

    fn dashboard(&mut self, ui: &mut egui::Ui) {
        let rect = ui.max_rect();
        let top = 128.0;
        let bottom = rect.max.y - 48.0;
        let pad = 28.0;
        let left_w = 400.0;
        let left = Rect::from_min_max(Pos2::new(rect.min.x + pad, top), Pos2::new(rect.min.x + pad + left_w, bottom));
        let right = Rect::from_min_max(
            Pos2::new(left.max.x + 18.0, top),
            Pos2::new(rect.max.x - pad, bottom),
        );

        // ---- left: target + prerequisites + log
        glass(ui.painter(), left, CYAN);
        let info = Rect::from_min_size(left.min + Vec2::new(22.0, 20.0), Vec2::new(left.width() - 44.0, 132.0));
        ui.painter().text(
            info.min,
            Align2::LEFT_TOP,
            "INSTALL TARGET",
            display(14.0),
            CYAN,
        );
        let galley = ui.painter().layout(
            self.path.clone(),
            mono(14.0),
            TEXT,
            info.width(),
        );
        ui.painter().galley(Pos2::new(info.min.x, info.min.y + 24.0), galley, TEXT);
        let mut y = info.min.y + 76.0;
        let loader_line = match &self.target.loader {
            Some(loader) => (format!("ASI loader: {loader}"), GOOD),
            None => ("ASI loader: missing".to_string(), AMBER),
        };
        ui.painter().text(Pos2::new(info.min.x, y), Align2::LEFT_TOP, loader_line.0, mono(13.0), loader_line.1);
        y += 22.0;
        let (text, color) = match (self.prereq, self.prereq_running) {
            (Some(true), _) => ("Visual C++ runtime: ready".to_string(), GOOD),
            (Some(false), _) => ("Visual C++ runtime: needs a manual install".to_string(), BAD),
            (None, true) => ("Visual C++ runtime: checking / installing…".to_string(), AMBER),
            (None, false) => ("Visual C++ runtime: unknown".to_string(), DIM),
        };
        ui.painter().text(Pos2::new(info.min.x, y), Align2::LEFT_TOP, text, mono(13.0), color);

        let mut buttons = Vec::new();
        if self.target.loader.is_none() {
            buttons.push("loader");
        }
        let mut by = info.max.y + 6.0;
        for kind in buttons {
            let r = Rect::from_min_size(Pos2::new(info.min.x, by), Vec2::new(210.0, 34.0));
            if glass_button(ui, r, "INSTALL ASI LOADER", AMBER, !self.busy) {
                self.install_loader(ui.ctx());
            }
            by += 42.0;
        }
        let change = Rect::from_min_size(Pos2::new(info.min.x, by), Vec2::new(150.0, 32.0));
        if glass_button(ui, change, "CHANGE FOLDER", DIM, !self.busy) {
            self.step = Step::Pick;
        }

        // log
        let log_rect = Rect::from_min_max(
            Pos2::new(left.min.x + 22.0, change.max.y + 16.0),
            Pos2::new(left.max.x - 22.0, left.max.y - 18.0),
        );
        ui.painter().text(log_rect.min, Align2::LEFT_TOP, "LOG", display(13.0), DIM);
        let mut log_y = log_rect.min.y + 22.0;
        for line in self.log.iter().rev().take(9).collect::<Vec<_>>().iter().rev() {
            if log_y > log_rect.max.y - 14.0 {
                break;
            }
            let galley = ui.painter().layout(line.to_string(), mono(11.5), DIM, log_rect.width());
            ui.painter().galley(Pos2::new(log_rect.min.x, log_y), galley, DIM);
            log_y += 15.0;
        }

        // ---- right: offline + online
        let gap = 16.0;
        let half = (right.height() - gap) * 0.5;
        let offline = Rect::from_min_max(right.min, Pos2::new(right.max.x, right.min.y + half));
        let online = Rect::from_min_max(Pos2::new(right.min.x, offline.max.y + gap), right.max);

        glass(ui.painter(), offline, PINK);
        ui.painter().text(
            offline.min + Vec2::new(24.0, 20.0),
            Align2::LEFT_TOP,
            "OFFLINE INSTALL",
            display(17.0),
            Color32::WHITE,
        );
        ui.painter().text(
            offline.min + Vec2::new(24.0, 48.0),
            Align2::LEFT_TOP,
            format!("the build baked into this exe · v{}", PAYLOAD_VERSION.trim()),
            mono(13.0),
            CYAN,
        );
        let offline_hint = "Works without internet and installs the same file into the folder you picked, \
                            whatever launcher version you run.";
        let galley = ui.painter().layout(offline_hint.to_string(), body(14.0), DIM, offline.width() - 48.0);
        ui.painter().galley(offline.min + Vec2::new(24.0, 70.0), galley, DIM);
        let off_btn = Rect::from_min_size(
            Pos2::new(offline.min.x + 24.0, offline.max.y - 62.0),
            Vec2::new(230.0, 42.0),
        );
        let payload_ok = !PAYLOAD.is_empty();
        if glass_button(ui, off_btn, "INSTALL OFFLINE BUILD", PINK, payload_ok) {
            self.install_offline();
        }

        glass(ui.painter(), online, CYAN);
        ui.painter().text(
            online.min + Vec2::new(24.0, 20.0),
            Align2::LEFT_TOP,
            "ONLINE INSTALL",
            display(17.0),
            Color32::WHITE,
        );
        let online_state = match &self.release {
            Some(rel) => format!("latest on GitHub: {} · {:.1} MB", rel.tag, rel.size as f64 / 1_048_576.0),
            None => format!("not checked yet ({})", self.release_state),
        };
        ui.painter().text(online.min + Vec2::new(24.0, 48.0), Align2::LEFT_TOP, online_state, mono(13.0), CYAN);
        let online_hint = "Fetches the newest official release zip from GitHub, pulls the .asi out of it and \
                           installs it exactly like the offline build.";
        let galley = ui.painter().layout(online_hint.to_string(), body(14.0), DIM, online.width() - 48.0);
        ui.painter().galley(online.min + Vec2::new(24.0, 70.0), galley, DIM);

        let check = Rect::from_min_size(
            Pos2::new(online.min.x + 24.0, online.max.y - 62.0),
            Vec2::new(150.0, 42.0),
        );
        if glass_button(ui, check, "CHECK GITHUB", CYAN, !self.busy) {
            self.check_online(ui.ctx());
        }
        let go = Rect::from_min_size(
            Pos2::new(check.max.x + 12.0, online.max.y - 62.0),
            Vec2::new(250.0, 42.0),
        );
        let can_go = self.release.is_some() && !self.busy;
        if glass_button(ui, go, "DOWNLOAD & INSTALL", PINK, can_go) {
            self.install_online(ui.ctx());
        }

        if self.progress > 0.0 {
            let bar = Rect::from_min_size(
                Pos2::new(online.min.x + 24.0, online.max.y - 14.0),
                Vec2::new(online.width() - 48.0, 4.0),
            );
            ui.painter().rect_filled(bar, 2.0, Color32::from_white_alpha(30));
            let filled = Rect::from_min_size(bar.min, Vec2::new(bar.width() * self.progress.clamp(0.0, 1.0), 4.0));
            ui.painter().rect_filled(filled, 2.0, CYAN);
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
                    .rect_filled(rect, 0.0, Color32::from_rgba_unmultiplied(8, 4, 16, 128));
                self.header(ui);
                match self.step {
                    Step::Pick => self.pick_screen(ui),
                    Step::Ready => self.dashboard(ui),
                }
                self.footer(ui);
            });
    }
}

// ---------------------------------------------------------------- drawing helpers

fn uv_full() -> Rect {
    Rect::from_min_max(Pos2::ZERO, Pos2::new(1.0, 1.0))
}

fn glass(p: &egui::Painter, rect: Rect, accent: Color32) {
    let radius = 18.0;
    p.rect_filled(
        rect.translate(Vec2::new(0.0, 8.0)).expand(1.0),
        radius,
        Color32::from_black_alpha(70),
    );
    p.rect_filled(rect, radius, Color32::from_rgba_unmultiplied(20, 14, 34, 205));
    let sheen = Rect::from_min_size(rect.min, Vec2::new(rect.width(), 46.0));
    p.rect_filled(sheen, radius, Color32::from_white_alpha(12));
    p.rect_stroke(rect, radius, Stroke::new(1.0, Color32::from_white_alpha(42)));
    p.rect_stroke(rect.expand(1.0), radius + 1.0, Stroke::new(1.0, accent.gamma_multiply(0.28)));
}

fn glass_button(ui: &mut egui::Ui, rect: Rect, label: &str, accent: Color32, enabled: bool) -> bool {
    let id = ui.id().with(("glass-btn", label));
    let response: Response = ui.interact(rect, id, Sense::click());
    let hovered = enabled && response.hovered();
    let p = ui.painter();
    let radius = 12.0;
    if hovered {
        p.rect_stroke(rect.expand(3.0), radius + 3.0, Stroke::new(5.0, accent.gamma_multiply(0.16)));
    }
    let fill = if !enabled {
        Color32::from_white_alpha(12)
    } else if hovered {
        Color32::from_white_alpha(38)
    } else {
        Color32::from_white_alpha(22)
    };
    p.rect_filled(rect, radius, fill);
    p.rect_filled(
        Rect::from_min_size(rect.min, Vec2::new(rect.width(), rect.height() * 0.45)),
        radius,
        Color32::from_white_alpha(if enabled { 12 } else { 4 }),
    );
    let stroke = if enabled { accent.gamma_multiply(if hovered { 0.95 } else { 0.55 }) } else { Color32::from_white_alpha(28) };
    p.rect_stroke(rect, radius, Stroke::new(1.0, stroke));
    p.text(
        rect.center(),
        Align2::CENTER_CENTER,
        label,
        display(12.5),
        if enabled { Color32::WHITE } else { Color32::from_white_alpha(110) },
    );
    enabled && response.clicked()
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
        .entry(FontFamily::Name("display".into()))
        .or_default()
        .push("display".to_owned());
    fonts
        .families
        .entry(FontFamily::Name("mono".into()))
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
    let icon = image::load_from_memory(LOGO_BYTES)
        .ok()
        .map(|img| {
            let rgba = img.to_rgba8();
            let (w, h) = rgba.dimensions();
            egui::IconData { rgba: rgba.into_raw(), width: w, height: h }
        });
    let mut viewport = egui::ViewportBuilder::default()
        .with_inner_size([1040.0, 720.0])
        .with_min_inner_size([960.0, 680.0])
        .with_title("Leonida Trainer Setup")
        .with_resizable(true);
    if let Some(icon) = icon {
        viewport = viewport.with_icon(icon);
    }
    let options = eframe::NativeOptions { viewport, ..Default::default() };
    eframe::run_native(
        "Leonida Trainer Setup",
        options,
        Box::new(|cc| Ok(Box::new(App::new(cc)))),
    )
}
