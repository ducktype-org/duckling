// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Abstraction over manifest which allows for lossless edits of the underlying file,
//! meaning that e.g. comments and stylistic choices in the underlying YAML file are kept.
//! Used by `add` and `remove` subcommands.
use std::path::Path;
use std::str::FromStr;

use duck_core::StrId;
use yaml_edit::{Mapping, YamlFile, YamlNode};

use super::valid_package_name::normalise_package_name;
use crate::core::lints::errors::Errors;
use crate::core::lints::warnings::Warnings;
use crate::core::{DependencyKind, Package, PackageContext, ParseMode, manifest, parse_schema};
use crate::schemas::manifest::Dependency;
use crate::util::filesystem::write_file;
use crate::{DuckContext, QuackResult, QuackResultContext};

/// Desired order of the top-level keys in a manifest.
const TOPLEVEL_KEYS_ORDER: [&str; 6] = [
    "metadata",
    "dependencies",
    "dev-dependencies",
    "features",
    "profiles",
    "venv",
];

/// Describe [`YamlNode`] with a correct article.
fn desc_with_article(node: &YamlNode) -> &'static str {
    match node {
        YamlNode::Scalar(..) => "a value",
        YamlNode::Sequence(..) => "an array",
        YamlNode::Mapping(..) => "a table",
        YamlNode::TaggedNode(..) => "a tagged value",
        YamlNode::Alias(..) => "an alias",
    }
}

/// Type allowing lossless manipulation of the manifest.
/// Lossless here means for example retaining comments present in the manifest or user's stylistic choises.
#[derive(Debug)]
pub struct EditableManifest<'duck> {
    ctx: &'duck DuckContext,
    package: &'duck Package,
    yaml_file: YamlFile,
}

/// Marker struct for a removal of a dependency.
#[derive(Debug, Clone, Copy)]
pub enum DependencyRemoved {
    /// Dependency successfully removed.
    Yes,
    /// No such dependency found.
    NoDependency,
    /// No such dependency found for the given kind.
    /// However there is a dependency with this name but of different kind.
    NoDependencyButKindExists(DependencyKind),
}

/// A reason why a dependency exists.
#[derive(Debug, Clone, Copy)]
pub enum DependencyAlreadyExistsReason {
    /// The [`DependencyKind`] signifies the kind of that dependency.
    WithKind(DependencyKind),
    DuplicatedNormalisedName {
        dep_dname: StrId,
        dep_kind: DependencyKind,
    },
}

/// Marker struct for an addition of a dependency.
#[derive(Debug, Clone, Copy)]
pub enum DependencyAdded {
    /// Dependency successfully added.
    Yes,
    /// Dependency with such name already exists.
    AlreadyExists(DependencyAlreadyExistsReason),
}

impl<'duck> EditableManifest<'duck> {
    /// Create a new [`EditableManifest`].
    pub fn new(pcx: &'duck PackageContext) -> QuackResult<Self> {
        let ctx = pcx.ctx();
        let pkg = pcx.package().get_package();
        let content = YamlFile::from_str(pkg.original_content()).with_context(|| {
            format!(
                "failed to create an editable manifest at `{}`",
                pkg.manifest_path().display()
            )
        })?;
        let result = Self {
            ctx,
            package: pkg,
            yaml_file: content,
        };
        Ok(result)
    }

    /// Get the path of the manifest of this [`EditableManifest`].
    fn manifest_path(&self) -> &Path {
        self.package.manifest_path()
    }

    /// Get the underlying top level [`Mapping`] of this [`EditableManifest`].
    fn as_mapping(&self) -> Mapping {
        if self.yaml_file.documents().count() > 1 {
            panic!(
                "manifest file `{}` contains multiple YAML documents which is not supported",
                self.manifest_path().display()
            )
        }
        self.yaml_file
            .document()
            .unwrap_or_else(|| {
                panic!(
                    "no yaml document found inside `{}`",
                    self.manifest_path().display()
                )
            })
            .as_mapping()
            .unwrap_or_else(|| {
                panic!(
                    "document found inside `{}` is not a mapping",
                    self.manifest_path().display()
                )
            })
    }

    /// Remove a dependency from the manifest.
    ///
    /// Important
    /// ---------
    /// For this to have IO effect, it should be followed by [`Self::save`].
    ///
    /// Note
    /// ----
    /// The reason this is so complicated (we check other kinds of dependencies, not only the desired one)
    /// is to provide the user with a better error message.
    pub fn remove_dependency(&self, ename: &str, kind: DependencyKind) -> DependencyRemoved {
        let manifest = self.as_mapping();
        // Mapping for `kind` and a slice of pairs (other kind, mapping for it).
        let (my_dep_map, other_dep_maps) = match kind {
            DependencyKind::Normal => (
                manifest.get(DependencyKind::Normal.key_in_manifest()),
                [(
                    DependencyKind::Dev,
                    manifest.get(DependencyKind::Dev.key_in_manifest()),
                )],
            ),
            DependencyKind::Dev => (
                manifest.get(DependencyKind::Dev.key_in_manifest()),
                [(
                    DependencyKind::Normal,
                    manifest.get(DependencyKind::Normal.key_in_manifest()),
                )],
            ),
        };
        // Try to remove the dependency from the map matching the kind.
        if let Some(my_dep_map) = my_dep_map {
            let my_dep_map = self.dependencies_as_mapping(my_dep_map, kind);
            let removed = my_dep_map.remove(ename).is_some();
            // If the mapping became empty, remove it from the manifest.
            if my_dep_map.is_empty() {
                manifest.remove(kind.key_in_manifest());
            }
            if removed {
                return DependencyRemoved::Yes;
            }
        }
        // There was no such dependency.
        // Check if there is dependency with such name but of other kind.
        for (other_kind, other_dep_map) in other_dep_maps {
            let Some(other_dep_map) = other_dep_map else {
                continue;
            };
            let other_dep_map = self.dependencies_as_mapping(other_dep_map, other_kind);
            if other_dep_map.contains_key(ename) {
                return DependencyRemoved::NoDependencyButKindExists(other_kind);
            }
        }
        // No dependency with such name of any kind.
        DependencyRemoved::NoDependency
    }

    /// Add a dependency into the manifest.
    /// This checks if there is already a dependency with such effective name, if so, this has no effect.
    /// It might seem that we can delegate catching this error to [`Self::check_if_parses`],
    /// but it is not the case.
    /// The new dependency entry could just override the old entry, and not add another entry with the same effective name.
    ///
    /// Important
    /// ---------
    /// For this to have IO effect, it should be followed by [`Self::save`].
    pub fn add_dependency(
        &self,
        ename: &str,
        dependency: Dependency,
        kind: DependencyKind,
    ) -> DependencyAdded {
        // Check that no dependency with such effective name exists.
        if let Some(reason) = self.check_duplicated_dependencies(ename) {
            return DependencyAdded::AlreadyExists(reason);
        }
        let dependencies_map = self.get_dependencies_map(kind);
        let dependency = Mapping::from(dependency);
        dependencies_map.set(ename, dependency);
        DependencyAdded::Yes
    }

    /// Get a [`Mapping`] of the dependencies of the given kind.
    /// If a mapping for the given kind is absent, inserts an empty one.
    fn get_dependencies_map(&self, kind: DependencyKind) -> Mapping {
        let manifest = self.as_mapping();
        let key = kind.key_in_manifest();
        if !manifest.contains_key(key) {
            manifest.set_with_field_order(key, Mapping::new(), TOPLEVEL_KEYS_ORDER);
        }
        let dependencies = manifest.get(key).unwrap_or_else(|| {
            panic!("inserted key {key} but there is no entry for it in {manifest:?}")
        });
        self.dependencies_as_mapping(dependencies, kind)
    }

    /// Cast a [`YamlNode`] representing an entry for dependencies into a [`Mapping`].
    ///
    /// # Panics
    /// Panics if this is not a YAML mapping.
    fn dependencies_as_mapping(&self, mapping: YamlNode, kind: DependencyKind) -> Mapping {
        let YamlNode::Mapping(mapping) = mapping else {
            panic!(
                "in the manifest at `{}`, `{}` should be a mapping, not {}",
                self.manifest_path().display(),
                kind.key_in_manifest(),
                desc_with_article(&mapping),
            )
        };
        mapping
    }

    /// Serialize the underlying [`YamlFile`] to the manifest.
    pub fn save(&self) -> QuackResult<()> {
        let new_manifest = self
            .check_if_parses()
            .context("the modified manifest would fail to parse")?;
        write_file(self.manifest_path(), new_manifest).with_context(|| {
            format!(
                "failed to write the new manifest into file at `{}`",
                self.manifest_path().display()
            )
        })?;
        self.ctx.info(format!(
            "written new manifest to `{}`",
            self.manifest_path().display()
        ))
    }

    /// Check if the manifest parses to [`Manifest`](crate::core::Manifest).
    /// If so, returns the raw string of the manifest.
    fn check_if_parses(&self) -> QuackResult<String> {
        let new_manifest = self.yaml_file.to_string();
        let mut warnings = Warnings::default();
        let mut errors = Errors::default();
        let schema = parse_schema(&new_manifest, &mut errors)?;
        manifest::parse(
            &schema,
            ParseMode::Package {
                package_root: self.package.root_directory(),
            },
            &mut warnings,
            &mut errors,
            self.ctx,
        )?;
        Ok(new_manifest)
    }

    /// Returns [`Some`] with a [`DependencyAlreadyExistsReason`] if adding a dependency with
    /// `ename` would introduce duplicates.
    fn check_duplicated_dependencies(&self, ename: &str) -> Option<DependencyAlreadyExistsReason> {
        let manifest = self.as_mapping();
        for dep_kind in [DependencyKind::Normal, DependencyKind::Dev] {
            let key = dep_kind.key_in_manifest();
            let Some(dep_map) = manifest.get(key) else {
                continue;
            };
            let dep_map = self.dependencies_as_mapping(dep_map, dep_kind);
            if dep_map.contains_key(ename) {
                return Some(DependencyAlreadyExistsReason::WithKind(dep_kind));
            }
        }
        let normalised_ename = normalise_package_name(ename);
        if let Some(dep) = self
            .package
            .manifest()
            .dependencies()
            .all_dependencies()
            .iter()
            .find(|dep| dep.normalised_effective_name() == normalised_ename)
        {
            return Some(DependencyAlreadyExistsReason::DuplicatedNormalisedName {
                dep_dname: dep.diagnostic_name(),
                dep_kind: dep.kind(),
            });
        }
        None
    }
}
