// Embeds the offline payload (the .asi this setup ships) and its version, then stamps the exe
// with the app icon. The payload is written by the packaging step; a bare `cargo build` without
// it still works and the offline card simply reports that it is missing.
use std::env;
use std::fs;
use std::path::PathBuf;

fn main() {
    let manifest = PathBuf::from(env::var("CARGO_MANIFEST_DIR").expect("CARGO_MANIFEST_DIR"));
    let out = PathBuf::from(env::var("OUT_DIR").expect("OUT_DIR"));
    let assets = manifest.join("assets");

    let payload = assets.join("LeonidaTrainer.asi");
    let version_file = assets.join("payload_version.txt");

    println!("cargo:rerun-if-changed={}", payload.display());
    println!("cargo:rerun-if-changed={}", version_file.display());

    if payload.is_file() {
        fs::copy(&payload, out.join("payload_leonida.asi")).expect("copy payload");
    } else {
        fs::write(out.join("payload_leonida.asi"), b"").expect("write empty payload");
    }

    let version = fs::read_to_string(&version_file)
        .map(|s| s.trim().to_string())
        .unwrap_or_else(|_| "dev".to_string());
    fs::write(out.join("payload_version.txt"), version).expect("write payload version");

    #[cfg(windows)]
    {
        let mut res = winresource::WindowsResource::new();
        let icon = manifest.join("..").join("assets").join("app.ico");
        if icon.is_file() {
            res.set_icon(icon.to_str().unwrap_or("app.ico"));
        }
        res.set("ProductName", "Leonida Trainer");
        res.set("FileDescription", "Leonida Trainer Setup");
        res.set("CompanyName", "Manixpcshot");
        res.set("LegalCopyright", "GPL-3.0-or-later");
        res.set("OriginalFilename", "LeonidaTrainer-Setup.exe");
        if let Err(e) = res.compile() {
            println!("cargo:warning=icon resource skipped: {e}");
        }
    }
}
