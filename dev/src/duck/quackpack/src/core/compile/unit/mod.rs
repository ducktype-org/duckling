// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! [`Unit`] is a single task to be performed during the compilation pipeline.
//! This is not to be misleaded with [`Task`](crate::core::compile::duckc::multipackage_schema::Task),
//! which represents a low-level duckc task.

use std::collections::HashSet;
use std::env::consts::{DLL_PREFIX, DLL_SUFFIX, EXE_SUFFIX};
use std::hash::Hash;
use std::sync::Arc;

use serde::{Deserialize, Serialize};

use self::graph::GraphNodeId;
use super::duckc::multipackage_schema;
use crate::StrId;
use crate::core::compile::BuildContext;
use crate::core::compile::unit::graph::UnitGraph;
use crate::core::compile::unit_runner::CompilationTarget;
use crate::core::identity::Identity;
use crate::core::valid_package_name::sanitize_duckc_package_id;
use crate::core::{AnyPackage, FeatureName};
use crate::util::hash::sha256_string;

pub mod graph;
pub mod graph_visitor;

// Missing constants from [`std::env::consts`].
pub(crate) const STATIC_LIB_SUFFIX: &str = ".a";

// Duckling specific.
const DVM_SUFFIX: &str = ".dbc";

/// Name of the [`UnitType::Std`] unit: used in messages and as the name of its artifacts directory.
pub const STD_UNIT_NAME: &str = "std";

/// The libraries of the standard library. `duckc` writes one output file for each of them (an
/// archive for LLVM, bytecode for DVM), which are the outputs of [`UnitType::Std`].
const STD_LIBRARIES: [&str; 3] = ["core", "std", "exp"];

#[derive(Clone, Debug)]
/// A single action to be performed during the compilation process.
///
/// [`Unit`]s are internally linked to the [`UnitGraph`] and they should not be mixed, as it could
/// lead to weird results.
pub struct Unit {
    /// Necessary information about the package for which this [`Unit`] is constructed.
    /// `None` only for the [`UnitType::Std`] unit, which is not a package.
    package_data: Option<Arc<PackageData>>,
    /// Type of the task to perform.
    unit_type: UnitType,
    /// Id of this [`Unit`] in a [`UnitGraph`].
    id: GraphNodeId,
}

#[derive(Debug, Clone, Copy, Eq, PartialEq, Hash, Serialize, Deserialize, PartialOrd, Ord)]
/// What task to perform this [`Unit`] represents.
///
/// Note: Mapping to the [`Strategy`] is done by [`UnitTaskGenerator`].
///
/// [`Strategy`]: super::duckc::multipackage_schema::PackageCompilationStrategy
/// [`UnitTaskGenerator`]: super::unit_task_generator::UnitTaskGenerator
pub enum UnitType {
    /// Compile to a binary.
    /// Maps to the `Native` or `DvmExe` strategy.
    Binary,
    /// Compile to a library (`.dll`, `.so`, `.a`, etc).
    /// This type is (still) unsupported.
    Library,
    /// This [`Unit`] is a dependency and can produce only minimal artifacts.
    /// Maps to the `Lib` or `DvmLib` compilation strategy, and will produce only minimal archives:
    /// they might be incomplete, but linker will take care of this (when compiling the root package
    /// with [`Binary`](Self::Binary) or [`Library`](Self::Library) types).
    Dependency,
    /// Compile the standard library (`core`, `std` and `exp`) on its own.
    /// It is not a package: it has no tasks and no packages in its `duckc` manifest, and every
    /// other [`Unit`] depends on it and reuses its artifacts.
    Std,
}

impl Unit {
    /// Create a new [`Unit`] for a package.
    pub fn new(package: Arc<PackageData>, unit_type: UnitType, id: GraphNodeId) -> Self {
        debug_assert_ne!(unit_type, UnitType::Std, "the std unit has no package");
        Self {
            package_data: Some(package),
            unit_type,
            id,
        }
    }

    /// Create a new [`UnitType::Std`] [`Unit`].
    pub fn new_std(id: GraphNodeId) -> Self {
        Self {
            package_data: None,
            unit_type: UnitType::Std,
            id,
        }
    }

    /// Returns `true` if this is the [`UnitType::Std`] unit.
    pub fn is_std(&self) -> bool {
        self.unit_type == UnitType::Std
    }

    /// Get the package of this [`Unit`].
    ///
    /// # Panics
    /// Panics for the [`UnitType::Std`] unit.
    pub fn package(&self) -> &AnyPackage {
        self.package_data().package()
    }

    /// Get the [`PackageData`] of the package of this [`Unit`].
    ///
    /// # Panics
    /// Panics for the [`UnitType::Std`] unit.
    pub fn package_data(&self) -> &PackageData {
        self.try_package_data()
            .unwrap_or_else(|| panic!("the std unit has no package: {self:?}"))
    }

    /// Get the [`PackageData`] of the package of this [`Unit`], or `None` for the
    /// [`UnitType::Std`] unit.
    pub fn try_package_data(&self) -> Option<&PackageData> {
        self.package_data.as_deref()
    }

    /// Get the name of this [`Unit`] to show to the user: the package name, or
    /// [`STD_UNIT_NAME`] for the [`UnitType::Std`] unit.
    pub fn name(&self) -> String {
        match self.try_package_data() {
            Some(data) => data.package().name().to_string(),
            None => STD_UNIT_NAME.to_string(),
        }
    }

    /// Get the enabled features of this [`Unit`].
    pub fn enabled_features(&self) -> &HashSet<FeatureName> {
        self.package_data().enabled_features()
    }

    /// Get the type of produced artifacts by this [`Unit`].
    pub fn unit_type(&self) -> UnitType {
        self.unit_type
    }

    /// Get the [`Identity`] of this [`Unit`], or `None` for the [`UnitType::Std`] unit.
    pub fn identity(&self) -> Option<Identity> {
        self.try_package_data().map(PackageData::identity)
    }

    /// Get a unique (in terms of the current compilation graph) name of the underlying package.
    /// See [`PackageData::unique_name`]. It is [`STD_UNIT_NAME`] for the [`UnitType::Std`] unit.
    pub fn pkg_unique_name(&self) -> String {
        match self.try_package_data() {
            Some(data) => data.unique_name(),
            None => STD_UNIT_NAME.to_string(),
        }
    }

    /// Get a descriptive name of the underlying package.
    ///
    /// It's a _nice_ name, which can be displayed to the user.
    pub fn pkg_descriptive_name(&self) -> String {
        let name = self.package().name();
        let version = self.package().version();
        format!("{name} version {version}")
    }

    /// Get the filenames of the outputs of this [`Unit`].
    ///
    /// It is one file for every unit, except [`UnitType::Std`], which has one file per library
    /// of the standard library. Those live in its `duckc` artifacts directory, not next to the
    /// other outputs.
    pub fn output_file_names(&self, bcx: &BuildContext<'_, '_>) -> Vec<String> {
        if self.is_std() {
            let suffix = match bcx.compilation_target() {
                CompilationTarget::LLVM => STATIC_LIB_SUFFIX,
                CompilationTarget::DVM => DVM_SUFFIX,
            };
            return STD_LIBRARIES
                .iter()
                .map(|library| format!("{library}{suffix}"))
                .collect();
        }
        let name = self.package().name();
        let file_name = match (self.unit_type(), bcx.compilation_target()) {
            // LLVM
            (UnitType::Binary, CompilationTarget::LLVM) => format!("{}{}", name, EXE_SUFFIX),
            (UnitType::Library, CompilationTarget::LLVM) => {
                format!("{}{}{}", DLL_PREFIX, name, DLL_SUFFIX)
            }
            (UnitType::Dependency, CompilationTarget::LLVM) => {
                format!("{}{}", self.pkg_unique_name(), STATIC_LIB_SUFFIX)
            }

            // DVM
            (UnitType::Binary | UnitType::Library, CompilationTarget::DVM) => {
                format!("{}{}", name, DVM_SUFFIX)
            }
            (UnitType::Dependency, CompilationTarget::DVM) => {
                format!("{}{}", self.pkg_unique_name(), DVM_SUFFIX)
            }
            (UnitType::Std, _) => unreachable!("handled above"),
        };
        vec![file_name]
    }

    /// Get the [`GraphNodeId`] of this [`Unit`].
    pub fn id(&self) -> GraphNodeId {
        self.id
    }
}

/// All compilation-necessary information about a singular package.
#[derive(Clone, Debug)]
pub struct PackageData {
    package: AnyPackage,
    /// Pairs `(pkg, alias)`.
    deps_realization: Vec<(Identity, Option<StrId>)>,
    enabled_features: HashSet<FeatureName>,
    identity: Identity,
}

impl PackageData {
    /// Get the underlying [`AnyPackage`].
    pub fn package(&self) -> &AnyPackage {
        &self.package
    }

    /// Get the underlying mapping for dependencies' realizations.
    pub fn deps_realization(&self) -> &[(Identity, Option<StrId>)] {
        &self.deps_realization
    }

    /// Get the underlying enabled features.
    pub fn enabled_features(&self) -> &HashSet<FeatureName> {
        &self.enabled_features
    }

    /// Get the underlying [`Identity`].
    pub fn identity(&self) -> Identity {
        self.identity
    }

    /// Get a unique (in terms of the current compilation graph) name of the package. It is the
    /// package id passed to duckc and the name of the directory with the package's artifacts.
    ///
    /// duckc mangles the id into symbol names, so it is restricted to the characters allowed
    /// there (see [`sanitize_duckc_package_id`]). It stays unique, as the hash of the origin of
    /// the package is a part of it.
    // @TODO: #4312 For a local package the origin is its absolute path, so the same project gets
    // different symbol names in different folders.
    pub fn unique_name(&self) -> String {
        let id = sha256_string(self.identity.origin().to_string());
        let name = self.package.name();
        let version = self.package.version();
        sanitize_duckc_package_id(&format!("{}-{}-{}", name, version, id))
    }

    /// Get a single [`multipackage_schema::Package`] for this package.
    pub fn multipackage_schema_package(&self, graph: &UnitGraph) -> multipackage_schema::Package {
        let package = &self.package;
        let import_name = package.normalised_name();
        let version = package.version();
        let features = {
            let mut features = self.enabled_features.iter().copied().collect::<Vec<_>>();
            features.sort();
            features
        };
        let dependencies = self
            .deps_realization
            .iter()
            .map(|(dep, alias)| multipackage_schema::Dependency {
                id: graph.package_data(*dep).unique_name().into(),
                alias: alias.map(|alias| alias.to_string()),
            })
            .collect();
        let Some(source_directory) = package.src() else {
            panic!("asked for src directory of the global package or a script: {package:#?}")
        };
        multipackage_schema::Package {
            id: self.unique_name().into(),
            import_name,
            version,
            features,
            path_to_the_src_directory: source_directory.to_path_buf(),
            dependencies,
        }
    }
}
