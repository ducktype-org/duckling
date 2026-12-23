// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Try to (wisely) fix user typos.
use std::ffi::OsString;

use clap::ArgMatches;
use itertools::Itertools;
use tracing::{debug, trace};

use crate::driver::cli;
use crate::driver::cli_args_preprocessing::builtin::{
    get_builtin_alias_expansion, get_builtin_aliases, is_builtin_subcommand,
};
use crate::driver::external_subcommands::ExternalSubcommands;
use crate::driver::subcommands::run_script::is_name_possible_script_path_subcmd;
use crate::driver::subcommands::subcommands;
use crate::util::edit_distance::find_all_closest_targets;
use crate::{DuckContext, QuackResult, qp_bail};

/// Try to fix user typos.
///
/// We're using [levenshtein distance](levenshtein::distance) for checking what is a typo.
/// When several targets are equally close, they are suggested in alphabetical order.
pub fn fix_typos(
    args: ArgMatches,
    ctx: &DuckContext,
    external_cmds: &ExternalSubcommands,
) -> QuackResult<ArgMatches> {
    // No subcommand.
    let Some((name, subcmd_args)) = args.subcommand() else {
        return Ok(args);
    };

    if is_valid_subcmd(ctx, name, external_cmds)? {
        return Ok(args);
    }

    let targets = possible_targets(ctx, external_cmds)?;
    trace!(?targets, "looking for subcommands close to `{name}`");
    let distance = ctx.max_fix_dist()? as u32;
    let targets = targets.iter().map(String::as_str).collect::<Vec<_>>();
    let mut closest_targets = find_all_closest_targets(name, &targets, Some(distance));
    // Tied targets come in the order of `targets`, which is not stable (aliases are a `HashMap`).
    closest_targets.sort_unstable();

    let Some((&first, rest)) = closest_targets.as_slice().split_first() else {
        return Ok(args);
    };

    if ctx.fixes_enabled()? && rest.is_empty() {
        let new_args = fix(name, first, subcmd_args)?;
        Ok(new_args)
    } else {
        qp_bail!("{}", make_levenshtein_nofix_msg(name, &closest_targets))
    }
}

/// Check, if command `name` is a valid duck subcommand.
///
/// Valid subcommands are:
/// - builtin subcommands,
/// - builtin aliases,
/// - user-defined aliases,
/// - external subcommands,
/// - anything that resembles a path to a script.
fn is_valid_subcmd(
    ctx: &DuckContext,
    name: &str,
    external_cmds: &ExternalSubcommands,
) -> QuackResult<bool> {
    Ok(is_builtin_subcommand(name)
        || get_builtin_alias_expansion(name).is_some()
        || ctx.alias_for(name)?.is_some()
        || is_name_possible_script_path_subcmd(name)
        || external_cmds.load(ctx).contains_key(name))
}

/// Get all known and valid subcommands.
///
/// This is a list containing all values for which [`is_valid_subcmd`] returns true.
fn possible_targets(
    ctx: &DuckContext,
    external_cmds: &ExternalSubcommands,
) -> QuackResult<Vec<String>> {
    let mut targets = subcommands()
        .into_iter()
        .map(|x| x.get_name().to_string())
        .collect::<Vec<_>>();
    let aliases = ctx.aliases()?;
    targets.extend(aliases.0.into_keys());
    targets.extend(external_cmds.load(ctx).keys().cloned());
    targets.extend(get_builtin_aliases().map(str::to_string));
    Ok(targets)
}

/// Helper for creating a common message if we didn't fix a typo.
fn make_levenshtein_nofix_msg(bad_cmd: &str, closest_targets: &[&str]) -> String {
    let suggestions = closest_targets
        .iter()
        .map(|target| format!("- `{target}`"))
        .join("\n");
    format!("no such command as `{bad_cmd}`; did you mean:\n{suggestions}?")
}

/// We'd guessed that `bad_cmd` can be replaced by `new_subcmd`.
///
/// Replace it and re-parse the arguments.
fn fix(bad_cmd: &str, new_subcmd: &str, subcmd_args: &ArgMatches) -> QuackResult<ArgMatches> {
    debug!("fixed a typo in the subcommand: `{bad_cmd}` -> `{new_subcmd}`");
    let new_cli_args = make_cli_args(new_subcmd, subcmd_args);
    parse_fixed_args(new_cli_args)
}

/// Create new CLI arguments for a fixed subcommand.
fn make_cli_args(fixed_cmd: &str, subcmd_args: &ArgMatches) -> Vec<OsString> {
    let mut result = vec![OsString::from(fixed_cmd)];
    result.extend(
        subcmd_args
            .get_many::<OsString>("")
            .unwrap_or_default()
            .cloned(),
    );
    result
}

/// Re-parse fixed arguments.
fn parse_fixed_args(new_cli_args: Vec<OsString>) -> QuackResult<ArgMatches> {
    Ok(cli()
        .no_binary_name(true)
        .try_get_matches_from(new_cli_args)?)
}
