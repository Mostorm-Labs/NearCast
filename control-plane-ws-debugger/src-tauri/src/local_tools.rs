use serde_json::Value;
use std::sync::{Mutex, MutexGuard};
use tauri::ipc::Channel;

static OPERATION: Mutex<()> = Mutex::new(());

pub(crate) fn lock_operation() -> Result<MutexGuard<'static, ()>, String> {
    OPERATION
        .try_lock()
        .map_err(|_| "A local operation is already in progress.".to_owned())
}

#[cfg(windows)]
pub(crate) struct OperationDirectory {
    pub(crate) path: std::path::PathBuf,
    resolved_root: std::path::PathBuf,
}

#[cfg(windows)]
impl OperationDirectory {
    pub(crate) fn create() -> Result<Self, String> {
        let mut seed = [0_u8; 16];
        getrandom::fill(&mut seed).map_err(|error| error.to_string())?;
        let root = std::env::temp_dir();
        let resolved_root = root.canonicalize().map_err(|error| error.to_string())?;
        let path = root.join(format!(
            "nearhub-cast-debugger-{:032x}",
            u128::from_ne_bytes(seed)
        ));
        std::fs::create_dir(&path).map_err(|error| error.to_string())?;
        Ok(Self {
            path,
            resolved_root,
        })
    }
}

#[cfg(windows)]
impl Drop for OperationDirectory {
    fn drop(&mut self) {
        if let Ok(resolved) = self.path.canonicalize() {
            if resolved.parent() == Some(self.resolved_root.as_path()) {
                let _ = std::fs::remove_dir_all(&self.path);
            }
        }
    }
}

#[cfg(windows)]
fn execute(request: Value, progress: Channel<Value>) -> Result<Value, String> {
    use std::{
        fs,
        io::{BufRead, BufReader},
        os::windows::process::CommandExt,
        path::PathBuf,
        process::{Command, Stdio},
        thread,
    };

    const ASSETS: &[(&str, &[u8])] = &[
        (
            "Invoke-NearHubCastDebuggerTool.ps1",
            include_bytes!("../../../scripts/Invoke-NearHubCastDebuggerTool.ps1"),
        ),
        (
            "Read-NearCastLaunchConfiguration.ps1",
            include_bytes!("../../../scripts/Read-NearCastLaunchConfiguration.ps1"),
        ),
        (
            "Download-NearCastScriptTools.ps1",
            include_bytes!("../../../scripts/Download-NearCastScriptTools.ps1"),
        ),
        (
            "Install-LatestNearCast.ps1",
            include_bytes!("../../../scripts/Install-LatestNearCast.ps1"),
        ),
        (
            "NearCast-InstallPrerequisites.psm1",
            include_bytes!("../../../scripts/NearCast-InstallPrerequisites.psm1"),
        ),
        (
            "Stop-NearCast.ps1",
            include_bytes!("../../../scripts/Stop-NearCast.ps1"),
        ),
        (
            "Check-NearCastGStreamer.ps1",
            include_bytes!("../../../scripts/Check-NearCastGStreamer.ps1"),
        ),
        (
            "Invoke-NearCastGStreamerMaintenance.ps1",
            include_bytes!("../../../scripts/Invoke-NearCastGStreamerMaintenance.ps1"),
        ),
        (
            "Upload-NearCastLogs.ps1",
            include_bytes!("../../../scripts/Upload-NearCastLogs.ps1"),
        ),
        (
            "NearCast-LaunchOptions.cs",
            include_bytes!("../../../scripts/NearCast-LaunchOptions.cs"),
        ),
        (
            "NearCast-VersionedLaunch.cs",
            include_bytes!("../../../scripts/NearCast-VersionedLaunch.cs"),
        ),
    ];

    let _operation = lock_operation()?;
    let json = request.to_string();
    if json.len() > 24_000 {
        return Err("The local tool request is too large.".into());
    }
    let directory = OperationDirectory::create()?;
    for (name, bytes) in ASSETS {
        fs::write(directory.path.join(name), bytes).map_err(|error| error.to_string())?;
    }
    let request_path = directory.path.join("request.json");
    fs::write(&request_path, json).map_err(|error| error.to_string())?;
    let windows =
        std::env::var_os("SystemRoot").ok_or("Windows system directory is unavailable.")?;
    let powershell = PathBuf::from(windows).join("System32/WindowsPowerShell/v1.0/powershell.exe");
    let mut child = Command::new(powershell)
        .args([
            "-NoProfile",
            "-NonInteractive",
            "-Sta",
            "-ExecutionPolicy",
            "Bypass",
            "-File",
        ])
        .arg(directory.path.join("Invoke-NearHubCastDebuggerTool.ps1"))
        .arg("-RequestPath")
        .arg(request_path)
        .env_remove("PSModulePath")
        .env_remove("LIB")
        .creation_flags(0x08000000) // CREATE_NO_WINDOW
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|error| format!("Could not start the local tool. {error}"))?;
    let stderr = child.stderr.take().expect("piped stderr");
    let reader = thread::spawn(move || {
        let mut errors = String::new();
        for line in BufReader::new(stderr).split(b'\n').map_while(Result::ok) {
            let line = String::from_utf8_lossy(&line);
            if let Some(json) = line.strip_prefix("__NEARCAST_PROGRESS__") {
                if let Ok(event) = serde_json::from_str(json) {
                    let _ = progress.send(event);
                }
            } else if errors.len() < 32_000 {
                errors.push_str(&line);
                errors.push('\n');
            }
        }
        errors
    });
    let output = child.wait_with_output().map_err(|error| error.to_string());
    let errors = reader.join().unwrap_or_default();
    let output = output?;
    if !output.status.success() {
        return Err(format!("The local tool failed. {}", errors.trim()));
    }
    serde_json::from_slice(&output.stdout)
        .map_err(|error| format!("Invalid local tool result. {error}"))
}

#[cfg(not(windows))]
fn execute(_request: Value, _progress: Channel<Value>) -> Result<Value, String> {
    Err("Local tools are available in the Windows desktop app.".into())
}

#[tauri::command]
pub async fn run_debugger_tool(request: Value, progress: Channel<Value>) -> Result<Value, String> {
    tauri::async_runtime::spawn_blocking(move || execute(request, progress))
        .await
        .map_err(|error| error.to_string())?
}
