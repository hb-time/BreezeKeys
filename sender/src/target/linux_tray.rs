//! Linux system tray for the PC target: a pure-Rust StatusNotifierItem (SNI)
//! + `com.canonical.dbusmenu` service over the session D-Bus (no GTK/Qt), so it
//! works with KDE Plasma, GNOME (AppIndicator extension), Xfce, Cinnamon, etc.
//!
//!  * SNI object `/StatusNotifierItem` (bus name `org.kde.StatusNotifierItem-<pid>-1`)
//!    registered with `org.kde.StatusNotifierWatcher`:
//!      - Title / ToolTip show target name, listen address and live session
//!        state (encrypted/plaintext, keyboard/mouse);
//!      - IconPixmap is rendered in-process (orange dot = waiting for pairing,
//!        green dot = connected) and `NewIcon`/`NewTitle`/`NewToolTip`/
//!        `NewStatus` are emitted whenever the state changes;
//!      - Activate (left click) shows the pairing QR, SecondaryActivate copies
//!        the pairing URI.
//!  * Menu object `/MenuBar` (`com.canonical.dbusmenu`):
//!      - status line, 「显示配对二维码」, 「复制配对 URI」, 「退出」;
//!      - clicking an item arrives via `Event` and runs the action;
//!      - `LayoutUpdated` is emitted on every status change.
//!  * 「显示配对二维码」 writes a crisp SVG to `$XDG_RUNTIME_DIR` (or temp),
//!    opens it with `xdg-open` (or `gio open`) and prints a terminal QR + URI
//!    to the console as a fallback.
//!  * 「复制配对 URI」 copies with `wl-copy` / `xclip` / `xsel` (whichever is
//!    installed) and always prints the URI to the console.

use std::collections::HashMap;
use std::io::Write;
use std::path::PathBuf;
use std::process::{Command, Stdio};
use std::sync::{mpsc as std_mpsc, Arc};
use std::time::Duration;

use anyhow::{anyhow, bail, Result};
use tokio::sync::watch;
use zbus::zvariant::{OwnedValue, Value};
use zbus::Connection;

use super::icon;
use super::qr;
use super::{TargetShared, TargetStatus, TargetUi};

const SNI_IFACE: &str = "org.kde.StatusNotifierItem";
const SNI_PATH: &str = "/StatusNotifierItem";
const MENU_IFACE: &str = "com.canonical.dbusmenu";
const MENU_PATH: &str = "/MenuBar";
const WATCHER_SERVICE: &str = "org.kde.StatusNotifierWatcher";
const WATCHER_PATH: &str = "/StatusNotifierWatcher";

const MENU_ITEM_STATUS: i32 = 5;
const MENU_ITEM_SHOW_QR: i32 = 1;
const MENU_ITEM_COPY_URI: i32 = 2;
const MENU_ITEM_SEPARATOR: i32 = 3;
const MENU_ITEM_QUIT: i32 = 4;

type MenuProps = HashMap<String, OwnedValue>;
/// `(id, properties, children)` — children are variants holding nested nodes.
type MenuNode = (i32, MenuProps, Vec<OwnedValue>);

fn oval(value: impl Into<Value<'static>>) -> OwnedValue {
    OwnedValue::try_from(value.into()).expect("OwnedValue conversion")
}

fn icon_pixmaps(connected: bool) -> Vec<(i32, i32, Vec<u8>)> {
    [22u32, 32, 48]
        .iter()
        .map(|&size| {
            let rgba = icon::render_rgba(size, connected);
            (size as i32, size as i32, icon::to_argb32_be(&rgba))
        })
        .collect()
}

fn title_of(status: &TargetStatus) -> String {
    format!(
        "BreezeKeys {} · {}",
        status.name,
        if status.connected() {
            "已连接"
        } else {
            "等待配对"
        }
    )
}

fn status_label(status: &TargetStatus) -> String {
    if let Some(s) = status.sessions.first() {
        let enc = if s.encrypted {
            "ChaCha20 加密"
        } else {
            "明文"
        };
        let io = match (s.kbd, s.mouse) {
            (true, true) => "键盘+鼠标",
            (true, false) => "键盘",
            (false, true) => "鼠标",
            (false, false) => "待配置",
        };
        let more = if status.sessions.len() > 1 {
            format!(" 等{}个会话", status.sessions.len())
        } else {
            String::new()
        };
        format!("状态：已连接 {}{more} · {enc} · {io}", s.peer)
    } else if status.listening {
        format!(
            "状态：等待配对 · 监听 {}:{}",
            status.ip.as_deref().unwrap_or("0.0.0.0"),
            status.port
        )
    } else {
        "状态：未监听 · 启动中…".to_string()
    }
}

// ---------------------------------------------------------------------------
// StatusNotifierItem
// ---------------------------------------------------------------------------

struct SniItem {
    shared: Arc<TargetShared>,
}

#[zbus::interface(name = "org.kde.StatusNotifierItem")]
impl SniItem {
    /// Tray host asked for the context menu at (x, y). The menu itself is
    /// exported at `/MenuBar` via dbusmenu, which hosts read through `Menu`.
    #[zbus(name = "ContextMenu")]
    fn context_menu(&self, _x: i32, _y: i32) {}

    /// Left click on the tray icon: show the pairing QR code.
    #[zbus(name = "Activate")]
    fn activate(&self, _x: i32, _y: i32) {
        open_qr(&self.shared);
    }

    /// Middle click: copy the pairing URI.
    #[zbus(name = "SecondaryActivate")]
    fn secondary_activate(&self, _x: i32, _y: i32) {
        copy_uri(&self.shared);
    }

    #[zbus(name = "Scroll")]
    fn scroll(&self, _delta: i32, _orientation: String) {}

    #[zbus(property(emits_changed_signal = "false"))]
    fn category(&self) -> String {
        "ApplicationStatus".to_string()
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn id(&self) -> String {
        "wifihid-target".to_string()
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn title(&self) -> String {
        title_of(&self.shared.snapshot())
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn status(&self) -> String {
        if self.shared.snapshot().connected() {
            "Active".to_string()
        } else {
            "Passive".to_string()
        }
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn window_id(&self) -> i32 {
        0
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn icon_name(&self) -> String {
        // No theme icon dependency: pixmaps are rendered in-process.
        String::new()
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn icon_pixmap(&self) -> Vec<(i32, i32, Vec<u8>)> {
        icon_pixmaps(self.shared.snapshot().connected())
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn overlay_icon_name(&self) -> String {
        String::new()
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn overlay_icon_pixmap(&self) -> Vec<(i32, i32, Vec<u8>)> {
        Vec::new()
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn attention_icon_name(&self) -> String {
        String::new()
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn attention_icon_pixmap(&self) -> Vec<(i32, i32, Vec<u8>)> {
        Vec::new()
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn attention_movie_name(&self) -> String {
        String::new()
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn tool_tip(&self) -> (String, Vec<(i32, i32, Vec<u8>)>, String, String) {
        let status = self.shared.snapshot();
        (
            String::new(),
            icon_pixmaps(status.connected()),
            title_of(&status),
            status.tooltip(),
        )
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn item_is_menu(&self) -> bool {
        false
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn menu(&self) -> String {
        MENU_PATH.to_string()
    }
}

// ---------------------------------------------------------------------------
// com.canonical.dbusmenu
// ---------------------------------------------------------------------------

struct MenuIface {
    shared: Arc<TargetShared>,
    revision: u32,
}

fn menu_props(item_id: i32, status: &TargetStatus) -> MenuProps {
    let mut props: MenuProps = HashMap::new();
    match item_id {
        MENU_ITEM_STATUS => {
            props.insert("label".into(), oval(status_label(status)));
            props.insert("enabled".into(), oval(false));
            props.insert("visible".into(), oval(true));
        }
        MENU_ITEM_SHOW_QR => {
            props.insert("label".into(), oval("显示配对二维码".to_string()));
            props.insert("enabled".into(), oval(true));
            props.insert("visible".into(), oval(true));
        }
        MENU_ITEM_COPY_URI => {
            props.insert("label".into(), oval("复制配对 URI".to_string()));
            props.insert("enabled".into(), oval(true));
            props.insert("visible".into(), oval(true));
        }
        MENU_ITEM_SEPARATOR => {
            props.insert("type".into(), oval("separator".to_string()));
            props.insert("visible".into(), oval(true));
        }
        MENU_ITEM_QUIT => {
            props.insert("label".into(), oval("退出 BreezeKeys 目标端".to_string()));
            props.insert("enabled".into(), oval(true));
            props.insert("visible".into(), oval(true));
        }
        _ => {}
    }
    if !props.is_empty() && item_id != MENU_ITEM_SEPARATOR {
        props.insert("type".into(), oval("standard".to_string()));
    }
    props
}

fn filter_props(props: MenuProps, property_names: &[String]) -> MenuProps {
    if property_names.is_empty() {
        props
    } else {
        props
            .into_iter()
            .filter(|(k, _)| property_names.iter().any(|want| want == k))
            .collect()
    }
}

fn child_node(item_id: i32, status: &TargetStatus, property_names: &[String]) -> OwnedValue {
    let node: MenuNode = (
        item_id,
        filter_props(menu_props(item_id, status), property_names),
        Vec::new(),
    );
    oval(node)
}

#[zbus::interface(name = "com.canonical.dbusmenu")]
impl MenuIface {
    #[zbus(property(emits_changed_signal = "false"))]
    fn version(&self) -> u32 {
        3
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn text_direction(&self) -> String {
        "ltr".to_string()
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn status(&self) -> String {
        "normal".to_string()
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn icon_theme_path(&self) -> String {
        String::new()
    }

    #[zbus(name = "GetLayout")]
    fn get_layout(
        &self,
        parent_id: i32,
        recursion_depth: i32,
        property_names: Vec<String>,
    ) -> (u32, MenuNode) {
        let status = self.shared.snapshot();
        let children: Vec<i32> = if parent_id != 0
            && parent_id != MENU_ITEM_STATUS
            && parent_id != MENU_ITEM_SHOW_QR
            && parent_id != MENU_ITEM_COPY_URI
            && parent_id != MENU_ITEM_SEPARATOR
            && parent_id != MENU_ITEM_QUIT
        {
            Vec::new()
        } else if parent_id == 0 {
            vec![
                MENU_ITEM_STATUS,
                MENU_ITEM_SHOW_QR,
                MENU_ITEM_COPY_URI,
                MENU_ITEM_SEPARATOR,
                MENU_ITEM_QUIT,
            ]
        } else {
            Vec::new()
        };

        let props = if parent_id == 0 {
            let mut p: MenuProps = HashMap::new();
            if property_names.is_empty() || property_names.iter().any(|n| n == "children-display") {
                p.insert("children-display".into(), oval("submenu".to_string()));
            }
            p
        } else {
            filter_props(menu_props(parent_id, &status), &property_names)
        };

        let child_variants: Vec<OwnedValue> = if recursion_depth != 0 && parent_id == 0 {
            children
                .iter()
                .map(|&id| child_node(id, &status, &property_names))
                .collect()
        } else {
            Vec::new()
        };

        (self.revision, (parent_id, props, child_variants))
    }

    #[zbus(name = "GetGroupProperties")]
    fn get_group_properties(
        &self,
        ids: Vec<i32>,
        property_names: Vec<String>,
    ) -> Vec<(i32, MenuProps)> {
        let status = self.shared.snapshot();
        let wanted: Vec<i32> = if ids.is_empty() {
            vec![
                MENU_ITEM_STATUS,
                MENU_ITEM_SHOW_QR,
                MENU_ITEM_COPY_URI,
                MENU_ITEM_SEPARATOR,
                MENU_ITEM_QUIT,
            ]
        } else {
            ids
        };
        wanted
            .into_iter()
            .map(|id| (id, filter_props(menu_props(id, &status), &property_names)))
            .collect()
    }

    #[zbus(name = "GetProperty")]
    fn get_property(&self, id: i32, name: String) -> OwnedValue {
        let status = self.shared.snapshot();
        menu_props(id, &status)
            .remove(&name)
            .unwrap_or_else(|| oval(String::new()))
    }

    #[zbus(name = "Event")]
    fn event(&mut self, id: i32, event_id: String, _data: OwnedValue, _timestamp: u32) {
        if event_id != "clicked" {
            return;
        }
        match id {
            MENU_ITEM_SHOW_QR => open_qr(&self.shared),
            MENU_ITEM_COPY_URI => copy_uri(&self.shared),
            MENU_ITEM_QUIT => {
                println!("[tray] quit requested from tray menu");
                self.shared.request_shutdown();
            }
            _ => {}
        }
    }

    #[zbus(name = "AboutToShow")]
    fn about_to_show(&self, _id: i32) -> Vec<i32> {
        // Every property is always up to date in this implementation.
        Vec::new()
    }

    #[zbus(name = "AboutToShowGroup")]
    fn about_to_show_group(&self, _ids: Vec<i32>) -> (Vec<i32>, Vec<i32>) {
        (Vec::new(), Vec::new())
    }
}

// ---------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------

fn qr_svg_path() -> PathBuf {
    let base = std::env::var_os("XDG_RUNTIME_DIR")
        .map(PathBuf::from)
        .unwrap_or_else(std::env::temp_dir);
    base.join(format!("wifihid-pairing-qr-{}.svg", std::process::id()))
}

/// Prints the pairing QR to the console, writes it as SVG and opens it with
/// the desktop's default viewer (xdg-open / gio open).
pub fn open_qr(shared: &Arc<TargetShared>) {
    let status = shared.snapshot();
    let matrix = match qr::encode(&status.uri) {
        Ok(m) => m,
        Err(e) => {
            eprintln!("[tray] QR encode failed: {e}");
            return;
        }
    };
    println!("[tray] pairing URI: {}", status.uri);
    println!("{}", matrix.render_terminal(2));

    let path = qr_svg_path();
    match std::fs::write(&path, matrix.render_svg(8, 4)) {
        Ok(()) => println!("[tray] pairing QR SVG: {}", path.display()),
        Err(e) => {
            eprintln!("[tray] cannot write {}: {e}", path.display());
            return;
        }
    }

    for (opener, pre_args) in [("xdg-open", &[][..]), ("gio", &["open"][..])] {
        let mut cmd = Command::new(opener);
        cmd.args(pre_args)
            .arg(&path)
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null());
        match cmd.spawn() {
            Ok(mut child) => {
                println!("[tray] opened pairing QR with {opener}");
                std::thread::spawn(move || {
                    let _ = child.wait();
                });
                return;
            }
            Err(_) => continue,
        }
    }
    println!(
        "[tray] no xdg-open/gio found; open {} manually or scan the terminal QR above",
        path.display()
    );
}

/// Copies the pairing URI to the Wayland/X11 clipboard and prints it.
pub fn copy_uri(shared: &Arc<TargetShared>) {
    let uri = shared.snapshot().uri;
    println!("[tray] pairing URI: {uri}");
    let uri_for_thread = uri.clone();
    std::thread::spawn(move || {
        let tools: [(&str, &[&str]); 3] = [
            ("wl-copy", &[]),
            ("xclip", &["-selection", "clipboard"]),
            ("xsel", &["--clipboard", "--input"]),
        ];
        for (tool, args) in tools {
            let mut child = match Command::new(tool)
                .args(args)
                .stdin(Stdio::piped())
                .stdout(Stdio::null())
                .stderr(Stdio::null())
                .spawn()
            {
                Ok(c) => c,
                Err(_) => continue,
            };
            if let Some(mut stdin) = child.stdin.take() {
                let _ = stdin.write_all(uri_for_thread.as_bytes());
            }
            match child.wait() {
                Ok(st) if st.success() => {
                    println!("[tray] pairing URI copied to clipboard via {tool}");
                    return;
                }
                _ => continue,
            }
        }
        eprintln!("[tray] no clipboard tool (wl-copy/xclip/xsel) available; URI printed above");
    });
}

// ---------------------------------------------------------------------------
// Tray task / UI handle
// ---------------------------------------------------------------------------

/// Handle returned to the receiver; `refresh` is non-blocking.
pub struct LinuxTrayUi {
    tx: watch::Sender<TargetStatus>,
}

impl TargetUi for LinuxTrayUi {
    fn refresh(&self, status: &TargetStatus) {
        let _ = self.tx.send(status.clone());
    }
}

fn bus_name() -> String {
    format!("org.kde.StatusNotifierItem-{}-1", std::process::id())
}

/// Spawns the tray thread (own current-thread tokio runtime + D-Bus
/// connection) and waits until the SNI/menu objects are exported and the
/// watcher registration has been attempted.
pub fn spawn(shared: Arc<TargetShared>) -> Result<Arc<LinuxTrayUi>> {
    let (tx, rx) = watch::channel(shared.snapshot());
    let (ready_tx, ready_rx) = std_mpsc::channel::<Result<(), String>>();
    let thread_shared = Arc::clone(&shared);
    std::thread::Builder::new()
        .name("wifihid-tray".into())
        .spawn(move || {
            let rt = match tokio::runtime::Builder::new_current_thread()
                .enable_all()
                .build()
            {
                Ok(rt) => rt,
                Err(e) => {
                    let _ = ready_tx.send(Err(format!("tray runtime: {e}")));
                    return;
                }
            };
            rt.block_on(async move {
                if let Err(e) = run_tray(thread_shared, rx, ready_tx.clone()).await {
                    let _ = ready_tx.send(Err(format!("{e:#}")));
                }
            });
        })
        .map_err(|e| anyhow!("spawn tray thread: {e}"))?;

    match ready_rx.recv_timeout(Duration::from_secs(5)) {
        Ok(Ok(())) => Ok(Arc::new(LinuxTrayUi { tx })),
        Ok(Err(e)) => bail!("{e}"),
        Err(_) => bail!("Linux tray did not become ready in time"),
    }
}

async fn run_tray(
    shared: Arc<TargetShared>,
    mut rx: watch::Receiver<TargetStatus>,
    ready: std_mpsc::Sender<Result<(), String>>,
) -> Result<()> {
    let name = bus_name();
    let conn = zbus::connection::Builder::session()
        .map_err(|e| anyhow!("D-Bus session bus unavailable: {e}"))?
        .name(name.clone())
        .map_err(|e| anyhow!("request tray bus name {name}: {e}"))?
        .serve_at(
            SNI_PATH,
            SniItem {
                shared: Arc::clone(&shared),
            },
        )
        .map_err(|e| anyhow!("export {SNI_IFACE}: {e}"))?
        .serve_at(
            MENU_PATH,
            MenuIface {
                shared: Arc::clone(&shared),
                revision: 1,
            },
        )
        .map_err(|e| anyhow!("export {MENU_IFACE}: {e}"))?
        .build()
        .await
        .map_err(|e| anyhow!("connect to session D-Bus: {e}"))?;

    // Register with the StatusNotifierWatcher (KDE Plasma, GNOME AppIndicator
    // extension, ...). A missing watcher is not fatal: the objects stay
    // exported under `name` and are logged for manual inspection.
    let registered = conn
        .call_method(
            Some(WATCHER_SERVICE),
            WATCHER_PATH,
            Some(WATCHER_SERVICE),
            "RegisterStatusNotifierItem",
            &(name.as_str(),),
        )
        .await;
    match registered {
        Ok(_) => println!("[tray] StatusNotifierItem registered with {WATCHER_SERVICE} as {name}"),
        Err(e) => eprintln!(
            "[tray] WARN: StatusNotifierWatcher unavailable ({e}); tray item exported as {name}"
        ),
    }
    let _ = ready.send(Ok(()));

    // The watch channel already holds the current status; apply it once so
    // the menu revision and signals start from a consistent state.
    let initial = rx.borrow_and_update().clone();
    apply_status(&conn, &initial, None).await;
    let mut last: Option<TargetStatus> = Some(initial);

    loop {
        tokio::select! {
            _ = shared.shutdown_requested() => {
                println!("[tray] shutdown requested; leaving StatusNotifierItem");
                break;
            }
            changed = rx.changed() => {
                if changed.is_err() {
                    break;
                }
                let status = rx.borrow_and_update().clone();
                apply_status(&conn, &status, last.as_ref()).await;
                last = Some(status);
            }
        }
    }
    let _ = conn.release_name(name).await;
    Ok(())
}

async fn apply_status(conn: &Connection, status: &TargetStatus, prev: Option<&TargetStatus>) {
    let connected = status.connected();
    let prev_connected = prev.map(|p| p.connected()).unwrap_or(false);
    let title = title_of(status);
    let tooltip = status.tooltip();
    let sni_status = if connected { "Active" } else { "Passive" };

    let changed_title = prev.map(|p| title_of(p) != title).unwrap_or(true);
    let changed_tooltip = prev.map(|p| p.tooltip() != tooltip).unwrap_or(true);
    let changed_icon = prev.is_none() || connected != prev_connected;
    let changed_status = prev.is_none() || connected != prev_connected;

    if changed_title {
        if let Err(e) = conn
            .emit_signal(None::<&str>, SNI_PATH, SNI_IFACE, "NewTitle", &())
            .await
        {
            eprintln!("[tray] emit NewTitle failed: {e}");
        }
    }
    if changed_tooltip {
        if let Err(e) = conn
            .emit_signal(None::<&str>, SNI_PATH, SNI_IFACE, "NewToolTip", &())
            .await
        {
            eprintln!("[tray] emit NewToolTip failed: {e}");
        }
    }
    if changed_icon {
        if let Err(e) = conn
            .emit_signal(None::<&str>, SNI_PATH, SNI_IFACE, "NewIcon", &())
            .await
        {
            eprintln!("[tray] emit NewIcon failed: {e}");
        }
    }
    if changed_status {
        let reason = if connected {
            "connected"
        } else {
            "waiting for pairing"
        };
        if let Err(e) = conn
            .emit_signal(None::<&str>, SNI_PATH, SNI_IFACE, "NewStatus", &(reason,))
            .await
        {
            eprintln!("[tray] emit NewStatus failed: {e}");
        }
        println!(
            "[tray] status: {} ({sni_status})",
            status_label(status).trim_start_matches("状态：")
        );
    }

    // Bump the dbusmenu revision and tell hosts that the layout/properties
    // (status line) changed.
    let revision = match conn
        .object_server()
        .interface::<_, MenuIface>(MENU_PATH)
        .await
    {
        Ok(iface) => {
            let mut menu = iface.get_mut().await;
            menu.revision = menu.revision.wrapping_add(1).max(1);
            menu.revision
        }
        Err(e) => {
            eprintln!("[tray] menu interface lookup failed: {e}");
            return;
        }
    };
    if let Err(e) = conn
        .emit_signal(
            None::<&str>,
            MENU_PATH,
            MENU_IFACE,
            "LayoutUpdated",
            &(revision, 0i32),
        )
        .await
    {
        eprintln!("[tray] emit LayoutUpdated failed: {e}");
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sval(v: &OwnedValue) -> String {
        <&str>::try_from(v).expect("string value").to_string()
    }

    fn sample(connected: bool) -> TargetStatus {
        let sessions = if connected {
            vec![super::super::SessionInfo {
                peer: "192.168.2.244:50000".into(),
                encrypted: true,
                kbd: true,
                mouse: true,
                kbd_reports: 10,
                mouse_reports: 4,
            }]
        } else {
            Vec::new()
        };
        TargetStatus {
            name: "PC-Target".into(),
            port: 37650,
            ip: Some("192.168.2.204".into()),
            uri: "wifihid://192.168.2.204:37650/?psk=00&bus=virtual&enc=1".into(),
            psk: [0u8; 32],
            psk_fingerprint: "00000000…0000".into(),
            listening: true,
            discovery_ok: true,
            smoothing: true,
            sessions,
            total_sessions: 1,
            last_event: "test".into(),
        }
    }

    #[test]
    fn status_label_reflects_connection_state() {
        let waiting = status_label(&sample(false));
        assert!(waiting.contains("等待配对"));
        assert!(waiting.contains("192.168.2.204:37650"));
        let connected = status_label(&sample(true));
        assert!(connected.contains("已连接 192.168.2.244:50000"));
        assert!(connected.contains("ChaCha20 加密"));
        assert!(connected.contains("键盘+鼠标"));
        assert!(title_of(&sample(true)).contains("已连接"));
        assert!(title_of(&sample(false)).contains("等待配对"));
    }

    #[test]
    fn menu_layout_has_status_qr_copy_separator_quit() {
        let shared = TargetShared::new(sample(false));
        let menu = MenuIface {
            shared,
            revision: 7,
        };
        let (rev, (id, props, children)) = menu.get_layout(0, -1, Vec::new());
        assert_eq!(rev, 7);
        assert_eq!(id, 0);
        assert_eq!(sval(props.get("children-display").unwrap()), "submenu");
        let ids: Vec<i32> = children
            .iter()
            .map(|v| {
                let (id, _, _) =
                    <(i32, MenuProps, Vec<OwnedValue>)>::try_from(v.try_clone().unwrap()).unwrap();
                id
            })
            .collect();
        assert_eq!(
            ids,
            vec![
                MENU_ITEM_STATUS,
                MENU_ITEM_SHOW_QR,
                MENU_ITEM_COPY_URI,
                MENU_ITEM_SEPARATOR,
                MENU_ITEM_QUIT
            ]
        );
        let (_rev, (_, _, no_children)) = menu.get_layout(0, 0, Vec::new());
        assert!(
            no_children.is_empty(),
            "recursion_depth 0 exposes no children"
        );
        let (_rev, (_, qr_props, _)) = menu.get_layout(MENU_ITEM_SHOW_QR, -1, Vec::new());
        assert_eq!(sval(qr_props.get("label").unwrap()), "显示配对二维码");
        let filtered = menu.get_group_properties(vec![MENU_ITEM_QUIT], vec!["label".into()]);
        assert_eq!(filtered.len(), 1);
        assert_eq!(filtered[0].0, MENU_ITEM_QUIT);
        assert_eq!(filtered[0].1.len(), 1);
        assert!(filtered[0].1.contains_key("label"));
    }

    #[test]
    fn icon_pixmaps_use_network_argb_and_multiple_sizes() {
        let pix = icon_pixmaps(false);
        assert_eq!(pix.len(), 3);
        for (w, h, data) in &pix {
            assert_eq!(w, h);
            assert_eq!(data.len(), (*w as usize) * (*h as usize) * 4);
        }
        let (w, _, wait) = &pix[0];
        // Bottom-right badge: ARGB bytes (A,R,G,B) — orange has R high, B low.
        let idx = ((*w as usize - 7) * (*w as usize) + (*w as usize - 7)) * 4;
        assert!(
            wait[idx] > 200 && wait[idx + 1] > 200 && wait[idx + 3] < 60,
            "orange badge: {:?}",
            &wait[idx..idx + 4]
        );
        let conn = icon_pixmaps(true);
        let idx = ((*w as usize - 7) * (*w as usize) + (*w as usize - 7)) * 4;
        assert!(
            conn[0].2[idx] > 200 && conn[0].2[idx + 1] < 60 && conn[0].2[idx + 2] > 150,
            "green badge"
        );
    }
}
