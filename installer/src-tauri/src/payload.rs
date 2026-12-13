use std::{
    fs::{self, File},
    io::{self, BufReader, Read},
    path::{Path, PathBuf},
};
use zip::ZipArchive;

pub struct PayloadInfo {
    pub has_payload: bool,
    pub total_uncompressed_bytes: u64,
}

/// Inspects the running executable to see if an SFX ZIP payload is appended.
pub fn inspect_self_payload() -> PayloadInfo {
    let Ok(exe_path) = std::env::current_exe() else {
        return PayloadInfo {
            has_payload: false,
            total_uncompressed_bytes: 0,
        };
    };
    let Ok(file) = File::open(exe_path) else {
        return PayloadInfo {
            has_payload: false,
            total_uncompressed_bytes: 0,
        };
    };
    let Ok(mut archive) = ZipArchive::new(BufReader::new(file)) else {
        return PayloadInfo {
            has_payload: false,
            total_uncompressed_bytes: 0,
        };
    };

    let mut total = 0u64;
    for i in 0..archive.len() {
        if let Ok(entry) = archive.by_index(i) {
            total = total.saturating_add(entry.size());
        }
    }

    PayloadInfo {
        has_payload: archive.len() > 0 && archive.offset() > 0,
        total_uncompressed_bytes: total,
    }
}

/// Extracts the appended SFX ZIP payload into `dest_dir`, returning the byte
/// offset where the ZIP begins (i.e., the length of the clean PE stub).
pub fn extract_payload<F>(dest_dir: &Path, mut on_progress: F) -> Result<u64, String>
where
    F: FnMut(u8, &str),
{
    let exe_path = std::env::current_exe()
        .map_err(|e| format!("Could not locate the installer file: {e}"))?;
    let file = File::open(&exe_path)
        .map_err(|e| format!("Could not open the installer package: {e}"))?;
    let mut archive = ZipArchive::new(BufReader::new(file)).map_err(|_| {
        "This installer file appears to be missing its app files. Please download a fresh copy.".to_string()
    })?;

    let sfx_offset = archive.offset();
    if sfx_offset == 0 || archive.is_empty() {
        return Err(
            "This installer file appears to be incomplete. Please download a fresh copy.".to_string(),
        );
    }

    let total_entries = archive.len();
    for i in 0..total_entries {
        let mut entry = archive
            .by_index(i)
            .map_err(|e| format!("Could not read an app file from the package: {e}"))?;
        let Some(rel_path) = entry.enclosed_name().map(|p| p.to_path_buf()) else {
            return Err("Installer package contained an invalid file path.".to_string());
        };
        let out_path = dest_dir.join(&rel_path);

        if entry.is_dir() {
            fs::create_dir_all(&out_path)
                .map_err(|e| format!("Could not create folder {}: {e}", out_path.display()))?;
        } else {
            if let Some(parent) = out_path.parent() {
                fs::create_dir_all(parent)
                    .map_err(|e| format!("Could not create folder {}: {e}", parent.display()))?;
            }
            let mut out_file = File::create(&out_path)
                .map_err(|e| format!("Could not write {}: {e}", out_path.display()))?;
            io::copy(&mut entry, &mut out_file)
                .map_err(|e| format!("Could not copy {}: {e}", out_path.display()))?;
        }

        let frac = ((i + 1) as f64) / (total_entries as f64);
        let pct = (15.0 + frac * 65.0).round().clamp(15.0, 80.0) as u8;
        on_progress(pct, "Copying Exeki External to your PC...");
    }

    Ok(sfx_offset)
}

/// Writes the clean PE stub (bytes `0..pe_len`, excluding the appended payload)
/// so the installed uninstaller is compact and self-contained.
pub fn write_uninstaller_stub(dest_dir: &Path, pe_len: u64, file_name: &str) -> Result<PathBuf, String> {
    if pe_len == 0 {
        return Err("Could not prepare the uninstaller file.".to_string());
    }
    let exe_path = std::env::current_exe()
        .map_err(|e| format!("Could not locate the installer file: {e}"))?;
    let src = File::open(&exe_path)
        .map_err(|e| format!("Could not read the installer executable: {e}"))?;
    let out_path = dest_dir.join(file_name);
    let mut dst = File::create(&out_path)
        .map_err(|e| format!("Could not create uninstaller {}: {e}", out_path.display()))?;

    let mut limited = src.take(pe_len);
    let copied = io::copy(&mut limited, &mut dst)
        .map_err(|e| format!("Could not write uninstaller: {e}"))?;
    if copied != pe_len {
        return Err("Uninstaller file copy was incomplete.".to_string());
    }
    Ok(out_path)
}
