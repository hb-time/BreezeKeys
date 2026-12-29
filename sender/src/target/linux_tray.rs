//! Linux system tray for the PC target: a pure-Rust StatusNotifierItem (SNI)
//! + `com.canonical.dbusmenu` service over the session D-Bus (no GTK/Qt), so it
//! works with KDE Plasma, GNOME (AppIndicator extension), Xfce, Cinnamon, etc.
//!
//!  * SNI object `/StatusNotifierItem` (bus name `org.kde.StatusNotifierItem-<pid>-1`)
//!    registered with `org.kde.StatusNotifierWatcher`:
//!      - Title / ToolTip show target name, listen address and live session
//!        state (encrypted/plaintext, keyboard/mouse);
//!      - IconPixmap is the brand artwork (`design/logo/breezekeys-mark.png`)
//!        at 16/22/24/32/48/64 px with a white ring + orange dot when waiting
//!        for a pairing and a green dot when connected; `IconName` is set to
//!        the `hicolor` theme icon of the same renderer when installed;
//!      - Status is always `Active`: GNOME's AppIndicator extension hides the
//!        panel button *and does not build the menu* while an item reports
//!        `Passive`, which is why the icon used to fall back to a placeholder
//!        and right-click showed nothing;
//!      - Activate (double click on GNOME / left click on KDE) shows the
//!        pairing QR, SecondaryActivate (middle click) copies the URI.
//!  * Menu object `/MenuBar` (`com.canonical.dbusmenu`):
//!      - status line (read-only), 「显示配对二维码」, 「复制配对 URI」,
//!        「打开状态/日志」, separator, 「退出」;
//!      - clicking an item arrives via `Event` and runs the action;
//!      - `AboutToShow` returns a boolean (spec) and `LayoutUpdated` is emitted
//!        on every status change.
//!  * 「显示配对二维码」 writes a crisp SVG to `$XDG_RUNTIME_DIR` (or temp),
//!    opens it with `xdg-open` (or `gio open`) and prints a terminal QR + URI
//!    to the console as a fallback. The file path is stable, so re-opening
//!    activates the existing viewer window instead of stacking duplicates.
//!  * 「复制配对 URI」 copies with `wl-copy` / `xclip` / `xsel` (whichever is
//!    installed) and always prints the URI to the console.

use std::collections::HashMap;
use std::io::Write;
use std::path::{Path, PathBuf};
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
const MENU_ITEM_SWITCH_PREV: i32 = 7;
const MENU_ITEM_SWITCH_NEXT: i32 = 8;
const MENU_ITEM_SHOW_QR: i32 = 1;
const MENU_ITEM_COPY_URI: i32 = 2;
const MENU_ITEM_OPEN_LOG: i32 = 6;
const MENU_ITEM_SEPARATOR: i32 = 3;
const MENU_ITEM_QUIT: i32 = 4;

/// Pixel sizes exported as `IconPixmap` (16 px panels up to 2× HiDPI).
const TRAY_ICON_SIZES: [u32; 6] = [16, 22, 24, 32, 48, 64];

type MenuProps = HashMap<String, OwnedValue>;
/// `(id, properties, children)` — children are variants holding nested nodes.
type MenuNode = (i32, MenuProps, Vec<OwnedValue>);

fn oval(value: impl Into<Value<'static>>) -> OwnedValue {
    OwnedValue::try_from(value.into()).expect("OwnedValue conversion")
}

fn icon_pixmaps(connected: bool) -> Vec<(i32, i32, Vec<u8>)> {
    TRAY_ICON_SIZES
        .iter()
        .map(|&size| {
            (
                size as i32,
                size as i32,
                icon::brand_argb32(size, connected),
            )
        })
        .collect()
}

/// `XDG_DATA_HOME` + `XDG_DATA_DIRS` roots where `hicolor` icons are installed.
fn icon_search_dirs() -> Vec<PathBuf> {
    let mut dirs = Vec::new();
    if let Some(home) = std::env::var_os("XDG_DATA_HOME") {
        dirs.push(PathBuf::from(home));
    } else if let Some(home) = std::env::var_os("HOME") {
        dirs.push(PathBuf::from(home).join(".local/share"));
    }
    match std::env::var_os("XDG_DATA_DIRS") {
        Some(list) => dirs.extend(std::env::split_paths(&list)),
        None => {
            dirs.push(PathBuf::from("/usr/local/share"));
            dirs.push(PathBuf::from("/usr/share"));
        }
    }
    dirs
}

/// True when `hicolor` contains the named app icon at a panel-friendly size.
fn theme_icon_available(dirs: &[PathBuf], name: &str) -> bool {
    [22u32, 24, 32].iter().any(|size| {
        dirs.iter().any(|dir| {
            dir.join("icons")
                .join("hicolor")
                .join(format!("{size}x{size}"))
                .join("apps")
                .join(format!("{name}.png"))
                .exists()
        })
    })
}

/// `IconName` for the current state: the installed theme icon when available
/// (crisp scaling / theme integration), otherwise empty so hosts use the
/// in-process `IconPixmap` (brand artwork at 6 sizes). If an older install only
/// has the waiting artwork, keep the brand tiles instead of a broken icon.
fn tray_icon_name_in(dirs: &[PathBuf], connected: bool) -> String {
    let wanted = if connected {
        icon::THEME_ICON_CONNECTED
    } else {
        icon::THEME_ICON_WAITING
    };
    if theme_icon_available(dirs, wanted) {
        return wanted.to_string();
    }
    if connected && theme_icon_available(dirs, icon::THEME_ICON_WAITING) {
        return icon::THEME_ICON_WAITING.to_string();
    }
    String::new()
}

fn tray_icon_name(connected: bool) -> String {
    tray_icon_name_in(&icon_search_dirs(), connected)
}

fn title_of(status: &TargetStatus) -> String {
    format!(
        "BreezeKeys {} · {}",
        status.name,
        if status.connected() {
            "已连接"
        } else if status.paired {
            "已配对 · 等待连接"
        } else {
            "等待连接"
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
        let state = if status.paired {
            "已配对 · 等待连接"
        } else {
            "等待连接"
        };
        format!(
            "状态：{state} · 监听 {}:{}",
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
        // Always `Active` while the target runs. `Passive` means "the item does
        // not need to be shown": GNOME's AppIndicator extension then hides the
        // panel button and never builds the menu (`_updateStatus` /
        // `_updateMenu` in ubuntu-appindicators), so right-click showed nothing.
        // The waiting/connected distinction is carried by the icon dot, the
        // tooltip and the menu's status row.
        "Active".to_string()
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn window_id(&self) -> i32 {
        0
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn icon_name(&self) -> String {
        // Theme icon when the installers put the brand artwork into `hicolor`;
        // an empty name makes hosts fall back to `IconPixmap` (same renderer).
        tray_icon_name(self.shared.snapshot().connected())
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
            status.linux_tooltip(),
        )
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn item_is_menu(&self) -> bool {
        false
    }

    #[zbus(property(emits_changed_signal = "false"))]
    fn menu(&self) -> zbus::zvariant::OwnedObjectPath {
        // The SNI/DBusMenu spec declares `Menu` as an object path (`o`).
        // Exporting it as a string (`s`) makes GNOME's AppIndicator extension
        // drop the value ("expected type o") and never build the menu.
        zbus::zvariant::ObjectPath::try_from(MENU_PATH)
            .expect("static menu path")
            .into()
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
        MENU_ITEM_SWITCH_PREV => {
            props.insert("label".into(), oval("切换到上一台".to_string()));
            props.insert("enabled".into(), oval(status.connected()));
            props.insert("visible".into(), oval(true));
        }
        MENU_ITEM_SWITCH_NEXT => {
            props.insert("label".into(), oval("切换到下一台".to_string()));
            props.insert("enabled".into(), oval(status.connected()));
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
        MENU_ITEM_OPEN_LOG => {
            props.insert(
                "label".into(),
                oval("打开状态/日志（监听地址、连接、错误）".to_string()),
            );
            props.insert("enabled".into(), oval(true));
            props.insert("visible".into(), oval(true));
        }
        MENU_ITEM_SEPARATOR => {
            props.insert("type".into(), oval("separator".to_string()));
            props.insert("visible".into(), oval(true));
        }
        MENU_ITEM_QUIT => {
            props.insert("label".into(), oval("退出".to_string()));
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
            && parent_id != MENU_ITEM_SWITCH_PREV
            && parent_id != MENU_ITEM_SWITCH_NEXT
            && parent_id != MENU_ITEM_SHOW_QR
            && parent_id != MENU_ITEM_COPY_URI
            && parent_id != MENU_ITEM_OPEN_LOG
            && parent_id != MENU_ITEM_SEPARATOR
            && parent_id != MENU_ITEM_QUIT
        {
            Vec::new()
        } else if parent_id == 0 {
            vec![
                MENU_ITEM_STATUS,
                MENU_ITEM_SWITCH_PREV,
                MENU_ITEM_SWITCH_NEXT,
                MENU_ITEM_SHOW_QR,
                MENU_ITEM_COPY_URI,
                MENU_ITEM_OPEN_LOG,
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
                MENU_ITEM_OPEN_LOG,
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
            MENU_ITEM_SWITCH_PREV => {
                self.shared.request_host_switch(-1, true);
            }
            MENU_ITEM_SWITCH_NEXT => {
                self.shared.request_host_switch(1, true);
            }
            MENU_ITEM_SHOW_QR => open_qr(&self.shared),
            MENU_ITEM_COPY_URI => copy_uri(&self.shared),
            MENU_ITEM_OPEN_LOG => open_log(&self.shared),
            MENU_ITEM_QUIT => {
                println!("[tray] quit requested from tray menu");
                self.shared.request_shutdown();
            }
            _ => {}
        }
    }

    /// `AboutToShow` must reply with a boolean (`b`) per the dbusmenu spec.
    /// Replying with an empty array (the old implementation) is tolerated by
    /// some hosts but tells GNOME's AppIndicator extension "no update needed".
    #[zbus(name = "AboutToShow")]
    fn about_to_show(&self, _id: i32) -> bool {
        // Every property is always up to date in this implementation.
        true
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

/// `$XDG_STATE_HOME/wifihid` (`~/.local/state/wifihid` by default).
fn state_dir() -> Option<PathBuf> {
    let base = std::env::var_os("XDG_STATE_HOME")
        .map(PathBuf::from)
        .or_else(|| std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".local/state")))?;
    Some(base.join("wifihid"))
}

/// Opens a file/directory with the desktop's default handler.
/// Returns false when neither `xdg-open` nor `gio` is available.
fn open_with_default(path: &Path) -> bool {
    for (opener, pre_args) in [("xdg-open", &[][..]), ("gio", &["open"][..])] {
        let mut cmd = Command::new(opener);
        cmd.args(pre_args)
            .arg(path)
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null());
        match cmd.spawn() {
            Ok(mut child) => {
                println!("[tray] opened {} with {opener}", path.display());
                std::thread::spawn(move || {
                    let _ = child.wait();
                });
                return true;
            }
            Err(_) => continue,
        }
    }
    false
}

/// Opens the pairing QR: prints it to the console, writes a stable SVG in
/// `$XDG_RUNTIME_DIR` and hands it to the desktop's default viewer. Re-opening
/// rewrites the same file, so `xdg-open`/Loupe activates the existing window
/// instead of stacking duplicates.
pub fn open_qr(shared: &Arc<TargetShared>) {
    let status = shared.snapshot();
    let matrix = match qr::encode(&status.uri) {
        Ok(m) => m,
        Err(e) => {
            eprintln!("[tray] QR encode failed: {e}");
            return;
        }
    };
    println!(
        "[tray] pairing QR ready on {}:{} (PSK {})",
        status.ip.as_deref().unwrap_or("0.0.0.0"),
        status.port,
        status.psk_fingerprint
    );
    println!("{}", matrix.render_terminal(2));

    let path = qr_svg_path();
    match std::fs::write(&path, matrix.render_svg(8, 4)) {
        Ok(()) => println!("[tray] pairing QR SVG: {}", path.display()),
        Err(e) => {
            eprintln!("[tray] cannot write {}: {e}", path.display());
            return;
        }
    }
    if !open_with_default(&path) {
        println!(
            "[tray] no xdg-open/gio found; open {} manually or scan the terminal QR above",
            path.display()
        );
    }
}

/// 「打开状态/日志」: opens the target log (listen address, sessions, errors) or,
/// when the target runs without a log file (console/`serve`), its state dir.
pub fn open_log(shared: &Arc<TargetShared>) {
    let status = shared.snapshot();
    let log_file = status
        .log_file
        .clone()
        .filter(|path| path.exists())
        .or_else(|| {
            state_dir()
                .map(|dir| dir.join("wifihid-target.log"))
                .filter(|path| path.exists())
        });
    let target = log_file
        .or_else(state_dir)
        .unwrap_or_else(std::env::temp_dir);
    println!("[tray] opening state/log: {}", target.display());
    if !open_with_default(&target) {
        println!(
            "[tray] no xdg-open/gio found; open {} manually",
            target.display()
        );
    }
}

/// Copies the pairing URI to the Wayland/X11 clipboard without printing the
/// key-bearing URI to the log.
pub fn copy_uri(shared: &Arc<TargetShared>) {
    let uri = shared.snapshot().uri;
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
        eprintln!(
            "[tray] no clipboard tool (wl-copy/xclip/xsel) available; use the QR window instead"
        );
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
    let tooltip = status.linux_tooltip();
    // Keep the item visible/Active at all times (see `SniItem::status`); the
    // dot + tooltip + menu row carry waiting/connected.
    let sni_status = "Active";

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
        // SNI `NewStatus` carries no arguments; hosts re-read the `Status`
        // property (always Active here) and the tooltip/icon on it.
        if let Err(e) = conn
            .emit_signal(None::<&str>, SNI_PATH, SNI_IFACE, "NewStatus", &())
            .await
        {
            eprintln!("[tray] emit NewStatus failed: {e}");
        }
        println!(
            "[tray] status: {} ({sni_status}, {reason})",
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

    // `LayoutUpdated` only re-reads the layout for hosts (GNOME's AppIndicator
    // client fetches labels only for *new* items), so the status row would keep
    // its first label forever. `ItemsPropertiesUpdated` is the dbusmenu signal
    // for exactly this: push the new status-row properties when the text
    // changes (e.g. 「已配对 · 等待连接」 → 「已连接 <peer>」).
    let old = prev.map(status_label);
    let new = status_label(status);
    if old.as_deref() != Some(new.as_str()) {
        let changed: Vec<(i32, MenuProps)> =
            vec![(MENU_ITEM_STATUS, menu_props(MENU_ITEM_STATUS, status))];
        let removed: Vec<(i32, Vec<String>)> = Vec::new();
        if let Err(e) = conn
            .emit_signal(
                None::<&str>,
                MENU_PATH,
                MENU_IFACE,
                "ItemsPropertiesUpdated",
                &(changed, removed),
            )
            .await
        {
            eprintln!("[tray] emit ItemsPropertiesUpdated failed: {e}");
        }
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
            log_file: None,
            paired: true,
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
        assert!(waiting.contains("已配对 · 等待连接"));
        assert!(waiting.contains("192.168.2.204:37650"));
        let connected = status_label(&sample(true));
        assert!(connected.contains("已连接 192.168.2.244:50000"));
        assert!(connected.contains("ChaCha20 加密"));
        assert!(connected.contains("键盘+鼠标"));
        assert!(title_of(&sample(true)).contains("已连接"));
        assert!(title_of(&sample(false)).contains("已配对 · 等待连接"));
    }

    #[test]
    fn unpaired_target_only_says_waiting_for_connection() {
        // A brand-new PSK file (no controller paired yet) must not claim to be
        // paired, and an idle paired target must not say "等待配对" (which read
        // as "pairing was lost").
        let mut fresh = sample(false);
        fresh.paired = false;
        let label = status_label(&fresh);
        assert!(label.contains("等待连接"), "fresh label: {label}");
        assert!(!label.contains("已配对"), "fresh label: {label}");
        assert!(title_of(&fresh).contains("等待连接"));
        assert!(fresh.linux_tooltip().contains("右键显示配对二维码"));
    }

    #[test]
    fn menu_layout_has_status_qr_copy_log_separator_quit() {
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
                MENU_ITEM_SWITCH_PREV,
                MENU_ITEM_SWITCH_NEXT,
                MENU_ITEM_SHOW_QR,
                MENU_ITEM_COPY_URI,
                MENU_ITEM_OPEN_LOG,
                MENU_ITEM_SEPARATOR,
                MENU_ITEM_QUIT
            ]
        );
        // `AboutToShow` replies with a boolean (dbusmenu spec); GNOME's
        // AppIndicator extension treats a non-boolean reply as "no update".
        assert!(menu.about_to_show(0));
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
        assert_eq!(pix.len(), 6);
        assert_eq!(
            pix.iter().map(|p| p.0).collect::<Vec<_>>(),
            vec![16, 22, 24, 32, 48, 64]
        );
        for (w, h, data) in &pix {
            assert_eq!(w, h);
            assert_eq!(data.len(), (*w as usize) * (*h as usize) * 4);
        }
        // Badge centre, ARGB bytes (A, R, G, B): orange has R high, B low.
        let size = pix[0].0 as usize;
        let c = (size as f32 * 0.795) as usize;
        let idx = (c * size + c) * 4;
        let wait = &pix[0].2;
        assert!(
            wait[idx] > 200 && wait[idx + 1] > 200 && wait[idx + 3] < 60,
            "orange badge: {:?}",
            &wait[idx..idx + 4]
        );
        let conn = icon_pixmaps(true);
        let idx = (c * size + c) * 4;
        assert!(
            conn[0].2[idx] > 200 && conn[0].2[idx + 1] < 60 && conn[0].2[idx + 2] > 150,
            "green badge: {:?}",
            &conn[0].2[idx..idx + 4]
        );
    }

    #[test]
    fn icon_name_uses_installed_hicolor_theme_icons() {
        let dir = std::env::temp_dir().join(format!("breezekeys-icon-{}", std::process::id()));
        let apps = dir.join("icons/hicolor/22x22/apps");
        std::fs::create_dir_all(&apps).unwrap();
        assert_eq!(tray_icon_name_in(&[dir.clone()], false), "");
        std::fs::write(apps.join("breezekeys-target.png"), b"png").unwrap();
        assert_eq!(
            tray_icon_name_in(&[dir.clone()], false),
            "breezekeys-target"
        );
        // Older install: only the waiting artwork → connected keeps the brand.
        assert_eq!(tray_icon_name_in(&[dir.clone()], true), "breezekeys-target");
        std::fs::write(apps.join("breezekeys-target-connected.png"), b"png").unwrap();
        assert_eq!(
            tray_icon_name_in(&[dir.clone()], true),
            "breezekeys-target-connected"
        );
        std::fs::remove_dir_all(&dir).ok();
    }
}
