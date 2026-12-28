// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

mod dependency_construction;

use std::path::Path;

use dependency_construction::construct_dependency;
pub use dependency_construction::{
    DependencySpecification, NameSpecification, SourceSpecification,
};
use duck_core::qp_err;
use futures::executor::block_on;
use futures::{StreamExt, stream};

use crate::core::editable_manifest::{
    DependencyAdded, DependencyAlreadyExistsReason, EditableManifest,
};
use crate::core::valid_package_name::normalise_package_name;
use crate::core::{AllowGlobalPackage, DependencyKind, PackageContext, PackageLoader};
use crate::schemas::manifest::Dependency;
use crate::{DuckContext, QuackError, QuackResult, QuackResultContext, StrId, qp_bail};

#[derive(Debug, Clone)]
/// All options that can be passed to `add`.
pub struct AddOptions<'matches> {
    /// Specification of the dependency.
    pub dep_specs: Vec<DependencySpecification<'matches>>,
    /// Use the global package instead of a local one.
    pub global: bool,
    /// Add a dev-dependency.
    pub kind: DependencyKind,
}

/// Logic for executing the `add` subcommand.
pub fn add(ctx: &DuckContext, options: AddOptions) -> QuackResult<()> {
    let AddOptions {
        dep_specs,
        global,
        kind,
    } = options;
    let pcx = if global {
        PackageLoader::global_package(ctx)?
    } else {
        PackageLoader::find_from_cwd(ctx, AllowGlobalPackage::No)?
    };
    add_deps(&pcx, dep_specs, kind)
}

fn add_deps(
    pcx: &PackageContext<'_>,
    specs: Vec<DependencySpecification<'_>>,
    kind: DependencyKind,
) -> QuackResult<()> {
    let editable_manifest = EditableManifest::new(pcx)?;
    let dependency_message = if specs.len() == 1 {
        "dependency"
    } else {
        "dependencies"
    };
    let dependencies_count = specs.len();
    let fetches = block_on(
        stream::iter(specs)
            .map(|spec| add_dep(pcx, &editable_manifest, spec, kind))
            .buffer_unordered(pcx.ctx().max_open_connections())
            .collect::<Vec<_>>(),
    );
    fetches.into_iter().collect::<QuackResult<Vec<_>>>()?;
    let pkg = pcx.package().get_package();

    // Only necessary for diagnostic messages.
    let pkg_name = pkg.name();
    let pkg_root = pkg.root_directory().to_path_buf();
    editable_manifest.save().with_context(|| {
        format!(
            "failed to add {dependencies_count} {kind}{dependency_message} to the project `{pkg_name}` at `{}`",
            pkg_root.display()
        )
    })?;
    pcx.ctx().info(format!(
        "successfully added {dependencies_count} {kind}{dependency_message} to the project `{pkg_name}` at `{}`",
        pkg_root.display(),
    ))?;
    Ok(())
}

async fn add_dep(
    pcx: &PackageContext<'_>,
    manifest: &EditableManifest<'_>,
    spec: DependencySpecification<'_>,
    kind: DependencyKind,
) -> QuackResult<()> {
    let has_alias = spec.name_spec.alias.is_none();
    let (ename, dep) = construct_dependency(spec, pcx).await?;

    let pkg = pcx.package().get_package();

    // Only necessary for diagnostic messages.
    let pkg_name = pkg.name();
    let pkg_root = pkg.root_directory().to_path_buf();

    insert_dep_to_manifest(manifest, &ename, dep, kind, has_alias, pkg_name, &pkg_root)?;
    pcx.ctx()
        .info(format!("successfully added {kind}dependency `{ename}`"))?;
    Ok(())
}

/// Add a dependency or provide a meaningful error.
fn insert_dep_to_manifest(
    editable_manifest: &EditableManifest<'_>,
    ename: &str,
    dep: Dependency,
    kind: DependencyKind,
    has_alias: bool,
    pkg_name: StrId,
    pkg_root: &Path,
) -> QuackResult<()> {
    match editable_manifest.add_dependency(ename, dep, kind) {
        DependencyAdded::Yes => Ok(()),
        DependencyAdded::AlreadyExists(DependencyAlreadyExistsReason::WithKind(other_kind)) => {
            // If no alias, add hint to use them.
            if has_alias {
                let mut err = QuackError::message(format!(
                    "there already is a {other_kind}dependency `{ename}` in the project `{pkg_name}` at `{}`",
                    pkg_root.display()
                ));
                err.add_hint("use aliases to have multiple dependencies with the same name");
                Err(err)
            } else {
                qp_bail!(
                    "there already is a {other_kind}dependency `{ename}` in the project `{pkg_name}` at `{}`",
                    pkg_root.display()
                )
            }
        }
        DependencyAdded::AlreadyExists(
            DependencyAlreadyExistsReason::DuplicatedNormalisedName {
                dep_dname,
                dep_kind,
            },
        ) => {
            let mut err = qp_err!(
                "there already is a {dep_kind}dependency `{dep_dname}` which has the same import name"
            );
            err.add_note(format!(
                "import name of both dependencies is `{}`",
                normalise_package_name(ename)
            ));
            Err(err)
        }
    }
}
