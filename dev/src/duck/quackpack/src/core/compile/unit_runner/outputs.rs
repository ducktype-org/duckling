// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use std::path::PathBuf;

use duck_core::qp_bail;
use tracing::{debug, trace};

use crate::QuackResult;
use crate::core::compile::BuildContext;
use crate::core::compile::artifacts_layout::ProfileLayout;
use crate::core::compile::duckc::multipackage_schema;
use crate::core::compile::unit::graph::{CompilationInput, GraphNodeId, UnitGraph};
use crate::core::compile::unit::{Unit, UnitType};
use crate::core::compile::unit_runner::CompilationOutput;
use crate::core::compile::unit_runner::external_libs::{
    ExternalLibrary, gather_external_libraries,
};

const STD_ARCHIVE: &str = "std.a";
const CORE_ARCHIVE: &str = "core.a";
const EXP_ARCHIVE: &str = "exp.a";

/// Get the output of this [`run`] pass.
///
/// Right now, this is deterministic (i.e. can be determined from the [`UnitGraph`] and
/// [`ProfileLayout`]), but it may change in the future.
///
/// [`run`]: super::UnitRunner::run
pub fn get_compiler_output(
    graph: &UnitGraph,
    layout: &dyn ProfileLayout,
    bcx: &BuildContext<'_, '_>,
) -> QuackResult<CompilationOutput> {
    let root = graph.root_unit();
    let path = unit_output(root, graph.root_id(), graph, layout, bcx)?;
    Ok(CompilationOutput {
        root: (root.clone(), path),
        backend: bcx.backend(),
    })
}

/// Get a path to the output artifact of this [`Unit`].
pub fn unit_output(
    unit: &Unit,
    unit_id_in_graph: GraphNodeId,
    graph: &UnitGraph,
    layout: &dyn ProfileLayout,
    bcx: &BuildContext<'_, '_>,
) -> QuackResult<PathBuf> {
    let is_root = graph.is_root(unit);
    let out = if is_root {
        layout.root_directory().join(unit.output_file_name(bcx))
    } else {
        let layout = layout.for_dependency(unit_id_in_graph, graph)?;
        layout.root_directory().join(unit.output_file_name(bcx))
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
pub fn collect_packages(
    unit_id_in_graph: GraphNodeId,
    graph: &UnitGraph,
) -> QuackResult<Vec<multipackage_schema::Package>> {
    let mut packages = vec![];
    for dep in graph.deps_for(unit_id_in_graph) {
        let dep = graph.node_for(*dep);
        let Some(input) = dep.as_input() else {
            continue;
        };
        let CompilationInput::PackageSourceCode(identity) = input;
        let pkg = graph.package_data(*identity);
        packages.push(pkg.multipackage_schema_package(graph)?);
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
    unit_id_in_graph: GraphNodeId,
    graph: &UnitGraph,
    layout: &dyn ProfileLayout,
    bcx: &BuildContext<'_, '_>,
) -> QuackResult<Option<multipackage_schema::LinkerOptions>> {
    let outputs = get_deps_outputs(unit_id_in_graph, graph, layout, bcx)?;
    let external_libs = gather_external_libraries(unit_id_in_graph, graph);
    let args = outputs
        .into_iter()
        .map(|output| output.display().to_string())
        .chain(
            external_libs
                .iter()
                .flat_map(ExternalLibrary::native_linker_args),
        )
        .collect::<Vec<_>>();
    debug!(?args, "raw linker args");
    if args.is_empty() && bcx.profile.c_std {
        return Ok(None);
    }
    let linker_options = if bcx.profile.c_std {
        multipackage_schema::LinkerOptions::RawLinkerArgs(args)
    } else {
        multipackage_schema::LinkerOptions::Complex(multipackage_schema::ComplexLinkerOptions {
            linker: None,
            additional_linking_options: Some(args),
            link_cstd: Some(false),
        })
    };
    Ok(Some(linker_options))
}

pub fn get_archiver_options(
    unit_id_in_graph: GraphNodeId,
    graph: &UnitGraph,
    layout: &dyn ProfileLayout,
    bcx: &BuildContext<'_, '_>,
) -> QuackResult<Option<multipackage_schema::ArchiverOptions>> {
    let outputs = get_deps_outputs(unit_id_in_graph, graph, layout, bcx)?;
    let external_libs = gather_external_libraries(unit_id_in_graph, graph);
    if !external_libs.is_empty() {
        qp_bail!("linking external libraries is unsupported for static library targets")
    }
    let mut bundle = outputs
        .into_iter()
        .map(|output| output.display().to_string())
        .collect::<Vec<_>>();
    bundle.extend(
        get_std_archives(graph, layout)?
            .into_iter()
            .map(|p| p.display().to_string()),
    );
    debug!(?bundle, "additional archives to bundle");
    Ok(Some(multipackage_schema::ArchiverOptions::Complex(
        multipackage_schema::ComplexArchiverOptions {
            archiver: None,
            // Always nonempty because of std artifacts.
            bundle: Some(bundle),
        },
    )))
}

/// Paths to the archives of `core`, `std` and `exp`.
fn get_std_archives(graph: &UnitGraph, layout: &dyn ProfileLayout) -> QuackResult<Vec<PathBuf>> {
    let root_id = graph.root_id();
    let artifacts = layout.for_dependency(root_id, graph)?.compiler_artifacts();
    Ok(vec![
        artifacts.join(STD_ARCHIVE),
        artifacts.join(CORE_ARCHIVE),
        artifacts.join(EXP_ARCHIVE),
    ])
}

/// Get DVM linking options for the given node.
pub fn get_dvm_linking_options(
    unit_id_in_graph: GraphNodeId,
    graph: &UnitGraph,
    layout: &dyn ProfileLayout,
    bcx: &BuildContext<'_, '_>,
) -> QuackResult<Option<multipackage_schema::DvmLinkingOptions>> {
    let bytecode_dependencies = get_deps_outputs(unit_id_in_graph, graph, layout, bcx)?;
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
fn get_deps_outputs(
    unit_id_in_graph: GraphNodeId,
    graph: &UnitGraph,
    layout: &dyn ProfileLayout,
    bcx: &BuildContext<'_, '_>,
) -> QuackResult<Vec<PathBuf>> {
    let mut outputs = vec![];
    for dep_id in graph.deps_for(unit_id_in_graph) {
        let Some(dep) = graph.node_for(*dep_id).as_unit() else {
            continue;
        };
        if !matches!(dep.unit_type(), UnitType::Dependency) {
            continue;
        }
        outputs.push(unit_output(dep, *dep_id, graph, layout, bcx)?)
    }
    trace!(?outputs);
    Ok(outputs)
}
