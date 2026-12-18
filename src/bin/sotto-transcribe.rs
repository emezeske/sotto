fn main() -> std::process::ExitCode {
    match sotto::cli::run() {
        Ok(code) => code,
        Err(error) => {
            sotto::log!("{error:#}");
            std::process::ExitCode::FAILURE
        }
    }
}
