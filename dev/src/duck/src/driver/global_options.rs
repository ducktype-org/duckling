// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Global options from cli.

use clap::ArgMatches;

use crate::driver::cli_ext::ArgMatchesExt;
use crate::duck_context::Verbosity;
use crate::{DuckContext, QuackResult, qp_bail};

/// Struct containing all global duck options, adjustable from cli.
#[derive(Debug)]
pub struct GlobalOptions {
    pub(crate) verbose: bool,
    pub(crate) quiet: bool,
    pub(crate) color: Color,
    pub(crate) offline: bool,
}

impl GlobalOptions {
    /// Parses the cli input to retrieve the values of the global options.
    pub fn from_matches(matches: &ArgMatches) -> Self {
        let quiet = matches.get_flag("quiet");
        let verbose = matches.get_flag("verbose");
        let offline = matches.get_flag("offline");
        let color = matches
            .get_one::<String>("color")
            .map(|color| Color::from_cli(color))
            .unwrap_or(Color::Auto);
        Self {
            verbose,
            quiet,
            color,
            offline,
        }
    }

    /// Update this [`GlobalOptions`] with global flags gathered inside a subcommand.
    pub fn update_with_subcommand_matches(&mut self, matches: &ArgMatches) {
        self.quiet |= matches.safe_get_flag("quiet");
        self.verbose |= matches.safe_get_flag("verbose");
        self.offline |= matches.safe_get_flag("offline");
        let color_str = matches.safe_get_one::<String>("color");
        if !color_str.is_empty() {
            self.color = Color::from_cli(&color_str);
        }
    }

    /// Updates [`DuckContext`], so that values of the global options specified by the user
    /// can be read in different parts of the program.
    pub fn update_context(&self, ctx: &mut DuckContext) -> QuackResult<()> {
        if self.verbose && self.quiet {
            qp_bail!("cannot specify both `--verbose` and `--quiet`")
        }
        if self.verbose {
            ctx.term().set_verbosity(Verbosity::Verbose);
        } else if self.quiet {
            ctx.term().set_verbosity(Verbosity::Quiet);
        }

        if matches!(self.color, Color::Never) {
            console::set_colors_enabled(false);
            console::set_colors_enabled_stderr(false);
            ctx.term().set_color(false);
        } else if matches!(self.color, Color::Always) {
            console::set_colors_enabled(true);
            console::set_colors_enabled_stderr(true);
            ctx.term().set_color(true);
        }
        ctx.set_offline(self.offline);
        Ok(())
    }
}

#[derive(Debug, Clone, Copy)]
/// Possible color output values.
pub enum Color {
    Always,
    Never,
    Auto,
}

impl Color {
    /// Parse this [`Color`] from a CLI value.
    ///
    /// # Panic
    ///
    /// Panics if `s` is an invalid colour.
    pub fn from_cli(s: &str) -> Self {
        match s.to_lowercase().as_str() {
            "always" => Self::Always,
            "never" => Self::Never,
            "auto" => Self::Auto,
            _ => panic!(
                "`{}` is not a valid color. This should be guarded by a parser",
                s,
            ),
        }
    }
}
