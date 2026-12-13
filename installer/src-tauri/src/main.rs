#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

use std::path::PathBuf;

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let uninstall = args.iter().any(|a| a.eq_ignore_ascii_case("--uninstall"));
    let quiet = args.iter().any(|a| a.eq_ignore_ascii_case("--quiet"));

    if uninstall && quiet {
        let dir = exeki_installer_lib::windows_ops::existing_install_dir()
            .unwrap_or_else(exeki_installer_lib::windows_ops::default_install_dir);
        if let Err(err) = exeki_installer_lib::windows_ops::perform_uninstall(&dir, false, |_, _, _| {}) {
            eprintln!("{err}");
            std::process::exit(1);
        }
        return;
    }

    // Keep WebView2 user-data inside %TEMP% so the installer never creates or
    // locks files inside the target install folder during install/uninstall.
    let temp_dir: PathBuf = std::env::temp_dir().join("ExekiExternalSetupWebView2");
    let _ = std::fs::create_dir_all(&temp_dir);
    std::env::set_var("WEBVIEW2_USER_DATA_FOLDER", temp_dir);

    exeki_installer_lib::run(uninstall);
}
