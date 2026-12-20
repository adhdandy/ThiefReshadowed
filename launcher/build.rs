fn main() {
    // The page is embedded at compile time: rebuild when it changes.
    println!("cargo:rerun-if-changed=ui");
    // Cloud saves' Google client, encrypted by google_client.py; empty without one.
    println!("cargo:rerun-if-changed=google_client.enc");
    // Only the Windows launcher builds the Android app.
    let windows = std::env::var("CARGO_CFG_TARGET_OS").map(|os| os == "windows").unwrap_or(false);
    let client = if windows { std::fs::read_to_string("google_client.enc").unwrap_or_default() } else { String::new() };
    println!("cargo:rustc-env=T3R_GOOGLE_CLIENT={}", client.trim());
    tauri_build::build()
}
