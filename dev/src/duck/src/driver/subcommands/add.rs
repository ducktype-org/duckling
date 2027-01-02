// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use std::collections::HashMap;
use std::path::Path;
use std::str::FromStr;

use clap::{Arg, ArgAction, ArgGroup, ArgMatches, Command, ValueHint};
use duck_core::{QuackError, qp_err};
use indexmap::IndexMap;
use indexmap::map::Entry;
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
    let kind = determine_kind(matches);
    let dep_specs = dep_specs_from_matches(ctx, matches, source_spec, kind)?;
    if !source_spec.hosts_multiple_packages() && dep_specs.len() > 1 {
        multiple_deps_warning_for_single_package_source(ctx, &source_spec, dep_specs.len())?;
    }
    let options = AddOptions {
        dep_specs,
        global: matches.get_flag("global"),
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
    ctx: &DuckContext,
    matches: &'a ArgMatches,
    source: SourceSpecification<'a>,
    kind: DependencyKind,
) -> QuackResult<Vec<DependencySpecification<'a>>> {
    let names_and_versions = names_and_versions_from_matches(matches)?;
    let mut features = CliFeatures::from_matches(matches);
    let mut dep_specs = vec![];
    for (name, versions) in names_and_versions {
        let spec = DependencySpecification {
            name_spec: NameSpecification { name, alias: None },
            source_spec: source,
            versions,
            features: features.for_package(name),
            kind,
        };
        dep_specs.push(spec);
    }
    features.warn_about_unused_package_features(ctx)?;
    Ok(dep_specs)
}

/// Get all names and versions from cli.
fn names_and_versions_from_matches(
    matches: &ArgMatches,
) -> QuackResult<IndexMap<&str, Vec<Version>>> {
    let mut names_and_versions: IndexMap<&str, Vec<Version>> = IndexMap::new();
    for name in matches.get_many::<String>("name").unwrap_or_default() {
        let (name, version) = match name.split_once('@') {
            Some((name, version)) => (name, Some(Version::from_str(version)?)),
            None => (name.as_str(), None),
        };
        let entry = names_and_versions.entry(name);

        // We've got an “any version” syntax, but some versions have been already specified.
        //
        // Examples:
        // ```
        // duck add foo@1 foo
        // duck add foo   foo
        //                ^^^
        // ```
        // we're parsing the second `foo` without a version (indicated by `version.is_none()`), but
        // some other `foo` has been specified (indicated by `Entry::Occupied`).
        if let Entry::Occupied(ref occupied) = entry
            && version.is_none()
        {
            return Err(duplicated_any_version_dep_error(occupied.get(), name));
        }

        // We've got a “specific version” syntax, but some “any version” syntax has already been used.
        //
        // Example:
        // ```
        // duck add foo foo@1
        //              ^^^^^
        // ```
        // we're parsing the second `foo` with a version (indicated by `version.is_some()`), but
        // `foo` without a version has been specified (indicated by `Entry::Occupied` and
        // `.get().is_empty()`).
        if let Entry::Occupied(ref occupied) = entry
            && occupied.get().is_empty()
            && version.is_some()
        {
            return Err(duplicated_specific_version_dep_error(name));
        }

        // Note that duplicated specific versions are fine, as we should allow:
        // ```
        // duck add foo@1 foo@2
        //                ^^^^^
        // ```
        // In that case, while parsing the second `foo` we have `version == Some(Version::from(2))`,
        // and `entry` is `Entry::Occupied`, but the vector is *not* empty, therefore we won't hit
        // any of the above ifs.

        entry.or_default().extend(version);
    }
    Ok(names_and_versions)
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

    fn for_package(&mut self, dep: &str) -> Vec<&'a str> {
        let mut global_features = self.global_features.clone();
        global_features.extend(self.package_features.remove(dep).unwrap_or_default());
        global_features
    }

    fn warn_about_unused_package_features(&self, ctx: &DuckContext) -> QuackResult<()> {
        for (package, features) in &self.package_features {
            for feature in features {
                warn_about_unused_package_feauture(ctx, package, feature)?;
            }
        }
        Ok(())
    }
}

fn warn_about_unused_package_feauture(
    ctx: &DuckContext,
    package: &str,
    feature: &str,
) -> QuackResult<()> {
    ctx.warning(format!("unused package feature `{package}/{feature}`"))
}

fn multiple_deps_warning_for_single_package_source(
    ctx: &DuckContext,
    source: &SourceSpecification<'_>,
    specified: usize,
) -> QuackResult<()> {
    let type_ = if source.is_git() {
        "git"
    } else {
        debug_assert!(source.is_local(), "guarded by the parser");
        "local"
    };
    ctx.warning(format!(
        "{type_} dependencies can host 1 package but {specified} were specified"
    ))?;
    Ok(())
}

fn duplicated_any_version_dep_error(seen_versions: &[Version], name: &str) -> QuackError {
    // Duplicated “any version”.
    if seen_versions.is_empty() {
        qp_err!("dependency `{name}` has been specified multiple times")
    } else {
        qp_err!("dependency `{name}` has been specified with contradicting versions' requirements")
    }
}

fn duplicated_specific_version_dep_error(name: &str) -> QuackError {
    qp_err!("dependency `{name}` has been specified with contradicting versions' requirements")
}
