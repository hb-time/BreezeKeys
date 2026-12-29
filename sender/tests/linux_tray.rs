//! End-to-end test of the Linux desktop target: real `wifihid-sender serve`
//! process on a private D-Bus session bus with a mock StatusNotifierWatcher.
//!
//! Verifies:
//!   * registration with `org.kde.StatusNotifierWatcher` (SNI bus name);
//!   * SNI properties (Title/Status/IconPixmap/ToolTip/Menu) and their change
//!     when the real ESP-style client connects (via `hold`), switching the
//!     icon from orange (waiting) to green (connected) and emitting
//!     NewTitle/NewIcon/NewToolTip/NewStatus + dbusmenu LayoutUpdated;
//!   * dbusmenu layout (status line, 显示配对二维码, 复制配对 URI, separator, 退出);
//!   * the QR action writes an SVG whose module matrix equals `qrcode`'s
//!     encoding of the exact pairing URI;
//!   * uinput virtual device lifecycle (appears while a session is active);
//!   * quit action cleanly stops the target.
//!
//! Needs root (to open `/dev/uinput`) and `dbus-daemon`; when not root the
//! test prints a skip notice and returns (run with
//! `wsl -d Debian -u root -- ... cargo test --test linux_tray -- --nocapture`).

#![cfg(target_os = "linux")]

use std::collections::HashMap;
use std::io::{BufRead, BufReader};
use std::process::{Child, Command, Stdio};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use futures_util::StreamExt;
use zbus::zvariant::OwnedValue;
use zbus::{Connection, MessageStream};

const PSK_HEX: &str = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";

type MenuProps = HashMap<String, OwnedValue>;
type MenuNode = (i32, MenuProps, Vec<OwnedValue>);
type Layout = (u32, MenuNode);

struct MockWatcher {
    items: Arc<Mutex<Vec<String>>>,
}

#[zbus::interface(name = "org.kde.StatusNotifierWatcher")]
impl MockWatcher {
    fn register_status_notifier_item(&self, service: String) {
        self.items.lock().unwrap().push(service);
    }

    #[zbus(property)]
    fn registered_status_notifier_items(&self) -> Vec<String> {
        self.items.lock().unwrap().clone()
    }

    #[zbus(property)]
    fn is_status_notifier_host_registered(&self) -> bool {
        true
    }

    #[zbus(property)]
    fn protocol_version(&self) -> i32 {
        0
    }
}

fn uinput_writable() -> bool {
    // Root or a member of the `input` group (udev rule from the .deb/install.sh),
    // not just euid==0: the tray test starts a real target that creates a device.
    std::fs::OpenOptions::new()
        .write(true)
        .open("/dev/uinput")
        .is_ok()
}

struct Logs {
    lines: Arc<Mutex<Vec<String>>>,
}

impl Logs {
    fn spawn(reader: impl std::io::Read + Send + 'static) -> Self {
        let lines = Arc::new(Mutex::new(Vec::new()));
        let sink = Arc::clone(&lines);
        std::thread::spawn(move || {
            let reader = BufReader::new(reader);
            for line in reader.lines().map_while(Result::ok) {
                sink.lock().unwrap().push(line);
            }
        });
        Self { lines }
    }

    fn contains(&self, needle: &str) -> bool {
        self.lines
            .lock()
            .unwrap()
            .iter()
            .any(|l| l.contains(needle))
    }

    fn count(&self, needle: &str) -> usize {
        self.lines
            .lock()
            .unwrap()
            .iter()
            .filter(|l| l.contains(needle))
            .count()
    }

    fn find_line(&self, needle: &str) -> Option<String> {
        self.lines
            .lock()
            .unwrap()
            .iter()
            .find(|l| l.contains(needle))
            .cloned()
    }

    fn join(&self) -> String {
        self.lines.lock().unwrap().join("\n")
    }
}

fn spawn_private_bus() -> (Child, String) {
    let mut child = Command::new("dbus-daemon")
        .args(["--session", "--print-address=1", "--nofork"])
        .stdout(Stdio::piped())
        .stderr(Stdio::null())
        .spawn()
        .expect("spawn dbus-daemon (is dbus-daemon installed?)");
    let stdout = child.stdout.take().unwrap();
    let mut reader = BufReader::new(stdout);
    let mut line = String::new();
    reader.read_line(&mut line).expect("read bus address");
    let addr = line.trim().to_string();
    assert!(addr.starts_with("unix:"), "unexpected bus address: {addr}");
    // Keep draining stdout so the daemon never blocks on a full pipe.
    std::thread::spawn(move || {
        let mut sink = String::new();
        while reader.read_line(&mut sink).map(|n| n > 0).unwrap_or(false) {
            sink.clear();
        }
    });
    (child, addr)
}

fn free_port() -> u16 {
    let l = std::net::TcpListener::bind("127.0.0.1:0").expect("bind ephemeral");
    l.local_addr().unwrap().port()
}

fn kill(child: &mut Child) {
    let _ = child.kill();
    let _ = child.wait();
}

async fn get_layout(conn: &Connection, dest: &str) -> Layout {
    let reply = conn
        .call_method(
            Some(dest),
            "/MenuBar",
            Some("com.canonical.dbusmenu"),
            "GetLayout",
            &(0i32, -1i32, Vec::<String>::new()),
        )
        .await
        .expect("dbusmenu.GetLayout call");
    reply
        .body()
        .deserialize::<Layout>()
        .expect("GetLayout body")
}

fn prop_text(props: &MenuProps, key: &str) -> String {
    props
        .get(key)
        .and_then(|v| <&str>::try_from(v).ok())
        .map(|s| s.to_string())
        .unwrap_or_default()
}

fn children(layout: &Layout) -> Vec<(i32, MenuProps)> {
    layout
        .1
         .2
        .iter()
        .map(|v| {
            let (id, props, _) = <MenuNode>::try_from(v.try_clone().unwrap()).expect("menu child");
            (id, props)
        })
        .collect()
}

fn status_line(layout: &Layout) -> String {
    children(layout)
        .into_iter()
        .find(|(id, _)| *id == 5)
        .map(|(_, props)| prop_text(&props, "label"))
        .unwrap_or_default()
}

async fn get_all_props(
    conn: &Connection,
    dest: &str,
    path: &str,
    iface: &str,
) -> HashMap<String, OwnedValue> {
    let reply = conn
        .call_method(
            Some(dest),
            path,
            Some("org.freedesktop.DBus.Properties"),
            "GetAll",
            &(iface,),
        )
        .await
        .expect("Properties.GetAll call");
    reply
        .body()
        .deserialize::<HashMap<String, OwnedValue>>()
        .expect("GetAll body")
}

fn oval_text(props: &HashMap<String, OwnedValue>, key: &str) -> String {
    props
        .get(key)
        .and_then(|v| <&str>::try_from(v).ok())
        .map(|s| s.to_string())
        .unwrap_or_default()
}

fn icon_pixmaps(props: &HashMap<String, OwnedValue>) -> Vec<(i32, i32, Vec<u8>)> {
    props
        .get("IconPixmap")
        .and_then(|v| <Vec<(i32, i32, Vec<u8>)>>::try_from(v.try_clone().ok()?).ok())
        .unwrap_or_default()
}

fn describe_signal(msg: &zbus::Message) -> Option<String> {
    if msg.header().message_type() != zbus::message::Type::Signal {
        return None;
    }
    let member = msg.header().member()?.to_string();
    if matches!(
        member.as_str(),
        "NameAcquired" | "NameLost" | "NameOwnerChanged" | "PropertiesChanged"
    ) {
        return None;
    }
    let iface = msg
        .header()
        .interface()
        .map(|i| i.to_string())
        .unwrap_or_default();
    let detail = match member.as_str() {
        "LayoutUpdated" => msg
            .body()
            .deserialize::<(u32, i32)>()
            .map(|(r, p)| format!("({r},{p})"))
            .unwrap_or_default(),
        "ItemsPropertiesUpdated" => msg
            .body()
            .deserialize::<(
                Vec<(i32, HashMap<String, OwnedValue>)>,
                Vec<(i32, Vec<String>)>,
            )>()
            .map(|(changed, _)| {
                let ids: Vec<String> = changed.iter().map(|(id, _)| id.to_string()).collect();
                format!("({})", ids.join(","))
            })
            .unwrap_or_default(),
        _ => String::new(),
    };
    Some(format!("{iface}.{member}{detail}"))
}

async fn next_signal(stream: &mut MessageStream, timeout_ms: u64) -> Option<String> {
    let deadline = tokio::time::Instant::now() + Duration::from_millis(timeout_ms);
    loop {
        let remaining = deadline.saturating_duration_since(tokio::time::Instant::now());
        if remaining.is_zero() {
            return None;
        }
        match tokio::time::timeout(remaining, stream.next()).await {
            Ok(Some(Ok(msg))) => {
                if let Some(desc) = describe_signal(&msg) {
                    return Some(desc);
                }
            }
            _ => return None,
        }
    }
}

async fn drain_signals(stream: &mut MessageStream, into: &mut Vec<String>, wait_ms: u64) {
    while let Some(desc) = next_signal(stream, wait_ms).await {
        into.push(desc);
    }
}

async fn wait_layout<F: Fn(&Layout) -> bool>(
    conn: &Connection,
    dest: &str,
    pred: F,
    stream: &mut MessageStream,
    signals: &mut Vec<String>,
    timeout_ms: u64,
) -> Option<Layout> {
    let start = Instant::now();
    loop {
        let layout = get_layout(conn, dest).await;
        if pred(&layout) {
            return Some(layout);
        }
        if start.elapsed() > Duration::from_millis(timeout_ms) {
            return None;
        }
        if let Some(desc) = next_signal(stream, 60).await {
            signals.push(desc);
        }
    }
}

/// Parses the QR module matrix out of the SVG written by the tray action and
/// returns it as `matrix[y][x]`.
fn parse_svg_matrix(svg: &str, module_px: usize, quiet: usize) -> Vec<Vec<bool>> {
    let width_pos = svg.find("width=\"").expect("svg width");
    let rest = &svg[width_pos + 7..];
    let side_px: usize = rest[..rest.find('"').unwrap()]
        .parse()
        .expect("svg width number");
    assert_eq!(
        side_px % module_px,
        0,
        "side must be a multiple of module_px"
    );
    let n = side_px / module_px - 2 * quiet;
    let mut matrix = vec![vec![false; n]; n];
    let d_pos = svg.find(" d=\"").expect("svg path d") + 4;
    let d_rest = &svg[d_pos..];
    let d = &d_rest[..d_rest.find('"').unwrap()];
    let mut runs = 0usize;
    for seg in d.split('z') {
        let seg = seg.trim();
        if seg.is_empty() {
            continue;
        }
        let seg = seg.strip_prefix('M').expect("path segment starts with M");
        let (mx, after_x) = seg.split_once(' ').expect("M x y");
        let x_px: usize = mx.trim().parse().unwrap();
        let hpos = after_x.find('h').expect("segment h");
        let y_px: usize = after_x[..hpos].trim().parse().unwrap();
        let after_h = &after_x[hpos + 1..];
        let vpos = after_h.find('v').expect("segment v");
        let w_px: usize = after_h[..vpos].parse().unwrap();
        let after_v = &after_h[vpos + 1..];
        let h2 = after_v.find('h').expect("segment second h");
        let h_px: usize = after_v[..h2].parse().unwrap();
        assert_eq!(h_px, module_px, "run height must be one module");
        assert_eq!(w_px % module_px, 0);
        assert_eq!(x_px % module_px, 0);
        assert_eq!(y_px % module_px, 0);
        let mx = x_px / module_px - quiet;
        let my = y_px / module_px - quiet;
        for i in 0..w_px / module_px {
            assert!(mx + i < n && my < n, "run outside matrix");
            matrix[my][mx + i] = true;
        }
        runs += 1;
    }
    assert!(runs > 10, "expected many dark runs, got {runs}");
    matrix
}

fn qrcode_matrix(text: &str) -> Vec<Vec<bool>> {
    let code = qrcode::QrCode::new(text.as_bytes()).expect("qrcode encode");
    let n = code.width();
    let colors = code.to_colors();
    (0..n)
        .map(|y| {
            (0..n)
                .map(|x| colors[y * n + x] == qrcode::types::Color::Dark)
                .collect()
        })
        .collect()
}

/// All `event*` nodes backed by a `BreezeKeys Virtual Input` device. Other
/// target instances on this machine (for example the tray app the developer is
/// running) may own devices too, so the test compares counts against a baseline
/// instead of assuming "no device == session ended".
fn breeze_devices() -> Vec<String> {
    let mut found = Vec::new();
    let Ok(entries) = std::fs::read_dir("/sys/class/input") else {
        return found;
    };
    for entry in entries.flatten() {
        let name = entry.file_name().to_string_lossy().to_string();
        if !name.starts_with("event") {
            continue;
        }
        let name_path = entry.path().join("device/name");
        if let Ok(content) = std::fs::read_to_string(&name_path) {
            if content.trim() == "BreezeKeys Virtual Input" {
                found.push(name);
            }
        }
    }
    found
}

fn wait_for<F: Fn() -> bool>(timeout_ms: u64, pred: F) -> bool {
    let start = Instant::now();
    while start.elapsed() < Duration::from_millis(timeout_ms) {
        if pred() {
            return true;
        }
        std::thread::sleep(Duration::from_millis(25));
    }
    pred()
}

#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn linux_tray_sni_menu_qr_and_status_end_to_end() {
    if !uinput_writable() {
        eprintln!(
            "SKIP linux_tray integration test: /dev/uinput not writable \
             (run as root or install the udev rule + join the input group)"
        );
        return;
    }
    let bin = env!("CARGO_BIN_EXE_wifihid-sender");
    // Devices owned by other running targets (e.g. the desktop tray app).
    let baseline_devices = breeze_devices();
    let (mut bus, addr) = spawn_private_bus();

    // Mock StatusNotifierWatcher on the private bus.
    let registered: Arc<Mutex<Vec<String>>> = Arc::new(Mutex::new(Vec::new()));
    let watcher_conn = zbus::connection::Builder::address(addr.as_str())
        .unwrap()
        .name("org.kde.StatusNotifierWatcher")
        .unwrap()
        .serve_at(
            "/StatusNotifierWatcher",
            MockWatcher {
                items: Arc::clone(&registered),
            },
        )
        .unwrap()
        .build()
        .await
        .expect("mock watcher connection");
    // Keep the mock watcher alive for the whole test.
    let _keep_watcher = watcher_conn;

    let port = free_port();
    let runtime_dir = std::env::temp_dir().join(format!("wifihid-p9-test-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&runtime_dir);
    std::fs::create_dir_all(&runtime_dir).unwrap();

    let mut target = Command::new(bin)
        .args([
            "--psk-hex",
            PSK_HEX,
            "serve",
            "--port",
            &port.to_string(),
            "--name",
            "WSL-Target",
            "--no-smooth",
        ])
        .env("DBUS_SESSION_BUS_ADDRESS", &addr)
        .env("XDG_RUNTIME_DIR", &runtime_dir)
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("spawn target");
    let out_logs = Logs::spawn(target.stdout.take().unwrap());
    let err_logs = Logs::spawn(target.stderr.take().unwrap());
    let pid = target.id();
    let expected_bus_name = format!("org.kde.StatusNotifierItem-{pid}-1");

    // 1. SNI registration with the watcher.
    assert!(
        wait_for(6000, || registered.lock().unwrap().iter().any(|s| s == &expected_bus_name)),
        "watcher did not receive RegisterStatusNotifierItem({expected_bus_name}); registered={:?}\nstdout:\n{}\nstderr:\n{}",
        registered.lock().unwrap(),
        out_logs.join(),
        err_logs.join()
    );
    println!("[test] registered with watcher as {expected_bus_name}");
    assert!(
        wait_for(3000, || out_logs
            .contains("[tray] StatusNotifierItem registered")),
        "registration log missing"
    );

    // 2. Waiting state: SNI properties + dbusmenu layout.
    let client_conn = zbus::connection::Builder::address(addr.as_str())
        .unwrap()
        .build()
        .await
        .expect("client connection");
    let rule = zbus::MatchRule::builder()
        .msg_type(zbus::message::Type::Signal)
        .build();
    let mut stream = MessageStream::for_match_rule(rule, &client_conn, Some(256))
        .await
        .expect("signal stream");
    let mut signals: Vec<String> = Vec::new();

    let waiting = wait_layout(
        &client_conn,
        &expected_bus_name,
        |l| {
            status_line(l).contains("已配对 · 等待连接")
                && status_line(l).contains(&format!(":{port}"))
        },
        &mut stream,
        &mut signals,
        6000,
    )
    .await;
    let waiting = waiting.unwrap_or_else(|| {
        panic!(
            "target never reached listening/waiting state\nstdout:\n{}\nstderr:\n{}",
            out_logs.join(),
            err_logs.join()
        )
    });
    // The startup log carries only the endpoint + masked PSK fingerprint; the
    // test reconstructs the pairing URI from its known PSK/port and the
    // advertised LAN address (the same value `initial_status()` stores).
    let endpoint_line = out_logs
        .find_line("endpoint ")
        .expect("startup log with pairing endpoint");
    let endpoint = endpoint_line.split("endpoint ").nth(1).unwrap().trim();
    let ip = endpoint
        .rsplit_once(':')
        .map(|(ip, _)| ip)
        .expect("endpoint host:port");
    let ip = if ip == "0.0.0.0" { "127.0.0.1" } else { ip };
    let uri = format!("wifihid://{ip}:{port}/?psk={PSK_HEX}&bus=virtual&enc=1");
    println!("[test] pairing URI reconstructed from endpoint: {uri}");

    let props = get_all_props(
        &client_conn,
        &expected_bus_name,
        "/StatusNotifierItem",
        "org.kde.StatusNotifierItem",
    )
    .await;
    assert_eq!(oval_text(&props, "Category"), "ApplicationStatus");
    assert_eq!(oval_text(&props, "Id"), "wifihid-target");
    assert_eq!(oval_text(&props, "Status"), "Active");
    // Spec: `Menu` is an object path (`o`), not a string — a string makes the
    // GNOME AppIndicator extension ignore the menu ("expected type o").
    let menu_path = zbus::zvariant::OwnedObjectPath::try_from(
        props
            .get("Menu")
            .expect("Menu property")
            .try_clone()
            .unwrap(),
    )
    .expect("Menu is an object path");
    assert_eq!(menu_path.as_str(), "/MenuBar");
    let title = oval_text(&props, "Title");
    assert!(
        title.contains("WSL-Target") && title.contains("已配对 · 等待连接"),
        "Title: {title}"
    );
    let pix_wait = icon_pixmaps(&props);
    assert_eq!(pix_wait.len(), 6, "icon pixmap sizes");
    assert_eq!(
        pix_wait.iter().map(|p| p.0).collect::<Vec<_>>(),
        vec![16, 22, 24, 32, 48, 64]
    );
    for (w, h, data) in &pix_wait {
        assert_eq!(w, h);
        assert_eq!(
            data.len(),
            (*w as usize) * (*h as usize) * 4,
            "ARGB32 data size"
        );
    }
    let (tip_icon, tip_pix, tip_title, tip_desc) =
        <(String, Vec<(i32, i32, Vec<u8>)>, String, String)>::try_from(
            props.get("ToolTip").expect("ToolTip").try_clone().unwrap(),
        )
        .expect("ToolTip tuple");
    assert!(tip_icon.is_empty());
    assert_eq!(tip_pix.len(), 6);
    assert!(tip_title.contains("WSL-Target"));
    assert!(
        tip_desc.contains("已配对 · 等待连接") && tip_desc.contains(&format!(":{port}")),
        "tooltip: {tip_desc}"
    );
    assert!(!<bool>::try_from(props.get("ItemIsMenu").unwrap().try_clone().unwrap()).unwrap());

    let menu_children = children(&waiting);
    let ids: Vec<i32> = menu_children.iter().map(|(id, _)| *id).collect();
    assert_eq!(ids, vec![5, 7, 8, 1, 2, 6, 3, 4]);
    let label = |id: i32| {
        menu_children
            .iter()
            .find(|(i, _)| *i == id)
            .map(|(_, p)| prop_text(p, "label"))
            .unwrap_or_default()
    };
    assert_eq!(label(1), "显示配对二维码");
    assert_eq!(label(2), "复制配对 URI");
    assert_eq!(label(6), "打开状态/日志（监听地址、连接、错误）");
    assert_eq!(label(4), "退出");
    assert_eq!(label(3), "");
    let sep = menu_children.iter().find(|(i, _)| *i == 3).unwrap();
    assert_eq!(prop_text(&sep.1, "type"), "separator");
    assert!(status_line(&waiting).contains("已配对 · 等待连接"));
    println!(
        "[test] waiting state verified: title={title:?} status=Active pixmaps=6 menu ids={ids:?}"
    );
    println!("[test] waiting status line: {}", status_line(&waiting));

    // 3. Connect a real client (`hold --seconds 3`) → tray switches to connected.
    signals.clear();
    let mut client = Command::new(bin)
        .args([
            "--uri",
            &uri,
            "hold",
            "--seconds",
            "3",
            "--config",
            "3",
            "--ping-ms",
            "250",
        ])
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("spawn hold client");
    let client_logs = Logs::spawn(client.stdout.take().unwrap());
    let client_err = Logs::spawn(client.stderr.take().unwrap());

    let connected = wait_layout(
        &client_conn,
        &expected_bus_name,
        |l| {
            let s = status_line(l);
            s.contains("已连接") && s.contains("ChaCha20") && s.contains("键盘+鼠标")
        },
        &mut stream,
        &mut signals,
        6000,
    )
    .await;
    let connected = match connected {
        Some(l) => l,
        None => panic!(
            "tray never showed connected session\nstdout:\n{}\nstderr:\n{}\nclient:\n{}\n{}",
            out_logs.join(),
            err_logs.join(),
            client_logs.join(),
            client_err.join()
        ),
    };
    drain_signals(&mut stream, &mut signals, 250).await;
    println!("[test] connected status line: {}", status_line(&connected));

    let props = get_all_props(
        &client_conn,
        &expected_bus_name,
        "/StatusNotifierItem",
        "org.kde.StatusNotifierItem",
    )
    .await;
    assert_eq!(oval_text(&props, "Status"), "Active");
    let title = oval_text(&props, "Title");
    assert!(title.contains("已连接"), "Title: {title}");
    let pix_conn = icon_pixmaps(&props);
    assert_ne!(
        pix_conn, pix_wait,
        "connected icon must differ from waiting icon"
    );
    // Waiting badge was orange (#FF8000 → ARGB FF FF 80 00); connected is
    // green (#10B981 → ARGB FF 10 B9 81). Find those pixels in the 48px icon.
    let has_argb = |pix: &[(i32, i32, Vec<u8>)], argb: [u8; 4]| -> bool {
        pix.last().unwrap().2.chunks_exact(4).any(|p| p == argb)
    };
    assert!(
        has_argb(&pix_wait, [0xFF, 0xFF, 0x80, 0x00]),
        "orange badge in waiting icon"
    );
    assert!(
        has_argb(&pix_conn, [0xFF, 0x10, 0xB9, 0x81]),
        "green badge in connected icon"
    );
    let (_, _, _, tip_desc) = <(String, Vec<(i32, i32, Vec<u8>)>, String, String)>::try_from(
        props.get("ToolTip").expect("ToolTip").try_clone().unwrap(),
    )
    .unwrap();
    assert!(
        tip_desc.contains("已连接") && tip_desc.contains("ChaCha20"),
        "tooltip: {tip_desc}"
    );

    // Signals emitted during the transition.
    println!("[test] signals: {signals:?}");
    assert!(
        signals
            .iter()
            .any(|s| s == "org.kde.StatusNotifierItem.NewTitle"),
        "NewTitle missing: {signals:?}"
    );
    assert!(
        signals
            .iter()
            .any(|s| s == "org.kde.StatusNotifierItem.NewToolTip"),
        "NewToolTip missing: {signals:?}"
    );
    assert!(
        signals
            .iter()
            .any(|s| s == "org.kde.StatusNotifierItem.NewIcon"),
        "NewIcon missing: {signals:?}"
    );
    assert!(
        signals
            .iter()
            .any(|s| s == "org.kde.StatusNotifierItem.NewStatus"),
        "NewStatus missing: {signals:?}"
    );
    assert!(
        signals
            .iter()
            .any(|s| s.starts_with("com.canonical.dbusmenu.LayoutUpdated(")),
        "LayoutUpdated missing: {signals:?}"
    );
    // GNOME's AppIndicator client only fetches labels for new items, so the
    // status row must be refreshed through `ItemsPropertiesUpdated` (item 5).
    assert!(
        signals
            .iter()
            .any(|s| s == "com.canonical.dbusmenu.ItemsPropertiesUpdated(5)"),
        "ItemsPropertiesUpdated(5) missing: {signals:?}"
    );

    // The session creates exactly one new device next to any baseline ones.
    let new_device = wait_for(6000, || breeze_devices().len() > baseline_devices.len())
        .then(|| {
            breeze_devices()
                .into_iter()
                .find(|d| !baseline_devices.contains(d))
        })
        .flatten();
    let event_node = new_device;
    assert!(
        event_node.is_some(),
        "BreezeKeys Virtual Input device for this session not found in /sys/class/input"
    );
    let caps = std::fs::read_to_string(format!(
        "/sys/class/input/{}/device/capabilities/key",
        event_node.as_deref().unwrap()
    ))
    .unwrap_or_default();
    assert!(
        caps.split_whitespace().count() >= 2,
        "key capabilities: {caps:?}"
    );
    println!(
        "[test] uinput device: {} (key caps words={})",
        event_node.unwrap(),
        caps.split_whitespace().count()
    );

    // 4. hold ends → back to waiting; client must have succeeded.
    let status = tokio::task::spawn_blocking(move || client.wait())
        .await
        .unwrap()
        .expect("wait client");
    assert!(
        status.success(),
        "hold client failed: {}",
        client_err.join()
    );
    assert!(
        wait_for(4000, || breeze_devices().len() <= baseline_devices.len()),
        "uinput device still present after session ended"
    );
    assert!(
        client_logs.contains("hold"),
        "client output:\n{}",
        client_logs.join()
    );

    let waiting_again = wait_layout(
        &client_conn,
        &expected_bus_name,
        |l| status_line(l).contains("已配对 · 等待连接"),
        &mut stream,
        &mut signals,
        5000,
    )
    .await;
    assert!(
        waiting_again.is_some(),
        "tray did not return to waiting after disconnect"
    );
    drain_signals(&mut stream, &mut signals, 200).await;
    let props = get_all_props(
        &client_conn,
        &expected_bus_name,
        "/StatusNotifierItem",
        "org.kde.StatusNotifierItem",
    )
    .await;
    assert_eq!(oval_text(&props, "Status"), "Active");
    assert_eq!(icon_pixmaps(&props), pix_wait, "waiting icon restored");
    assert!(
        signals
            .iter()
            .any(|s| s == "org.kde.StatusNotifierItem.NewStatus"),
        "waiting NewStatus missing: {signals:?}"
    );
    println!("[test] disconnect handled: status=Active, icon restored, signals={signals:?}");

    // 5. QR action (SNI Activate): SVG matrix equals the QR encoding of the URI.
    let svg_path = runtime_dir.join(format!("wifihid-pairing-qr-{pid}.svg"));
    let _ = std::fs::remove_file(&svg_path);
    client_conn
        .call_method(
            Some(expected_bus_name.as_str()),
            "/StatusNotifierItem",
            Some("org.kde.StatusNotifierItem"),
            "Activate",
            &(0i32, 0i32),
        )
        .await
        .expect("SNI Activate");
    assert!(
        wait_for(2000, || out_logs.contains("[tray] pairing QR SVG:")),
        "QR action log missing:\n{}",
        out_logs.join()
    );
    let svg = std::fs::read_to_string(&svg_path).expect("pairing SVG written");
    assert!(svg.contains("<svg ") && svg.contains("fill=\"#ffffff\""));
    let svg_matrix = parse_svg_matrix(&svg, 8, 4);
    let expected_matrix = qrcode_matrix(&uri);
    assert_eq!(svg_matrix.len(), expected_matrix.len(), "QR version size");
    assert_eq!(
        svg_matrix, expected_matrix,
        "SVG QR matrix must equal qrcode(URI)"
    );
    let psk = wifihid_sender::uri::parse_psk_hex(PSK_HEX).expect("test PSK hex");
    let fp = wifihid_sender::target::psk_fingerprint(&psk);
    assert!(
        out_logs.contains("[tray] pairing QR ready on")
            && out_logs.contains(&format!(":{port} (PSK {fp})")),
        "QR action log must name the endpoint + masked PSK only"
    );
    println!(
        "[test] QR SVG verified: {} modules, matrix equals QR encode of URI ({} bytes)",
        svg_matrix.len(),
        uri.len()
    );

    // 6. dbusmenu 复制配对 URI event. The URI must never be printed to logs;
    // success is reported as "copied to clipboard", and a missing tool goes to
    // stderr.
    client_conn
        .call_method(
            Some(expected_bus_name.as_str()),
            "/MenuBar",
            Some("com.canonical.dbusmenu"),
            "Event",
            &(2i32, "clicked", OwnedValue::from(0i32), 0u32),
        )
        .await
        .expect("dbusmenu Event(copy)");
    assert!(
        wait_for(4000, || out_logs.contains("copied to clipboard")
            || err_logs.contains("no clipboard tool")),
        "copy outcome log missing\nstdout:\n{}\nstderr:\n{}",
        out_logs.join(),
        err_logs.join()
    );
    assert!(
        !out_logs.contains("pairing URI:"),
        "copy action must not print the key-bearing URI"
    );

    // 7. dbusmenu 显示配对二维码 event recreates the SVG.
    std::fs::remove_file(&svg_path).expect("remove svg");
    client_conn
        .call_method(
            Some(expected_bus_name.as_str()),
            "/MenuBar",
            Some("com.canonical.dbusmenu"),
            "Event",
            &(1i32, "clicked", OwnedValue::from(0i32), 0u32),
        )
        .await
        .expect("dbusmenu Event(show qr)");
    assert!(
        wait_for(2000, || svg_path.exists()),
        "Event(show qr) did not rewrite SVG"
    );

    // 7b. dbusmenu 打开状态/日志 event.
    client_conn
        .call_method(
            Some(expected_bus_name.as_str()),
            "/MenuBar",
            Some("com.canonical.dbusmenu"),
            "Event",
            &(6i32, "clicked", OwnedValue::from(0i32), 0u32),
        )
        .await
        .expect("dbusmenu Event(open log)");
    assert!(
        wait_for(2000, || out_logs.contains("[tray] opening state/log")),
        "open-log action log missing\nstdout:\n{}",
        out_logs.join()
    );
    println!("[test] menu events verified: copy URI + show QR (SVG recreated) + open log");

    // 7c. Rapid repeated "show QR" activations (double/triple click): every
    // click must rewrite the *same* SVG path (so the viewer activates one
    // window instead of stacking new files) and the target must stay serving.
    let svg_before = std::fs::read(&svg_path).expect("read svg before rapid clicks");
    let qr_lines_before = out_logs.count("[tray] pairing QR ready on");
    for _ in 0..3 {
        client_conn
            .call_method(
                Some(expected_bus_name.as_str()),
                "/MenuBar",
                Some("com.canonical.dbusmenu"),
                "Event",
                &(1i32, "clicked", OwnedValue::from(0i32), 0u32),
            )
            .await
            .expect("rapid dbusmenu Event(show qr)");
    }
    assert!(
        wait_for(2000, || out_logs.count("[tray] pairing QR ready on")
            >= qr_lines_before + 3),
        "rapid QR clicks were not all handled\nstdout:\n{}",
        out_logs.join()
    );
    let svg_after = std::fs::read(&svg_path).expect("read svg after rapid clicks");
    assert_eq!(
        svg_before, svg_after,
        "repeated activations must rewrite the same SVG (one window, not new files)"
    );
    let still_serving = get_layout(&client_conn, &expected_bus_name).await;
    assert!(
        status_line(&still_serving).contains("已配对")
            || status_line(&still_serving).contains("已连接"),
        "target stopped serving after rapid clicks: {}",
        status_line(&still_serving)
    );
    println!("[test] rapid QR activations: 3 clicks on the same SVG, target still serving");

    // 7d. Security regression: no plaintext PSK / pairing URI in stdout or
    // stderr, even after QR/copy actions.
    let combined = format!("{}\n{}", out_logs.join(), err_logs.join());
    assert!(
        !combined.contains(PSK_HEX),
        "logs leaked the plaintext PSK:\n{combined}"
    );
    assert!(
        !combined.contains("wifihid://"),
        "logs leaked the pairing URI:\n{combined}"
    );

    // 8. dbusmenu 退出 event stops the target cleanly.
    client_conn
        .call_method(
            Some(expected_bus_name.as_str()),
            "/MenuBar",
            Some("com.canonical.dbusmenu"),
            "Event",
            &(4i32, "clicked", OwnedValue::from(0i32), 0u32),
        )
        .await
        .expect("dbusmenu Event(quit)");
    let start = Instant::now();
    let status = loop {
        match target.try_wait() {
            Ok(Some(st)) => break Some(st),
            Ok(None) if start.elapsed() > Duration::from_secs(6) => break None,
            _ => tokio::time::sleep(Duration::from_millis(50)).await,
        }
    };
    match status {
        Some(st) => {
            assert!(
                st.success(),
                "target exit status: {st:?}\nstderr:\n{}",
                err_logs.join()
            );
            assert!(
                out_logs.contains("[tray] quit requested from tray menu"),
                "quit log missing"
            );
            println!("[test] quit from tray menu: target exited cleanly ({st})");
        }
        None => {
            kill(&mut target);
            panic!(
                "target did not exit after quit event\nstdout:\n{}\nstderr:\n{}",
                out_logs.join(),
                err_logs.join()
            );
        }
    }
    kill(&mut bus);
    let _ = std::fs::remove_dir_all(&runtime_dir);
}
