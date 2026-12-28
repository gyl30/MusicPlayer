#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

use std::sync::{Arc, Mutex, Weak};

use base64::{Engine, engine::general_purpose::STANDARD};
use player_core::{Command, Player, Snapshot};
use player_desktop::{Tray, TrayEvent, lyrics::Expansion};
use serde::Serialize;
use tauri::{DragDropEvent, Manager, RunEvent, State, WindowEvent};

#[derive(Serialize)]
struct Frame {
    state: Snapshot,
    tracks_changed: bool,
    tree_changed: bool,
    playlists_changed: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    tint: Option<[u8; 3]>,
    #[serde(skip_serializing_if = "Option::is_none")]
    icons: Option<std::collections::BTreeMap<&'static str, String>>,
    lyrics_changed: bool,
    sung_utf16: usize,
    #[serde(skip_serializing_if = "Option::is_none")]
    cover: Option<String>,
}

// 每次只传当前页面需要且发生变化的集合，避免在歌单页重复传输活跃歌单。
#[tauri::command]
async fn poll(
    player: State<'_, Weak<Player>>,
    previous: State<'_, Mutex<Option<Snapshot>>>,
    full: bool,
) -> Result<Frame, &'static str> {
    if !full {
        let updates = player.upgrade().ok_or("播放器已退出")?.updates();
        updates.recv().await.map_err(|_| "播放器已退出")?;
    }
    let mut state = player.upgrade().ok_or("播放器已退出")?.snapshot();
    let last = previous
        .lock()
        .map_err(|_| "界面状态不可用")?
        .replace(state.clone());
    let last = last.as_ref().filter(|_| !full);
    let tracks_changed = state.playlist.is_none()
        && last
            .is_none_or(|old| old.playlist.is_some() || !Arc::ptr_eq(&old.tracks, &state.tracks));
    let lyrics_changed = last.is_none_or(|old| !Arc::ptr_eq(&old.lyrics, &state.lyrics));
    let tree_changed = state.playlist.is_some()
        && last.is_none_or(|old| old.playlist.is_none() || !Arc::ptr_eq(&old.tree, &state.tree));
    let playlists_changed = last.is_none_or(|old| !Arc::ptr_eq(&old.playlists, &state.playlists));
    if !playlists_changed {
        state.playlists = Arc::default();
    }
    if last.and_then(|old| state.new_transfer(old)).is_none() {
        state.transfer = None;
    }
    if !tree_changed {
        state.tree = Arc::default();
    }
    let icons = last.is_none_or(|old| old.theme != state.theme).then(|| {
        [
            "play",
            "pause",
            "previous",
            "next",
            "repeat",
            "repeat-one",
            "shuffle",
            "sequential",
            "stop",
            "volume",
            "volume-muted",
            "add",
            "search",
            "lyrics",
            "lyrics-active",
            "lyrics-unavailable",
            "theme",
            "app_icon",
            "song",
            "minimize",
            "maximize",
            "restore",
            "close",
            "window-close",
            "window-minimize",
            "window-zoom",
            "scroll-up",
            "scroll-down",
            "chevron-right",
            "chevron-down",
            "clear",
        ]
        .into_iter()
        .map(|name| {
            let size = if name == "song" { 128 } else { 64 };
            let png = player_desktop::icon_png(state.theme, name, size);
            (name, STANDARD.encode(png.as_slice()))
        })
        .collect()
    });
    if !tracks_changed {
        state.tracks = Arc::default();
    }
    let sung_utf16 = state.line.map_or(0, |i| {
        state.lyrics[i].text[..state.sung].encode_utf16().count()
    });
    if !lyrics_changed {
        state.lyrics = Arc::default();
    }
    let cover_changed = match (last.map(|s| &s.cover), &state.cover) {
        (Some(Some(old)), Some(new)) => !Arc::ptr_eq(old, new),
        (Some(None), None) => false,
        _ => true,
    };
    let cover = cover_changed.then(|| {
        state
            .cover
            .as_ref()
            .map_or_else(String::new, |png| STANDARD.encode(png.as_slice()))
    });
    let tint = (cover_changed || icons.is_some()).then(|| {
        player_desktop::tint::cover_tint(
            state.theme,
            state.cover.as_ref().map_or(&[], |png| png.as_slice()),
        )
    });
    Ok(Frame {
        state,
        sung_utf16,
        tint,
        playlists_changed,
        tracks_changed,
        tree_changed,
        icons,
        lyrics_changed,
        cover,
    })
}

#[tauri::command]
fn dispatch(player: State<'_, Weak<Player>>, command: Command) -> Result<(), &'static str> {
    if matches!(command, Command::Import(_) | Command::ImportTo(..)) {
        return Err("请通过系统对话框或拖放添加音乐");
    }
    player.upgrade().ok_or("播放器已退出")?.send(command);
    Ok(())
}

#[tauri::command]
async fn pick(
    player: State<'_, Weak<Player>>,
    folder: bool,
    playlist: Option<player_core::PlaylistId>,
) -> Result<(), &'static str> {
    let dialog = rfd::AsyncFileDialog::new();
    let files = if folder {
        dialog.pick_folders().await
    } else {
        dialog
            .add_filter("音频文件", player_core::AUDIO_EXTENSIONS)
            .pick_files()
            .await
    };
    if let Some(files) = files {
        let player = player.upgrade().ok_or("播放器已退出")?;
        player.send(Command::ImportTo(
            playlist,
            files.into_iter().map(|f| f.path().to_owned()).collect(),
        ));
    }
    Ok(())
}

// 只收回为歌词增加的宽度，不覆盖用户拖动窗口后的尺寸。
#[tauri::command]
fn set_lyrics_open(
    window: tauri::WebviewWindow,
    expansion: State<'_, Mutex<Expansion>>,
    open: bool,
) -> Result<(), String> {
    let mut expansion = expansion.lock().map_err(|_| "窗口尺寸不可用")?;
    resize_lyrics(&window, &mut expansion, open).map_err(|e| e.to_string())
}

fn resize_lyrics(
    window: &tauri::WebviewWindow,
    expansion: &mut Expansion,
    open: bool,
) -> tauri::Result<()> {
    if window.is_maximized()? || window.is_fullscreen()? {
        return Ok(());
    }
    let Some(monitor) = window.current_monitor()? else {
        return Ok(());
    };
    let scale = window.scale_factor()?;
    let area = monitor.work_area();
    let left = area.position.to_logical::<f32>(scale).x;
    let right = left + area.size.to_logical::<f32>(scale).width;
    let mut size = window.inner_size()?.to_logical::<f32>(scale);
    let pos = window
        .outer_position()
        .ok()
        .map(|p| p.to_logical::<f32>(scale));
    let mut next = *expansion;
    let (width, moved) = next.resize(open, size.width, pos.map(|p| p.x), left..right);
    if width != size.width {
        size.width = width;
        window.set_size(size)?;
    }
    *expansion = next;
    if let (Some(mut pos), Some(x)) = (pos, moved) {
        pos.x = x;
        window.set_position(pos)?;
    }
    Ok(())
}

fn main() -> anyhow::Result<()> {
    // WebView 持有的应用句柄可能超过事件循环的生命周期。主函数独占播放器的强引用。
    let player = Arc::new(Player::new()?);
    let (width, height, maximized) = player.snapshot().window_size;
    let app = tauri::Builder::default()
        .setup(move |app| {
            if let Some(window) = app.get_webview_window("main") {
                window.set_size(tauri::LogicalSize::new(width.max(340), height.max(400)))?;
                if maximized {
                    window.maximize()?;
                }
            }
            Ok(())
        })
        .manage(Arc::downgrade(&player))
        .manage(Mutex::new(None::<Snapshot>))
        .manage(Mutex::new(Expansion::default()))
        .invoke_handler(tauri::generate_handler![
            poll,
            dispatch,
            pick,
            set_lyrics_open
        ])
        .on_window_event(|window, event| {
            if let WindowEvent::Resized(size) = event
                && let Some(player) = window.state::<Weak<Player>>().upgrade()
                && let Ok(scale) = window.scale_factor()
                && let Ok(maximized) = window.is_maximized()
                && size.width != 0
                && size.height != 0
            {
                let mut size = size.to_logical::<u32>(scale);
                if maximized {
                    (size.width, size.height, _) = player.snapshot().window_size;
                } else if size.width >= 700 {
                    let stored = window.state::<Mutex<Expansion>>();
                    let Ok(growth) = stored.try_lock() else {
                        return;
                    };
                    size.width = size
                        .width
                        .saturating_sub(growth.growth.round() as u32)
                        .max(340);
                }
                player.send(Command::WindowSize(size.width, size.height, maximized));
            }
            if let WindowEvent::DragDrop(DragDropEvent::Drop { paths, position }) = event
                && let Some(webview) = window.get_webview_window("main")
            {
                let player = window.state::<Weak<Player>>().inner().clone();
                let files = paths.clone();
                let query = format!("dropPlaylist({}, {})", position.x, position.y);
                let result = webview.eval_with_callback(query, move |result| {
                    if let Some(player) = player.upgrade() {
                        player_desktop::drop_files::import(
                            &player,
                            result.parse().ok(),
                            files.clone(),
                        );
                    }
                });
                if result.is_err()
                    && let Some(player) = window.state::<Weak<Player>>().upgrade()
                {
                    player.send(Command::Import(paths.clone()));
                }
            }
        })
        .build(tauri::generate_context!())?;
    let handle = app.handle().clone();
    let tray = Tray::new(move |event| {
        let Some(window) = handle.get_webview_window("main") else {
            return;
        };
        match event {
            TrayEvent::Quit => handle.exit(0),
            TrayEvent::Toggle if window.is_visible().unwrap_or(false) => {
                let _ = window.hide();
            }
            TrayEvent::Toggle | TrayEvent::Show => {
                let _ = window.show();
                let _ = window.unminimize();
                let _ = window.set_focus();
            }
        }
    });
    let code = app.run_return(move |app, event| {
        if let RunEvent::WindowEvent {
            label,
            event: WindowEvent::CloseRequested { api, .. },
            ..
        } = event
            && tray.available()
            && let Some(window) = app.get_webview_window(&label)
            && window.hide().is_ok()
        {
            api.prevent_close();
            Tray::notify_hidden();
        }
    });
    anyhow::ensure!(code == 0, "应用退出码 {code}");
    Ok(())
}
