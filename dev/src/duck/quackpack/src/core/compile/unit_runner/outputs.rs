// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use std::path::PathBuf;

use tracing::{debug, trace};

use super::UnitRunner;
use crate::QuackResult;
use crate::core::compile::duckc::multipackage_schema;
use crate::core::compile::unit::graph::CompilationInputData;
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
    pub fn get_compiler_output(&self) -> QuackResult<CompilationOutput> {
        let root = self.graph.root_unit();
        let path = self.unit_output(root)?;
        Ok(CompilationOutput {
            root: (root.clone(), path),
            target: self.bcx.compilation_target(),
        })
    }

    /// Get a path to the output artifact of this [`Unit`].
    pub fn unit_output(&self, unit: &Unit) -> QuackResult<PathBuf> {
        let is_root = self.graph.is_root(unit);
        let out = if is_root {
            self.profile_layout
                .root_directory()
                .join(unit.output_file_name(self.bcx))
        } else {
            let layout = self.profile_layout.for_dependency(unit.id(), &self.graph)?;
            layout
                .root_directory()
                .join(unit.output_file_name(self.bcx))
        };
        trace!(
            "output of `{}` is `{}`",
            unit.package().name(),
            out.display()
        );
        Ok(out)
    }

    /// Collect this [`Unit`] and all its dependencies (direct and transitive), as a vector of
    /// [`multipackage_schema::Package`].
    ///
    /// Each dependency is present exactly once.
    ///
    /// We currently do this by looking at unit's dependencies which are source code inputs.
    pub fn collect_packages(&self, unit: &Unit) -> QuackResult<Vec<multipackage_schema::Package>> {
        let mut packages = vec![];
        for dep in self.graph.deps_for(unit.id()) {
            let dep = self.graph.node_for(*dep);
            let Some(input) = dep.as_input() else {
                continue;
            };
            let CompilationInputData::PackageSourceCode(identity) = input.data();
            let pkg = self.graph.package_data(*identity);
            packages.push(pkg.multipackage_schema_package(&self.graph)?);
        }
        trace!(?packages);
        Ok(packages)
    }

    /// Get linker options appropriate for the given `unit`.
    ///
    /// Right now, this:
    /// 1. returns `None` if there are no dependencies,
    /// 2. creates a [`multipackage_schema::LinkerOptions::RawLinkerArgs`] only for
    ///    [`UnitType::Dependency`] dependencies (which _should_ be only `.a` files).
    pub fn get_linker_options(
        &self,
        unit: &Unit,
    ) -> QuackResult<Option<multipackage_schema::LinkerOptions>> {
        let outputs = self.get_deps_outputs(unit)?;
        let external_libs = self.gather_external_libraries(unit);
        let mut args = outputs
            .into_iter()
            .map(|output| output.display().to_string())
            .chain(
                external_libs
                    .iter()
                    .flat_map(ExternalLibrary::native_linker_args),
            )
            .collect::<Vec<_>>();
        debug!(?args, ?self.build_config, "linker args and configuration");
        if self.can_short_circuit_linker_config() {
            if args.is_empty() {
                return Ok(None);
            }
            return Ok(Some(multipackage_schema::LinkerOptions::RawLinkerArgs(
                args,
            )));
        }
        let link_cstd = if self.bcx.profile.c_std {
            None
        } else {
            Some(false)
        };
        args.extend(self.build_config.linkerflags.iter().flatten().cloned());
        let linker_options = multipackage_schema::LinkerOptions::Complex(
            multipackage_schema::ComplexLinkerOptions {
                linker: self.build_config.linker.clone(),
                additional_linking_options: Some(args),
                link_cstd,
            },
        );
        Ok(Some(linker_options))
    }

    /// Get DVM linking options for the given node.
    pub fn get_dvm_linking_options(
        &self,
        unit: &Unit,
    ) -> QuackResult<Option<multipackage_schema::DvmLinkingOptions>> {
        let bytecode_dependencies = self.get_deps_outputs(unit)?;
        if bytecode_dependencies.is_empty() {
            return Ok(None);
        }
        Ok(Some(multipackage_schema::DvmLinkingOptions {
            shared_libraries: None,
            bytecode_dependencies: Some(bytecode_dependencies),
        }))
    }

    /// Collect outputs of dependencies (direct and transitive) of this `unit`.
    /// Note:
    /// -----
    /// This collects outputs of only [`UnitType::Dependency`] dependencies.
    fn get_deps_outputs(&self, unit: &Unit) -> QuackResult<Vec<PathBuf>> {
        let mut outputs = vec![];
        for dep_id in self.graph.deps_for(unit.id()) {
            let Some(dep) = self.graph.node_for(*dep_id).as_unit() else {
                continue;
            };
            if !matches!(dep.unit_type(), UnitType::Dependency) {
                continue;
            }
            outputs.push(self.unit_output(dep)?);
        }
        trace!(?outputs);
        Ok(outputs)
    }

    /// Check whether we can short circuit linker configuration.
    fn can_short_circuit_linker_config(&self) -> bool {
        // Check whether we use defaults, i.e.:
        // * link libc,
        // * use default linker,
        // * don't pass any linker flags.
        self.bcx.profile.c_std
            && self.build_config.linker.is_none()
            && self
                .build_config
                .linkerflags
                .as_ref()
                .is_none_or(Vec::is_empty)
    }
}
