//! 窗口由各框架的主线程管理，托盘只通知用户意图。
pub mod drop_files;
mod icons;
pub mod layout;
pub mod library;
pub mod lyrics;
pub mod theme;
pub mod tint;
pub mod transport;
pub use icons::icon_png;
use std::sync::{
    Arc,
    atomic::{AtomicBool, Ordering},
};

pub const WINDOW_TITLE: &str = "音乐播放器";

#[cfg(target_os = "linux")]
pub fn x11_window_id(window: &(impl raw_window_handle::HasWindowHandle + ?Sized)) -> Option<u32> {
    use raw_window_handle::RawWindowHandle;
    match window.window_handle().ok()?.as_raw() {
        RawWindowHandle::Xlib(w) => u32::try_from(w.window).ok(),
        RawWindowHandle::Xcb(w) => Some(w.window.get()),
        _ => None,
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum TrayEvent {
    Toggle,
    Show,
    Quit,
}

#[derive(Clone)]
pub struct Tray {
    available: Arc<AtomicBool>,
    #[cfg(target_os = "linux")]
    handle: Option<Arc<ksni::blocking::Handle<linux::Item>>>,
}

impl Tray {
    pub fn new(callback: impl Fn(TrayEvent) + Send + Sync + 'static) -> Self {
        let available = Arc::new(AtomicBool::new(false));
        #[cfg(target_os = "linux")]
        {
            use ksni::blocking::TrayMethods;
            let item = linux::Item {
                callback: Box::new(callback),
                available: available.clone(),
            };
            // ksni 的阻塞 API 不能在已有的 Tokio 运行时里直接调用。
            let handle = std::thread::spawn(move || item.spawn())
                .join()
                .ok()
                .and_then(Result::ok)
                .map(Arc::new);
            available.store(handle.is_some(), Ordering::Release);
            Self { available, handle }
        }
        #[cfg(not(target_os = "linux"))]
        {
            #[cfg(any(target_os = "macos", target_os = "windows"))]
            available.store(native::install(callback).is_ok(), Ordering::Release);
            Self { available }
        }
    }

    pub fn available(&self) -> bool {
        #[cfg(target_os = "linux")]
        if self.handle.as_ref().is_none_or(|h| h.is_stopped()) {
            return false;
        }
        self.available.load(Ordering::Acquire)
    }

    pub fn close_to_tray(&self) -> bool {
        if !self.available() {
            return false;
        }
        Self::notify_hidden();
        true
    }

    /// 仅由关闭窗口的路径调用，主动点击托盘隐藏时无需提示。
    pub fn notify_hidden() {
        static HINT: std::sync::Once = std::sync::Once::new();
        HINT.call_once(|| {
            let _ = std::thread::Builder::new().spawn(show_tray_hint);
        });
    }
}

fn show_tray_hint() {
    let Ok(dir) = player_core::Player::data_dir() else {
        return;
    };
    let marker = dir.join("tray_hint_shown");
    if std::fs::File::create_new(&marker).is_err() {
        return;
    }
    if notify_rust::Notification::new()
        .appname("MusicPlayer")
        .summary("MusicPlayer 仍在运行")
        .body("窗口已隐藏到系统托盘，可从托盘图标重新打开或退出。")
        .show()
        .is_err()
    {
        let _ = std::fs::remove_file(marker);
    }
}

#[cfg(target_os = "linux")]
mod linux {
    use super::*;
    pub struct Item {
        pub callback: Box<dyn Fn(TrayEvent) + Send + Sync>,
        pub available: Arc<AtomicBool>,
    }
    impl ksni::Tray for Item {
        fn id(&self) -> String {
            "musicplayer-rust".into()
        }
        fn title(&self) -> String {
            "MusicPlayer".into()
        }
        fn icon_pixmap(&self) -> Vec<ksni::Icon> {
            [16, 24, 32, 48]
                .into_iter()
                .map(|side| {
                    let png = icon_png(player_core::Theme::Light, "app_icon", side);
                    let mut data = image::load_from_memory(&png)
                        .expect("内置图标")
                        .into_rgba8()
                        .into_raw();
                    for pixel in data.as_chunks_mut::<4>().0 {
                        pixel.rotate_right(1);
                    }
                    ksni::Icon {
                        width: side as i32,
                        height: side as i32,
                        data,
                    }
                })
                .collect()
        }
        fn activate(&mut self, _: i32, _: i32, _: Option<String>) {
            (self.callback)(TrayEvent::Toggle);
        }
        fn menu(&self) -> Vec<ksni::MenuItem<Self>> {
            [("显示/隐藏", TrayEvent::Toggle), ("退出", TrayEvent::Quit)]
                .map(|(label, event)| {
                    ksni::menu::StandardItem {
                        label: label.into(),
                        activate: Box::new(move |item: &mut Self, _| (item.callback)(event)),
                        ..Default::default()
                    }
                    .into()
                })
                .into()
        }
        fn tray_unavailable(&self, _: ksni::Error) -> bool {
            self.available.store(false, Ordering::Release);
            (self.callback)(TrayEvent::Show);
            true
        }
        fn tray_available(&self) {
            self.available.store(true, Ordering::Release);
        }
    }
}

#[cfg(any(target_os = "windows", target_os = "macos"))]
mod native {
    use super::*;
    use std::{cell::RefCell, error::Error};
    use tray_icon::{
        Icon, MouseButton, MouseButtonState, TrayIcon, TrayIconBuilder, TrayIconEvent,
        menu::{Menu, MenuEvent, MenuItem},
    };
    // 操作系统的托盘句柄必须由创建它的 UI 线程持有。
    thread_local! {static ICON: RefCell<Option<TrayIcon>>=const {RefCell::new(None)};}
    pub fn install(
        callback: impl Fn(TrayEvent) + Send + Sync + 'static,
    ) -> Result<(), Box<dyn Error>> {
        let image = image::load_from_memory(include_bytes!("../../../packaging/app_icon.ico"))?
            .thumbnail(32, 32)
            .to_rgba8();
        let (w, h) = image.dimensions();
        let toggle = MenuItem::new("显示/隐藏", true, None);
        let quit = MenuItem::new("退出", true, None);
        let menu = Menu::with_items(&[&toggle, &quit])?;
        let icon = TrayIconBuilder::new()
            .with_tooltip("MusicPlayer")
            .with_icon(Icon::from_rgba(image.into_raw(), w, h)?)
            .with_menu(Box::new(menu))
            .with_menu_on_left_click(false)
            .build()?;
        let toggle_id = toggle.id().clone();
        let quit_id = quit.id().clone();
        let handler = Arc::new(callback);
        let click = handler.clone();
        TrayIconEvent::set_event_handler(Some(move |event| {
            if matches!(
                event,
                TrayIconEvent::Click {
                    button: MouseButton::Left,
                    button_state: MouseButtonState::Up,
                    ..
                }
            ) {
                click(TrayEvent::Toggle);
            }
        }));
        MenuEvent::set_event_handler(Some(move |event: MenuEvent| {
            if event.id == toggle_id {
                handler(TrayEvent::Toggle);
            }
            if event.id == quit_id {
                handler(TrayEvent::Quit);
            }
        }));
        ICON.with(|slot| slot.replace(Some(icon)));
        Ok(())
    }
}
