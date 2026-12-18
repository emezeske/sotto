use std::{env, fs, path::PathBuf, process::Command};

fn main() -> anyhow::Result<()> {
    const HEADER: &str = "third_party/sherpa-onnx/include/sherpa-onnx/c-api/c-api.h";
    println!("cargo:rerun-if-changed={HEADER}");
    println!("cargo:rerun-if-changed=scripts/fetch.py");
    let out = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    bindgen::Builder::default()
        .header(HEADER)
        .allowlist_function("SherpaOnnxGetVersionStr")
        .allowlist_function("SherpaOnnxCreateOffline(Recognizer|Stream|StreamWithHotwords)")
        .allowlist_function("SherpaOnnxDestroyOffline(Recognizer|RecognizerResult|Stream)")
        .allowlist_function(
            "SherpaOnnx(AcceptWaveformOffline|DecodeOfflineStream|GetOfflineStreamResult)",
        )
        .allowlist_function("SherpaOnnx(Create|Destroy)VoiceActivityDetector")
        .allowlist_function("SherpaOnnxVoiceActivityDetector.*")
        .allowlist_function("SherpaOnnxDestroySpeechSegment")
        .derive_default(true)
        .generate_comments(false)
        .generate()?
        .write_to_file(out.join("sherpa.rs"))?;
    if env::var("CARGO_CFG_TARGET_OS")? == "windows" {
        let status = Command::new("uv")
            .args(["run", "scripts/fetch.py", "--runtime"])
            .status()?;
        anyhow::ensure!(status.success(), "Could not prepare speech libraries");
        let runtime = env::current_dir()?.join("build/runtime");
        println!("cargo:rustc-link-search=native={}", runtime.display());
        // Test binaries can be in per-unit directories. Delay-load sherpa
        // so tests can load the pinned runtime before System32's copy.
        println!("cargo:rustc-link-lib=delayimp");
        println!("cargo:rustc-link-arg=/DELAYLOAD:sherpa-onnx-c-api.dll");
        println!("cargo:rustc-env=SOTTO_RUNTIME={}", runtime.display());
        let profile = out
            .ancestors()
            .find(|dir| dir.ends_with("build"))
            .unwrap()
            .parent()
            .unwrap();
        for name in [
            "sherpa-onnx-c-api.dll",
            "onnxruntime.dll",
            "onnxruntime_providers_shared.dll",
        ] {
            let source = runtime.join(name);
            println!("cargo:rerun-if-changed={}", source.display());
            let target = profile.join(name);
            if fs::read(&target).ok() != Some(fs::read(&source)?) {
                fs::copy(source, target)?;
            }
        }
    }
    println!("cargo:rustc-link-lib=dylib=sherpa-onnx-c-api");
    Ok(())
}
