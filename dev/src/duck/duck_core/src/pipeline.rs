// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! The common entry point of a duck tool: logger setup, [`DuckContext`] creation and printing of
//! the returned [`QuackError`] with the matching exit code.
use std::backtrace::Backtrace;
use std::error::Error;
use std::panic::{self, PanicHookInfo};
use std::sync::atomic::{AtomicBool, Ordering};

use chrono::Local;
use tracing::info;

use crate::duck_context::Terminal;
use crate::error::{ErrorExt, ErrorType, InternalError};
use crate::util::indent::indent;
use crate::{DuckContext, QuackError, QuackResult};

/// The entry point of a duck tool: sets up the loggers, creates the [`DuckContext`] and calls
/// `run` with it.
///
/// An error, from the context creation or from `run`, is printed and the process exits with
/// [`QuackError::exit_code`]. Returns normally only when `run` succeeds.
pub fn main(run: impl FnOnce(&mut DuckContext) -> QuackResult<()>) {
    setup_logger();
    let mut ctx = match DuckContext::new() {
        Ok(ctx) => ctx,
        Err(err) => print_error_and_exit(err, &Terminal::default()),
    };
    let term = ctx.term().clone();
    let captures_backtrace_in_panics = ctx.captures_backtrace_in_panics();
    panic::set_hook(Box::new(move |info| {
        panic_hook(info, &term, captures_backtrace_in_panics)
    }));
    if let Err(e) = run(&mut ctx) {
        print_error_and_exit(e, ctx.term())
    }
}

/// Setup [`tracing`] loggers.
pub fn setup_logger() {
    use tracing::level_filters::LevelFilter;
    use tracing_subscriber::fmt::layer;
    use tracing_subscriber::fmt::time::Uptime;
    use tracing_subscriber::prelude::*;
    use tracing_subscriber::{EnvFilter, Layer, registry};
    let subscriber = EnvFilter::builder()
        .with_env_var("DUCK_DEBUG")
        // NOTE: This level is used only when `DUCK_DEBUG` is unset or empty, so every `error!` log
        // is visible to a user by default.
        .with_default_directive(LevelFilter::ERROR.into())
        .from_env_lossy();
    let layer = layer()
        .with_timer(Uptime::default())
        .with_ansi(true)
        .with_writer(std::io::stderr)
        .with_filter(subscriber);

    registry().with(layer).init();
    info!("started at {}", Local::now());
}

/// Print returned [`QuackError`] and exit.
fn print_error_and_exit(error: QuackError, term: &Terminal) -> ! {
    print_error(&error, term);
    std::process::exit(error.exit_code())
}

/// Print [`QuackError`] as an error.
fn print_error(error: &QuackError, term: &Terminal) {
    print_errors_stack(error, term);
    print_internals(error, term);
}

/// Print stack of [`QuackError`]s.
fn print_errors_stack(error: &QuackError, term: &Terminal) {
    let mut should_follow_with_newline = true;
    for (i, error) in error.sources().enumerate() {
        let (msg, is_clap) = if let Some(clap_error) = error.downcast_ref::<clap::Error>() {
            (
                // Clap internally adds a trailing newline, remove it.
                clap_error
                    .render()
                    .ansi()
                    .to_string()
                    .trim_end()
                    .to_string(),
                true,
            )
        } else {
            (error.to_string(), false)
        };
        if i == 0 {
            // Clap errors already start with `error: ` prefix, ignore it.
            if is_clap {
                let _ = term.print(msg);
            } else {
                let _ = term.error(msg);
            }
        } else {
            if should_follow_with_newline {
                let _ = term.print("");
            }
            match error.error_type() {
                ErrorType::Hint => {
                    should_follow_with_newline = false;
                    let _ = term.hint(msg);
                }
                ErrorType::Note => {
                    should_follow_with_newline = false;
                    let _ = term.note(msg);
                }
                ErrorType::BareMessage => {
                    should_follow_with_newline = false;
                    let _ = term.print(msg);
                }
                ErrorType::Error => {
                    should_follow_with_newline = true;
                    let _ = term.print(indent("Caused by:", 2));
                    let _ = term.print(indent(msg.as_str(), 4));
                }
                ErrorType::Internal => {
                    should_follow_with_newline = true;
                    let _ = term.print(indent("Caused by:", 2));
                    let _ = term.print(indent(msg.as_str(), 4));
                }
            }
        }
    }
}

fn panic_hook(info: &PanicHookInfo<'_>, term: &Terminal, captures_backtrace_in_panics: bool) {
    static PANICKED: AtomicBool = AtomicBool::new(false);
    // Don't report panics twice.
    if PANICKED.swap(true, Ordering::AcqRel) {
        return;
    }
    if let Some(location) = info.location() {
        let _ = term.critical_ignoring_verbosity(format!(
            "duck unexpectadly panicked at {}; this is an error",
            location
        ));
    } else {
        let _ = term.critical_ignoring_verbosity("duck unexpectadly panicked; this is an error");
    }
    let _ = term.note_ignoring_verbosity(
        "please file a bug report at: https://github.com/ducktype-org/duckling/issues/",
    );
    if let Some(text) = payload_as_str(info) {
        let _ = term.print_ignoring_verbosity(format!("duck panicked with: {text}"));
    }
    if !captures_backtrace_in_panics {
        let _ = term.note_ignoring_verbosity("run with `DUCK_BACKTRACE=1` to see backtraces");
        return;
    }
    let backtrace = Backtrace::force_capture();
    let _ = term.print_ignoring_verbosity("Backtrace:");
    let _ = term.print_ignoring_verbosity(backtrace);
}

/// A version of [`PanicHookInfo::payload_as_str`] which works in `1.90` :).
// @TODO: #3318 Remove this and use `payload_as_str` from rust 1.91.
fn payload_as_str<'a>(info: &'a PanicHookInfo<'_>) -> Option<&'a str> {
    if let Some(s) = info.payload().downcast_ref::<&str>() {
        Some(s)
    } else if let Some(s) = info.payload().downcast_ref::<String>() {
        Some(s)
    } else {
        None
    }
}

/// Print all internal errors in the [`QuackError`] stack.
///
/// This is done at the end, so URL shows at the bottom of the user's terminal.
fn print_internals(error: &QuackError, term: &Terminal) {
    let errors = error
        .sources()
        .filter_map(<dyn Error>::downcast_ref::<InternalError>)
        .collect::<Vec<_>>();
    if errors.is_empty() {
        return;
    }
    for e in errors.iter() {
        let _ = term.print("");
        let _ = term.critical(format!("got the internal error: {}", e));
    }
    print_backtraces(errors.iter().map(|error| error.backtrace()), term);
    let _ =
        term.note("Please file a bug report at: https://github.com/ducktype-org/duckling/issues/");
}

/// Print captured [`Backtrace`](std::backtrace::Backtrace)s of captured [`InternalError`]s.
fn print_backtraces<'a>(backtraces: impl IntoIterator<Item = &'a Backtrace>, term: &Terminal) {
    if std::env::var("DUCK_BACKTRACE").as_deref() != Ok("1") {
        let _ = term.note("run with `DUCK_BACKTRACE=1` to see backtraces");
        return;
    }
    for (i, bt) in backtraces.into_iter().enumerate() {
        if i != 0 {
            // Print a newline.
            let _ = term.print("");
        }
        let _ = term.print(format!("Backtrace #{i}:"));
        let _ = term.print(bt);
    }
}
