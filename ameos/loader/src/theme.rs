use crossterm::style::Color;

pub struct Theme {
    pub border: Color,
    pub title: Color,
    pub selected: Color,
    pub normal: Color,
    pub status: Color,
    pub error: Color,
    pub muted: Color,
    pub accent: Color,
}

impl Theme {
    pub fn ameos() -> Self {
        Self {
            border: Color::Cyan,
            title: Color::White,
            selected: Color::Yellow,
            normal: Color::White,
            status: Color::Green,
            error: Color::Red,
            muted: Color::DarkGrey,
            accent: Color::Cyan,
        }
    }
}

pub const LOGO: &str = "\
    ___                  ____  _____\n\
   /   |  ____ ___  ___ / __ \\/ ___/\n\
  / /| | / __ `__ \\/ _ \\ / / /\\__ \\ \n\
 / ___ |/ / / / / /  __/ /_/ /___/ / \n\
/_/  |_/_/ /_/ /_/\\___/\\____//____/  ";
