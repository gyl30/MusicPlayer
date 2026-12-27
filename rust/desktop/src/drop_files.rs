//! 原生文件拖入。文件路径只来自窗口系统，界面只负责命中歌单。
use player_core::{Command, Player, PlaylistId};
use raw_window_handle::HasWindowHandle;
use std::path::PathBuf;

pub fn import(player: &Player, target: Option<PlaylistId>, paths: Vec<PathBuf>) {
    if !paths.is_empty() {
        player.send(Command::ImportTo(target, paths));
    }
}

// winit 的 DroppedFile 不含落点，X11 拖动期间的 CursorMoved 也不会更新。
#[cfg(target_os = "linux")]
pub fn position(window: &(impl HasWindowHandle + ?Sized), scale: f32) -> Option<(f32, f32)> {
    use x11rb::protocol::xproto::ConnectionExt;
    let id = crate::x11_window_id(window)?;
    let (conn, _) = x11rb::connect(None).ok()?;
    let p = conn.query_pointer(id).ok()?.reply().ok()?;
    p.same_screen
        .then_some((f32::from(p.win_x) / scale, f32::from(p.win_y) / scale))
}

#[cfg(not(target_os = "linux"))]
pub fn position(_: &(impl HasWindowHandle + ?Sized), _: f32) -> Option<(f32, f32)> {
    None
}
