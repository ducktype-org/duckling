// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use std::path::Path;

use crate::core::editable_manifest::{
    DependencyAdded, DependencyAlreadyExistsReason, EditableManifest,
};
use crate::core::valid_package_name::normalise_package_name;
use crate::core::{AllowGlobalPackage, DependencyKind, PackageLoader};
use crate::schemas::manifest::Dependency;
use crate::{DuckContext, QuackError, QuackResult, QuackResultContext, StrId, qp_bail};

mod dependency_construction;
use dependency_construction::construct_dependency;
pub use dependency_construction::{
    DependencySpecification, NameSpecification, SourceSpecification,
};
use duck_core::qp_err;

#[derive(Debug, Clone)]
/// All options that can be passed to `add`.
pub struct AddOptions<'matches> {
    /// Specification of the dependency.
    pub dep_spec: DependencySpecification<'matches>,
    /// Use the global package instead of a local one.
    pub global: bool,
    /// Add a dev-dependency.
    pub kind: DependencyKind,
}

/// Logic for executing the `add` subcommand.
pub fn add(ctx: &DuckContext, options: AddOptions) -> QuackResult<()> {
    let AddOptions {
        dep_spec,
        global,
        kind,
    } = options;
    let pcx = if global {
        PackageLoader::global_package(ctx)?
    } else {
        PackageLoader::find_from_cwd(ctx, AllowGlobalPackage::No)?
    };
    let has_alias = dep_spec.name_spec.alias.is_none();
    let (ename, dep) = construct_dependency(dep_spec, &pcx)?;

    let pkg = pcx.package().get_package();

    // Only necessary for diagnostic messages.
    let pkg_name = pkg.name();
    let pkg_root = pkg.root_directory().to_path_buf();

    let editable_manifest = EditableManifest::new(&pcx)?;
    add_dep(
        &editable_manifest,
        &ename,
        dep,
        kind,
        has_alias,
        pkg_name,
        &pkg_root,
    )?;
    editable_manifest.save().with_context(|| {
        format!(
            "failed to add the {kind}dependency `{ename}` to the project `{pkg_name}` at `{}`",
            pkg_root.display()
        )
    })?;
    ctx.info(format!(
        "successfully added {kind}dependency `{ename}` to the project `{pkg_name}` at `{}`",
        pkg_root.display(),
    ))?;
    Ok(())
}

/// Add a dependency or provide a meaningful error.
fn add_dep(
    editable_manifest: &EditableManifest,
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
