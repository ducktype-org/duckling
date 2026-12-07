// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use crate::core::PackageLoader;
use crate::core::compile::early_graph::creating_graph::create_early_graph_from_bcx;
use crate::core::compile::early_graph::tests::cycling::setup::*;
use crate::core::compile::early_graph::tests::{
    mock_local_identity, mock_local_pkg, mock_registry_pkg,
};
use crate::core::compile::profiles::Profile;
use crate::core::compile::unit::Unit;
use crate::core::compile::unit::graph::lower_early_graph;
use crate::core::compile::unit_runner::UnitRunner;
use crate::core::compile::{BuildContext, CompilationTarget};
use crate::core::fetcher::Fetcher;
use crate::core::storage::load_deps::load_packages_in_freeze as load_packages;
use crate::core::storage::paths::Storage;

#[test]
fn collects_packages() {
    let (ctx, root) = setup_mock_storage();
    let storage = Storage::new(root.path().join("storage"));
    let fetcher = Fetcher::new(&ctx);

    let packages = load_packages(
        &storage,
        &fetcher,
        vec![
            mock_local_pkg(root.path(), "root"),
            mock_local_pkg(root.path(), "cycle"),
            mock_registry_pkg("foo"),
            mock_registry_pkg("bar"),
            mock_registry_pkg("baz"),
        ],
    )
    .unwrap();
    let root_pkg = PackageLoader::find_at_exact_directory(&root.path().join("root"), &ctx).unwrap();
    let profile =
        Profile::construct_profile("dev".into(), root_pkg.package().manifest().profiles()).unwrap();
    let root_identity = mock_local_identity(root.path(), "root").into();
    let bcx = BuildContext {
        pcx: &root_pkg,
        root_identity,
        freeze: freeze(root.path()),
        storage: Storage::new(ctx.default_storage_root().into_not_locked_path()),
        used_features: vec!["full".into()],
        targets: vec![CompilationTarget::Executable],
        profile,
        shared: false,
        jobs: 1,
    };
    let graph = create_early_graph_from_bcx(&bcx, packages.pkgs).unwrap();
    let unit_graph = lower_early_graph(graph, &bcx).unwrap();
    let runner = UnitRunner::new(unit_graph, &bcx).unwrap();
    for node in runner.graph.compilation_order() {
        let Some(unit) = node.as_unit() else {
            continue;
        };
        let expected: &[&str] = match unit.package().name().as_str() {
            "root" => &["bar", "baz", "foo", "root"],
            "foo" => &["baz", "foo"],
            "bar" => &["bar", "baz"],
            "baz" => &["baz"],
            _ => unreachable!(),
        };
        assert_packages_names(unit, &runner, expected);
    }
}

#[test]
fn collects_packages_cycle() {
    let (ctx, root) = setup_mock_storage();
    let storage = Storage::new(root.path().join("storage"));
    let fetcher = Fetcher::new(&ctx);

    let packages = load_packages(
        &storage,
        &fetcher,
        vec![
            mock_local_pkg(root.path(), "root"),
            mock_local_pkg(root.path(), "cycle"),
            mock_registry_pkg("foo"),
            mock_registry_pkg("bar"),
            mock_registry_pkg("baz"),
        ],
    )
    .unwrap();
    let root_pkg = PackageLoader::find_at_exact_directory(&root.path().join("root"), &ctx).unwrap();
    let profile =
        Profile::construct_profile("dev".into(), root_pkg.package().manifest().profiles()).unwrap();
    let root_identity = mock_local_identity(root.path(), "root").into();
    let bcx = BuildContext {
        pcx: &root_pkg,
        root_identity,
        freeze: freeze(root.path()),
        storage: Storage::new(ctx.default_storage_root().into_not_locked_path()),
        used_features: vec!["cycle".into()],
        targets: vec![CompilationTarget::Executable],
        profile,
        shared: false,
        jobs: 1,
    };
    let graph = create_early_graph_from_bcx(&bcx, packages.pkgs).unwrap();
    let unit_graph = lower_early_graph(graph, &bcx).unwrap();
    let runner = UnitRunner::new(unit_graph, &bcx).unwrap();
    for node in runner.graph.compilation_order() {
        let Some(unit) = node.as_unit() else {
            continue;
        };
        let expected: &[&str] = match unit.package().name().as_str() {
            "root" | "cycle" => &["bar", "cycle", "foo", "root"],
            "foo" => &["foo"],
            "bar" => &["bar"],
            _ => unreachable!(),
        };
        assert_packages_names(unit, &runner, expected);
    }
}

fn assert_packages_names(unit: &Unit, runner: &UnitRunner<'_, '_>, expected: &[&str]) {
    let mut names = runner
        .collect_packages(unit)
        .unwrap()
        .into_iter()
        .map(|package| package.import_name)
        .collect::<Vec<_>>();
    names.sort();
    assert_eq!(names, expected)
}
