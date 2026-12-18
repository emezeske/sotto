#![windows_subsystem = "windows"]

fn main() {
    if let Err(error) = sotto::desktop::run() {
        sotto::log!("Startup failed: {error:#}");
        std::process::exit(1);
    }
}
