// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use std::collections::HashMap;
use std::path::Path;
use std::str::FromStr;

use clap::{Arg, ArgAction, ArgGroup, ArgMatches, Command, ValueHint};
use duck_core::{QuackResultContext, qp_err};
use quackpack::core::valid_package_name::validate_package_name;
use quackpack::core::{DependencyKind, Version};
use quackpack::subcommands::add::{
    AddOptions, DependencySpecification, NameSpecification, SourceSpecification, add,
};

use crate::cli::{flag, multi, optional, subcommand};
use crate::{DuckContext, QuackResult};

/// Creates parser for the `add` subcommand.
pub fn get_parser() -> Command {
    // Conflict are defined through groups.
    // @TODO: #3336 Readd `--dev` flag
    subcommand("add")
        .about("add dependencies to the current venv")
        .arg(flag("global", "add dependencies from the global venv instead").short('g'))
        .arg(
            multi("alias", "how to alias dependencies").long_help(
                "how to alias dependencies; used format is `<dependency name>/<alias name>`"
            ),
        )
        .arg(
            optional("local", "add local dependencies, specified by path")
                .value_hint(ValueHint::DirPath),
        )
        .arg(
            optional("git", "add git dependencies, on a repository under a URL")
                .value_hint(ValueHint::Url),
        )
        .arg(optional("branch", "specify a git branch of dependencies"))
        .arg(optional("tag", "specify a git tag of dependencies"))
        .arg(optional(
            "commit",
            "specify a git commit of dependencies; can be either short or long commit id",
        ))
        .arg(
            optional(
                "registry",
                "specify a registry from which dependencies should be taken",
            )
            .value_hint(ValueHint::Url),
        )
        .group(ArgGroup::new("dependency-source").args(["local", "git", "registry"]))
        .group(
            ArgGroup::new("git-references")
                .args(["branch", "tag", "commit"])
                .requires("git"),
        )
        .arg(
            multi(
                "features",
                "features of dependencies to add"
            )
            .long_help(
                    "features of dependencies to add; they can be specified in two formats:\n\
                    * `<feature name>`, which enables the feature for all dependencies,\n\
                    * `<dependency name>/<feature name>`, which enables the feature only for the specified dependency"
            ),
        )
        .arg(
            Arg::new("name")
                .long_help(
                    "names of dependencies to add, in format `<dependency name>[@<version>]`; multiple versions are allowed and merged"
                )
                .action(ArgAction::Append)
                .required(true),
        )
}

/// Logic for executing the `add` subcommand.
pub fn execute(ctx: &DuckContext, matches: &ArgMatches) -> QuackResult<()> {
    let source_spec = get_source_specification(matches);
    let dep_specs = dep_specs_from_matches(matches, source_spec)?;
    let kind = determine_kind(matches);
    let options = AddOptions {
        dep_specs,
        global: matches.get_flag("global"),
        kind,
    };
    add(ctx, options)
}

/// Construct the [`SourceSpecification`] from the matches.
fn get_source_specification(matches: &ArgMatches) -> SourceSpecification<'_> {
    let local_path = matches.get_one::<String>("local").map(Path::new);
    let git_url = matches.get_one::<String>("git").map(String::as_str);
    let git_tag = matches.get_one::<String>("tag").map(String::as_ref);
    let git_branch = matches.get_one::<String>("branch").map(String::as_ref);
    let git_commit = matches.get_one::<String>("commit").map(String::as_ref);
    let registry_url = matches.get_one::<String>("registry").map(String::as_ref);
    SourceSpecification {
        local_path,
        git_url,
        git_branch,
        git_tag,
        git_commit,
        registry_url,
    }
}

/// Determine the kind of the dependency to add.
fn determine_kind(_matches: &ArgMatches) -> DependencyKind {
    DependencyKind::Normal
}

fn dep_specs_from_matches<'a>(
    matches: &'a ArgMatches,
    source: SourceSpecification<'a>,
) -> QuackResult<Vec<DependencySpecification<'a>>> {
    let aliases = aliases_from_matches(matches)?;
    let names_and_versions = names_and_versions_from_matches(matches)?;
    let features = CliFeatures::from_matches(matches);
    let mut dep_specs = vec![];
    for (name, versions) in names_and_versions {
        let alias = aliases.get(name).copied();
        let spec = DependencySpecification {
            name_spec: NameSpecification { name, alias },
            source_spec: source,
            versions,
            features: features.for_package(name),
        };
        dep_specs.push(spec);
    }
    Ok(dep_specs)
}

/// Get all names and versions from cli.
fn names_and_versions_from_matches(
    matches: &ArgMatches,
) -> QuackResult<HashMap<&str, Vec<Version>>> {
    let mut names_and_versions: HashMap<&str, Vec<Version>> = HashMap::new();
    for name in matches.get_many::<String>("name").unwrap_or_default() {
        let (name, version) = match name.split_once('@') {
            Some((name, version)) => (name, Some(Version::from_str(version)?)),
            None => (name.as_str(), None),
        };
        names_and_versions.entry(name).or_default().extend(version);
    }
    Ok(names_and_versions)
}

/// Get all aliases from CLI. Returns map `name` -> `alias`.
fn aliases_from_matches(matches: &ArgMatches) -> QuackResult<HashMap<&str, &str>> {
    matches
        .get_many::<String>("alias")
        .unwrap_or_default()
        .map(|alias| parse_alias(alias))
        .collect::<QuackResult<HashMap<_, _>>>()
}

fn parse_alias(alias: &str) -> QuackResult<(&str, &str)> {
    let Some((name, alias)) = alias.split_once('/') else {
        let mut err = qp_err!("invalid alias `{alias}`");
        err.add_hint("format is `name/alias`");
        return Err(err);
    };
    validate_package_name(name).context("dependency name is invalid")?;
    validate_package_name(alias).context("alias is invalid")?;
    Ok((name, alias))
}

struct CliFeatures<'a> {
    global_features: Vec<&'a str>,
    package_features: HashMap<&'a str, Vec<&'a str>>,
}

impl<'a> CliFeatures<'a> {
    fn from_matches(matches: &'a ArgMatches) -> Self {
        let mut global_features = vec![];
        let mut package_features: HashMap<&str, Vec<&str>> = HashMap::new();
        for feature in matches.get_many::<String>("features").unwrap_or_default() {
            if let Some((package, feature)) = feature.split_once('/') {
                package_features.entry(package).or_default().push(feature);
            } else {
                global_features.push(feature.as_str());
            }
        }
        Self {
            global_features,
            package_features,
        }
    }

    fn for_package(&self, dep: &str) -> Vec<&'a str> {
        let mut global_features = self.global_features.clone();
        global_features.extend(
            self.package_features
                .get(dep)
                .map(Vec::as_slice)
                .unwrap_or_default(),
        );
        global_features
    }
}
