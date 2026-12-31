// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use std::path::PathBuf;

use tracing::{debug, trace};

use super::UnitRunner;
use crate::core::compile::duckc::multipackage_schema;
use crate::core::compile::unit::{Unit, UnitType};
use crate::core::compile::unit_runner::CompilationOutput;
use crate::core::compile::unit_runner::external_libs::ExternalLibrary;

impl UnitRunner<'_, '_> {
    /// Get the output of this [`run`] pass.
    ///
    /// Right now, this is deterministic (i.e. can be determined from the [`UnitGraph`] and
    /// [`ProfileLayout`]), but it may change in the future.
    ///
    /// [`run`]: super::UnitRunner::run
    pub fn get_compiler_output(&self) -> CompilationOutput {
        let root = self.graph.root_unit();
        let path = self.single_unit_output(root);
        CompilationOutput {
            root: (root.clone(), path),
            target: self.bcx.compilation_target(),
        }
    }

    /// Get the `duckc` artifacts directory of the [`UnitType::Std`] unit, where the compiled
    /// standard library lives. Every other unit passes it to `--custom-std-artifacts-path`.
    pub fn std_artifacts_dir(&self) -> PathBuf {
        self.profile_layout
            .for_dependency(self.graph.std_unit().id(), &self.graph)
            .compiler_artifacts()
    }

    /// Get the paths to the output artifacts of this [`Unit`]: one file for every unit, except
    /// [`UnitType::Std`] (see [`Unit::output_file_names`]).
    pub fn unit_outputs(&self, unit: &Unit) -> Vec<PathBuf> {
        let dir = if unit.is_std() {
            self.std_artifacts_dir()
        } else if self.graph.is_root(unit) {
            self.profile_layout.root_directory().to_path_buf()
        } else {
            let layout = self.profile_layout.for_dependency(unit.id(), &self.graph);
            layout.root_directory().to_path_buf()
        };
        let outputs = unit
            .output_file_names(self.bcx)
            .into_iter()
            .map(|file_name| dir.join(file_name))
            .collect();
        trace!(?outputs, "outputs of `{}`", unit.name());
        outputs
    }

    /// Get the path to the only output artifact of this [`Unit`].
    ///
    /// # Panics
    /// Panics if the unit has more than one output, i.e. for the [`UnitType::Std`] unit.
    pub fn single_unit_output(&self, unit: &Unit) -> PathBuf {
        let outputs = self.unit_outputs(unit);
        let [output] = <[PathBuf; 1]>::try_from(outputs).unwrap_or_else(|outputs| {
            panic!(
                "`{}` has {} outputs, expected one",
                unit.name(),
                outputs.len()
            )
        });
        output
    }

    /// Collect this [`Unit`] and all its dependencies (direct and transitive), as a vector of
    /// [`multipackage_schema::Package`].
    ///
    /// Each dependency is present exactly once.
    ///
    /// We currently do this by looking at unit's dependencies which are source code inputs.
    pub fn collect_packages(&self, unit: &Unit) -> Vec<multipackage_schema::Package> {
        let mut packages = vec![];
        for dep in self.graph.deps_for(unit.id()) {
            let dep = self.graph.node_for(*dep);
            // The standard library is not a package: the std unit compiles it on its own.
            let Some(identity) = dep
                .as_input()
                .and_then(|input| input.data().package_identity())
            else {
                continue;
            };
            let pkg = self.graph.package_data(identity);
            packages.push(pkg.multipackage_schema_package(&self.graph));
        }
        trace!(?packages);
        packages
    }

    /// Get linker options appropriate for the given `unit`.
    ///
    /// Right now, this:
    /// 1. returns `None` if there are no dependencies,
    /// 2. creates a [`multipackage_schema::LinkerOptions::RawLinkerArgs`] only for
    ///    [`UnitType::Dependency`] dependencies (which _should_ be only `.a` files).
    pub fn get_linker_options(&self, unit: &Unit) -> Option<multipackage_schema::LinkerOptions> {
        let outputs = self.get_deps_outputs(unit);
        let external_libs = self.gather_external_libraries(unit);
        let args = outputs
            .into_iter()
            .map(|output| output.display().to_string())
            .chain(
                external_libs
                    .iter()
                    .flat_map(ExternalLibrary::native_linker_args),
            )
            .chain(self.build_config.linkerflags.iter().flatten().cloned())
            .collect::<Vec<_>>();
        debug!(?args, ?self.build_config, "linker args and configuration");
        if self.can_use_simple_linker_options() {
            if args.is_empty() {
                return None;
            }
            return Some(multipackage_schema::LinkerOptions::RawLinkerArgs(args));
        }
        let link_cstd = if self.bcx.profile.c_std {
            None
        } else {
            Some(false)
        };
        let linker_options = multipackage_schema::LinkerOptions::Complex(
            multipackage_schema::ComplexLinkerOptions {
                linker: self.build_config.linker.clone(),
                additional_linking_options: Some(args),
                link_cstd,
            },
        );
        Some(linker_options)
    }

    /// Get DVM linking options for the given node.
    pub fn get_dvm_linking_options(
        &self,
        unit: &Unit,
    ) -> Option<multipackage_schema::DvmLinkingOptions> {
        let bytecode_dependencies = self.get_deps_outputs(unit);
        if bytecode_dependencies.is_empty() {
            return None;
        }
        Some(multipackage_schema::DvmLinkingOptions {
            shared_libraries: None,
            bytecode_dependencies: Some(bytecode_dependencies),
        })
    }

    /// Collect outputs of dependencies (direct and transitive) of this `unit`.
    /// Note:
    /// -----
    /// This collects outputs of only [`UnitType::Dependency`] dependencies.
    fn get_deps_outputs(&self, unit: &Unit) -> Vec<PathBuf> {
        let mut outputs = vec![];
        for dep_id in self.graph.deps_for(unit.id()) {
            let Some(dep) = self.graph.node_for(*dep_id).as_unit() else {
                continue;
            };
            if !matches!(dep.unit_type(), UnitType::Dependency) {
                continue;
            }
            outputs.extend(self.unit_outputs(dep));
        }
        trace!(?outputs);
        outputs
    }

    /// Check whether we can use [`LinkerOptions::RawLinkerArgs`].
    ///
    /// [`LinkerOptions::RawLinkerArgs`]: multipackage_schema::LinkerOptions::RawLinkerArgs
    fn can_use_simple_linker_options(&self) -> bool {
        // We don't need to check `linkerflags`, since they can be appended without any noticeable
        // difference.
        self.bcx.profile.c_std && self.build_config.linker.is_none()
    }
}
