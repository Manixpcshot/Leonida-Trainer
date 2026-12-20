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

    fn header(&self, ui: &egui::Ui, rect: Rect) {
        let p = ui.painter();
        p.rect_filled(
            Rect::from_min_size(rect.min, Vec2::new(rect.width(), HEADER_H)),
            0.0,
            Color32::from_rgba_unmultiplied(10, 6, 18, 165),
        );
        p.line_segment(
            [
                Pos2::new(rect.left(), HEADER_H),
                Pos2::new(rect.right(), HEADER_H),
            ],
            Stroke::new(1.0, PINK.gamma_multiply(0.45)),
        );
        if let Some(logo) = &self.logo {
            let box_ = Rect::from_min_size(Pos2::new(rect.left() + 26.0, 16.0), Vec2::splat(60.0));
            p.image(logo.id(), box_, uv_full(), Color32::WHITE);
        }
        p.text(
            Pos2::new(rect.left() + 100.0, 32.0),
            Align2::LEFT_CENTER,
            "LEONIDA TRAINER",
            display(25.0),
            Color32::WHITE,
        );
        p.text(
            Pos2::new(rect.left() + 100.0, 60.0),
            Align2::LEFT_CENTER,
            "setup · offline + online",
            mono(13.0),
            CYAN,
        );
        p.text(
            Pos2::new(rect.right() - 26.0, 32.0),
            Align2::RIGHT_CENTER,
            format!("v{}", env!("CARGO_PKG_VERSION")),
            mono(13.0),
            AMBER,
        );
        p.text(
            Pos2::new(rect.right() - 26.0, 56.0),
            Align2::RIGHT_CENTER,
            REPO,
            mono(11.5),
            DIM,
        );
    }

    fn footer(&self, ui: &egui::Ui, rect: Rect) {
        let p = ui.painter();
        let y = rect.bottom() - 22.0;
        p.line_segment(
            [
                Pos2::new(rect.left() + PAD, y - 14.0),
                Pos2::new(rect.right() - PAD, y - 14.0),
            ],
            Stroke::new(1.0, Color32::from_white_alpha(16)),
        );
        let credit = "GPL-3.0 · overlay design based on PEVsufferer's VImenu";
        let credit_font = mono(11.5);
        let credit_w = measure(&p, credit, credit_font.clone(), f32::INFINITY);
        p.text(
            Pos2::new(rect.right() - PAD, y),
            Align2::RIGHT_CENTER,
            credit,
            credit_font,
            DIM,
        );
        // The status line shrinks instead of running into the credit.
        let room = (rect.width() - PAD * 2.0 - credit_w - 24.0).max(80.0);
        let font = fit_font(&p, &self.status, mono_family(), 13.0, 9.5, room);
        p.text(
            Pos2::new(rect.left() + PAD, y),
            Align2::LEFT_CENTER,
            &self.status,
            font,
            TEXT,
        );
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
                "Folder ok · no ASI loader yet (the next screen can install one)".to_string(),
                AMBER,
            ),
        };
        if self.target.exes == 0 {
            text.push_str(" · no .exe found here");
            color = AMBER;
        }
        (text, color)
    }

    fn pick_screen(&mut self, ui: &mut egui::Ui, area: Rect) {
        const HINT: &str = "Pick the folder that holds the game and its .asi loader (dinput8.dll, \
                            winmm.dll or version.dll). The trainer is copied there and nothing else \
                            is touched.";
        let card_w = area.width().min(800.0).max(320.0);
        let inner_w = card_w - 64.0;
        let hint_font = body(14.5);
        self.target = inspect(&self.path);
        let (caption, caption_color) = self.path_caption();
        let caption_font = mono(12.5);
        let title_font;
        let hint_h;
        let caption_h;
        {
            let p = ui.painter();
            title_font = fit_font(
                &p,
                "Where is your Vodka launcher?",
                display_family(),
                21.0,
                13.0,
                inner_w,
            );
            hint_h = measure(&p, HINT, hint_font.clone(), inner_w);
            caption_h = measure(&p, &caption, caption_font.clone(), inner_w);
        }
        let button_h = 46.0;
        let card_h = 28.0 + 30.0 + 12.0 + hint_h + 18.0 + 46.0 + 10.0 + caption_h + 22.0 + button_h + 28.0;
        let card_rect = Rect::from_center_size(
            area.center(),
            Vec2::new(card_w, card_h.min(area.height())),
        );
        let inner = Rect::from_min_max(
            card_rect.min + Vec2::new(32.0, 26.0),
            card_rect.max - Vec2::new(32.0, 26.0),
        );
        let mut y = inner.top();
        {
            let p = ui.painter();
            card(&p, card_rect, PINK);
            p.text(
                Pos2::new(inner.left(), y),
                Align2::LEFT_TOP,
                "Where is your Vodka launcher?",
                title_font,
                Color32::WHITE,
            );
        }
        y += 30.0 + 12.0;
        {
            let p = ui.painter();
            y += draw_wrapped(
                &p,
                Pos2::new(inner.left(), y),
                HINT,
                hint_font,
                DIM,
                inner.width(),
                160.0,
            );
        }
        y += 18.0;

        let field_rect = Rect::from_min_size(Pos2::new(inner.left(), y), Vec2::new(inner.width(), 46.0));
        field(ui, field_rect, &mut self.path);
        self.target = inspect(&self.path);
        y += 46.0 + 10.0;
        {
            let p = ui.painter();
            draw_wrapped(
                &p,
                Pos2::new(inner.left(), y),
                &caption,
                caption_font,
                caption_color,
                inner.width(),
                caption_h,
            );
        }
        y += caption_h + 22.0;

        let cont = Rect::from_min_size(
            Pos2::new(inner.right() - 210.0, y),
            Vec2::new(210.0, button_h),
        );
        let browse = Rect::from_min_size(
            Pos2::new(cont.left() - 12.0 - 140.0, y),
            Vec2::new(140.0, button_h),
        );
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
            self.step = Step::Ready;
            self.status = "Choose offline or online install.".into();
            self.push_log(format!("install target: {}", self.path.trim()));
        }
        if ready && ui.input(|i| i.key_pressed(egui::Key::Enter)) {
            self.step = Step::Ready;
            self.status = "Choose offline or online install.".into();
            self.push_log(format!("install target: {}", self.path.trim()));
        }
    }

    fn dashboard(&mut self, ui: &mut egui::Ui, area: Rect) {
        let gap = 18.0;
        let left_w = (area.width() * 0.36).clamp(330.0, 430.0);
        let left = Rect::from_min_size(area.min, Vec2::new(left_w, area.height()));
        let right = Rect::from_min_max(
            Pos2::new(left.right() + gap, area.top()),
            Pos2::new(area.right(), area.bottom()),
        );
        self.target_card(ui, left);

        // Two content-sized cards, and whatever is left goes to the "after install" card.
        let mut offline_h = 176.0;
        let mut online_h = 216.0;
        let mut next_h = right.height() - gap * 2.0 - offline_h - online_h;
        if next_h < 110.0 {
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
        let inner = rect.shrink2(Vec2::new(22.0, 20.0));
        let mut y = inner.top();
        {
            let p = ui.painter();
            card(&p, rect, CYAN);
            p.text(
                Pos2::new(inner.left(), y),
                Align2::LEFT_TOP,
                "INSTALL TARGET",
                display(12.0),
                CYAN,
            );
        }
        y += 24.0;

        let path_text = if self.path.trim().is_empty() {
            "—".to_string()
        } else {
            self.path.trim().to_string()
        };
        {
            let p = ui.painter();
            y += draw_wrapped(&p, Pos2::new(inner.left(), y), &path_text, mono(13.0), TEXT, inner.width(), 58.0);
        }
        y += 14.0;

        let loader = match &self.target.loader {
            Some(name) => (name.as_str(), GOOD),
            None => ("missing", AMBER),
        };
        let runtime = match (self.prereq, self.prereq_running) {
            (Some(true), _) => ("ready".to_string(), GOOD),
            (Some(false), _) => ("needs a manual install".to_string(), BAD),
            (None, true) => ("installing…".to_string(), AMBER),
            (None, false) => ("unknown".to_string(), DIM),
        };
        {
            let p = ui.painter();
            y = status_row(&p, Pos2::new(inner.left(), y), inner.width(), "ASI loader", loader.0, loader.1);
            y = status_row(&p, Pos2::new(inner.left(), y), inner.width(), "VC++ runtime", &runtime.0, runtime.1);
        }
        y += 10.0;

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
        y += 36.0 + 16.0;

        {
            let p = ui.painter();
            p.line_segment(
                [Pos2::new(inner.left(), y), Pos2::new(inner.right(), y)],
                Stroke::new(1.0, Color32::from_white_alpha(20)),
            );
        }
        y += 14.0;

        let log_top = y;
        if inner.bottom() - log_top > 56.0 {
            let p = ui.painter();
            p.text(Pos2::new(inner.left(), log_top), Align2::LEFT_TOP, "LOG", display(11.0), DIM);
            let lines_top = log_top + 20.0;
            let line_h = 15.0;
            let max_lines = (((inner.bottom() - lines_top) / line_h).floor() as usize).max(1);
            let clip = p.with_clip_rect(Rect::from_min_max(
                Pos2::new(inner.left(), lines_top),
                Pos2::new(inner.right(), inner.bottom()),
            ));
            let mut ly = lines_top;
            let shown: Vec<&String> = self.log.iter().rev().take(max_lines).collect();
            for line in shown.iter().rev() {
                let text: &str = line.as_str();
                let font = fit_font(&clip, text, mono_family(), 11.0, 8.5, clip.clip_rect().width());
                clip.text(Pos2::new(inner.left(), ly), Align2::LEFT_TOP, text, font, DIM);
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
        let mut y = inner.top();
        {
            let p = ui.painter();
            card(&p, rect, PINK);
            p.text(
                Pos2::new(inner.left(), y),
                Align2::LEFT_TOP,
                "OFFLINE INSTALL",
                display(15.5),
                Color32::WHITE,
            );
            // version chip, right aligned on the title line
            let chip_text = format!("payload v{}", PAYLOAD_VERSION.trim());
            let chip_font = mono(11.5);
            let chip_w = measure(&p, &chip_text, chip_font.clone(), f32::INFINITY) + 22.0;
            let chip = Rect::from_min_size(
                Pos2::new(inner.right() - chip_w, y - 3.0),
                Vec2::new(chip_w, 22.0),
            );
            p.rect_filled(chip, 8.0, Color32::from_white_alpha(18));
            p.rect_stroke(chip, 8.0, Stroke::new(1.0, CYAN.gamma_multiply(0.45)));
            p.text(chip.center(), Align2::CENTER_CENTER, chip_text, chip_font, CYAN);
        }
        y += 26.0;
        {
            let p = ui.painter();
            let room = (btn.top() - 14.0 - y).max(0.0);
            y += draw_wrapped(&p, Pos2::new(inner.left(), y), HINT, body(13.5), DIM, inner.width(), room);
        }
        {
            let p = ui.painter();
            let room = (btn.top() - 14.0 - y).max(0.0);
            if room > 26.0 {
                draw_wrapped(
                    &p,
                    Pos2::new(inner.left(), y + 6.0),
                    if PAYLOAD.is_empty() {
                        "This exe was built without a payload, use the online install."
                    } else {
                        "The .asi lands next to your launcher, a previous copy is kept as .bak."
                    },
                    mono(11.5),
                    if PAYLOAD.is_empty() { BAD } else { AMBER },
                    inner.width(),
                    room - 6.0,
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
        let mut y = inner.top();
        {
            let p = ui.painter();
            card(&p, rect, CYAN);
            p.text(
                Pos2::new(inner.left(), y),
                Align2::LEFT_TOP,
                "ONLINE INSTALL",
                display(15.5),
                Color32::WHITE,
            );
            let state = match &self.release {
                Some(rel) => format!(
                    "{} · {:.1} MB",
                    rel.tag,
                    rel.size as f64 / 1_048_576.0
                ),
                None => format!("not checked ({})", self.release_state),
            };
            let chip_font = mono(11.5);
            let chip_w = measure(&p, &state, chip_font.clone(), f32::INFINITY) + 22.0;
            let chip = Rect::from_min_size(
                Pos2::new(inner.right() - chip_w, y - 3.0),
                Vec2::new(chip_w, 22.0),
            );
            p.rect_filled(chip, 8.0, Color32::from_white_alpha(18));
            p.rect_stroke(chip, 8.0, Stroke::new(1.0, AMBER.gamma_multiply(0.45)));
            p.text(chip.center(), Align2::CENTER_CENTER, state, chip_font, AMBER);
        }
        y += 26.0;
        {
            let p = ui.painter();
            let room = (btn_y - 24.0 - y).max(0.0);
            draw_wrapped(&p, Pos2::new(inner.left(), y), HINT, body(13.5), DIM, inner.width(), room);
        }

        // progress bar sits right above the buttons
        if self.progress > 0.0 {
            let p = ui.painter();
            let bar = Rect::from_min_size(
                Pos2::new(inner.left(), btn_y - 18.0),
                Vec2::new(inner.width(), 5.0),
            );
            p.rect_filled(bar, 3.0, Color32::from_white_alpha(28));
            let filled = Rect::from_min_size(
                bar.min,
                Vec2::new(bar.width() * self.progress.clamp(0.0, 1.0), bar.height()),
            );
            p.rect_filled(filled, 3.0, CYAN);
        }

        let check_w = 165.0;
        let check = Rect::from_min_size(Pos2::new(inner.left(), btn_y), Vec2::new(check_w, button_h));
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
        let mut y = inner.top();
        {
            let p = ui.painter();
            card(&p, rect, GOOD);
            p.text(
                Pos2::new(inner.left(), y),
                Align2::LEFT_TOP,
                "AFTER INSTALL",
                display(13.0),
                Color32::WHITE,
            );
        }
        y += 26.0;
        let steps = [
            "1  start the game through Vodka",
            "2  press F7 in game to open the menu",
            "3  settings: %LOCALAPPDATA%\\Leonida Trainer\\",
        ];
        for step in steps {
            let p = ui.painter();
            let room = (inner.bottom() - 44.0 - y).max(0.0);
            if room < 14.0 {
                break;
            }
            y += draw_wrapped(&p, Pos2::new(inner.left(), y), step, mono(12.0), DIM, inner.width(), room) + 6.0;
        }
        let open = Rect::from_min_size(
            Pos2::new(inner.left(), inner.bottom() - 34.0),
            Vec2::new(160.0, 34.0),
        );
        if button(ui, open, "OPEN FOLDER", CYAN, !self.path.trim().is_empty(), false) {
            let _ = std::process::Command::new("explorer")
                .arg(self.path.trim())
                .spawn();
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
                    .rect_filled(rect, 0.0, Color32::from_rgba_unmultiplied(8, 4, 16, 132));
                self.header(ui, rect);
                let area = Rect::from_min_max(
                    Pos2::new(rect.left() + PAD, HEADER_H + 20.0),
                    Pos2::new(rect.right() - PAD, rect.bottom() - FOOTER_H),
                );
                match self.step {
                    Step::Pick => self.pick_screen(ui, area),
                    Step::Ready => self.dashboard(ui, area),
                }
                self.footer(ui, rect);
            });
    }
}

// ---------------------------------------------------------------- drawing helpers

const HEADER_H: f32 = 92.0;
const FOOTER_H: f32 = 46.0;
const PAD: f32 = 26.0;

fn uv_full() -> Rect {
    Rect::from_min_max(Pos2::ZERO, Pos2::new(1.0, 1.0))
}

fn display_family() -> FontFamily {
    FontFamily::Name("display".into())
}

fn mono_family() -> FontFamily {
    FontFamily::Name("mono".into())
}

fn measure(p: &egui::Painter, text: &str, font: FontId, width: f32) -> f32 {
    p.layout(text.to_owned(), font, Color32::WHITE, width.max(24.0))
        .size()
        .y
}

/// Largest size (down to `min`) that still fits `text` on one line inside `max_w`.
fn fit_font(
    p: &egui::Painter,
    text: &str,
    family: FontFamily,
    size: f32,
    min: f32,
    max_w: f32,
) -> FontId {
    let mut current = size;
    loop {
        let font = FontId::new(current, family.clone());
        let width = p
            .layout(text.to_owned(), font.clone(), Color32::WHITE, f32::INFINITY)
            .size()
            .x;
        if width <= max_w || current <= min {
            return font;
        }
        current = (current - 0.5).max(min);
    }
}

/// Wrapped paragraph, trimmed with an ellipsis when it would grow past `max_h`. Returns its height.
fn draw_wrapped(
    p: &egui::Painter,
    pos: Pos2,
    text: &str,
    font: FontId,
    color: Color32,
    width: f32,
    max_h: f32,
) -> f32 {
    let mut current = text.to_owned();
    loop {
        let galley = p.layout(current.clone(), font.clone(), color, width.max(24.0));
        let height = galley.size().y;
        if height <= max_h || current.chars().count() < 12 {
            p.galley(pos, galley, color);
            return height;
        }
        match current.rfind(' ') {
            Some(idx) => current.truncate(idx),
            None => current.truncate(current.len().saturating_sub(4)),
        }
        current.push('…');
    }
}

fn card(p: &egui::Painter, rect: Rect, accent: Color32) {
    let radius = 18.0;
    p.rect_filled(
        rect.translate(Vec2::new(0.0, 8.0)).expand(1.0),
        radius,
        Color32::from_black_alpha(70),
    );
    p.rect_filled(rect, radius, Color32::from_rgba_unmultiplied(20, 14, 34, 208));
    p.rect_filled(
        Rect::from_min_size(rect.min, Vec2::new(rect.width(), 44.0)),
        radius,
        Color32::from_white_alpha(12),
    );
    p.rect_stroke(rect, radius, Stroke::new(1.0, Color32::from_white_alpha(42)));
    p.rect_stroke(
        rect.expand(1.0),
        radius + 1.0,
        Stroke::new(1.0, accent.gamma_multiply(0.26)),
    );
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
    let radius = 12.0;
    if hovered {
        p.rect_stroke(
            rect.expand(2.0),
            radius + 2.0,
            Stroke::new(4.0, accent.gamma_multiply(0.18)),
        );
    }
    let fill = if !enabled {
        Color32::from_white_alpha(10)
    } else if primary {
        accent.gamma_multiply(if hovered { 0.62 } else { 0.4 })
    } else if hovered {
        Color32::from_white_alpha(42)
    } else {
        Color32::from_white_alpha(24)
    };
    p.rect_filled(rect, radius, fill);
    p.rect_filled(
        Rect::from_min_size(rect.min, Vec2::new(rect.width(), rect.height() * 0.5)).shrink2(Vec2::new(1.0, 1.0)),
        radius,
        Color32::from_white_alpha(if enabled { 10 } else { 3 }),
    );
    let border = if !enabled {
        Color32::from_white_alpha(24)
    } else if primary {
        accent.gamma_multiply(0.95)
    } else if hovered {
        accent.gamma_multiply(0.8)
    } else {
        accent.gamma_multiply(0.45)
    };
    p.rect_stroke(rect, radius, Stroke::new(1.0, border));
    let label_font = fit_font(&p, label, display_family(), 12.5, 9.0, rect.width() - 26.0);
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
        p.rect_filled(rect, 12.0, Color32::from_rgba_unmultiplied(8, 5, 14, 225));
        p.rect_stroke(rect, 12.0, Stroke::new(1.0, CYAN.gamma_multiply(0.45)));
    }
    ui.scope(|ui| {
        ui.visuals_mut().extreme_bg_color = Color32::TRANSPARENT;
        ui.visuals_mut().selection.bg_fill = PINK.gamma_multiply(0.6);
        ui.put(
            rect.shrink2(Vec2::new(14.0, 12.0)),
            egui::TextEdit::singleline(text)
                .frame(false)
                .vertical_align(egui::Align::Center)
                .margin(Vec2::ZERO)
                .hint_text("C:\\Vodka\\launchers\\…")
                .font(mono(15.0)),
        );
    });
}

fn status_row(
    p: &egui::Painter,
    pos: Pos2,
    width: f32,
    label: &str,
    value: &str,
    value_color: Color32,
) -> f32 {
    let label_font = mono(12.5);
    p.circle_filled(Pos2::new(pos.x + 3.0, pos.y + 8.0), 3.5, value_color);
    p.text(Pos2::new(pos.x + 13.0, pos.y), Align2::LEFT_TOP, label, label_font.clone(), DIM);
    let label_w = measure(p, label, label_font, f32::INFINITY);
    let value_font = fit_font(p, value, mono_family(), 12.5, 9.0, (width - label_w - 40.0).max(40.0));
    p.text(
        Pos2::new(pos.x + width, pos.y),
        Align2::RIGHT_TOP,
        value,
        value_font,
        value_color,
    );
    pos.y + 22.0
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
        .with_inner_size([1120.0, 780.0])
        .with_min_inner_size([1000.0, 720.0])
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
