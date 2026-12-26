//! Windows system tray + pairing QR window for the PC target (pure Win32 via
//! `windows-sys`, no GUI toolkit):
//!
//!  * Hidden tray window with `Shell_NotifyIconW`: tooltip shows target name,
//!    listen address and live session state; icon badge turns green when a
//!    session is connected (orange while waiting for a pairing).
//!  * Right-click menu: 「显示配对二维码」/「复制配对 URI」/「退出」.
//!    Double-click opens the QR window.
//!  * QR window: GDI-rendered pairing QR (`wifihid://IP:PORT/?psk=…&bus=virtual&enc=1`)
//!    plus the URI text; clicking the window (or the tray menu item) copies the
//!    URI to the clipboard. Closing the window only hides it — the tray stays.
//!
//! Implementation notes:
//!  * One UI thread owns all HWNDs, icons, fonts and menus. `refresh()` is
//!    called from the async receiver and only posts `WM_APP_REFRESH`.
//!  * Test hooks (also usable from scripts): post `WM_APP_OPEN_QR`,
//!    `WM_APP_COPY_URI`, `WM_APP_TOGGLE_EDGE` or `WM_APP_QUIT` to a window of
//!    class `WifiHidTargetWnd` (tray window title: `BreezeKeys Tray <name>`).

use std::ffi::c_void;
use std::mem::{size_of, zeroed};
use std::ptr::{null, null_mut};
use std::sync::atomic::{AtomicIsize, Ordering};
use std::sync::{mpsc, Arc};
use std::time::{Duration, Instant};

use anyhow::{anyhow, bail, Result};
use windows_sys::Win32::Foundation::{HWND, LPARAM, LRESULT, POINT, RECT, WPARAM};
use windows_sys::Win32::Graphics::Gdi::{
    BeginPaint, CreateBitmap, CreateDIBSection, CreateFontW, CreateSolidBrush, DeleteObject,
    DrawTextW, EndPaint, FillRect, GetDC, GetDeviceCaps, InvalidateRect, ReleaseDC, SelectObject,
    SetBkMode, SetTextColor, UpdateWindow, BITMAPINFO, BITMAPINFOHEADER, BI_RGB, CLEARTYPE_QUALITY,
    DEFAULT_CHARSET, DIB_RGB_COLORS, DT_CENTER, DT_NOPREFIX, DT_SINGLELINE, DT_WORDBREAK, FW_BOLD,
    HGDIOBJ, LOGPIXELSX, PAINTSTRUCT, TRANSPARENT,
};
use windows_sys::Win32::System::DataExchange::{
    CloseClipboard, EmptyClipboard, OpenClipboard, SetClipboardData,
};
use windows_sys::Win32::System::LibraryLoader::GetModuleHandleW;
use windows_sys::Win32::System::Memory::{GlobalAlloc, GlobalLock, GlobalUnlock, GMEM_MOVEABLE};
use windows_sys::Win32::System::Ole::CF_UNICODETEXT;
use windows_sys::Win32::UI::Input::KeyboardAndMouse::SetFocus;
use windows_sys::Win32::UI::Shell::{
    Shell_NotifyIconW, NIF_ICON, NIF_MESSAGE, NIF_TIP, NIM_ADD, NIM_DELETE, NIM_MODIFY,
    NOTIFYICONDATAW,
};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    AppendMenuW, CreateIconIndirect, CreatePopupMenu, CreateWindowExW, DefWindowProcW, DestroyIcon,
    DestroyMenu, DestroyWindow, DispatchMessageW, GetClientRect, GetCursorPos, GetMessageW,
    GetSystemMetrics, GetWindowLongPtrW, IsWindowVisible, KillTimer, LoadCursorW, MessageBoxW,
    PostMessageW, PostQuitMessage, RegisterClassExW, SetForegroundWindow, SetProcessDPIAware,
    SetTimer, SetWindowLongPtrW, SetWindowTextW, ShowWindow, SystemParametersInfoW,
    TrackPopupMenuEx, TranslateMessage, CS_HREDRAW, CS_VREDRAW, GWLP_USERDATA, HICON, HMENU,
    ICONINFO, IDC_ARROW, MB_ICONERROR, MB_OK, MF_CHECKED, MF_GRAYED, MF_SEPARATOR, MF_STRING, MSG,
    SM_CXSMICON, SPI_GETWORKAREA, SW_HIDE, SW_SHOWNORMAL, TPM_RETURNCMD, TPM_RIGHTBUTTON, WM_APP,
    WM_CLOSE, WM_CONTEXTMENU, WM_DESTROY, WM_ERASEBKGND, WM_KEYDOWN, WM_LBUTTONDBLCLK,
    WM_LBUTTONDOWN, WM_NULL, WM_PAINT, WM_RBUTTONUP, WM_TIMER, WNDCLASSEXW, WS_CAPTION, WS_SYSMENU,
};

use super::icon::{self, TrayIconState};
use super::qr::{self, QrMatrix};
use super::{TargetShared, TargetStatus, TargetUi};

const WINDOW_CLASS: &str = "WifiHidTargetWnd";
const TRAY_UID: u32 = 1;
const WM_TRAY: u32 = WM_APP + 1;
const WM_APP_REFRESH: u32 = WM_APP + 2;
/// Test/script hook: open (and refresh) the pairing QR window.
pub const WM_APP_OPEN_QR: u32 = WM_APP + 3;
/// Test/script hook: copy the pairing URI to the clipboard.
pub const WM_APP_COPY_URI: u32 = WM_APP + 4;
/// Test/script hook: remove the tray icon, stop the UI loop and shut down the target.
pub const WM_APP_QUIT: u32 = WM_APP + 5;
/// Test/script hook: flips the runtime edge-switch flag like the tray tick.
pub const WM_APP_TOGGLE_EDGE: u32 = WM_APP + 6;

const IDM_SHOW_QR: usize = 1;
const IDM_COPY_URI: usize = 2;
const IDM_QUIT: usize = 3;
const IDM_SWITCH_PREV: usize = 4;
const IDM_SWITCH_NEXT: usize = 5;
const IDM_TOGGLE_EDGE: usize = 6;

// QR window keyboard support (no child controls; Tab switches the virtual focus).
const VK_TAB_KEY: usize = 0x09;
const VK_RETURN_KEY: usize = 0x0D;
const VK_ESCAPE_KEY: usize = 0x1B;
const VK_SPACE_KEY: usize = 0x20;
const QR_FOCUS_COPY: u8 = 0;
const QR_FOCUS_CLOSE: u8 = 1;

#[derive(Debug, PartialEq, Eq)]
enum QrKeyAction {
    None,
    Copy,
    Close,
    ToggleFocus,
}

fn qr_key_action(vk: usize, focus: u8) -> QrKeyAction {
    match vk {
        VK_ESCAPE_KEY => QrKeyAction::Close,
        VK_TAB_KEY => QrKeyAction::ToggleFocus,
        VK_RETURN_KEY | VK_SPACE_KEY if focus == QR_FOCUS_CLOSE => QrKeyAction::Close,
        VK_RETURN_KEY | VK_SPACE_KEY => QrKeyAction::Copy,
        _ => QrKeyAction::None,
    }
}

fn wide(text: &str) -> Vec<u16> {
    text.encode_utf16().chain(std::iter::once(0)).collect()
}

fn rgb(r: u8, g: u8, b: u8) -> u32 {
    r as u32 | ((g as u32) << 8) | ((b as u32) << 16)
}

/// Physical pixels per 96-DPI logical pixel (call after `SetProcessDPIAware`).
unsafe fn system_scale() -> f32 {
    let hdc = GetDC(null_mut());
    if hdc.is_null() {
        return 1.0;
    }
    let dpi = GetDeviceCaps(hdc, LOGPIXELSX as i32);
    ReleaseDC(null_mut(), hdc);
    if dpi >= 96 {
        (dpi as f32 / 96.0).clamp(1.0, 4.0)
    } else {
        1.0
    }
}

/// Scales a 96-DPI design metric to physical pixels.
fn px(scale: f32, value: f32) -> i32 {
    (scale * value).round() as i32
}

/// Breaks the long pairing URI into fixed-width lines (GDI `DT_WORDBREAK`
/// only wraps at spaces, and the URI has none) so the whole URI is readable.
fn wrap_uri(uri: &str, width: usize) -> String {
    let mut out = String::with_capacity(uri.len() + 8);
    let mut count = 0usize;
    for ch in uri.chars() {
        if count == width {
            out.push_str("\r\n");
            count = 0;
        }
        out.push(ch);
        count += 1;
    }
    out
}

/// Posts `WM_APP_REFRESH` to the tray window from any thread.
struct UiHandle {
    hwnd: AtomicIsize,
}

struct QrRender {
    uri: String,
    matrix: QrMatrix,
}

struct WindowState {
    shared: Arc<TargetShared>,
    /// System DPI scale (1.0 = 96 DPI, 2.0 = 200% scaling).
    scale: f32,
    tray_hwnd: HWND,
    qr_hwnd: HWND,
    icon_waiting: HICON,
    icon_paired_idle: HICON,
    icon_offline: HICON,
    icon_connected: HICON,
    current_state: TrayIconState,
    tray_added: bool,
    last_tip: String,
    last_uri: String,
    qr: Option<QrRender>,
    qr_generation: u32,
    /// Set for ~2s after the QR window copy action; drives the inline hint.
    qr_copied_at: Option<Instant>,
    /// Keyboard focus in the QR window: 0 = copy action, 1 = close action.
    qr_focus: u8,
}

/// Tray handle returned to the receiver; `refresh` is non-blocking.
pub struct WinTrayUi {
    handle: Arc<UiHandle>,
}

impl TargetUi for WinTrayUi {
    fn refresh(&self, _status: &TargetStatus) {
        let h = self.handle.hwnd.load(Ordering::Acquire);
        if h != 0 {
            unsafe {
                PostMessageW(h as HWND, WM_APP_REFRESH, 0, 0);
            }
        }
    }
}

/// Starts the tray UI thread and waits until the tray icon has been added.
pub fn spawn(shared: Arc<TargetShared>) -> Result<Arc<WinTrayUi>> {
    let (tx, rx) = mpsc::channel::<Result<(), String>>();
    let handle = Arc::new(UiHandle {
        hwnd: AtomicIsize::new(0),
    });
    let thread_handle = Arc::clone(&handle);
    std::thread::Builder::new()
        .name("wifihid-tray".into())
        .spawn(move || unsafe {
            run_ui_thread(shared, thread_handle, tx);
        })
        .map_err(|e| anyhow!("spawn tray thread: {e}"))?;
    match rx.recv_timeout(Duration::from_secs(5)) {
        Ok(Ok(())) => Ok(Arc::new(WinTrayUi { handle })),
        Ok(Err(e)) => bail!("{e}"),
        Err(_) => bail!("tray UI thread did not become ready in time"),
    }
}

unsafe fn make_hicon(size: u32, state: TrayIconState) -> HICON {
    let rgba = icon::render_state_rgba(size, state);
    let bgra = icon::to_bgra(&rgba);
    let hdc = GetDC(null_mut());
    if hdc.is_null() {
        return null_mut();
    }
    let mut bmi: BITMAPINFO = zeroed();
    bmi.bmiHeader = BITMAPINFOHEADER {
        biSize: size_of::<BITMAPINFOHEADER>() as u32,
        biWidth: size as i32,
        biHeight: -(size as i32), // top-down
        biPlanes: 1,
        biBitCount: 32,
        biCompression: BI_RGB,
        biSizeImage: 0,
        biXPelsPerMeter: 0,
        biYPelsPerMeter: 0,
        biClrUsed: 0,
        biClrImportant: 0,
    };
    let mut bits: *mut c_void = null_mut();
    let hbm_color = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &mut bits, null_mut(), 0);
    ReleaseDC(null_mut(), hdc);
    if hbm_color.is_null() || bits.is_null() {
        return null_mut();
    }
    std::ptr::copy_nonoverlapping(bgra.as_ptr(), bits as *mut u8, bgra.len());
    let hbm_mask = CreateBitmap(size as i32, size as i32, 1, 1, null());
    let info = ICONINFO {
        fIcon: 1,
        xHotspot: 0,
        yHotspot: 0,
        hbmMask: hbm_mask,
        hbmColor: hbm_color,
    };
    let hicon = CreateIconIndirect(&info);
    DeleteObject(hbm_color as HGDIOBJ);
    DeleteObject(hbm_mask as HGDIOBJ);
    hicon
}

unsafe fn fill_notify_data(
    hwnd: HWND,
    icon: HICON,
    tip: &str,
    flags: u32,
    cb_msg: u32,
) -> NOTIFYICONDATAW {
    let mut nid: NOTIFYICONDATAW = zeroed();
    nid.cbSize = size_of::<NOTIFYICONDATAW>() as u32;
    nid.hWnd = hwnd;
    nid.uID = TRAY_UID;
    nid.uFlags = flags;
    nid.uCallbackMessage = cb_msg;
    nid.hIcon = icon;
    for (i, unit) in tip.encode_utf16().take(127).enumerate() {
        nid.szTip[i] = unit;
    }
    nid
}

unsafe fn update_tray(state: &mut WindowState) {
    let status = state.shared.snapshot();
    let icon_state = if status.connected() {
        TrayIconState::Connected
    } else if !status.listening {
        TrayIconState::NotListening
    } else if status.paired {
        TrayIconState::PairedIdle
    } else {
        TrayIconState::WaitingPair
    };
    state.current_state = icon_state;
    let icon = match icon_state {
        TrayIconState::Connected => state.icon_connected,
        TrayIconState::PairedIdle => state.icon_paired_idle,
        TrayIconState::WaitingPair => state.icon_waiting,
        TrayIconState::NotListening => state.icon_offline,
    };
    let tip = status.tooltip();
    let tip_changed = tip != state.last_tip || status.uri != state.last_uri;
    let nid = fill_notify_data(state.tray_hwnd, icon, &tip, NIF_TIP | NIF_ICON, WM_TRAY);
    if !state.tray_added {
        // First add includes NIF_MESSAGE as well.
        let mut add = nid;
        add.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        if Shell_NotifyIconW(NIM_ADD, &add) != 0 {
            state.tray_added = true;
            println!("[tray] status: {tip}");
        } else {
            eprintln!("[tray] Shell_NotifyIconW(NIM_ADD) failed");
        }
    } else {
        if tip_changed {
            println!("[tray] status: {tip}");
        }
        let _ = Shell_NotifyIconW(NIM_MODIFY, &nid);
    }
    state.last_tip = tip;
    state.last_uri = status.uri.clone();
    // Keep an open QR window in sync when the URI changed (e.g. late LAN IP).
    if state.qr_hwnd != null_mut() && state.qr_generation != 0 {
        let need_refresh = match &state.qr {
            Some(render) => render.uri != status.uri,
            None => true,
        };
        if need_refresh {
            state.qr = qr::encode(&status.uri).ok().map(|matrix| QrRender {
                uri: status.uri.clone(),
                matrix,
            });
            InvalidateRect(state.qr_hwnd, null(), 1);
        }
    }
}

unsafe fn copy_text_to_clipboard(hwnd: HWND, text: &str) -> bool {
    let units = wide(text);
    let hmem = GlobalAlloc(GMEM_MOVEABLE as u32, units.len() * 2);
    if hmem.is_null() {
        return false;
    }
    let dst = GlobalLock(hmem) as *mut u16;
    if dst.is_null() {
        return false;
    }
    std::ptr::copy_nonoverlapping(units.as_ptr(), dst, units.len());
    GlobalUnlock(hmem);
    if OpenClipboard(hwnd) == 0 {
        return false;
    }
    EmptyClipboard();
    let ok = !SetClipboardData(CF_UNICODETEXT as u32, hmem).is_null();
    CloseClipboard();
    ok
}

unsafe fn open_qr_window(state: &mut WindowState) {
    let status = state.shared.snapshot();
    state.qr = qr::encode(&status.uri).ok().map(|matrix| QrRender {
        uri: status.uri.clone(),
        matrix,
    });
    if state.qr.is_none() {
        let msg = wide("无法生成配对二维码（URI 编码失败）");
        let cap = wide("BreezeKeys");
        MessageBoxW(
            state.tray_hwnd,
            msg.as_ptr(),
            cap.as_ptr(),
            MB_OK | MB_ICONERROR,
        );
        return;
    }
    let title = wide(&format!("BreezeKeys 配对二维码 — {}", status.name));
    if state.qr_hwnd.is_null() {
        let hinstance = GetModuleHandleW(null());
        let class = wide(WINDOW_CLASS);
        // Cap the QR window to the monitor work area (85% height) so 150%/
        // 200% scaling and small 1366x768 screens never open an unreachable
        // window; the painter rescales the QR to the client rect.
        let mut work: RECT = zeroed();
        let mut win_w = px(state.scale, 480.0);
        let mut win_h = px(state.scale, 700.0);
        let mut win_x = px(state.scale, 140.0);
        let mut win_y = px(state.scale, 90.0);
        if SystemParametersInfoW(SPI_GETWORKAREA, 0, &mut work as *mut RECT as *mut c_void, 0) != 0
        {
            let work_w = work.right - work.left;
            let work_h = work.bottom - work.top;
            win_w = win_w.min((work_w - px(state.scale, 16.0)).max(px(state.scale, 320.0)));
            win_h = win_h
                .min(((work_h as f32) * 0.85) as i32)
                .max(px(state.scale, 420.0));
            win_x = work.left + (work_w - win_w).max(0) / 2;
            win_y = work.top + (work_h - win_h).max(0) / 2;
        }
        let hwnd = CreateWindowExW(
            0,
            class.as_ptr(),
            title.as_ptr(),
            WS_CAPTION | WS_SYSMENU,
            win_x,
            win_y,
            win_w,
            win_h,
            null_mut(),
            null_mut(),
            hinstance,
            null_mut(),
        );
        if hwnd.is_null() {
            eprintln!("[tray] CreateWindowExW(QR) failed");
            return;
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, state as *mut WindowState as isize);
        state.qr_hwnd = hwnd;
    } else {
        SetWindowTextW(state.qr_hwnd, title.as_ptr());
        InvalidateRect(state.qr_hwnd, null(), 1);
    }
    state.qr_generation = state.qr_generation.wrapping_add(1);
    state.qr_focus = QR_FOCUS_COPY;
    ShowWindow(state.qr_hwnd, SW_SHOWNORMAL);
    // If the process was started with STARTUPINFO.wShowWindow = SW_HIDE (e.g.
    // launched hidden by a script), Windows applies that value to the first
    // ShowWindow call; make sure the QR window really becomes visible.
    if IsWindowVisible(state.qr_hwnd) == 0 {
        ShowWindow(state.qr_hwnd, SW_SHOWNORMAL);
    }
    SetForegroundWindow(state.qr_hwnd);
    SetFocus(state.qr_hwnd);
    UpdateWindow(state.qr_hwnd);
}

fn toggle_edge_switch(shared: &TargetShared) {
    let on = !shared.edge_switch_enabled();
    shared.set_edge_switch(on);
    println!(
        "[tray] screen-edge switching {}",
        if on { "on" } else { "off" }
    );
}

unsafe fn show_tray_menu(state: &mut WindowState) {
    let menu: HMENU = CreatePopupMenu();
    if menu.is_null() {
        return;
    }
    let status = state.shared.snapshot();
    let state_text = if status.connected() {
        "已连接"
    } else if !status.listening {
        "未监听"
    } else if status.paired {
        "已配对 · 等待连接"
    } else {
        "等待配对"
    };
    let header = wide(&format!("{} · {}", status.name, state_text));
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, header.as_ptr());
    AppendMenuW(menu, MF_SEPARATOR, 0, null());
    let edge_on = state.shared.edge_switch_enabled();
    let edge_item = wide("贴边/分区切换：边缘或分界");
    AppendMenuW(
        menu,
        MF_STRING | if edge_on { MF_CHECKED } else { 0 },
        IDM_TOGGLE_EDGE,
        edge_item.as_ptr(),
    );
    let switch_flags = if status.connected() {
        MF_STRING
    } else {
        MF_STRING | MF_GRAYED
    };
    let prev = wide("切换到上一台");
    AppendMenuW(menu, switch_flags, IDM_SWITCH_PREV, prev.as_ptr());
    let next = wide("切换到下一台");
    AppendMenuW(menu, switch_flags, IDM_SWITCH_NEXT, next.as_ptr());
    AppendMenuW(menu, MF_SEPARATOR, 0, null());
    let show = wide("显示配对二维码");
    AppendMenuW(menu, MF_STRING, IDM_SHOW_QR, show.as_ptr());
    let copy = wide("复制配对 URI");
    AppendMenuW(menu, MF_STRING, IDM_COPY_URI, copy.as_ptr());
    AppendMenuW(menu, MF_SEPARATOR, 0, null());
    let quit = wide("退出");
    AppendMenuW(menu, MF_STRING, IDM_QUIT, quit.as_ptr());

    let mut pt = POINT { x: 0, y: 0 };
    GetCursorPos(&mut pt);
    SetForegroundWindow(state.tray_hwnd);
    let cmd = TrackPopupMenuEx(
        menu,
        TPM_RIGHTBUTTON | TPM_RETURNCMD,
        pt.x,
        pt.y,
        state.tray_hwnd,
        null(),
    );
    PostMessageW(state.tray_hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);

    match cmd as usize {
        IDM_TOGGLE_EDGE => {
            toggle_edge_switch(&state.shared);
        }
        IDM_SWITCH_PREV => {
            state.shared.request_host_switch(-1, true);
        }
        IDM_SWITCH_NEXT => {
            state.shared.request_host_switch(1, true);
        }
        IDM_SHOW_QR => open_qr_window(state),
        IDM_COPY_URI => {
            let uri = state.shared.snapshot().uri;
            if copy_text_to_clipboard(state.tray_hwnd, &uri) {
                println!("[tray] pairing URI copied to clipboard");
            } else {
                eprintln!("[tray] clipboard copy failed");
            }
        }
        IDM_QUIT => quit_ui(state),
        _ => {}
    }
}

unsafe fn quit_ui(state: &mut WindowState) {
    if state.tray_added {
        let nid = fill_notify_data(state.tray_hwnd, null_mut(), "", 0, 0);
        let _ = Shell_NotifyIconW(NIM_DELETE, &nid);
        state.tray_added = false;
    }
    state.shared.request_shutdown();
    PostQuitMessage(0);
}

unsafe fn paint_qr_window(state: &WindowState, hwnd: HWND) {
    let s = state.scale;
    let mut ps: PAINTSTRUCT = zeroed();
    let hdc = BeginPaint(hwnd, &mut ps);
    let mut rc: RECT = zeroed();
    GetClientRect(hwnd, &mut rc);
    let w = rc.right - rc.left;
    let h = rc.bottom - rc.top;

    let white = CreateSolidBrush(rgb(255, 255, 255));
    FillRect(hdc, &rc, white);
    DeleteObject(white as HGDIOBJ);
    SetBkMode(hdc, TRANSPARENT as i32);

    let dark = CreateSolidBrush(rgb(0x1E, 0x1E, 0x24));
    let orange = CreateSolidBrush(rgb(0xFF, 0x80, 0x00));

    // Title bar stripe + heading (all design metrics are 96-DPI pixels).
    let stripe = RECT {
        left: 0,
        top: 0,
        right: w,
        bottom: px(s, 8.0),
    };
    FillRect(hdc, &stripe, orange);

    let title_font = CreateFontW(
        -px(s, 24.0),
        0,
        0,
        0,
        FW_BOLD as i32,
        0,
        0,
        0,
        DEFAULT_CHARSET as u32,
        0,
        0,
        CLEARTYPE_QUALITY as u32,
        0,
        wide("Microsoft YaHei UI").as_ptr(),
    );
    let old_font = SelectObject(hdc, title_font as HGDIOBJ);
    SetTextColor(hdc, rgb(0x1E, 0x1E, 0x24));
    let mut title_rect = RECT {
        left: px(s, 16.0),
        top: px(s, 20.0),
        right: w - px(s, 16.0),
        bottom: px(s, 58.0),
    };
    let title = wide("用 BreezeKeys 控制终端扫描二维码配对");
    DrawTextW(
        hdc,
        title.as_ptr(),
        -1,
        &mut title_rect,
        DT_CENTER | DT_SINGLELINE | DT_NOPREFIX,
    );

    // QR code, centered, with a 3-module quiet zone.
    if let Some(render) = &state.qr {
        let n = render.matrix.width as i32;
        let quiet = 3i32;
        let avail_w = (w - px(s, 48.0)).max(64);
        let avail_h = (h - px(s, 250.0)).max(64);
        let min_module = px(s, 2.0).max(2);
        let module = ((avail_w.min(avail_h)) / (n + quiet * 2)).max(min_module);
        let side = (n + quiet * 2) * module;
        let x0 = (w - side) / 2;
        let y0 = px(s, 72.0) + ((avail_h - side).max(0)) / 2;

        // White quiet zone (already white) then dark modules as horizontal runs.
        for y in 0..n {
            let mut x = 0;
            while x < n {
                if render.matrix.dark(x as usize, y as usize) {
                    let start = x;
                    while x < n && render.matrix.dark(x as usize, y as usize) {
                        x += 1;
                    }
                    let run = RECT {
                        left: x0 + (quiet + start) * module,
                        top: y0 + (quiet + y) * module,
                        right: x0 + (quiet + x) * module,
                        bottom: y0 + (quiet + y + 1) * module,
                    };
                    FillRect(hdc, &run, dark);
                } else {
                    x += 1;
                }
            }
        }

        // URI + hint text below the QR code.
        SelectObject(hdc, old_font);
        DeleteObject(title_font as HGDIOBJ);
        let mono_font = CreateFontW(
            -px(s, 14.0),
            0,
            0,
            0,
            400,
            0,
            0,
            0,
            DEFAULT_CHARSET as u32,
            0,
            0,
            CLEARTYPE_QUALITY as u32,
            0,
            wide("Consolas").as_ptr(),
        );
        let old_mono = SelectObject(hdc, mono_font as HGDIOBJ);
        let mut uri_rect = RECT {
            left: px(s, 16.0),
            top: y0 + side + px(s, 10.0),
            right: w - px(s, 16.0),
            bottom: y0 + side + px(s, 104.0),
        };
        let uri = wide(&wrap_uri(&render.uri, 48));
        DrawTextW(
            hdc,
            uri.as_ptr(),
            -1,
            &mut uri_rect,
            DT_CENTER | DT_WORDBREAK | DT_NOPREFIX,
        );
        SelectObject(hdc, old_mono);
        DeleteObject(mono_font as HGDIOBJ);

        let small_font = CreateFontW(
            -px(s, 13.0),
            0,
            0,
            0,
            400,
            0,
            0,
            0,
            DEFAULT_CHARSET as u32,
            0,
            0,
            CLEARTYPE_QUALITY as u32,
            0,
            wide("Microsoft YaHei UI").as_ptr(),
        );
        let old_small = SelectObject(hdc, small_font as HGDIOBJ);
        let copied = state
            .qr_copied_at
            .map(|t| t.elapsed() < Duration::from_millis(2000))
            .unwrap_or(false);
        if copied {
            SetTextColor(hdc, rgb(0x16, 0x65, 0x34));
        } else {
            SetTextColor(hdc, rgb(0x52, 0x55, 0x60));
        }
        let mut hint_rect = RECT {
            left: px(s, 16.0),
            top: h - px(s, 56.0),
            right: w - px(s, 16.0),
            bottom: h - px(s, 12.0),
        };
        let hint = wide(&if copied {
            "已复制配对信息（含敏感密钥）".to_string()
        } else if state.qr_focus == QR_FOCUS_CLOSE {
            "复制配对信息 · ▶ 关闭（空格/回车） · Tab 切换 · Esc 关闭".to_string()
        } else {
            "▶ 复制配对信息（空格/回车） · 关闭 · Tab 切换 · Esc 关闭".to_string()
        });
        DrawTextW(
            hdc,
            hint.as_ptr(),
            -1,
            &mut hint_rect,
            DT_CENTER | DT_WORDBREAK | DT_NOPREFIX,
        );
        SelectObject(hdc, old_small);
        DeleteObject(small_font as HGDIOBJ);
    }

    DeleteObject(dark as HGDIOBJ);
    DeleteObject(orange as HGDIOBJ);
    EndPaint(hwnd, &ps);
}

unsafe extern "system" fn wnd_proc(
    hwnd: HWND,
    msg: u32,
    wparam: WPARAM,
    lparam: LPARAM,
) -> LRESULT {
    let ptr = GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *mut WindowState;
    if !ptr.is_null() {
        let state = &mut *ptr;
        let is_qr = hwnd == state.qr_hwnd;
        match msg {
            WM_APP_REFRESH => {
                update_tray(state);
                return 0;
            }
            WM_TRAY => {
                let ev = (lparam & 0xFFFF) as u32;
                if ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU {
                    show_tray_menu(state);
                } else if ev == WM_LBUTTONDBLCLK {
                    open_qr_window(state);
                }
                return 0;
            }
            WM_APP_OPEN_QR => {
                open_qr_window(state);
                return 0;
            }
            WM_APP_TOGGLE_EDGE => {
                toggle_edge_switch(&state.shared);
                return 0;
            }
            WM_APP_COPY_URI => {
                let uri = state.shared.snapshot().uri;
                if copy_text_to_clipboard(hwnd, &uri) {
                    println!("[tray] pairing URI copied to clipboard");
                }
                return 0;
            }
            WM_APP_QUIT => {
                quit_ui(state);
                return 0;
            }
            WM_PAINT => {
                if is_qr {
                    paint_qr_window(state, hwnd);
                    return 0;
                }
            }
            WM_ERASEBKGND => {
                if is_qr {
                    return 1;
                }
            }
            WM_LBUTTONDOWN => {
                if is_qr {
                    state.qr_focus = QR_FOCUS_COPY;
                    let uri = state.shared.snapshot().uri;
                    if copy_text_to_clipboard(hwnd, &uri) {
                        println!("[tray] pairing URI copied to clipboard");
                        state.qr_copied_at = Some(Instant::now());
                        SetTimer(hwnd, 1, 2000, None);
                        InvalidateRect(hwnd, null(), 0);
                    }
                    return 0;
                }
            }
            WM_KEYDOWN => {
                if is_qr {
                    match qr_key_action(wparam as usize, state.qr_focus) {
                        QrKeyAction::Close => {
                            PostMessageW(hwnd, WM_CLOSE, 0, 0);
                        }
                        QrKeyAction::ToggleFocus => {
                            state.qr_focus = if state.qr_focus == QR_FOCUS_COPY {
                                QR_FOCUS_CLOSE
                            } else {
                                QR_FOCUS_COPY
                            };
                            InvalidateRect(hwnd, null(), 0);
                        }
                        QrKeyAction::Copy => {
                            let uri = state.shared.snapshot().uri;
                            if copy_text_to_clipboard(hwnd, &uri) {
                                println!("[tray] pairing URI copied to clipboard (keyboard)");
                                state.qr_copied_at = Some(Instant::now());
                                SetTimer(hwnd, 1, 2000, None);
                                InvalidateRect(hwnd, null(), 0);
                            }
                        }
                        QrKeyAction::None => {}
                    }
                    return 0;
                }
            }
            WM_TIMER => {
                if is_qr && wparam == 1 {
                    state.qr_copied_at = None;
                    KillTimer(hwnd, 1);
                    InvalidateRect(hwnd, null(), 0);
                }
                return 0;
            }
            WM_CLOSE => {
                if is_qr {
                    KillTimer(hwnd, 1);
                    ShowWindow(hwnd, SW_HIDE);
                    return 0;
                }
            }
            WM_DESTROY => {
                if hwnd == state.tray_hwnd {
                    if state.tray_added {
                        let nid = fill_notify_data(state.tray_hwnd, null_mut(), "", 0, 0);
                        let _ = Shell_NotifyIconW(NIM_DELETE, &nid);
                        state.tray_added = false;
                    }
                    if state.qr_hwnd != null_mut() {
                        DestroyWindow(state.qr_hwnd);
                        state.qr_hwnd = null_mut();
                    }
                    PostQuitMessage(0);
                }
                return 0;
            }
            _ => {}
        }
    }
    DefWindowProcW(hwnd, msg, wparam, lparam)
}

unsafe fn run_ui_thread(
    shared: Arc<TargetShared>,
    handle: Arc<UiHandle>,
    ready: mpsc::Sender<Result<(), String>>,
) {
    // Become DPI-aware before creating any window so the QR window and its
    // GDI text/QR modules are crisp at 125%/150%/200% display scaling.
    SetProcessDPIAware();
    let scale = system_scale();
    let hinstance = GetModuleHandleW(null());
    let class = wide(WINDOW_CLASS);
    let wc = WNDCLASSEXW {
        cbSize: size_of::<WNDCLASSEXW>() as u32,
        style: CS_HREDRAW | CS_VREDRAW,
        lpfnWndProc: Some(wnd_proc),
        cbClsExtra: 0,
        cbWndExtra: 0,
        hInstance: hinstance,
        hIcon: null_mut(),
        hCursor: LoadCursorW(null_mut(), IDC_ARROW),
        hbrBackground: null_mut(),
        lpszMenuName: null(),
        lpszClassName: class.as_ptr(),
        hIconSm: null_mut(),
    };
    if RegisterClassExW(&wc) == 0 {
        let _ = ready.send(Err("RegisterClassExW failed".into()));
        return;
    }

    let name = shared.snapshot().name;
    let tray_title = wide(&format!("BreezeKeys Tray {name}"));
    let tray_hwnd = CreateWindowExW(
        0,
        class.as_ptr(),
        tray_title.as_ptr(),
        0, // hidden message-only style top-level window
        0,
        0,
        0,
        0,
        null_mut(),
        null_mut(),
        hinstance,
        null_mut(),
    );
    if tray_hwnd.is_null() {
        let _ = ready.send(Err("CreateWindowExW(tray) failed".into()));
        return;
    }

    // Render the tray icon at the system small-icon size (16 px at 100%,
    // 32 px at 200% scaling) so it stays sharp in the notification area.
    let icon_px = GetSystemMetrics(SM_CXSMICON).clamp(16, 64) as u32;
    let icon_waiting = make_hicon(icon_px, TrayIconState::WaitingPair);
    let icon_paired_idle = make_hicon(icon_px, TrayIconState::PairedIdle);
    let icon_offline = make_hicon(icon_px, TrayIconState::NotListening);
    let icon_connected = make_hicon(icon_px, TrayIconState::Connected);
    if icon_waiting.is_null()
        || icon_paired_idle.is_null()
        || icon_offline.is_null()
        || icon_connected.is_null()
    {
        let _ = ready.send(Err("CreateIconIndirect failed".into()));
        return;
    }
    println!("[tray] DPI scale {:.2}x, tray icon {}px", scale, icon_px);

    let mut state = Box::new(WindowState {
        shared,
        scale,
        tray_hwnd,
        qr_hwnd: null_mut(),
        icon_waiting,
        icon_paired_idle,
        icon_offline,
        icon_connected,
        current_state: TrayIconState::NotListening,
        tray_added: false,
        last_tip: String::new(),
        last_uri: String::new(),
        qr: None,
        qr_generation: 0,
        qr_copied_at: None,
        qr_focus: 0,
    });
    let state_ptr: *mut WindowState = &mut *state;
    SetWindowLongPtrW(tray_hwnd, GWLP_USERDATA, state_ptr as isize);
    handle.hwnd.store(tray_hwnd as isize, Ordering::Release);

    update_tray(&mut state);
    if !state.tray_added {
        let _ = ready.send(Err("Shell_NotifyIconW(NIM_ADD) failed".into()));
        return;
    }
    println!("[tray] Windows system tray icon active (right-click for pairing QR / URI)");
    let _ = ready.send(Ok(()));

    let mut msg: MSG = zeroed();
    while GetMessageW(&mut msg, null_mut(), 0, 0) > 0 {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    // Cleanup icons (window already destroyed in WM_DESTROY).
    for icon in [
        state.icon_waiting,
        state.icon_paired_idle,
        state.icon_offline,
        state.icon_connected,
    ] {
        if !icon.is_null() {
            DestroyIcon(icon);
        }
    }
    handle.hwnd.store(0, Ordering::Release);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn qr_keyboard_shortcuts_are_explicit() {
        assert_eq!(
            qr_key_action(VK_ESCAPE_KEY, QR_FOCUS_COPY),
            QrKeyAction::Close
        );
        assert_eq!(
            qr_key_action(VK_ESCAPE_KEY, QR_FOCUS_CLOSE),
            QrKeyAction::Close
        );
        assert_eq!(
            qr_key_action(VK_TAB_KEY, QR_FOCUS_COPY),
            QrKeyAction::ToggleFocus
        );
        assert_eq!(
            qr_key_action(VK_TAB_KEY, QR_FOCUS_CLOSE),
            QrKeyAction::ToggleFocus
        );
        assert_eq!(
            qr_key_action(VK_RETURN_KEY, QR_FOCUS_COPY),
            QrKeyAction::Copy
        );
        assert_eq!(
            qr_key_action(VK_SPACE_KEY, QR_FOCUS_COPY),
            QrKeyAction::Copy
        );
        assert_eq!(
            qr_key_action(VK_RETURN_KEY, QR_FOCUS_CLOSE),
            QrKeyAction::Close
        );
        assert_eq!(
            qr_key_action(VK_SPACE_KEY, QR_FOCUS_CLOSE),
            QrKeyAction::Close
        );
        assert_eq!(qr_key_action(0x41, QR_FOCUS_COPY), QrKeyAction::None);
    }
}
