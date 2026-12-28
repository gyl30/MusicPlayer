//! 系统只决定明暗，亮色风格由用户选择。会话中的 theme 仍是界面实际显示的主题。
use super::{Engine, Theme};
use crossbeam_channel::{Receiver, unbounded};
use mundy::{ColorScheme, Interest, Preferences, Subscription};
use std::time::Duration;

pub(crate) struct SystemTheme {
    _subscription: Subscription,
    pub changes: Receiver<bool>,
}

impl SystemTheme {
    // macOS 要求从主线程订阅。订阅不持有 Player，也不会阻止播放线程退出。
    pub fn watch() -> Self {
        let (sender, changes) = unbounded();
        let subscription = Preferences::subscribe(Interest::ColorScheme, move |preferences| {
            // GNOME 等桌面退出夜间模式时可能报告 NoPreference。
            let _ = sender.send(preferences.color_scheme == ColorScheme::Dark);
        });
        Self {
            _subscription: subscription,
            changes,
        }
    }

    pub fn initialize(&self, engine: &mut Engine) {
        // 订阅与打开曲库并行。门户响应慢时先显示保存的主题，稍后再接收通知。
        if let Ok(dark) = self.changes.recv_timeout(Duration::from_millis(50)) {
            engine.system_theme_changed(dark);
        }
    }
}

impl Engine {
    pub(super) fn choose_theme(&mut self, theme: Theme) {
        if theme != Theme::Dark {
            self.light_theme = theme;
        }
        self.state.theme = theme;
    }

    pub(super) fn system_theme_changed(&mut self, dark: bool) {
        // 同一明暗状态下保留手动选择，包括退出再打开的情况。
        if self.system_dark != dark {
            self.system_dark = dark;
            self.state.theme = if dark { Theme::Dark } else { self.light_theme };
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{Command, library::Library, playback::Output};
    use anyhow::Result;

    #[test]
    fn legacy_sessions_remember_each_light_style_across_night_and_restart() -> Result<()> {
        for light in [Theme::Light, Theme::Xp, Theme::Mac] {
            let dir = tempfile::tempdir()?;
            let db = Library::open(dir.path())?;
            let old = serde_json::json!({
                "theme": light, "mode": "ListLoop", "volume": 37, "position_ms": 0, "grouping": "None"
            });
            db.save("ui", &old.to_string())?;
            let mut engine = Engine::new(db, "ui".into())?;
            engine.system_theme_changed(true);
            assert_eq!(engine.state.theme, Theme::Dark);
            engine.save()?;
            drop(engine);

            let mut reopened = Engine::new(Library::open(dir.path())?, "ui".into())?;
            reopened.system_theme_changed(true);
            assert_eq!(reopened.state.theme, Theme::Dark);
            reopened.system_theme_changed(false);
            assert_eq!(reopened.state.theme, light);
            assert_eq!(reopened.state.volume, 37);
        }
        Ok(())
    }

    #[test]
    fn repeated_notifications_preserve_manual_choice_and_dark_never_replaces_light() -> Result<()> {
        let dir = tempfile::tempdir()?;
        let mut engine = Engine::new(Library::open(dir.path())?, "ui".into())?;
        let mut output = Output::default();
        engine.system_theme_changed(true);
        engine.apply(Command::CycleTheme, &mut output)?;
        engine.system_theme_changed(true);
        assert_eq!(engine.state.theme, Theme::Xp);
        engine.apply(Command::SetTheme(Theme::Mac), &mut output)?;
        engine.save()?;
        drop(engine);

        let mut engine = Engine::new(Library::open(dir.path())?, "ui".into())?;
        engine.system_theme_changed(true);
        assert_eq!(engine.state.theme, Theme::Mac);
        engine.apply(Command::SetTheme(Theme::Dark), &mut output)?;
        for _ in 0..4 {
            engine.system_theme_changed(true);
            engine.system_theme_changed(false);
            assert_eq!(engine.state.theme, Theme::Mac);
        }
        Ok(())
    }
}
