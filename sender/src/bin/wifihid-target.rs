#![cfg_attr(windows, windows_subsystem = "windows")]
//! wifihid-target: tray-first desktop target executable.
//!
//! Double-click it (no console window) and it sits in the system tray:
//!   * orange dot = listening / waiting for pairing, green dot = connected
//!   * double-click the tray icon or right-click →「显示配对二维码」opens the
//!     pairing QR window (`wifihid://<lan-ip>:<port>/?psk=…&bus=virtual&enc=1`)
//!   * right-click →「复制配对 URI」/「退出」
//!
//! Both desktop platforms behave the same when the executable is launched
//! without arguments:
//!
//!   * stdout/stderr are appended to `<state-dir>/wifihid-target.log`
//!     (Windows: `SetStdHandle`, Linux: `dup2` on fds 1/2), so nothing is lost
//!     when the process is started by Explorer or a `.desktop` launcher;
//!   * the pairing PSK is persisted at `<state-dir>/pc_target.psk` on first run
//!     (auto-generated) and reused on later launches, so already-paired
//!     phones/ESP32-C3 controllers reconnect without re-pairing;
//!   * a second launch does not start another server: it asks the running
//!     instance to show its pairing QR and exits with code 0 (Windows: named
//!     mutex `Local\WiFiHID-Target-Tray-v1` + `WM_APP_OPEN_QR`; Linux: abstract
//!     UNIX socket `wifihid-target-tray-v1-<uid>` + `open-qr` request);
//!   * fatal startup errors are reported in a dialog (Windows `MessageBoxW`,
//!     Linux `zenity`/`kdialog`/`xmessage` when a display is present) and in
//!     the log.
//!
//! State dir defaults: `%LOCALAPPDATA%\WiFiHID` (Windows),
//! `$XDG_STATE_HOME/wifihid` or `~/.local/state/wifihid` (Linux).
//!
//! Optional arguments (normally not needed when double-clicking):
//!   --port <u16>        TCP port (default 37650)
//!   --name <name>       discovery/session name (default COMPUTERNAME/HOSTNAME)
//!   --psk-hex <64hex>   explicit PSK (not persisted)
//!   --psk-file <path>   read PSK from file (64 hex or 32 raw bytes)
//!   --state-dir <dir>   state directory (PSK + log by default)
//!   --log-file <path>   log file path (default <state-dir>/wifihid-target.log)
//!   --console           Linux only: log to the terminal instead of the file
//!   --no-smooth         disable pointer motion smoothing
//!   --no-inject         validate/count reports without injecting (tests/CI)
//!   --dump-icons <dir>  write hicolor theme icons (packaging helper) and exit
//!
//! The CLI (ping/type/mouse/hold/capture/serve) remains in `wifihid-sender`.

use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::{SystemTime, UNIX_EPOCH};

use anyhow::{anyhow, bail, Context, Result};
use wifihid_sender::receiver;
use wifihid_sender::target;
use wifihid_sender::uri;

static LOG_READY: AtomicBool = AtomicBool::new(false);

#[cfg(windows)]
use std::os::windows::io::AsRawHandle;
#[cfg(windows)]
use windows_sys::Win32::Foundation::{
    CloseHandle, GetLastError, BOOL, ERROR_ALREADY_EXISTS, HANDLE, HWND, LPARAM,
};
#[cfg(windows)]
use windows_sys::Win32::System::Console::{SetStdHandle, STD_ERROR_HANDLE, STD_OUTPUT_HANDLE};
#[cfg(windows)]
use windows_sys::Win32::System::Threading::CreateMutexW;
#[cfg(windows)]
use windows_sys::Win32::UI::WindowsAndMessaging::{
    EnumWindows, GetClassNameW, GetWindowTextW, MessageBoxW, PostMessageW, MB_ICONERROR, MB_OK,
};

#[cfg(target_os = "linux")]
use std::os::linux::net::SocketAddrExt;
#[cfg(target_os = "linux")]
use std::os::unix::net::{SocketAddr, UnixListener, UnixStream};
#[cfg(target_os = "linux")]
use std::process::{Command, Stdio};

/// What `main` hands to `run_app`: the platform's single-instance resources.
#[cfg(windows)]
type Activation = ();
#[cfg(target_os = "linux")]
type Activation = Option<UnixListener>;
#[cfg(not(any(windows, target_os = "linux")))]
type Activation = ();

fn print_usage() {
    use std::io::Write;
    let text = "\
wifihid-target — BreezeKeys desktop target (tray icon + pairing QR + virtual input)

Usage: wifihid-target [options]
  --port <u16>        TCP port (default 37650)
  --name <name>       discovery/session name (default COMPUTERNAME/HOSTNAME)
  --psk-hex <64hex>   explicit PSK (not persisted)
  --psk-file <path>   read PSK from file (64 hex or 32 raw bytes)
  --state-dir <dir>   state directory (PSK + log by default)
  --log-file <path>   log file (default <state-dir>/wifihid-target.log)
  --console           Linux only: log to the terminal instead of the file
  --no-smooth         disable pointer motion smoothing
  --no-inject         validate/count reports without injecting them
  --no-edge-switch    disable screen-edge host switching (Windows)
                      (no /dev/uinput; for packaging tests, CI and diagnosis)
  --dump-icons <dir>  write the hicolor theme icons (16..256 px, waiting and
                      connected) under <dir> and exit; used by install.sh and
                      the .deb builder so the tray/launcher art matches the app
  --instance <name>   single-instance namespace suffix (Linux): run an isolated
                      test/debug target next to the tray instance already running
  -h, --help          show this help

Without arguments it starts straight into the system tray. The pairing PSK is
generated at <state-dir>/pc_target.psk on first run and reused afterwards; a
second launch asks the running instance to show its pairing QR and exits 0.
";
    let _ = std::io::stdout().write_all(text.as_bytes());
    let _ = std::io::stdout().flush();
}

#[derive(Default, Debug)]
struct Options {
    port: Option<u16>,
    name: Option<String>,
    psk_hex: Option<String>,
    psk_file: Option<PathBuf>,
    no_smooth: bool,
    no_inject: bool,
    no_edge_switch: bool,
    dump_icons: Option<PathBuf>,
    /// Linux-only single-instance namespace; parsed on Windows too so the
    /// shared argument parser stays identical, but never read there.
    #[cfg_attr(not(target_os = "linux"), allow(dead_code))]
    instance: Option<String>,
    console: bool,
    state_dir: Option<PathBuf>,
    log_file: Option<PathBuf>,
}

fn parse_args() -> Result<Options> {
    let mut opts = Options::default();
    let mut it = std::env::args_os().skip(1);
    while let Some(arg) = it.next() {
        let arg = arg.to_string_lossy().to_string();
        let mut value = |flag: &str| -> Result<String> {
            it.next()
                .map(|v| v.to_string_lossy().to_string())
                .ok_or_else(|| anyhow!("{flag} requires a value"))
        };
        match arg.as_str() {
            "--port" => {
                let v = value("--port")?;
                opts.port = Some(v.parse().context("invalid --port (expected 1..65535)")?);
            }
            "--name" => opts.name = Some(value("--name")?),
            "--psk-hex" => opts.psk_hex = Some(value("--psk-hex")?),
            "--psk-file" => opts.psk_file = Some(PathBuf::from(value("--psk-file")?)),
            "--state-dir" => opts.state_dir = Some(PathBuf::from(value("--state-dir")?)),
            "--log-file" => opts.log_file = Some(PathBuf::from(value("--log-file")?)),
            "--no-smooth" => opts.no_smooth = true,
            "--no-inject" => opts.no_inject = true,
            "--no-edge-switch" => opts.no_edge_switch = true,
            "--dump-icons" => opts.dump_icons = Some(PathBuf::from(value("--dump-icons")?)),
            "--instance" => opts.instance = Some(value("--instance")?),
            "--console" => opts.console = true,
            other => bail!(
                "unknown argument: {other} (supported: --port, --name, --psk-hex, --psk-file, --state-dir, --log-file, --console, --no-smooth, --no-inject, --no-edge-switch, --dump-icons, --instance)"
            ),
        }
    }
    Ok(opts)
}

// ---------------------------------------------------------------------------
// Windows: GUI-subsystem plumbing (log redirection + single instance)
// ---------------------------------------------------------------------------

#[cfg(windows)]
fn wide(text: &str) -> Vec<u16> {
    text.encode_utf16().chain(std::iter::once(0)).collect()
}

/// Redirects Rust's stdout/stderr (used by the receiver/tray logging) to an
/// append-only log file. A GUI-subsystem process launched from Explorer has
/// no console handles, so `println!` would otherwise fail.
#[cfg(windows)]
fn redirect_stdio_to_log(path: &Path) -> Result<()> {
    if let Some(parent) = path.parent() {
        let _ = std::fs::create_dir_all(parent);
    }
    let mut file = std::fs::OpenOptions::new()
        .create(true)
        .write(true)
        .open(path)
        .with_context(|| format!("open log file {}", path.display()))?;
    use std::io::Seek;
    let _ = file.seek(std::io::SeekFrom::End(0));
    let handle = file.as_raw_handle() as HANDLE;
    unsafe {
        if SetStdHandle(STD_OUTPUT_HANDLE, handle) == 0
            || SetStdHandle(STD_ERROR_HANDLE, handle) == 0
        {
            bail!("SetStdHandle failed: {}", std::io::Error::last_os_error());
        }
    }
    // Keep the handle valid for the whole process lifetime.
    std::mem::forget(file);
    LOG_READY.store(true, Ordering::SeqCst);
    Ok(())
}

#[cfg(windows)]
enum SingleInstance {
    First(HANDLE),
    AlreadyRunning,
    Unavailable,
}

#[cfg(windows)]
unsafe extern "system" fn enum_open_tray_qr(hwnd: HWND, lparam: LPARAM) -> BOOL {
    let mut class = [0u16; 64];
    let n = GetClassNameW(hwnd, class.as_mut_ptr(), class.len() as i32);
    if n > 0 && String::from_utf16_lossy(&class[..n as usize]) == "WifiHidTargetWnd" {
        let mut title = [0u16; 256];
        let m = GetWindowTextW(hwnd, title.as_mut_ptr(), title.len() as i32);
        if m > 0 && String::from_utf16_lossy(&title[..m as usize]).starts_with("BreezeKeys Tray ") {
            PostMessageW(hwnd, target::win_tray::WM_APP_OPEN_QR, 0, 0);
            *(lparam as *mut bool) = true;
            return 0;
        }
    }
    1
}

/// Opens the pairing QR window of an already-running instance (if any).
#[cfg(windows)]
fn activate_existing_tray() -> bool {
    let mut found = false;
    unsafe {
        EnumWindows(Some(enum_open_tray_qr), &mut found as *mut bool as LPARAM);
    }
    found
}

/// Named mutex so a second double-click does not start another server; it
/// brings up the existing tray instance's QR window instead.
#[cfg(windows)]
fn acquire_single_instance() -> SingleInstance {
    let name = wide("Local\\WiFiHID-Target-Tray-v1");
    unsafe {
        let handle = CreateMutexW(std::ptr::null(), 0, name.as_ptr());
        if handle.is_null() {
            return SingleInstance::Unavailable;
        }
        if GetLastError() == ERROR_ALREADY_EXISTS {
            CloseHandle(handle);
            let _ = activate_existing_tray();
            return SingleInstance::AlreadyRunning;
        }
        SingleInstance::First(handle)
    }
}

// ---------------------------------------------------------------------------
// Linux: log redirection + single instance (abstract UNIX socket)
// ---------------------------------------------------------------------------

/// Linux counterpart of the Windows `SetStdHandle` redirection: `dup2` moves
/// fds 1/2 onto the log file, so `println!`/`eprintln!` from the receiver and
/// the tray thread land in the log even when the process was started by a
/// `.desktop` launcher (no terminal).
#[cfg(target_os = "linux")]
fn redirect_stdio_to_log(path: &Path) -> Result<()> {
    use std::os::unix::io::AsRawFd;
    if let Some(parent) = path.parent() {
        let _ = std::fs::create_dir_all(parent);
    }
    let file = std::fs::OpenOptions::new()
        .create(true)
        .append(true)
        .open(path)
        .with_context(|| format!("open log file {}", path.display()))?;
    let fd = file.as_raw_fd();
    unsafe {
        for target_fd in [1, 2] {
            if libc::dup2(fd, target_fd) < 0 {
                bail!(
                    "dup2({fd}, {target_fd}) failed: {}",
                    std::io::Error::last_os_error()
                );
            }
        }
    }
    // fds 1/2 now own the file description; closing the original fd is safe.
    drop(file);
    LOG_READY.store(true, Ordering::SeqCst);
    Ok(())
}

#[cfg(target_os = "linux")]
enum SingleInstance {
    First(UnixListener),
    AlreadyRunning,
    Unavailable,
}

/// Abstract UNIX-socket name, scoped per user: abstract sockets live in the
/// network namespace, not the filesystem, so no stale socket file can block a
/// restart and two different users on one machine never collide.
///
/// `suffix` (`--instance <name>`) isolates test/debug instances from the tray
/// instance the user is already running.
#[cfg(target_os = "linux")]
fn instance_socket_name(suffix: &str) -> String {
    let uid = unsafe { libc::geteuid() };
    let clean: String = suffix
        .chars()
        .filter(|c| c.is_ascii_alphanumeric() || *c == '-' || *c == '_')
        .collect();
    if clean.is_empty() {
        format!("wifihid-target-tray-v1-{uid}")
    } else {
        format!("wifihid-target-tray-v1-{uid}-{clean}")
    }
}

/// Binds the abstract socket; a second launch connects to it, asks the running
/// instance to show its pairing QR and exits 0 (same contract as Windows).
#[cfg(target_os = "linux")]
fn acquire_single_instance(suffix: &str) -> SingleInstance {
    let addr = match SocketAddr::from_abstract_name(instance_socket_name(suffix).as_bytes()) {
        Ok(addr) => addr,
        Err(_) => return SingleInstance::Unavailable,
    };
    match UnixListener::bind_addr(&addr) {
        Ok(listener) => SingleInstance::First(listener),
        Err(e) if e.kind() == std::io::ErrorKind::AddrInUse => {
            use std::io::Write;
            if let Ok(mut stream) = UnixStream::connect_addr(&addr) {
                let _ = stream.write_all(b"open-qr");
            }
            SingleInstance::AlreadyRunning
        }
        Err(_) => SingleInstance::Unavailable,
    }
}

/// Serves `open-qr` requests from later launches (Linux equivalent of the
/// Windows `WM_APP_OPEN_QR` post to the tray window).
#[cfg(target_os = "linux")]
fn spawn_activation_listener(listener: UnixListener, shared: Arc<target::TargetShared>) {
    use std::io::Read;
    use std::time::Duration;
    let spawned = std::thread::Builder::new()
        .name("wifihid-activate".into())
        .spawn(move || {
            for stream in listener.incoming() {
                let mut stream = match stream {
                    Ok(s) => s,
                    Err(_) => break,
                };
                let _ = stream.set_read_timeout(Some(Duration::from_secs(2)));
                let mut request = String::new();
                let _ = stream.read_to_string(&mut request);
                if request.trim() == "open-qr" {
                    println!("[target] activation request from another launch; showing pairing QR");
                    target::linux_tray::open_qr(&shared);
                }
            }
        });
    if let Err(e) = spawned {
        eprintln!("[target] WARN: cannot spawn the single-instance listener: {e}");
    }
}

/// Best-effort desktop error dialog (zenity/kdialog/xmessage), only when a
/// display is present. The child is detached so the failed process can exit.
#[cfg(target_os = "linux")]
fn linux_error_dialog(message: &str) {
    if std::env::var_os("DISPLAY").is_none() && std::env::var_os("WAYLAND_DISPLAY").is_none() {
        return;
    }
    let title = "BreezeKeys 目标端启动失败";
    let attempts: [(&str, Vec<String>); 3] = [
        (
            "zenity",
            vec![
                "--error".into(),
                "--no-wrap".into(),
                "--title".into(),
                title.into(),
                "--text".into(),
                message.into(),
            ],
        ),
        (
            "kdialog",
            vec![
                "--title".into(),
                title.into(),
                "--error".into(),
                message.into(),
            ],
        ),
        (
            "xmessage",
            vec![
                "-center".into(),
                "-title".into(),
                title.into(),
                message.into(),
            ],
        ),
    ];
    for (program, args) in attempts {
        let spawned = Command::new(program)
            .args(&args)
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .spawn();
        if spawned.is_ok() {
            return;
        }
    }
}

/// True while stderr is still a terminal. The error text is then already on
/// screen, so a desktop dialog would be redundant (e.g. a typo'd flag typed in
/// a shell). GUI launches have no TTY, so they still get the dialog.
#[cfg(target_os = "linux")]
fn stderr_is_terminal() -> bool {
    unsafe { libc::isatty(2) == 1 }
}

/// Writes the hicolor theme icons (`--dump-icons <hicolor-dir>`) and prints
/// every path. Shared by the packaging helper and `run_app`.
fn run_dump_icons(dir: &Path) -> Result<()> {
    let written = target::icon::dump_theme_icons(dir)
        .with_context(|| format!("write theme icons to {}", dir.display()))?;
    for path in written {
        println!("[icons] {}", path.display());
    }
    Ok(())
}

fn report_fatal(message: &str) {
    if LOG_READY.load(Ordering::SeqCst) {
        eprintln!("[target] ERROR: {message}");
    }
    #[cfg(windows)]
    unsafe {
        let text = wide(&format!("BreezeKeys 目标端启动失败：\n\n{message}"));
        let caption = wide("BreezeKeys 目标端");
        MessageBoxW(
            std::ptr::null_mut(),
            text.as_ptr(),
            caption.as_ptr(),
            MB_OK | MB_ICONERROR,
        );
    }
    #[cfg(target_os = "linux")]
    {
        if !LOG_READY.load(Ordering::SeqCst) {
            eprintln!("[target] ERROR: {message}");
        }
        if !stderr_is_terminal() {
            linux_error_dialog(message);
        }
    }
    #[cfg(not(any(windows, target_os = "linux")))]
    eprintln!("[target] ERROR: {message}");
}

// ---------------------------------------------------------------------------
// Startup helpers (PSK persistence, defaults)
// ---------------------------------------------------------------------------

fn default_state_dir() -> PathBuf {
    #[cfg(windows)]
    if let Some(dir) = std::env::var_os("LOCALAPPDATA") {
        return PathBuf::from(dir).join("WiFiHID");
    }
    if let Some(dir) = std::env::var_os("XDG_STATE_HOME") {
        return PathBuf::from(dir).join("wifihid");
    }
    if let Some(home) = std::env::var_os("HOME") {
        return PathBuf::from(home).join(".local/state/wifihid");
    }
    std::env::temp_dir().join("wifihid")
}

fn default_name() -> String {
    std::env::var("COMPUTERNAME")
        .or_else(|_| std::env::var("HOSTNAME"))
        .unwrap_or_else(|_| "PC".to_string())
}

fn hex_of(key: &[u8; 32]) -> String {
    let mut hex = String::with_capacity(64);
    for b in key {
        hex.push_str(&format!("{b:02x}"));
    }
    hex
}

/// Resolution order: `--psk-hex`, `--psk-file`, then `<state-dir>/pc_target.psk`
/// (loaded if present, otherwise a fresh random PSK is generated and saved).
/// Returns the key, its source and whether it was already configured
/// (reused file / explicit key), i.e. a controller may already be paired.
fn resolve_psk(opts: &Options, state_dir: &Path) -> Result<([u8; 32], String, bool)> {
    if let Some(hex) = &opts.psk_hex {
        let key = uri::parse_psk_hex(hex).context("invalid --psk-hex")?;
        return Ok((key, "--psk-hex".to_string(), true));
    }
    if let Some(path) = &opts.psk_file {
        let key = uri::load_psk_file(path)
            .with_context(|| format!("load PSK file {}", path.display()))?;
        return Ok((key, format!("file {}", path.display()), true));
    }
    let path = state_dir.join("pc_target.psk");
    if path.exists() {
        let key = uri::load_psk_file(&path)
            .with_context(|| format!("load PSK file {}", path.display()))?;
        println!("[target] reusing saved PSK: {}", path.display());
        return Ok((key, format!("file {}", path.display()), true));
    }
    let mut key = [0u8; 32];
    getrandom::getrandom(&mut key).map_err(|e| anyhow!("getrandom failed: {e}"))?;
    std::fs::create_dir_all(state_dir)
        .with_context(|| format!("create state dir {}", state_dir.display()))?;
    let hex = hex_of(&key);
    std::fs::write(&path, format!("{hex}\n"))
        .with_context(|| format!("write PSK file {}", path.display()))?;
    println!(
        "[target] generated new 32-byte PSK -> {} (fingerprint {}…{})",
        path.display(),
        &hex[..8],
        &hex[hex.len() - 4..]
    );
    Ok((key, format!("file {}", path.display()), false))
}

fn run_app(opts: Options, activation: Activation) -> Result<()> {
    // Packaging helper: write the hicolor theme icons and exit (no listener,
    // no tray, no PSK). Usually handled in `main` before the single-instance
    // check; kept here for the Windows/other-platform entry points.
    if let Some(dir) = opts.dump_icons.clone() {
        run_dump_icons(&dir)?;
        return Ok(());
    }
    let state_dir = opts.state_dir.clone().unwrap_or_else(default_state_dir);
    std::fs::create_dir_all(&state_dir)
        .with_context(|| format!("create state dir {}", state_dir.display()))?;
    let log_path = opts
        .log_file
        .clone()
        .unwrap_or_else(|| state_dir.join("wifihid-target.log"));

    #[cfg(windows)]
    {
        if opts.console {
            bail!("--console is only supported on Linux (this Windows build has no console window; use wifihid-sender.exe serve)");
        }
        redirect_stdio_to_log(&log_path)?;
    }
    #[cfg(target_os = "linux")]
    {
        if opts.console {
            LOG_READY.store(true, Ordering::SeqCst);
            println!("[target] logging to the terminal (--console)");
        } else {
            redirect_stdio_to_log(&log_path)?;
        }
    }
    #[cfg(not(any(windows, target_os = "linux")))]
    {
        let _ = &log_path;
        LOG_READY.store(true, Ordering::SeqCst);
        println!("[target] log file: {}", log_path.display());
    }
    println!("[target] log file: {}", log_path.display());

    let unix = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0);
    println!(
        "--- wifihid-target start (pid {}, unix {unix}) ---",
        std::process::id()
    );

    let (psk, psk_source, paired) = resolve_psk(&opts, &state_dir)?;
    let port = opts.port.unwrap_or(37650);
    let raw_name = opts.name.clone().unwrap_or_else(default_name);
    let name = receiver::sanitize_name(&raw_name);
    let ip = receiver::local_ipv4().map(|ip| ip.to_string());
    let smooth = !opts.no_smooth;
    let inject_mode = if opts.no_inject {
        receiver::InjectMode::CountOnly
    } else {
        receiver::InjectMode::Real
    };
    let shared = target::TargetShared::new(target::initial_status(&name, port, &psk, ip, smooth));
    // Let the Linux tray menu's「打开状态/日志」open this exact file.
    shared.set_log_file(log_path.clone());
    // Reused PSK / explicit key => a controller may already be paired; a brand
    // new key starts as "等待连接" until the first authenticated session.
    shared.set_paired(paired);
    let status = shared.snapshot();
    println!(
        "[target] name={} port={} smoothing={} psk={} state_dir={}",
        status.name,
        port,
        if smooth { "on" } else { "off" },
        psk_source,
        state_dir.display()
    );
    println!(
        "[pc] target {} · PSK {} · endpoint {}:{}",
        status.name,
        status.psk_fingerprint,
        status.ip.as_deref().unwrap_or("0.0.0.0"),
        port
    );
    // A missing session bus / StatusNotifierWatcher must not kill the target:
    // degrade to console mode (the pairing URI is printed only when --console is used).
    match target::start_platform_ui(Arc::clone(&shared)) {
        Ok(()) => println!(
            "[target] tray ready · left-click the tray icon (or menu → 显示配对二维码) to pair · log: {}",
            log_path.display()
        ),
        Err(e) => {
            eprintln!(
                "[target] WARN: system tray unavailable ({e:#}); continuing without a tray"
            );
            shared.mutate(|st| st.last_event = format!("托盘不可用：{e:#}"));
            // Security: without `--console`, stdout/stderr are redirected into
            // the log file, so the pairing URI (which embeds the PSK) must not
            // be printed there. Log only the endpoint + how to get the URI;
            // print the URI and terminal QR only on a real terminal.
            let status = shared.snapshot();
            let addr = format!(
                "{}:{}",
                status.ip.as_deref().unwrap_or("0.0.0.0"),
                status.port
            );
            if opts.console {
                println!("[target] pairing URI (no tray): {}", status.uri);
                match target::qr::encode(&status.uri) {
                    Ok(matrix) => println!("{}", matrix.render_terminal(2)),
                    Err(e) => eprintln!("[target] WARN: cannot render terminal QR: {e}"),
                }
            } else {
                println!(
                    "[target] tray unavailable: pairing endpoint {addr}; run `wifihid-target --console` \
                     to print the pairing URI and terminal QR (PSK stays in the state file)"
                );
            }
        }
    }

    if opts.no_edge_switch {
        shared.set_edge_switch(false);
        #[cfg(windows)]
        println!("[edge] screen-edge switching disabled by --no-edge-switch (tray can re-enable)");
        #[cfg(not(windows))]
        println!("[edge] screen-edge switching disabled by --no-edge-switch");
    }
    target::edge::spawn(Arc::clone(&shared));

    #[cfg(target_os = "linux")]
    if let Some(listener) = activation {
        spawn_activation_listener(listener, Arc::clone(&shared));
        println!("[target] single instance: later launches open this instance's pairing QR");
    }
    #[cfg(windows)]
    let _ = activation;
    #[cfg(not(any(windows, target_os = "linux")))]
    let _ = activation;

    let rt = tokio::runtime::Builder::new_multi_thread()
        .enable_all()
        .build()
        .context("build tokio runtime")?;
    rt.block_on(async {
        #[cfg(target_os = "linux")]
        {
            // Desktop-session shutdown (systemd/logout sends SIGTERM; a user
            // in a terminal sends Ctrl+C): stop cleanly so the uinput device
            // and tray item are released.
            let shutdown = Arc::clone(&shared);
            tokio::spawn(async move {
                use tokio::signal::unix::{signal, SignalKind};
                let mut term = match signal(SignalKind::terminate()) {
                    Ok(sig) => sig,
                    Err(_) => return,
                };
                let mut int = match signal(SignalKind::interrupt()) {
                    Ok(sig) => sig,
                    Err(_) => return,
                };
                let received = tokio::select! {
                    _ = term.recv() => "SIGTERM",
                    _ = int.recv() => "SIGINT",
                };
                println!("[target] {received} received; shutting down");
                shutdown.request_shutdown();
            });
        }
        receiver::run(port, &name, psk, smooth, inject_mode, Arc::clone(&shared)).await
    })
}

fn main() {
    if std::env::args_os()
        .skip(1)
        .any(|a| a == "-h" || a == "--help")
    {
        print_usage();
        return;
    }
    // Parse before the single-instance check: argument errors (and the
    // `--dump-icons` packaging helper) must work while a tray instance runs.
    let opts = match parse_args() {
        Ok(opts) => opts,
        Err(e) => {
            report_fatal(&format!("{e:#}"));
            std::process::exit(1);
        }
    };
    if let Some(dir) = opts.dump_icons.clone() {
        if let Err(e) = run_dump_icons(&dir) {
            eprintln!("[icons] ERROR: {e:#}");
            std::process::exit(1);
        }
        return;
    }
    #[cfg(windows)]
    let activation: Activation = match acquire_single_instance() {
        SingleInstance::AlreadyRunning => return,
        SingleInstance::First(handle) => {
            // Intentionally not closed: the named mutex stays alive until the
            // process exits (and is released by the OS).
            let _ = handle;
        }
        SingleInstance::Unavailable => (),
    };
    #[cfg(target_os = "linux")]
    let activation: Activation =
        match acquire_single_instance(opts.instance.as_deref().unwrap_or("")) {
            SingleInstance::AlreadyRunning => {
                eprintln!(
                    "[target] another instance is already running; asked it to show the pairing QR"
                );
                return;
            }
            SingleInstance::First(listener) => Some(listener),
            SingleInstance::Unavailable => None,
        };
    #[cfg(not(any(windows, target_os = "linux")))]
    let activation: Activation = ();

    if let Err(e) = run_app(opts, activation) {
        report_fatal(&format!("{e:#}"));
        std::process::exit(1);
    }
}
