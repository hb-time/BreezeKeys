//! wifihid-sender: Host Sender CLI for the wifi-hid Android bridge.
//!
//! Connects to the native server running inside the phone's Shizuku
//! UserService (Wire Protocol v1 over TCP), authenticates with HMAC-SHA256,
//! and forwards keyboard/mouse input either from scripted commands or from
//! this computer's physical devices (`capture`).

use std::io::IsTerminal;
use std::path::PathBuf;
use std::sync::Arc;
use std::time::{Duration, Instant};

use anyhow::{anyhow, bail, Context, Result};
use clap::{Args, Parser, Subcommand};

use wifihid_sender::capture::{self, CaptureOptions, InputEvent};
use wifihid_sender::client::{now_ms, spawn_heartbeat, Client, RttStats, Sender, ServerEvent};
use wifihid_sender::coalescer::MouseCoalescer;
use wifihid_sender::hid::{
    config_has_keyboard, config_has_mouse, dev_config_byte, KbdReport, MouseReport, BTN_LEFT,
};
use wifihid_sender::keymap::{char_to_usage, KeyAction, KeyboardState};
use wifihid_sender::protocol::{self, CONFIG_KEYBOARD as CFG_KBD, CONFIG_MOUSE as CFG_MOUSE};
use wifihid_sender::uri::{load_psk_file, parse_psk_hex, parse_uri, BusMode, ConnectTarget};
use wifihid_sender::{receiver, target};

#[derive(Parser, Debug)]
#[command(
    name = "wifihid-sender",
    version,
    about = "BreezeKeys: low-latency Wi-Fi keyboard/mouse sender (wifihid engine, Shizuku UserService + dual /dev/uhid)",
    after_help = "Connection: pass --uri \"wifihid://IP:PORT/?psk=<64 hex>&bus=virtual\" (the text encoded in the\nphone app's QR code), or --host/--port with --psk-hex/--psk-file."
)]
struct Cli {
    /// Connection URI from the phone app's QR code
    #[arg(long, global = true, value_name = "URI")]
    uri: Option<String>,

    /// Phone IP / host (alternative to --uri)
    #[arg(long, global = true)]
    host: Option<String>,

    /// Phone TCP port (alternative to --uri)
    #[arg(long, global = true)]
    port: Option<u16>,

    /// 64 hex character PSK (alternative to --uri / --psk-file)
    #[arg(long, global = true, value_name = "HEX")]
    psk_hex: Option<String>,

    /// File containing the PSK: 64 hex characters or 32 raw bytes
    #[arg(long, global = true, value_name = "PATH")]
    psk_file: Option<PathBuf>,

    /// Negotiate the encrypted transport (ChaCha20-Poly1305 record layer) after
    /// authentication. Can also be requested by the URI parameter enc=1.
    #[arg(long, global = true)]
    encrypt: bool,

    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Authenticate and measure PING/PONG round-trip time
    Ping {
        /// Number of PINGs
        #[arg(long, default_value_t = 5)]
        count: u32,
        /// Delay between PINGs in milliseconds
        #[arg(long, default_value_t = 300)]
        interval_ms: u64,
    },

    /// Type ASCII text through the virtual keyboard (US layout)
    Type {
        /// Text to type (ASCII)
        #[arg(long)]
        text: String,
        /// Delay after enabling the keyboard before the first key
        #[arg(long, default_value_t = 800)]
        settle_ms: u64,
        /// How long each key is held down
        #[arg(long, default_value_t = 25)]
        hold_ms: u64,
        /// Gap between key presses
        #[arg(long, default_value_t = 25)]
        gap_ms: u64,
    },

    /// Draw a square with the virtual mouse (optionally drag / click)
    Mouse {
        /// Square side length in pointer units
        #[arg(long, default_value_t = 80)]
        side: i32,
        /// Pixels moved per report step
        #[arg(long, default_value_t = 20)]
        step_px: i32,
        /// Delay between steps in milliseconds
        #[arg(long, default_value_t = 10)]
        step_ms: u64,
        /// Hold the left button while tracing the square
        #[arg(long)]
        drag: bool,
        /// Left-click at the final pointer position
        #[arg(long)]
        click: bool,
        /// Delay after enabling the mouse before moving
        #[arg(long, default_value_t = 600)]
        settle_ms: u64,
    },

    /// Scripted end-to-end check: type "ok", mouse square, PINGs
    Test {
        /// Delay after enabling keyboard + mouse before typing
        #[arg(long, default_value_t = 800)]
        settle_ms: u64,
        /// Number of PINGs at the end
        #[arg(long, default_value_t = 5)]
        pings: u32,
    },

    /// Hold a session open with heartbeats and report RTT for N seconds
    Hold {
        /// Duration in seconds
        #[arg(long, default_value_t = 10)]
        seconds: u64,
        /// DEV_CONFIG mask: 1 keyboard, 2 mouse, 3 both, 0 none
        #[arg(long, default_value_t = 3)]
        config: u8,
        /// PING interval in milliseconds (50..2000). A short interval keeps
        /// the phone's Wi-Fi out of power-save and avoids latency spikes.
        #[arg(long, default_value_t = 1000)]
        ping_ms: u64,
    },

    /// Capture this computer's physical keyboard and mouse and forward them
    Capture(CaptureArgs),

    /// Run this computer as a wifi-hid target (PC receiver): UDP discovery +
    /// Wire Protocol v1 server + system tray status with pairing QR code.
    /// Windows injects via SendInput, Linux via a /dev/uinput virtual device;
    /// the ESP32-C3 controller can discover/pair/switch to this PC like the
    /// Android phone.
    Serve(ServeArgs),
}

#[derive(Args, Debug, Clone)]
struct ServeArgs {
    /// TCP listen port
    #[arg(long, default_value_t = 37650)]
    port: u16,
    /// Discovery display name (default: COMPUTERNAME)
    #[arg(long)]
    name: Option<String>,
    /// Disable pointer motion smoothing (default: smooth 125 Hz pump)
    #[arg(long)]
    no_smooth: bool,
    /// Where to save a freshly generated PSK when neither --psk-hex nor
    /// --psk-file is given
    #[arg(long, default_value = "pc_target.psk")]
    psk_out: PathBuf,
    /// Start without the system tray icon/window (console-only mode)
    #[arg(long)]
    no_tray: bool,
    /// Print the pairing QR code to the console at startup
    #[arg(long)]
    qr: bool,
    /// Validate/count reports without injecting them (no /dev/uinput or
    /// SendInput): for packaging tests, CI and protocol diagnosis
    #[arg(long)]
    no_inject: bool,
}

#[derive(Args, Debug, Clone)]
struct CaptureArgs {
    /// Do not forward keyboard input
    #[arg(long)]
    no_keyboard: bool,

    /// Do not forward mouse input
    #[arg(long)]
    no_mouse: bool,

    /// Mouse coalescing tick rate in Hz (60..125)
    #[arg(long, default_value_t = 100)]
    mouse_hz: u32,

    /// Multiplier applied to relative mouse deltas (1.0 = 1:1 raw counts)
    #[arg(long, default_value_t = 1.0)]
    mouse_scale: f64,

    /// Keepalive PING interval in milliseconds while capturing (0 = only the
    /// regular 2 s heartbeat). 100..2000; default 250. A short interval keeps
    /// the phone's Wi-Fi radio out of power-save, which removes 30-200 ms
    /// latency spikes while the phone screen is off or idle.
    #[arg(long, default_value_t = 250)]
    keepalive_ms: u64,

    /// Stop after this many seconds (default: run until Ctrl+C)
    #[arg(long)]
    duration: Option<u64>,

    /// Also forward synthetic input (SendInput / automation); off by default
    #[arg(long)]
    allow_injected: bool,

    /// Print every HID report that is sent (very verbose)
    #[arg(long)]
    trace: bool,
}

fn resolve_target(cli: &Cli) -> Result<ConnectTarget> {
    if let Some(uri_text) = &cli.uri {
        if cli.host.is_some()
            || cli.port.is_some()
            || cli.psk_hex.is_some()
            || cli.psk_file.is_some()
        {
            bail!("--uri cannot be combined with --host/--port/--psk-hex/--psk-file");
        }
        return parse_uri(uri_text);
    }
    let host = cli.host.clone().ok_or_else(|| {
        anyhow!("provide --uri, or --host/--port together with --psk-hex or --psk-file")
    })?;
    let port = cli
        .port
        .ok_or_else(|| anyhow!("--port is required when --uri is not used"))?;
    let psk = if let Some(hex) = &cli.psk_hex {
        parse_psk_hex(hex)?
    } else if let Some(path) = &cli.psk_file {
        load_psk_file(path)?
    } else {
        bail!("--psk-hex or --psk-file is required when --uri is not used")
    };
    ConnectTarget::from_parts(&host, port, psk, BusMode::Virtual, false)
}

#[tokio::main]
async fn main() {
    let cli = Cli::parse();
    if let Err(err) = run(cli).await {
        eprintln!("[sender] ERROR: {err:#}");
        std::process::exit(1);
    }
}

async fn run(cli: Cli) -> Result<()> {
    if let Command::Serve(args) = &cli.command {
        let psk = if let Some(hex) = &cli.psk_hex {
            parse_psk_hex(hex)?
        } else if let Some(path) = &cli.psk_file {
            load_psk_file(path)?
        } else {
            let mut key = [0u8; 32];
            getrandom::getrandom(&mut key).map_err(|e| anyhow!("getrandom failed: {e}"))?;
            let mut hex = String::with_capacity(64);
            for b in key {
                hex.push_str(&format!("{b:02x}"));
            }
            std::fs::write(&args.psk_out, format!("{hex}\n"))
                .with_context(|| format!("write PSK file {}", args.psk_out.display()))?;
            println!(
                "[pc] generated new 32-byte PSK -> {} (hex: {hex})",
                args.psk_out.display()
            );
            key
        };
        let raw_name = args.name.clone().unwrap_or_else(|| {
            std::env::var("COMPUTERNAME")
                .or_else(|_| std::env::var("HOSTNAME"))
                .unwrap_or_else(|_| "PC".to_string())
        });
        let name = receiver::sanitize_name(&raw_name);
        let ip = receiver::local_ipv4().map(|ip| ip.to_string());
        let smooth = !args.no_smooth;
        let shared =
            target::TargetShared::new(target::initial_status(&name, args.port, &psk, ip, smooth));
        // An explicit --psk-hex/--psk-file means the key was already handed to
        // controllers; a freshly generated file starts unpaired until the first
        // authenticated session.
        shared.set_paired(cli.psk_hex.is_some() || cli.psk_file.is_some());
        let status = shared.snapshot();
        if std::io::stdout().is_terminal() {
            println!(
                "[pc] target {} · PSK {} · URI {}",
                status.name, status.psk_fingerprint, status.uri
            );
        } else {
            // Redirected to a log/journal: never persist the key-bearing URI.
            println!(
                "[pc] target {} · PSK {} · endpoint {}:{}",
                status.name,
                status.psk_fingerprint,
                status.ip.as_deref().unwrap_or("0.0.0.0"),
                status.port
            );
        }
        if args.qr {
            match target::qr::encode(&status.uri) {
                Ok(matrix) => println!("{}", matrix.render_terminal(2)),
                Err(e) => eprintln!("[pc] WARN: cannot render pairing QR: {e}"),
            }
        }
        if !args.no_tray {
            if let Err(e) = target::start_platform_ui(Arc::clone(&shared)) {
                eprintln!("[pc] WARN: system tray unavailable ({e:#}); continuing in console mode");
            }
        } else {
            println!("[pc] system tray disabled (--no-tray)");
        }
        // Ctrl+C → graceful shutdown (also stops the tray loop).
        {
            let shared = Arc::clone(&shared);
            tokio::spawn(async move {
                if tokio::signal::ctrl_c().await.is_ok() {
                    shared.request_shutdown();
                }
            });
        }
        return receiver::run(
            args.port,
            &name,
            psk,
            smooth,
            if args.no_inject {
                receiver::InjectMode::CountOnly
            } else {
                receiver::InjectMode::Real
            },
            shared,
        )
        .await;
    }

    let mut target = resolve_target(&cli)?;
    // --encrypt on the command line overrides / adds to the URI's enc=1 flag.
    if cli.encrypt {
        target.encrypt = true;
    }
    match &cli.command {
        Command::Ping { count, interval_ms } => cmd_ping(&target, *count, *interval_ms).await,
        Command::Type {
            text,
            settle_ms,
            hold_ms,
            gap_ms,
        } => cmd_type(&target, text, *settle_ms, *hold_ms, *gap_ms).await,
        Command::Mouse {
            side,
            step_px,
            step_ms,
            drag,
            click,
            settle_ms,
        } => {
            cmd_mouse(
                &target, *side, *step_px, *step_ms, *drag, *click, *settle_ms,
            )
            .await
        }
        Command::Test { settle_ms, pings } => cmd_test(&target, *settle_ms, *pings).await,
        Command::Hold {
            seconds,
            config,
            ping_ms,
        } => cmd_hold(&target, *seconds, *config, *ping_ms).await,
        Command::Capture(args) => cmd_capture(&target, args.clone()).await,
        Command::Serve(_) => unreachable!("Serve handled before resolve_target"),
    }
}

// ---------------------------------------------------------------------------
// Shared session helpers
// ---------------------------------------------------------------------------

async fn connect_authenticated(target: &ConnectTarget) -> Result<Client> {
    println!(
        "[sender] connecting to {}:{} (TCP_NODELAY=1) ...",
        target.host, target.port
    );
    let mut client = Client::connect(&target.host, target.port, target.psk, target.encrypt).await?;
    client
        .authenticate(target.encrypt)
        .await
        .context("HMAC-SHA256 challenge-response authentication")?;
    println!(
        "[sender] authenticated (HMAC-SHA256, 32-byte PSK, bus={}, transport={})",
        target.bus.as_str(),
        if target.encrypt {
            "ChaCha20-Poly1305 encrypted records"
        } else {
            "plaintext v1"
        }
    );
    Ok(client)
}

enum Outcome {
    Ok,
    Closed(String),
}

fn led_text(mask: u8) -> String {
    let mut names = Vec::new();
    if mask & 0x01 != 0 {
        names.push("NumLock");
    }
    if mask & 0x02 != 0 {
        names.push("CapsLock");
    }
    if mask & 0x04 != 0 {
        names.push("ScrollLock");
    }
    if mask & 0x08 != 0 {
        names.push("Compose");
    }
    if mask & 0x10 != 0 {
        names.push("Kana");
    }
    if names.is_empty() {
        String::new()
    } else {
        format!(" [{}]", names.join(" "))
    }
}

fn process_server_event(ev: ServerEvent, rtt: &mut RttStats) -> Outcome {
    match ev {
        ServerEvent::Pong(timestamp) => {
            let rtt_ms = now_ms().saturating_sub(timestamp) as f64;
            rtt.record(rtt_ms);
            Outcome::Ok
        }
        ServerEvent::Led(mask) => {
            println!(
                "[led] remote keyboard LED mask=0x{mask:02x}{}",
                led_text(mask)
            );
            Outcome::Ok
        }
        ServerEvent::CryptoAccept(_) => Outcome::Ok, // already consumed by authenticate()
        ServerEvent::Closed(reason) => {
            Outcome::Closed(reason.unwrap_or_else(|| "connection closed".to_string()))
        }
        ServerEvent::Other(msg_type) => {
            eprintln!(
                "[sender] WARN unexpected {} from server (ignored)",
                protocol::type_name(msg_type)
            );
            Outcome::Ok
        }
        other => {
            eprintln!("[sender] WARN unexpected {} event (ignored)", other.kind());
            Outcome::Ok
        }
    }
}

/// Sleeps up to `ms` while continuing to consume server events.
async fn wait_with_events(client: &mut Client, rtt: &mut RttStats, ms: u64) -> Result<()> {
    let deadline = tokio::time::Instant::now() + Duration::from_millis(ms);
    loop {
        let now = tokio::time::Instant::now();
        if now >= deadline {
            return Ok(());
        }
        match tokio::time::timeout(deadline - now, client.next_event()).await {
            Err(_) => return Ok(()), // waited the full duration
            Ok(None) => bail!("connection closed by server"),
            Ok(Some(ev)) => {
                if let Outcome::Closed(reason) = process_server_event(ev, rtt) {
                    bail!("connection closed: {reason}");
                }
            }
        }
    }
}

/// Sends one PING and waits for its PONG. Returns the measured RTT.
async fn ping_once(
    client: &mut Client,
    sender: &Sender,
    rtt: &mut RttStats,
    timeout_ms: u64,
) -> Result<f64> {
    let timestamp = now_ms();
    sender.send_ping(timestamp)?;
    let deadline = tokio::time::Instant::now() + Duration::from_millis(timeout_ms);
    loop {
        let remaining = deadline.saturating_duration_since(tokio::time::Instant::now());
        if remaining.is_zero() {
            bail!("timed out after {timeout_ms} ms waiting for PONG");
        }
        match tokio::time::timeout(remaining, client.next_event()).await {
            Err(_) => bail!("timed out after {timeout_ms} ms waiting for PONG"),
            Ok(None) => bail!("connection closed while waiting for PONG"),
            Ok(Some(ev)) => {
                let before = rtt.count;
                if let Outcome::Closed(reason) = process_server_event(ev, rtt) {
                    bail!("connection closed: {reason}");
                }
                if rtt.count > before {
                    return Ok(rtt.last_ms);
                }
            }
        }
    }
}

/// Sends the all-zero reports for actions that are still held, asks the
/// server to disable both virtual devices (DEV_CONFIG=0), then closes.
async fn release_and_close(
    client: &mut Client,
    keyboard_active: bool,
    mouse_active: bool,
) -> Result<()> {
    let sender = client.sender();
    if keyboard_active {
        let _ = sender.send_kbd(&KbdReport::zero());
    }
    if mouse_active {
        let _ = sender.send_mouse(&MouseReport::zero());
    }
    let _ = sender.send_config(0);
    sender.close();
    tokio::time::sleep(Duration::from_millis(120)).await;
    Ok(())
}

fn onoff(value: bool) -> &'static str {
    if value {
        "on"
    } else {
        "off"
    }
}

fn bytes_hex(bytes: &[u8]) -> String {
    bytes
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect::<Vec<_>>()
        .join(" ")
}

fn describe_action(action: KeyAction, down: bool) -> String {
    match action {
        KeyAction::Modifier(bit) => {
            format!("modifier 0x{bit:02x} {}", if down { "down" } else { "up" })
        }
        KeyAction::Usage(usage) => {
            format!("usage 0x{usage:02x} {}", if down { "down" } else { "up" })
        }
    }
}

/// Splits `total` into `steps` integer parts whose sum is exactly `total`.
fn split_delta(total: i32, steps: i32) -> Vec<i32> {
    let steps = steps.max(1);
    let base = total / steps;
    let mut parts = vec![base; steps as usize];
    parts[(steps - 1) as usize] += total - base * steps;
    parts
}

// ---------------------------------------------------------------------------
// Scripted typing helper
// ---------------------------------------------------------------------------

async fn type_text(sender: &Sender, text: &str, hold_ms: u64, gap_ms: u64) -> Result<()> {
    // Validate the whole string first so a bad character never leaves a
    // partially typed field behind.
    for (idx, ch) in text.chars().enumerate() {
        if char_to_usage(ch).is_none() {
            bail!("character #{idx} ({ch:?}) is not supported by the US-layout ASCII key map");
        }
    }
    let mut kbd = KeyboardState::new();
    for ch in text.chars() {
        let (mods, usage) = char_to_usage(ch).expect("validated above");
        let mut press = KbdReport::zero();
        press.modifiers = mods;
        press.keys[0] = usage;
        press.len = 1;
        sender.send_kbd(&press)?;
        tokio::time::sleep(Duration::from_millis(hold_ms)).await;
        let report = kbd.clear();
        sender.send_kbd(&report)?;
        tokio::time::sleep(Duration::from_millis(gap_ms)).await;
    }
    Ok(())
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

async fn cmd_ping(target: &ConnectTarget, count: u32, interval_ms: u64) -> Result<()> {
    let mut client = connect_authenticated(target).await?;
    let sender = client.sender();
    let mut rtt = RttStats::default();
    let count = count.max(1);
    for i in 0..count {
        let rtt_ms = ping_once(&mut client, &sender, &mut rtt, 2500).await?;
        println!("[ping] #{:<2} rtt={:.1} ms", i + 1, rtt_ms);
        if i + 1 < count {
            tokio::time::sleep(Duration::from_millis(interval_ms)).await;
        }
    }
    println!("[ping] {} samples: {}", rtt.count, rtt.summary());
    sender.close();
    tokio::time::sleep(Duration::from_millis(80)).await;
    Ok(())
}

async fn cmd_type(
    target: &ConnectTarget,
    text: &str,
    settle_ms: u64,
    hold_ms: u64,
    gap_ms: u64,
) -> Result<()> {
    let mut client = connect_authenticated(target).await?;
    let sender = client.sender();
    let mut rtt = RttStats::default();
    sender.send_config(CFG_KBD)?;
    wait_with_events(&mut client, &mut rtt, settle_ms).await?;
    type_text(&sender, text, hold_ms, gap_ms).await?;
    println!(
        "[type] sent {} character(s): {:?}",
        text.chars().count(),
        text.escape_debug().to_string()
    );
    release_and_close(&mut client, true, false).await?;
    Ok(())
}

async fn cmd_mouse(
    target: &ConnectTarget,
    side: i32,
    step_px: i32,
    step_ms: u64,
    drag: bool,
    click: bool,
    settle_ms: u64,
) -> Result<()> {
    let mut client = connect_authenticated(target).await?;
    let sender = client.sender();
    let mut rtt = RttStats::default();
    sender.send_config(CFG_MOUSE)?;
    wait_with_events(&mut client, &mut rtt, settle_ms).await?;

    let side = side.abs().max(1);
    let step_px = step_px.max(1);
    let buttons = if drag { BTN_LEFT } else { 0 };
    let edges = [(side, 0), (0, side), (-side, 0), (0, -side)];

    for (index, (dx, dy)) in edges.iter().enumerate() {
        let steps = (dx.abs().max(dy.abs()) / step_px).max(1);
        let xs = split_delta(*dx, steps);
        let ys = split_delta(*dy, steps);
        for k in 0..steps as usize {
            sender.send_mouse(&MouseReport {
                buttons,
                dx: xs[k] as i16,
                dy: ys[k] as i16,
                wheel: 0,
                hwheel: 0,
            })?;
            tokio::time::sleep(Duration::from_millis(step_ms)).await;
        }
        println!(
            "[mouse] edge {}/4 dx={:+} dy={:+} buttons=0x{buttons:02x}",
            index + 1,
            dx,
            dy
        );
        wait_with_events(&mut client, &mut rtt, step_ms * 2).await?;
    }
    // Rest at the last corner with the button state unchanged, then release.
    sender.send_mouse(&MouseReport {
        buttons,
        dx: 0,
        dy: 0,
        wheel: 0,
        hwheel: 0,
    })?;
    if drag {
        wait_with_events(&mut client, &mut rtt, 40).await?;
        sender.send_mouse(&MouseReport::zero())?;
        wait_with_events(&mut client, &mut rtt, 40).await?;
        println!("[mouse] left button released after square drag");
    }
    if click {
        sender.send_mouse(&MouseReport {
            buttons: BTN_LEFT,
            dx: 0,
            dy: 0,
            wheel: 0,
            hwheel: 0,
        })?;
        wait_with_events(&mut client, &mut rtt, 60).await?;
        sender.send_mouse(&MouseReport::zero())?;
        wait_with_events(&mut client, &mut rtt, 60).await?;
        println!("[mouse] left click at final position");
    }
    println!("[mouse] square {side} px done (DEV_CONFIG=0x02)");
    release_and_close(&mut client, false, true).await?;
    Ok(())
}

async fn cmd_test(target: &ConnectTarget, settle_ms: u64, pings: u32) -> Result<()> {
    let mut client = connect_authenticated(target).await?;
    let sender = client.sender();
    let mut rtt = RttStats::default();
    let heartbeat = spawn_heartbeat(sender.clone(), Duration::from_millis(2000));

    sender.send_config(dev_config_byte(true, true))?;
    wait_with_events(&mut client, &mut rtt, settle_ms).await?;

    type_text(&sender, "ok", 25, 30).await?;
    println!("[test] typed \"ok\"");

    // Mouse square, 80 px in 4 steps of 20 px per edge at 100 Hz.
    let side = 80i16;
    for (dx, dy) in [(side, 0i16), (0, side), (-side, 0), (0, -side)] {
        let steps = 4;
        let ax = dx / steps;
        let ay = dy / steps;
        for _ in 0..steps {
            sender.send_mouse(&MouseReport {
                buttons: 0,
                dx: ax,
                dy: ay,
                wheel: 0,
                hwheel: 0,
            })?;
            tokio::time::sleep(Duration::from_millis(10)).await;
        }
        wait_with_events(&mut client, &mut rtt, 20).await?;
    }
    sender.send_mouse(&MouseReport::zero())?;
    println!("[test] mouse square 80 px sent");

    for i in 0..pings.max(1) {
        let rtt_ms = ping_once(&mut client, &sender, &mut rtt, 2500).await?;
        println!("[test] ping #{} rtt={:.1} ms", i + 1, rtt_ms);
    }
    heartbeat.abort();
    println!("[test] PING/PONG: {}", rtt.summary());
    release_and_close(&mut client, true, true).await?;
    println!("[test] PASS: typed \"ok\", moved mouse 80 px square, closed cleanly");
    Ok(())
}

async fn cmd_hold(target: &ConnectTarget, seconds: u64, config: u8, ping_ms: u64) -> Result<()> {
    if config & !0x03 != 0 {
        bail!("--config must be 0..3 (bit0 keyboard, bit1 mouse)");
    }
    if !(50..=2000).contains(&ping_ms) {
        bail!("--ping-ms must be between 50 and 2000");
    }
    let mut client = connect_authenticated(target).await?;
    let sender = client.sender();
    let mut rtt = RttStats::default();
    if config != 0 {
        sender.send_config(config)?;
        println!(
            "[hold] DEV_CONFIG=0x{config:02x} (keyboard={}, mouse={})",
            onoff(config_has_keyboard(config)),
            onoff(config_has_mouse(config))
        );
    }
    println!("[hold] PING every {ping_ms} ms for {seconds} s");
    let heartbeat = spawn_heartbeat(sender.clone(), Duration::from_millis(ping_ms));
    let started = tokio::time::Instant::now();
    let end = started + Duration::from_secs(seconds);
    let mut next_report = started + Duration::from_secs(2);
    let mut last_pong = Instant::now();

    loop {
        if tokio::time::Instant::now() >= end {
            break;
        }
        tokio::select! {
            ev = client.next_event() => {
                match ev {
                    None => bail!("connection closed by server"),
                    Some(ev) => {
                        let was_pong = matches!(ev, ServerEvent::Pong(_));
                        if let Outcome::Closed(reason) = process_server_event(ev, &mut rtt) {
                            bail!("connection closed: {reason}");
                        }
                        if was_pong {
                            last_pong = Instant::now();
                        }
                    }
                }
            }
            _ = tokio::time::sleep_until(next_report) => {
                let elapsed = started.elapsed().as_secs_f64();
                println!("[hold] t={elapsed:.1}s rtt: {}", rtt.summary());
                next_report += Duration::from_secs(2);
            }
            _ = tokio::time::sleep_until(end) => break,
        }
        if last_pong.elapsed() > Duration::from_secs(6) {
            bail!("no PONG for 6 s; link lost");
        }
    }
    heartbeat.abort();
    println!(
        "[hold] held {:.1}s: {}",
        started.elapsed().as_secs_f64(),
        rtt.summary()
    );
    release_and_close(
        &mut client,
        config_has_keyboard(config),
        config_has_mouse(config),
    )
    .await?;
    Ok(())
}

#[derive(Default)]
struct CaptureStats {
    kbd_reports: u64,
    mouse_reports: u64,
    coalesced_moves: u64,
    button_events: u64,
    button_changes: u64,
    wheel_events: u64,
}

async fn cmd_capture(target: &ConnectTarget, args: CaptureArgs) -> Result<()> {
    if args.no_keyboard && args.no_mouse {
        bail!("nothing to capture: --no-keyboard and --no-mouse were both given");
    }
    if !(60..=125).contains(&args.mouse_hz) {
        bail!("--mouse-hz must be between 60 and 125");
    }
    if !(args.mouse_scale.is_finite() && args.mouse_scale > 0.0 && args.mouse_scale <= 10.0) {
        bail!("--mouse-scale must be in (0, 10]");
    }
    if args.keepalive_ms != 0 && !(100..=2000).contains(&args.keepalive_ms) {
        bail!("--keepalive-ms must be 0 (off) or between 100 and 2000");
    }
    let heartbeat_ms = if args.keepalive_ms == 0 {
        2000
    } else {
        args.keepalive_ms
    };
    let keyboard = !args.no_keyboard;
    let mouse = !args.no_mouse;

    let mut client = connect_authenticated(target).await?;
    let sender = client.sender();
    let config = dev_config_byte(keyboard, mouse);
    sender.send_config(config)?;
    println!(
        "[capture] DEV_CONFIG=0x{config:02x} (keyboard={}, mouse={}); waiting for the virtual devices to attach...",
        onoff(keyboard),
        onoff(mouse)
    );

    let mut rtt = RttStats::default();
    let heartbeat = spawn_heartbeat(sender.clone(), Duration::from_millis(heartbeat_ms));
    wait_with_events(&mut client, &mut rtt, 500).await?;

    let (mut session, mut input_rx) = capture::spawn(CaptureOptions {
        keyboard,
        mouse,
        allow_injected: args.allow_injected,
    })
    .context("starting system input capture")?;

    println!(
        "[capture] system capture active: keyboard={} mouse={} coalescing={} Hz scale={} keepalive={} ms allow_injected={}",
        onoff(keyboard),
        onoff(mouse),
        args.mouse_hz,
        args.mouse_scale,
        heartbeat_ms,
        onoff(args.allow_injected)
    );
    println!("[capture] press Ctrl+C to stop; every held key and button is released on exit.");

    let tick_period = Duration::from_millis(1000 / args.mouse_hz as u64);
    let mut ticker =
        tokio::time::interval_at(tokio::time::Instant::now() + tick_period, tick_period);
    ticker.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Skip);

    let mut kbd = KeyboardState::new();
    let mut coalescer = MouseCoalescer::new();
    let mut stats = CaptureStats::default();
    let started = Instant::now();
    let mut last_pong = Instant::now();
    let mut last_report = Instant::now();
    let end = tokio::time::Instant::now() + Duration::from_secs(args.duration.unwrap_or(24 * 3600));
    let mut exit_reason: Option<String> = None;
    let mut fatal: Option<String> = None;
    let ctrl_c = tokio::signal::ctrl_c();
    tokio::pin!(ctrl_c);

    loop {
        tokio::select! {
            biased;
            _ = &mut ctrl_c => {
                println!("\n[capture] Ctrl+C received; releasing inputs...");
                break;
            }
            _ = tokio::time::sleep_until(end) => {
                println!("[capture] duration reached; releasing inputs...");
                break;
            }
            ev = input_rx.recv() => {
                match ev {
                    None => { exit_reason = Some("capture thread ended".to_string()); break; }
                    Some(InputEvent::Key { action, down }) => {
                        let changed = match action {
                            KeyAction::Modifier(bit) => kbd.set_modifier(bit, down),
                            KeyAction::Usage(usage) => {
                                if down {
                                    if !kbd.pressed().contains(&usage) && kbd.is_full() {
                                        eprintln!("[capture] 6KRO limit: key usage 0x{usage:02x} dropped until a slot frees up");
                                    }
                                    kbd.press_usage(usage)
                                } else {
                                    kbd.release_usage(usage)
                                }
                            }
                        };
                        if changed {
                            if let Err(e) = sender.send_kbd(&kbd.report()) {
                                fatal = Some(format!("send failed: {e}"));
                            } else {
                                stats.kbd_reports += 1;
                                if args.trace {
                                    println!("[trace] kbd {} -> {}", describe_action(action, down), bytes_hex(&kbd.report().to_bytes()));
                                }
                            }
                        }
                    }
                    Some(InputEvent::MouseMove { dx, dy }) => {
                        stats.coalesced_moves += 1;
                        let sx = (dx as f64 * args.mouse_scale).round() as i32;
                        let sy = (dy as f64 * args.mouse_scale).round() as i32;
                        coalescer.accumulate(sx, sy, 0, 0);
                    }
                    Some(InputEvent::MouseButtons { mask }) => {
                        stats.button_events += 1;
                        let reports = coalescer.set_buttons(mask);
                        let mut changed = false;
                        for report in reports {
                            changed = true;
                            if let Err(e) = sender.send_mouse(&report) {
                                fatal = Some(format!("send failed: {e}"));
                                break;
                            }
                            stats.mouse_reports += 1;
                            if args.trace {
                                println!("[trace] mouse button -> {}", bytes_hex(&report.to_bytes()));
                            }
                        }
                        if changed {
                            stats.button_changes += 1;
                        }
                    }
                    Some(InputEvent::MouseWheel { wheel, hwheel }) => {
                        stats.wheel_events += 1;
                        coalescer.accumulate(0, 0, wheel, hwheel);
                    }
                    Some(InputEvent::CaptureStopped(reason)) => {
                        exit_reason = Some(reason.unwrap_or_else(|| "capture stopped".to_string()));
                        break;
                    }
                }
            }
            _ = ticker.tick() => {
                if let Some(report) = coalescer.tick() {
                    if let Err(e) = sender.send_mouse(&report) {
                        fatal = Some(format!("send failed: {e}"));
                    } else {
                        stats.mouse_reports += 1;
                        if args.trace {
                            println!("[trace] mouse tick -> {}", bytes_hex(&report.to_bytes()));
                        }
                    }
                }
            }
            ev = client.next_event() => {
                match ev {
                    None => { exit_reason = Some("connection closed".to_string()); break; }
                    Some(ev) => {
                        let was_pong = matches!(ev, ServerEvent::Pong(_));
                        if let Outcome::Closed(reason) = process_server_event(ev, &mut rtt) {
                            exit_reason = Some(format!("connection closed: {reason}"));
                            break;
                        }
                        if was_pong {
                            last_pong = Instant::now();
                        }
                    }
                }
            }
        }

        if let Some(reason) = fatal.take() {
            exit_reason = Some(reason);
            break;
        }
        // The server answers every PING. Six seconds without a PONG means the
        // link is dead in at least one direction; stop and release.
        if last_pong.elapsed() > Duration::from_secs(6) {
            exit_reason = Some("no PONG for 6 s (link lost?)".to_string());
            break;
        }
        if last_report.elapsed() >= Duration::from_secs(5) {
            last_report = Instant::now();
            println!(
                "[capture] t={:.0}s kbd_reports={} mouse_reports={} coalesced_moves={} buttons=0x{:02x} rtt: {}",
                started.elapsed().as_secs_f64(),
                stats.kbd_reports,
                stats.mouse_reports,
                stats.coalesced_moves,
                coalescer.buttons(),
                rtt.summary()
            );
        }
    }

    heartbeat.abort();
    // Stop OS capture first so no further events are queued while releasing.
    session.stop();

    // Mandatory release: flush pending motion, release held buttons/keys,
    // then DEV_CONFIG=0 lets the server neutral-release and destroy devices.
    let mut release_error: Option<anyhow::Error> = None;
    if mouse {
        for report in coalescer.release() {
            if let Err(e) = sender.send_mouse(&report) {
                release_error = Some(e);
                break;
            }
        }
        if release_error.is_none() {
            if let Err(e) = sender.send_mouse(&MouseReport::zero()) {
                release_error = Some(e);
            }
        }
    }
    if release_error.is_none() && keyboard {
        if let Err(e) = sender.send_kbd(&KbdReport::zero()) {
            release_error = Some(e);
        }
    }
    let release_ok = release_error.is_none();
    if release_ok {
        let _ = sender.send_config(0);
    }
    sender.close();
    tokio::time::sleep(Duration::from_millis(120)).await;

    println!(
        "[capture] stopped ({}): kbd_reports={} mouse_reports={} button_changes={} coalesced_moves={} wheel_events={} rtt: {}",
        exit_reason.unwrap_or_else(|| "ok".to_string()),
        stats.kbd_reports,
        stats.mouse_reports,
        stats.button_changes,
        stats.coalesced_moves,
        stats.wheel_events,
        rtt.summary()
    );
    if let Some(err) = release_error {
        bail!("failed to release inputs cleanly: {err}");
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn split_delta_preserves_the_total() {
        assert_eq!(split_delta(80, 4), vec![20, 20, 20, 20]);
        assert_eq!(split_delta(10, 3), vec![3, 3, 4]);
        assert_eq!(split_delta(-10, 3), vec![-3, -3, -4]);
        assert_eq!(split_delta(7, 1), vec![7]);
        assert_eq!(split_delta(5, 7), vec![0, 0, 0, 0, 0, 0, 5]);
        for total in [-81, -80, -7, 0, 7, 80, 81] {
            for steps in 1..=8 {
                let parts = split_delta(total, steps);
                assert_eq!(parts.len(), steps as usize);
                assert_eq!(parts.iter().sum::<i32>(), total);
            }
        }
    }

    #[test]
    fn led_and_action_formatting() {
        assert_eq!(led_text(0), "");
        assert_eq!(led_text(0x02), " [CapsLock]");
        assert_eq!(led_text(0x03), " [NumLock CapsLock]");
        assert_eq!(
            describe_action(KeyAction::Usage(0x04), true),
            "usage 0x04 down"
        );
        assert_eq!(
            describe_action(KeyAction::Modifier(0x02), false),
            "modifier 0x02 up"
        );
        assert_eq!(bytes_hex(&[0x02, 0x00, 0x12]), "02 00 12");
    }
}
