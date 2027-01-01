// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use std::fmt;
use std::io::{Read, Write};
use std::str::FromStr;
use std::sync::atomic::{AtomicBool, AtomicU8, Ordering};

use console::{Term, WithoutAnsi, colors_enabled_stderr, style};
use dialoguer::{Input, Password};

use crate::strings::indent::indent;
use crate::{QuackError, QuackResult, QuackResultContext};

/// A struct which is responsible for printing.
pub struct Terminal {
    term: Term,
    verbosity: AtomicVerbosity,
    colors_enabled: AtomicBool,
}

impl fmt::Debug for Terminal {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("Terminal")
            .field("verbosity", &self.verbosity)
            .field("colors_enabled", &self.colors_enabled)
            .finish_non_exhaustive()
    }
}

/// Atomic version of [`Verbosity`].
pub struct AtomicVerbosity {
    inner: AtomicU8,
}

impl fmt::Debug for AtomicVerbosity {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let text = match self.inner.load(Ordering::Acquire) {
            atomic_verbosity::QUIET => "quiet",
            atomic_verbosity::DEFAULT => "default",
            atomic_verbosity::VERBOSE => "verbose",
            _ => "unknown",
        };
        f.debug_tuple("AtomicVerbosity").field(&text).finish()
    }
}

impl AtomicVerbosity {
    /// Returns `true` if this verbosity is quiet.
    pub fn is_quiet(&self) -> bool {
        self.inner.load(Ordering::Acquire) == atomic_verbosity::QUIET
    }

    /// Returns `true` if this verbosity is verbose.
    pub fn is_verbose(&self) -> bool {
        self.inner.load(Ordering::Acquire) == atomic_verbosity::VERBOSE
    }

    /// Set this `verbosity` as quiet.
    pub fn set_quiet(&self) {
        self.inner.store(atomic_verbosity::QUIET, Ordering::Release);
    }

    /// Set this `verbosity` as verbose.
    pub fn set_verbose(&self) {
        self.inner
            .store(atomic_verbosity::VERBOSE, Ordering::Release);
    }
}

impl Default for AtomicVerbosity {
    fn default() -> Self {
        Self {
            inner: AtomicU8::new(atomic_verbosity::DEFAULT),
        }
    }
}

mod atomic_verbosity {
    pub(super) const QUIET: u8 = 0;
    pub(super) const DEFAULT: u8 = 1;
    pub(super) const VERBOSE: u8 = 2;
}

macro_rules! delegate_styles {
    (
        FunctionName: $name:ident $(,)?
        VerboseName: $verbose:ident $(,)?
        IgnoringVerbosity: $ignoring:ident $(,)?
        Prefix: $value:literal $(,)?
        OptionalStyles: $( $opt:ident $(+)? )* $(,)?
    ) => {
        #[inline]
        /// Print a
        #[doc = stringify!($name)]
        /// message to the terminal.
        pub fn $name(&self, text: impl ::std::fmt::Display) -> QuackResult<()> {
            let full_text = format!("{} {}", style($value)$(.$opt())*, text);
            let full_text = indent_without_first_line(full_text, $value.len() + 1);
            self.print(full_text)
        }

        #[inline]
        /// Print a
        #[doc = stringify!($name)]
        /// message to the terminal.
        #[allow(dead_code)]
        pub(crate) fn $ignoring(&self, text: impl ::std::fmt::Display) -> QuackResult<()> {
            let full_text = format!("{} {}", style($value)$(.$opt())*, text);
            let full_text = indent_without_first_line(full_text, $value.len() + 1);
            self.print_ignoring_verbosity(full_text)
        }

        #[inline]
        /// Print a verbose
        #[doc = stringify!($name)]
        /// message to the terminal.
        pub fn $verbose(&self, text: impl ::std::fmt::Display) -> QuackResult<()> {
            let full_text = format!("{} {}", style($value)$(.$opt())*, text);
            let full_text = indent_without_first_line(full_text, $value.len() + 1);
            self.print_verbose(full_text)
        }
    }
}

#[derive(Debug, Default, Clone, Copy)]
pub enum Verbosity {
    Quiet,
    #[default]
    Default,
    Verbose,
}

impl Verbosity {
    #[inline]
    /// Check if this verbosity is quiet.
    pub fn is_quiet(self) -> bool {
        matches!(self, Verbosity::Quiet)
    }

    #[inline]
    /// Check if this verbosity is verbose.
    pub fn is_verbose(self) -> bool {
        matches!(self, Verbosity::Verbose)
    }
}

impl Default for Terminal {
    fn default() -> Self {
        Self::new()
    }
}

impl Terminal {
    /// Get the default [`Terminal`].
    pub fn new() -> Terminal {
        Terminal {
            term: Term::stderr(),
            verbosity: AtomicVerbosity::default(),
            colors_enabled: AtomicBool::new(colors_enabled_stderr()),
        }
    }

    /// Set [`Verbosity`] on this [`Terminal`].
    pub fn set_verbosity(&self, verbosity: Verbosity) {
        match verbosity {
            Verbosity::Quiet => self.verbosity.set_quiet(),
            Verbosity::Default => {}
            Verbosity::Verbose => self.verbosity.set_verbose(),
        }
    }

    /// Set whether colors are enabled on this terminal.
    pub fn set_color(&self, colors_enabled: bool) {
        self.colors_enabled.store(colors_enabled, Ordering::Release);
    }

    /// Print a generic message to the terminal.
    ///
    /// If [`Verbosity`] is [`Quiet`](Verbosity::Quiet), this has no effect.
    pub fn print(&self, text: impl fmt::Display) -> QuackResult<()> {
        if self.verbosity.is_quiet() {
            return Ok(());
        }

        self.print_ignoring_verbosity(text)
    }

    /// Print a generic message to the terminal, ignoring [`Verbosity`].
    ///
    /// Only used by panic hook.
    pub(crate) fn print_ignoring_verbosity(&self, text: impl fmt::Display) -> QuackResult<()> {
        let text = text.to_string();
        if !self.colors_enabled.load(Ordering::Acquire) {
            self.term.write_line(&WithoutAnsi::new(&text).to_string())
        } else {
            self.term.write_line(&text)
        }
        .context("failed to print a message")
    }

    #[inline]
    /// Print a generic verbose message to the terminal.
    ///
    /// If [`Verbosity`] is not [`Verbose`](Verbosity::Verbose), this has no effect.
    pub fn print_verbose(&self, text: impl fmt::Display) -> QuackResult<()> {
        if !self.verbosity.is_verbose() {
            return Ok(());
        }
        self.print(text)
    }

    delegate_styles! {
        FunctionName: error
        VerboseName: error_verbose
        IgnoringVerbosity: error_ignoring_verbosity
        Prefix: "error:"
        OptionalStyles: red + bold
    }

    delegate_styles! {
        FunctionName: warning
        VerboseName: warning_verbose
        IgnoringVerbosity: warning_ignoring_verbosity
        Prefix: "warning:"
        OptionalStyles: yellow + bold
    }

    delegate_styles! {
        FunctionName: info
        VerboseName: info_verbose
        IgnoringVerbosity: info_ignoring_verbosity
        Prefix: "info:"
        OptionalStyles: cyan + bold
    }

    delegate_styles! {
        FunctionName: note
        VerboseName: note_verbose
        IgnoringVerbosity: note_ignoring_verbosity
        Prefix: "note:"
        OptionalStyles: cyan + bold
    }

    delegate_styles! {
        FunctionName: hint
        VerboseName: hint_verbose
        IgnoringVerbosity: hint_ignoring_verbosity
        Prefix: "hint:"
        OptionalStyles: cyan + bold
    }

    delegate_styles! {
        FunctionName: critical
        VerboseName: critical_verbose
        IgnoringVerbosity: critical_ignoring_verbosity
        Prefix: "critical:"
        OptionalStyles: red + bold + reverse
    }

    /// Get the [`Verbosity`] of this [`Terminal`].
    pub fn verbosity(&self) -> &AtomicVerbosity {
        &self.verbosity
    }

    /// Get the underlying [`Term`] used for printing.
    pub fn term(&self) -> &Term {
        &self.term
    }

    /// Get a [`String`] input from the user.
    pub fn prompt_once(&self, prompt: impl Into<String>) -> QuackResult<String> {
        Ok(Input::new()
            .with_prompt(prompt)
            .interact_text_on(&self.term)?)
    }

    /// Get a [`String`] input from the user as password.
    /// This means that the inputted letters are invisible.
    pub fn password_once(&self, prompt: impl Into<String>) -> QuackResult<String> {
        Ok(Password::new()
            .with_prompt(prompt)
            .interact_on(&self.term)?)
    }

    /// Get a [`String`] input from the user, with a default value supplied.
    pub fn prompt_once_with_default(
        &self,
        prompt: impl Into<String>,
        default: String,
    ) -> QuackResult<String> {
        Ok(Input::new()
            .with_prompt(prompt)
            .default(default)
            .interact_text_on(&self.term)?)
    }

    /// Prompt user for an input until it can be correctly deserialized.
    pub fn prompt_until_valid<T>(&self, prompt: impl Into<String> + Clone) -> T
    where
        T: fmt::Display + FromStr<Err = QuackError> + Clone,
    {
        loop {
            let input = Input::<'_, ParseProxy<T>>::new()
                .with_prompt(prompt.clone())
                .interact_text_on(&self.term);
            if let Ok(t) = input {
                return t.0;
            }
        }
    }

    /// Prompt user for an input until it can be correctly deserialized, with a default value supplied.
    pub fn prompt_until_valid_with_default<T>(
        &self,
        prompt: impl Into<String> + Clone,
        default: T,
    ) -> T
    where
        T: fmt::Display + FromStr<Err = QuackError> + Clone,
    {
        let default = ParseProxy(default);
        loop {
            let input = Input::<'_, ParseProxy<T>>::new()
                .with_prompt(prompt.clone())
                .default(default.clone())
                .interact_text_on(self.term());
            if let Ok(t) = input {
                return t.0;
            }
        }
    }
}

#[derive(Clone)]
/// A proxy wrapper, which turns [`FromStr<Err = QuackError>`] into [`FromStr<Err = String>`].
///
/// Since [`Term`] requires `FromStr::Err: ToString`, and we're removing `QuackError: Display`,
/// we introduce this proxy which reduces changes in codebase.
struct ParseProxy<T>(T);

impl<T: fmt::Display> fmt::Display for ParseProxy<T> {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        fmt::Display::fmt(&self.0, f)
    }
}

impl<T: FromStr<Err = QuackError>> FromStr for ParseProxy<T> {
    type Err = String;

    fn from_str(s: &str) -> Result<Self, Self::Err> {
        T::from_str(s)
            .map_err(|err| err.display().to_string())
            .map(Self)
    }
}

impl Write for Terminal {
    fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
        if self.verbosity.is_quiet() {
            Ok(0)
        } else {
            self.term.write(buf)
        }
    }

    fn flush(&mut self) -> std::io::Result<()> {
        self.term.flush()
    }
}

impl Write for &Terminal {
    fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
        let mut term: &Term = &self.term;
        if self.verbosity.is_quiet() {
            Ok(0)
        } else {
            term.write(buf)
        }
    }

    fn flush(&mut self) -> std::io::Result<()> {
        self.term.flush()
    }
}

impl Read for Terminal {
    fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        self.term.read(buf)
    }
}

impl Read for &Terminal {
    fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        let mut term: &Term = &self.term;
        term.read(buf)
    }
}

/// Indents all lines of `text` with `indentation`, expect for the first line.
fn indent_without_first_line(text: String, indentation: usize) -> String {
    let Some((first_line, rest)) = text.split_once('\n') else {
        return text;
    };
    let rest = indent(rest, indentation);
    format!("{first_line}\n{rest}")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn indent_tests() {
        assert_eq!(
            "",
            indent_without_first_line("".into(), 2),
            "indent ignores empty lines"
        );
        assert_eq!(
            "ala",
            indent_without_first_line("ala".into(), 2),
            "indent ignores first line"
        );
        assert_eq!(
            "\n",
            indent_without_first_line("\n".into(), 2),
            "indent should keep trailing newline"
        );
        assert_eq!(
            "ala
  ma
  kota",
            indent_without_first_line("ala\nma\nkota".into(), 2)
        );
        assert_eq!(
            "ala
  ma
  kota
",
            indent_without_first_line("ala\nma\nkota\n".into(), 2)
        );
    }
}
