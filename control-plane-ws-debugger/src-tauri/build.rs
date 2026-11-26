use std::{env, fs, path::PathBuf};

#[derive(serde::Deserialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
struct BuildCounter {
    logical_version: String,
    build: u16,
}

fn main() {
    let counter_path =
        PathBuf::from(env::var_os("CARGO_MANIFEST_DIR").unwrap()).join("../../build-version.json");
    println!("cargo:rerun-if-changed={}", counter_path.display());
    let counter: BuildCounter = serde_json::from_str(
        &fs::read_to_string(&counter_path).expect("read NearCast build-version.json"),
    )
    .expect("valid NearCast build-version.json");

    let parts: Vec<_> = counter.logical_version.split('.').collect();
    assert!(
        parts.len() == 3
            && parts.iter().all(|part| {
                part.parse::<u16>()
                    .is_ok_and(|number| number.to_string() == *part)
            }),
        "NearCast logicalVersion must contain three canonical 16-bit fields"
    );
    // Tauri maps numeric SemVer build metadata to the fourth Windows version field.
    let version = format!("{}+{}", counter.logical_version, counter.build);
    let mut config = env::var("TAURI_CONFIG")
        .map(|value| serde_json::from_str::<serde_json::Value>(&value).expect("valid TAURI_CONFIG"))
        .unwrap_or_else(|_| serde_json::json!({}));
    let config_fields = config
        .as_object_mut()
        .expect("TAURI_CONFIG must be an object");
    if let Some(supplied) = config_fields.get("version") {
        assert_eq!(
            supplied.as_str(),
            Some(version.as_str()),
            "Tauri version must match the NearCast build counter"
        );
    }
    config_fields.insert("version".into(), version.into());
    let config = config.to_string();
    // Use the same value for Windows resources and the embedded Tauri context.
    env::set_var("TAURI_CONFIG", &config);
    println!("cargo:rustc-env=TAURI_CONFIG={config}");
    tauri_build::build();
}
