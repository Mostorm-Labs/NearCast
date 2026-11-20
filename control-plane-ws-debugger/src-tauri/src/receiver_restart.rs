use serde::{de::DeserializeOwned, Deserialize, Serialize};

#[derive(Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct RestartPlan {
    process_id: u32,
    start_ticks: String,
    executable: String,
    port: u16,
    binding: String,
    #[serde(default)]
    local_only: bool,
    receipt_hash: String,
    command_line: String,
}

#[derive(Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct RestartResult {
    process_id: u32,
    command_line: String,
    address: String,
    port: u16,
}

fn validate_endpoint(address: &str, port: u16) -> Result<(), String> {
    if port == 0 || !matches!(address, "127.0.0.1" | "::1" | "localhost") {
        return Err("Connect to a local receiver to restart it.".into());
    }
    Ok(())
}

#[cfg(windows)]
fn run<T: DeserializeOwned>(request: serde_json::Value) -> Result<T, String> {
    use base64::{engine::general_purpose::STANDARD, Engine};
    use std::{os::windows::process::CommandExt, path::PathBuf, process::Command};

    let windows =
        std::env::var_os("SystemRoot").ok_or("Windows system directory is unavailable.")?;
    let powershell = PathBuf::from(windows).join("System32/WindowsPowerShell/v1.0/powershell.exe");
    let script = include_str!("../../../scripts/Restart-NearCastFromConsole.ps1");
    let bytes: Vec<u8> = script.encode_utf16().flat_map(u16::to_le_bytes).collect();
    let result = Command::new(powershell)
        .args(["-NoProfile", "-NonInteractive", "-EncodedCommand"])
        .arg(STANDARD.encode(bytes))
        // Windows PowerShell must discover its own modules and compiler libraries.
        .env_remove("PSModulePath")
        .env_remove("LIB")
        .env("NEARCAST_CONSOLE_RESTART_INPUT", request.to_string())
        .creation_flags(0x08000000) // CREATE_NO_WINDOW
        .output()
        .map_err(|error| format!("Could not start the receiver restart helper. {error}"))?;
    if !result.status.success() {
        let error = String::from_utf8_lossy(&result.stderr);
        return Err(if error.trim().is_empty() {
            "The receiver restart helper did not complete.".into()
        } else {
            error.trim().to_owned()
        });
    }
    serde_json::from_slice(&result.stdout)
        .map_err(|error| format!("Invalid receiver restart response. {error}"))
}

#[cfg(not(windows))]
fn run<T: DeserializeOwned>(_request: serde_json::Value) -> Result<T, String> {
    Err("Restart is available in the Windows desktop console.".into())
}

#[tauri::command]
pub async fn receiver_restart_plan(
    address: String,
    port: u16,
    local_only: Option<bool>,
) -> Result<RestartPlan, String> {
    validate_endpoint(&address, port)?;
    tauri::async_runtime::spawn_blocking(move || {
        run(serde_json::json!({"action":"plan","address":address,"port":port,"localOnly":local_only.unwrap_or(false)}))
    })
    .await
    .map_err(|error| error.to_string())?
}

#[tauri::command]
pub async fn restart_receiver(
    address: String,
    port: u16,
    expected: RestartPlan,
) -> Result<RestartResult, String> {
    validate_endpoint(&address, port)?;
    tauri::async_runtime::spawn_blocking(move || {
        let _operation = crate::local_tools::lock_operation()?;
        let result: RestartResult =
            run(serde_json::json!({"action":"restart","address":address,"port":port,"expected":expected}))?;
        validate_endpoint(&result.address, result.port)?;
        Ok(result)
    })
    .await
    .map_err(|error| error.to_string())?
}

#[cfg(test)]
mod tests {
    use super::validate_endpoint;

    #[test]
    fn restart_only_targets_loopback_listener() {
        for address in ["127.0.0.1", "::1", "localhost"] {
            assert!(validate_endpoint(address, 7020).is_ok());
        }
        for address in ["192.168.0.11", "127.0.0.1.example.com", "other-host", ""] {
            assert!(validate_endpoint(address, 7020).is_err());
        }
        assert!(validate_endpoint("127.0.0.1", 0).is_err());
    }
}
