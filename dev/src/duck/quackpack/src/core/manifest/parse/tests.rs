// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

use std::collections::{HashMap, HashSet};
use std::env::home_dir;
use std::io;
use std::path::{Path, PathBuf};

use duck_core::util::test_utils::duck_context_for_tests;
use tempfile::{TempDir, tempdir};

use super::parse_manifest;
use crate::StrId;
use crate::core::lints::{Lint, LintLevel};
use crate::core::manifest::parse::frontmatter::parse_frontmatter;
use crate::core::script::{FrontMatter, Script};
use crate::core::{GitReference, Manifest, OptLevel, Profile, Version, capture_frontmatter};
use crate::util::filesystem::{normalize, touch, try_fsync_dir, write_file};
use crate::util::to_path_buf::ToPathBuf;
use crate::util::to_url::ToUrl;

fn prepare_manifest(contents: &str) -> (TempDir, PathBuf) {
    let dir = tempdir().unwrap();
    let manifest = dir.path().join("x");
    touch(&manifest).unwrap();
    write_file(&manifest, contents).unwrap();
    try_fsync_dir(dir.path()).unwrap();
    (dir, manifest)
}

fn prepare_frontmatter(contents: &str) -> (TempDir, PathBuf) {
    let dir = tempdir().unwrap();
    let frontmatter = dir.path().join("x");
    touch(&frontmatter).unwrap();
    write_file(
        &frontmatter,
        format!("<frontmatter>\n{}\n</frontmatter>", contents),
    )
    .unwrap();
    try_fsync_dir(dir.path()).unwrap();
    (dir, frontmatter)
}

fn frontmatter(contents: &str) -> FrontMatter {
    let (_dir, frontmatter_path) = prepare_frontmatter(contents);
    let ctx = duck_context_for_tests();
    parse_frontmatter(&frontmatter_path, &ctx).unwrap().0
}

fn frontmatter_err(contents: &str) -> (String, PathBuf) {
    let (_dir, frontmatter_path) = prepare_frontmatter(contents);
    let ctx = duck_context_for_tests();
    let err = parse_frontmatter(&frontmatter_path, &ctx).unwrap_err();
    (err.display().to_string(), frontmatter_path)
}

fn ok(contents: &str) -> Manifest {
    ok_with_dir(contents).0
}

fn ok_with_dir(contents: &str) -> (Manifest, PathBuf) {
    let (dir, manifest_path) = prepare_manifest(contents);
    let ctx = duck_context_for_tests();
    let manifest = parse_manifest(&manifest_path, &ctx).unwrap().0;
    (*manifest.into_manifest(), dir.path().to_path_buf())
}

fn err(contents: &str) -> (String, PathBuf) {
    let (dir, manifest_path) = prepare_manifest(contents);
    let ctx = duck_context_for_tests();
    let err = parse_manifest(&manifest_path, &ctx).unwrap_err();
    (err.display().to_string(), dir.path().to_path_buf())
}

fn make_errors_message<const N: usize>(root: &Path, errors: [&str; N]) -> String {
    let mut vec = [format!(
        "failed to parse the user manifest at `{}`",
        root.join("x").display()
    )]
    .to_vec();
    vec.extend(errors.iter().map(|&x| String::from(x)));
    vec.join("\n")
}

fn make_errors_message_frontmatter<const N: usize>(root: &Path, errors: [&str; N]) -> String {
    let mut vec = [format!(
        "failed to parse the frontmatter of the script at `{}`",
        root.join("x").display(),
    )]
    .to_vec();
    vec.extend(errors.iter().map(|&x| String::from(x)));
    vec.join("\n")
}

#[test]
fn parse_metadata() {
    let manifest = ok(r#"
metadata:
  name: xd
  version: '0.1'
"#);
    let ctx = duck_context_for_tests();
    assert_eq!(manifest.name(), "xd");
    assert!(manifest.dependencies().all_dependencies().is_empty());
    assert!(manifest.features().all_features().is_empty());
    assert!(!manifest.venv().ephemeral());
    assert!(manifest.venv().expose_freezefile());
    assert_eq!(
        manifest.venv().storage_path(),
        ctx.default_storage_root().not_locked_path()
    );
}

#[test]
fn fail_duplicate_fields_in_maps() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.1'
dependencies:
  dx:
    version: '0.1'
  dx:
    version: '0.1'
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            ["dependencies: duplicate entry with key \"dx\" at line 6 column 3",]
        )
    );
}

#[test]
fn parse_with_deps() {
    let manifest = ok(r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    version: '0.1'
"#);
    assert_eq!(manifest.dependencies().all_dependencies().len(), 1);
    assert!(manifest.dependencies().has_by_name(StrId::new("a")));
    let a = manifest
        .dependencies()
        .get_by_name(StrId::new("a"))
        .unwrap();
    assert_eq!(a.versions(), [Version::new(0, 1, 0)]);
    assert!(a.source().is_registry());
    assert!(a.features().is_empty());
    assert!(manifest.features().all_features().is_empty());
}

#[test]
fn parse_with_integer_dep_version() {
    let manifest = ok(r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    version: '1'
"#);
    assert_eq!(manifest.dependencies().all_dependencies().len(), 1);
    assert!(manifest.dependencies().has_by_name(StrId::new("a")));
    let a = manifest
        .dependencies()
        .get_by_name(StrId::new("a"))
        .unwrap();
    assert_eq!(a.versions(), [Version::new(1, 0, 0)]);
    assert!(a.source().is_registry());
    assert!(a.features().is_empty());
    assert!(manifest.features().all_features().is_empty());
}

#[test]
fn parse_with_negative_dep_version() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    version: '-1'
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            ["dependencies.a.version: invalid digit found in string at line 8 column 14"]
        )
    );
}

#[test]
fn parse_with_dep_or_versions() {
    let manifest = ok(r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    version: 0.1 or 2 # Here it's not needed, because `or` makes it implicitly a string...
"#);
    assert_eq!(manifest.dependencies().all_dependencies().len(), 1);
    let a = manifest
        .dependencies()
        .get_by_name(StrId::new("a"))
        .unwrap();
    assert_eq!(a.versions(), [Version::new(0, 1, 0), Version::new(2, 0, 0)]);
    assert!(a.source().is_registry());
    assert!(a.features().is_empty());
    assert!(manifest.features().all_features().is_empty());
}

#[test]
fn parse_with_git_dep() {
    let manifest = ok(r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    version: 0.1 or 2
    source:
      git-url: https://google.com
"#);
    assert_eq!(manifest.dependencies().all_dependencies().len(), 1);
    let a = manifest
        .dependencies()
        .get_by_name(StrId::new("a"))
        .unwrap();
    assert_eq!(a.versions(), [Version::new(0, 1, 0), Version::new(2, 0, 0)]);
    assert!(a.source().is_git());
    assert_eq!(a.source().url().as_str(), "https://google.com/");
    assert!(manifest.features().all_features().is_empty());
}

#[test]
fn parse_with_extra_fields_fail() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    version: 0.1 or 2
    source:
      tag: xd
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "expected the dependency `dependencies.a` to not be a git dependency, \
       but the field `dependencies.a.source.tag` is set"
            ]
        )
    );
}

#[test]
fn fail_registry_without_version() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    source:
      registry-url: https://google.com
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `dependencies.a`",
                "a registry dependency must provide at least one version",
            ]
        )
    );
}

#[test]
fn parse_local_dep_with_versions() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    version: '0.1'
    source:
      path: xd
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "couldn't determine the type of the dependency `dependencies.a`
remove one of the fields `dependencies.a.version` or `dependencies.a.source.path`"
            ]
        )
    )
}

#[test]
fn fail_no_metadata() {
    let (err, dir) = err(r#"
dependencies:
  a:
    source:
      path: xd
"#);
    assert_eq!(
        err,
        make_errors_message(&dir, ["missing the obligatory section `metadata`"])
    )
}

#[test]
fn fail_no_metadata_name() {
    let (err, dir) = err(r#"
metadata:
  version: '0.1'

dependencies:
  a:
    source:
      path: xd
"#);
    assert_eq!(
        err,
        make_errors_message(&dir, ["missing the obligatory key `metadata.name`"])
    )
}

#[test]
fn fail_no_metadata_version() {
    let (err, dir) = err(r#"
metadata:
  name: xd

dependencies:
  a:
    source:
      path: xd
"#);
    assert_eq!(
        err,
        make_errors_message(&dir, ["missing the obligatory key `metadata.version`"])
    )
}

#[test]
fn parse_deps_sources() {
    let (manifest, dir) = ok_with_dir(
        r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    source:
      path: xd
  a1:
    source:
      path: ../xd
  a2:
    source:
      path: ~/xd
  a3:
    source:
      path: /xd
  b:
    version: '0.1'
  c:
    version: '0.1'
    source:
      name: alias
  d:
    version: '0.1'
    source:
      name: alias2
      registry-url: https://google.com
  e:
    source:
      git-url: https://google.com
      branch: branch

  f:
    source:
      git-url: https://google.com
      tag: tag

  g:
    source:
      git-url: https://google.com
      commit: commit

  h:
    source:
      git-url: https://google.com
"#,
    );
    let manifest_path = dir.join("x");
    assert_eq!(manifest.dependencies().all_dependencies().len(), 11);
    let ctx = duck_context_for_tests();

    let a = manifest
        .dependencies()
        .get_by_name(StrId::new("a"))
        .unwrap();
    assert!(a.source().is_local());
    let path = a.source().url().to_path_buf().unwrap();
    assert_eq!(path, normalize(manifest_path.parent().unwrap()).join("xd"));
    assert!(a.versions().is_empty());
    assert_eq!(a.name(), a.effective_name());
    assert!(a.alias().is_none());

    let a1 = manifest
        .dependencies()
        .get_by_name(StrId::new("a1"))
        .unwrap();
    assert!(a1.source().is_local());

    let path = a1.source().url().to_path_buf().unwrap();
    assert_eq!(
        path,
        normalize(manifest_path.parent().unwrap().parent().unwrap()).join("xd")
    );
    assert!(a1.alias().is_none());

    let a2 = manifest
        .dependencies()
        .get_by_name(StrId::new("a2"))
        .unwrap();
    assert!(a2.source().is_local());
    let path = a2.source().url().to_path_buf().unwrap();
    let home_dir = home_dir().unwrap();
    assert_eq!(path, home_dir.join("xd"));
    assert!(a2.alias().is_none());

    let a3 = manifest
        .dependencies()
        .get_by_name(StrId::new("a3"))
        .unwrap();
    assert!(a3.source().is_local());
    let path = a3.source().url().to_path_buf().unwrap();
    #[cfg(windows)]
    // On Windows `/xd` is an absolute path.
    assert_eq!(path, PathBuf::from("C:\\xd"));
    #[cfg(not(windows))]
    assert_eq!(path, PathBuf::from("/xd"));
    assert!(a3.alias().is_none());

    let b = manifest
        .dependencies()
        .get_by_name(StrId::new("b"))
        .unwrap();
    assert!(b.source().is_registry());
    let default_registry = ctx.registry_url().unwrap();
    assert_eq!(b.source().url(), default_registry);
    assert_eq!(b.versions(), [Version::new(0, 1, 0)]);
    assert_eq!(b.name(), b.effective_name());
    assert!(b.alias().is_none());

    let c = manifest
        .dependencies()
        .get_by_alias(StrId::new("c"))
        .unwrap();
    assert!(c.source().is_registry());
    assert_eq!(c.versions(), [Version::new(0, 1, 0)]);
    assert_eq!(c.name(), "alias");
    assert_eq!(c.alias(), Some("c".into()));
    assert_ne!(c.name(), c.effective_name());

    let d = manifest
        .dependencies()
        .get_by_alias(StrId::new("d"))
        .unwrap();
    assert!(d.source().is_registry());
    assert_eq!(d.source().url().as_str(), "https://google.com/");
    assert_eq!(c.versions(), [Version::new(0, 1, 0)]);
    assert_eq!(d.name(), "alias2");
    assert_eq!(d.alias(), Some("d".into()));
    assert_ne!(d.name(), d.effective_name());

    let e = manifest
        .dependencies()
        .get_by_name(StrId::new("e"))
        .unwrap();
    assert!(e.source().is_git());
    assert_eq!(e.source().url().as_str(), "https://google.com/");
    let reference = e.source().maybe_reference().unwrap();
    assert_eq!(reference, GitReference::Branch("branch".into()));
    assert!(e.versions().is_empty());
    assert_eq!(e.name(), e.effective_name());

    let f = manifest
        .dependencies()
        .get_by_name(StrId::new("f"))
        .unwrap();
    assert!(f.source().is_git());
    assert_eq!(f.source().url().as_str(), "https://google.com/");
    let reference = f.source().maybe_reference().unwrap();
    assert_eq!(reference, GitReference::Tag("tag".into()));
    assert!(f.versions().is_empty());
    assert_eq!(f.name(), f.effective_name());

    let g = manifest
        .dependencies()
        .get_by_name(StrId::new("g"))
        .unwrap();
    assert!(g.source().is_git());
    assert_eq!(g.source().url().as_str(), "https://google.com/");
    let reference = g.source().maybe_reference().unwrap();
    assert_eq!(reference, GitReference::Rev("commit".into()));
    assert!(g.versions().is_empty());
    assert_eq!(g.name(), g.effective_name());

    let h = manifest
        .dependencies()
        .get_by_name(StrId::new("h"))
        .unwrap();
    assert!(h.source().is_git());
    assert_eq!(h.source().url().as_str(), "https://google.com/");
    let reference = h.source().maybe_reference().unwrap();
    assert_eq!(reference, GitReference::Default);
    assert!(h.versions().is_empty());
    assert_eq!(h.name(), h.effective_name());

    assert!(b.alias().is_none());
}

#[test]
fn fail_exclusive_git_fields() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    version: '0.1'
    source:
      git-url: git
      tag: tag
      branch: branch
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "the dependency `dependencies.a.source` is a git dependency, but it contains mutually exclusive fields: \
                  `dependencies.a.source.branch`, `dependencies.a.source.tag`"
            ]
        )
    );
}

#[test]
fn features() {
    let manifest = ok(r#"
metadata:
  name: xd
  version: '0.1'

features:
  a: []
"#);
    assert_eq!(manifest.features().all_features().len(), 1);
    let a_feature = manifest
        .features()
        .all_features()
        .iter()
        .find(|(id, _)| *id == "a");
    assert!(a_feature.is_some());
    assert!(a_feature.unwrap().1.is_empty());
}

#[test]
fn features_expansion() {
    let manifest = ok(r#"
metadata:
  name: xd
  version: '0.1'

features:
  a: [b]
  b: [c, d]
  c: []
  d: []
"#);
    assert_eq!(manifest.features().all_features().len(), 4);

    // Find feature IDs
    let a = manifest
        .features()
        .all_features()
        .keys()
        .find(|id| *id == "a")
        .unwrap();
    let b = manifest
        .features()
        .all_features()
        .keys()
        .find(|id| *id == "b")
        .unwrap();
    let c = manifest
        .features()
        .all_features()
        .keys()
        .find(|id| *id == "c")
        .unwrap();
    let d = manifest
        .features()
        .all_features()
        .keys()
        .find(|id| *id == "d")
        .unwrap();

    assert_eq!(manifest.features().all_features()[a].len(), 1);
    assert_eq!(manifest.features().all_features()[b].len(), 2);
    assert!(manifest.features().all_features()[c].is_empty());
    assert!(manifest.features().all_features()[d].is_empty());

    // Test feature expansion
    let expanded_a = manifest.features().expand_features([*a]).unwrap();
    assert_eq!(expanded_a, HashSet::from([*a, *b, *c, *d]));

    let expanded_b = manifest.features().expand_features([*b]).unwrap();
    assert_eq!(expanded_b, HashSet::from([*b, *c, *d]));
}

#[test]
fn invalid_feature_name() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.1'

features:
  123: []
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `features`",
                "failed to parse the field `features.123`",
                "invalid feature name `123`",
                "feature name `123` starts with an illegal character `1`"
            ]
        )
    );
}

#[test]
fn invalid_pulled_feature_name() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.1'

features:
  a: [123]
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `features`",
                "failed to parse the field `features.a`",
                "invalid feature name `123` required by `a`",
                "feature name `123` starts with an illegal character `1`"
            ]
        )
    );
}

#[test]
fn dep_features() {
    let manifest = ok(r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    version: '0.1'
    features: [a, b]
"#);
    let dep = manifest
        .dependencies()
        .get_by_name(StrId::new("a"))
        .unwrap();

    let feature_names: Vec<String> = dep
        .features()
        .iter()
        .map(|f| f.name().to_string())
        .collect();
    assert_eq!(feature_names, ["a", "b"]);

    let enabled = dep.enabled_features(&[].into());
    assert_eq!(enabled, [StrId::new("a"), StrId::new("b")]);
}

#[test]
fn invalid_dep_feature() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    version: '0.1'
    features: [a, b, "123"]
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `dependencies.a.features.2`",
                "invalid feature name `123`",
                "feature name `123` starts with an illegal character `1`"
            ]
        )
    );
}

#[test]
fn dep_features_with_conds() {
    let manifest = ok(r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    version: '0.1'
    features:
      - a
      -
        b:
          package-features:
            - a
      - c
"#);
    let dep = manifest
        .dependencies()
        .get_by_name(StrId::new("a"))
        .unwrap();

    let feature_names: Vec<String> = dep
        .features()
        .iter()
        .map(|f| f.name().to_string())
        .collect();
    assert_eq!(feature_names, ["a", "b", "c"]);

    let enabled_features = dep.enabled_features(&[].into());
    assert_eq!(enabled_features, [StrId::new("a"), StrId::new("c")]);
}

#[test]
fn dep_features_with_invalid_conds() {
    let (error, dir) = err(r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    version: '0.1'
    features:
      -
        b:
          package-features:
            - a
        c:
"#);
    assert_eq!(
        error,
        make_errors_message(
            &dir,
            [
                "dependencies.a.features[0]: invalid length 0, expected a map with exactly one entry at line 11 column 9",
            ]
        )
    );

    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    version: '0.1'
    features:
      - {}
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "dependencies.a.features[0]: invalid length 0, expected a map with exactly one entry at line 10 column 9",
            ]
        )
    );
}

#[test]
fn git_url_points_to_local_dir() {
    let root_dir = TempDir::new().unwrap();
    let manifest = format!(
        r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    source:
      git-url: {}
"#,
        root_dir.path().display()
    );
    // Unfortunately, `C:\xd` is a valid URL, so on Windows `parse_manifest returns `Ok`.
    if cfg!(windows) {
        ok(&manifest);
    } else {
        let (err, dir) = err(&manifest);
        let file_url = root_dir.path().to_url().unwrap();
        assert_eq!(
            err,
            make_errors_message(
                &dir,
                [
                    &format!("`{}` is not a valid URL", root_dir.path().display()),
                    "relative URL without a base",
                    "git dependency points to a file on the disk",
                    &format!(
                        "either change it to a local dependency or change the URL to `{}`",
                        file_url,
                    ),
                ]
            )
        );
    }
}

#[test]
fn valid_git_url_points_to_local_dir() {
    let root_dir = TempDir::new().unwrap();
    let _ = ok(&format!(
        r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    source:
      git-url: file://{}
"#,
        root_dir.path().display()
    ));
}

#[test]
fn floats_explicit_string_dont_work() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.10'

dependencies:
  a:
    version: '0.10'
  b:
    version: ['0.10', 0.10]
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "dependencies.b.version[1]: invalid type: floating point `0.1`, expected a semver string at line 10 column 23"
            ]
        )
    );
}

#[test]
fn floats_dont_parse() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.10'

dependencies:
  a:
    version: 0.10
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "dependencies.a.version: invalid type: floating point `0.1`, expected an ored semver string or a list of semver strings at line 8 column 14"
            ]
        )
    );
}

#[test]
fn floats_root_version_parses() {
    let manifest = ok(r#"
metadata:
  name: xd
  version: '0.10'
"#);
    assert_eq!(manifest.version(), Version::new(0, 10, 0));
}

#[test]
fn profiles_parse() {
    let manifest = ok(r#"
metadata:
  name: xd
  version: '0.10'

profiles:
  prof1:
    opt-level: s
    dvm-bytecode: true
  prof2:
    inherits: prof1
"#);
    let profiles = manifest.profiles();
    assert_eq!(
        *profiles.get_profiles(),
        HashMap::from([
            (
                "prof1".into(),
                Profile {
                    opt_level: Some(OptLevel::S),
                    dvm_bytecode: Some(true),
                    incremental: None,
                    c_std: None,
                    inherits: None
                }
            ),
            (
                "prof2".into(),
                Profile {
                    opt_level: None,
                    dvm_bytecode: None,
                    incremental: None,
                    c_std: None,
                    inherits: Some("prof1".into())
                }
            )
        ])
    )
}

#[test]
fn invalid_profile_name() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.10'

profiles:
  123:
    opt-level: s
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `profiles`",
                "failed to parse the field `profiles.123`",
                "invalid profile name `123`",
                "profile name `123` starts with an illegal character `1`"
            ]
        )
    );
}

#[test]
fn unknown_opt_level() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.10'

profiles:
  prof1:
    opt-level: x
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `profiles`",
                "failed to parse the field `profiles.prof1`",
                "Unknown optimization level `x`. Optimization levels are 0, 1, 2, 3, s (or S), z (or Z)."
            ]
        )
    );
}

#[test]
#[ignore = "@TODO: #3336 Reenable"]
fn duplicated_effective_names() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.10'

dependencies:
  a:
    version: '1'
dev-dependencies:
  a:
    version: '1'
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            ["dev dependency `a` has the same name as a different dependency"]
        )
    );
}

#[test]
fn duplicated_identities_registry() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.10'

dependencies:
  a:
    version: '1'
  b:
    version: '2'
    source:
      name: a
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            ["dependency `b` has the same source as dependency `a`"]
        )
    );
}

#[test]
fn branch_and_tag_are_mutually_exclusive() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.10'

dependencies:
  a:
    source:
      git-url: https://google.com
      branch: branch
      tag: tag
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "the dependency `dependencies.a.source` is a git dependency, but it contains mutually exclusive fields: `dependencies.a.source.branch`, `dependencies.a.source.tag`"
            ]
        )
    );
}

#[test]
fn branch_and_commit_are_mutually_exclusive() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.10'

dependencies:
  a:
    source:
      git-url: https://google.com
      branch: branch
      commit: commit
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "the dependency `dependencies.a.source` is a git dependency, but it contains mutually exclusive fields: `dependencies.a.source.branch`, `dependencies.a.source.commit`"
            ]
        )
    );
}

#[test]
fn tag_and_commit_are_mutually_exclusive() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.10'

dependencies:
  a:
    source:
      git-url: https://google.com
      tag: tag
      commit: commit
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "the dependency `dependencies.a.source` is a git dependency, but it contains mutually exclusive fields: `dependencies.a.source.tag`, `dependencies.a.source.commit`"
            ]
        )
    );
}

#[test]
fn branch_tag_and_commit_are_mutually_exclusive() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.10'

dependencies:
  a:
    source:
      git-url: https://google.com
      branch: branch
      tag: tag
      commit: commit
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "the dependency `dependencies.a.source` is a git dependency, but it contains mutually exclusive fields: `dependencies.a.source.branch`, `dependencies.a.source.tag`, `dependencies.a.source.commit`"
            ]
        )
    );
}

#[test]
fn basic_frontmatter() {
    let frontmatter = frontmatter(
        r#"
dependencies:
  a:
    version: '1'
"#,
    );
    assert!(frontmatter.dependencies().has_by_name(StrId::new("a")));
    assert_eq!(frontmatter.dependencies().all_dependencies().len(), 1);
    assert_eq!(frontmatter.profiles().get_profiles().len(), 0);
}

#[test]
fn fails_frontmatter_with_import_and_other_fields() {
    let (err, frontmatter_path) = frontmatter_err(
        r#"
import: xd
dependencies:
  a:
    version: '1'
"#,
    );
    assert_eq!(
        err,
        make_errors_message_frontmatter(
            frontmatter_path.parent().unwrap(),
            [
                &format!(
                    "script at `{}` imports a frontmatter but also specifies some of the frontmatter fields",
                    frontmatter_path.display()
                ),
                "either remove the `import` field or all the other fields",
            ]
        )
    );
}

#[test]
fn frontmatter_with_import() {
    let dir = TempDir::new().unwrap();
    let importing = dir.path().join("x");
    let imported = dir.path().join("y");
    touch(&importing).unwrap();
    write_file(
        &importing,
        r#" 
            
<frontmatter>
import: y
</frontmatter>
        "#,
    )
    .unwrap();
    touch(&imported).unwrap();
    write_file(
        &imported,
        r#"
dependencies:
  a:
    version: '1'
        "#,
    )
    .unwrap();
    let ctx = duck_context_for_tests();
    let frontmatter = parse_frontmatter(&importing, &ctx).unwrap().0;
    assert!(frontmatter.dependencies().has_by_name(StrId::new("a")));
    assert_eq!(frontmatter.dependencies().all_dependencies().len(), 1);
    assert_eq!(frontmatter.profiles().get_profiles().len(), 0);
}

#[test]
fn fails_frontmatter_import_not_existing() {
    let (err, frontmatter_path) = frontmatter_err(
        r#"
import: y
"#,
    );
    let dir = frontmatter_path.parent().unwrap();
    let no_file_err = io::Error::from_raw_os_error(libc::ENOENT);
    assert_eq!(
        err,
        make_errors_message_frontmatter(
            dir,
            [
                &format!(
                    "failed to read the file imported by `{}` at `{}`",
                    frontmatter_path.display(),
                    dir.join("y").display(),
                ),
                &format!("failed to read `{}`", dir.join("y").display()),
                &no_file_err.to_string(),
            ]
        )
    );
}

#[test]
fn frontmatter_after_code_not_read() {
    let dir = TempDir::new().unwrap();
    let script = dir.path().join("x");
    touch(&script).unwrap();
    let contents = r#" 
let a = 5
<frontmatter>
import: y
</frontmatter>
        "#;
    write_file(&script, contents).unwrap();
    let ctx = duck_context_for_tests();
    // Check that we don't find a frontmatter...
    assert!(!Script::has_frontmatter(&script).unwrap());
    assert!(capture_frontmatter(contents).unwrap().is_none());
    // ...but parsing returns a default.
    let frontmatter = parse_frontmatter(&script, &ctx).unwrap().0;
    assert!(frontmatter.dependencies().all_dependencies().is_empty());
}

#[test]
fn fail_not_closed_frontmatter() {
    let dir = TempDir::new().unwrap();
    let script = dir.path().join("x");
    touch(&script).unwrap();
    write_file(
        &script,
        r#"
<frontmatter>
import: y
</front-matter>
        "#,
    )
    .unwrap();
    let ctx = duck_context_for_tests();
    let err = parse_frontmatter(&script, &ctx).unwrap_err();
    assert_eq!(
        err.display().to_string(),
        make_errors_message_frontmatter(dir.path(), ["frontmatter begins but does not end"])
    );
}

#[test]
fn fail_frontmatter_with_illegal_fields() {
    let (err, frontmatter_path) = frontmatter_err(
        r#"
metadata:
  description: "Bad frontmatter"
features: {}
dependencies:
  a:
    version: '1'
"#,
    );
    assert_eq!(
        err,
        make_errors_message_frontmatter(
            frontmatter_path.parent().unwrap(),
            [
                &format!(
                    "illegal fields `metadata`, `features` in the frontmatter at `{}`",
                    frontmatter_path.display()
                ),
                "remove all the fields besides `dependencies` and `profiles`",
            ]
        )
    );
}

#[test]
fn custom_venv_with_relative_path() {
    let (manifest, dir) = ok_with_dir(
        r#"
metadata:
  name: xd
  version: '0.10'

venv:
  storage-path: storage
  expose-freezefile: false
  ephemeral: true
"#,
    );
    assert!(manifest.venv().ephemeral());
    assert!(!manifest.venv().expose_freezefile());
    assert_eq!(
        manifest.venv().storage_path(),
        normalize(dir.join("storage"))
    );
}

#[test]
fn custom_venv_with_absolute_path() {
    let manifest = ok(r#"
metadata:
  name: xd
  version: '0.10'

venv:
  storage-path: /storage
"#);
    #[cfg(windows)]
    let desired_path = PathBuf::from("C:\\storage");
    #[cfg(not(windows))]
    let desired_path = PathBuf::from("/storage");
    assert_eq!(manifest.venv().storage_path(), desired_path,);
}

#[test]
fn custom_venv_with_home_path() {
    let manifest = ok(r#"
metadata:
  name: xd
  version: '0.10'

venv:
  storage-path: ~/storage
"#);
    let home_dir = home_dir().unwrap();
    assert_eq!(manifest.venv().storage_path(), home_dir.join("storage"));
}

#[test]
fn empty_frontmatter_works() {
    frontmatter("");
}

#[test]
fn empty_package_name() {
    let (err, dir) = err(r#"
metadata:
  name: ''
  version: '1'
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `metadata.name`",
                "package has an invalid name",
                "package name is empty",
            ]
        )
    );
}

#[test]
fn package_name_starts_with_a_dash() {
    let (err, dir) = err(r#"
metadata:
  name: '-a'
  version: '1'
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `metadata.name`",
                "package has an invalid name",
                "package name `-a` starts with an illegal character `-`",
            ]
        )
    );
}

#[test]
fn package_name_starts_with_an_illegal_char() {
    let (err, dir) = err(r#"
metadata:
  name: '!a'
  version: '1'
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `metadata.name`",
                "package has an invalid name",
                "package name `!a` starts with an illegal character `!`",
            ]
        )
    );
}

#[test]
fn package_name_contains_an_illegal_char() {
    let (err, dir) = err(r#"
metadata:
  name: 'an~'
  version: '1'
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `metadata.name`",
                "package has an invalid name",
                "package name `an~` contains an illegal character `~`",
            ]
        )
    );
}

#[test]
fn empty_dependency_name() {
    let (err, dir) = err(r#"
metadata:
  name: foo
  version: '1'

dependencies:
  '':
    version: '1'
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `dependencies.`",
                "dependency `` has an invalid name",
                "dependency name is empty",
            ]
        )
    );
}

#[test]
fn dependency_name_starts_with_a_dash() {
    let (err, dir) = err(r#"
metadata:
  name: foo
  version: '1'

dependencies:
  '-a':
    version: '1'
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `dependencies.-a`",
                "dependency `-a` has an invalid name",
                "dependency name `-a` starts with an illegal character `-`",
            ]
        )
    );
}

#[test]
fn dependency_name_starts_with_an_illegal_char() {
    let (err, dir) = err(r#"
metadata:
  name: foo
  version: '1'

dependencies:
  '!a':
    version: '1'
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `dependencies.!a`",
                "dependency `!a` has an invalid name",
                "dependency name `!a` starts with an illegal character `!`",
            ]
        )
    );
}

#[test]
fn dependency_name_contains_an_illegal_char() {
    let (err, dir) = err(r#"
metadata:
  name: foo
  version: '1'

dependencies:
  'an~':
    version: '1'
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `dependencies.an~`",
                "dependency `an~` has an invalid name",
                "dependency name `an~` contains an illegal character `~`",
            ]
        )
    );
}

#[test]
fn dependency_name_contains_an_illegal_char_and_so_does_alias() {
    let (err, dir) = err(r#"
metadata:
  name: foo
  version: '1'

dependencies:
  'an~':
    version: '1'
    source:
      name: '!foo'
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `dependencies.an~`",
                "dependency `an~` points to a package `!foo` with an invalid name",
                "dependency name `!foo` starts with an illegal character `!`",
            ]
        )
    );
}

#[test]
fn dependency_name_contains_an_illegal_alias_name() {
    let (err, dir) = err(r#"
metadata:
  name: foo
  version: '1'

dependencies:
  an:
    version: '1'
    source:
      name: '!foo'
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `dependencies.an`",
                "dependency `an` points to a package `!foo` with an invalid name",
                "dependency name `!foo` starts with an illegal character `!`",
            ]
        )
    );
}

#[test]
fn dependency_name_contains_an_illegal_char_and_but_not_alias() {
    let (err, dir) = err(r#"
metadata:
  name: foo
  version: '1'

dependencies:
  'an~':
    version: '1'
    source:
      name: foo
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `dependencies.an~`",
                "dependency `an~` has an invalid alias",
                "dependency name `an~` contains an illegal character `~`",
            ]
        )
    );
}

#[test]
fn two_deps_can_share_name_if_aliased() {
    let manifest = ok(r#"
metadata:
  name: foo
  version: '1'
dependencies:
  a:
    version: '1'
  b:
    source:
      name: a
      path: ../a
"#);
    let deps = manifest.dependencies();
    assert_eq!(deps.all_dependencies().len(), 2);
    let a = deps.get_by_effective_name("a".into()).unwrap();
    let ab = deps.get_by_effective_name("b".into()).unwrap();
    assert_eq!(a.name(), "a");
    assert_eq!(ab.name(), "a");
}

#[test]
fn valid_lint_levels() {
    let manifest = ok(r#"
metadata:
  name: foo
  version: '1'
lints:
  duck:
    a: error
    b: warning
    c: allow
"#);
    let a_lint = Lint {
        name: "a",
        description: "",
        level: LintLevel::Allow,
    };

    let b_lint = Lint {
        name: "b",
        description: "",
        level: LintLevel::Warning,
    };

    let c_lint = Lint {
        name: "c",
        description: "",
        level: LintLevel::Error,
    };

    let ommited_lint = Lint {
        name: "x",
        description: "",
        level: LintLevel::Error,
    };
    let lints = manifest.lints();
    let duck_lints = &lints.duck_lints;
    assert_eq!(duck_lints.len(), 3);
    assert_eq!(
        duck_lints,
        &HashMap::from([
            ("a".to_string(), LintLevel::Error),
            ("b".to_string(), LintLevel::Warning),
            ("c".to_string(), LintLevel::Allow)
        ]),
    );
    assert_eq!(lints.level_for_duck_lint(&a_lint), LintLevel::Error);
    assert_eq!(lints.level_for_duck_lint(&b_lint), LintLevel::Warning);
    assert_eq!(lints.level_for_duck_lint(&c_lint), LintLevel::Allow);
    assert_eq!(lints.level_for_duck_lint(&ommited_lint), LintLevel::Error);
}

#[test]
fn invalid_lint_levels() {
    let (err, dir) = err(r#"
metadata:
  name: foo
  version: '1'

lints:
  duck:
    a: invalid
"#);
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `lints.duck.a`",
                "invalid lint level: expected one of `allow`, `warning`, `error`, but found `invalid`"
            ]
        )
    );
}

#[test]
fn external_libs_and_paths() {
    let manifest = ok(r#"
metadata:
  name: foo
  version: '1'
  external-libs: [sqlite3, python3.12, sqlite3]
  external-lib-paths: [libs, /opt/foo/lib]
"#);
    let build_options = manifest.build_options();
    assert_eq!(
        build_options.external_libs,
        [
            StrId::from("sqlite3"),
            StrId::from("python3.12"),
            StrId::from("sqlite3")
        ]
    );
    assert_eq!(
        build_options.external_lib_paths,
        [PathBuf::from("libs"), PathBuf::from("/opt/foo/lib")]
    );
}

#[test]
fn external_libs_default_to_empty() {
    let manifest = ok(r#"
metadata:
  name: foo
  version: '1'
"#);
    let build_options = manifest.build_options();
    assert!(build_options.external_libs.is_empty());
    assert!(build_options.external_lib_paths.is_empty());
}

/// Parse a manifest whose `external-libs` is `['<name>']`, and check that it fails with `note`.
fn check_invalid_external_lib_name(name: &str, note: &str) {
    let (err, dir) = err(&format!(
        r#"
metadata:
  name: foo
  version: '1'
  external-libs: ['{name}']
"#
    ));
    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `metadata`",
                "failed to parse the field `metadata.external-libs`",
                &format!("invalid external library name `{name}`"),
                note,
                "use the bare library name (e.g. `sqlite3` for `libsqlite3.a`) and put its directory in `metadata.external-lib-paths`",
            ]
        )
    );
}

const LIB_PREFIX_NOTE: &str =
    "the `lib` prefix is added when the library is searched for, so it must not be in the name";
const EXTENSION_NOTE: &str =
    "the file extension is added when the library is searched for, so it must not be in the name";

#[test]
fn external_lib_name_empty() {
    check_invalid_external_lib_name("", "the name is empty");
}

#[test]
fn external_lib_name_is_a_path() {
    check_invalid_external_lib_name("libs/foo", "the name looks like a path");
}

#[test]
fn external_lib_name_with_lib_prefix() {
    check_invalid_external_lib_name("libsqlite3", LIB_PREFIX_NOTE);
}

#[test]
fn external_lib_name_with_static_extension() {
    check_invalid_external_lib_name("sqlite3.a", EXTENSION_NOTE);
}

#[test]
fn external_lib_name_with_shared_extension() {
    check_invalid_external_lib_name("sqlite3.so", EXTENSION_NOTE);
}

#[test]
fn external_lib_name_with_versioned_shared_extension() {
    check_invalid_external_lib_name("sqlite3.so.0", EXTENSION_NOTE);
}

#[test]
fn external_lib_name_with_dylib_extension() {
    check_invalid_external_lib_name("sqlite3.dylib", EXTENSION_NOTE);
}

#[test]
fn external_lib_name_with_dll_extension() {
    check_invalid_external_lib_name("sqlite3.dll", EXTENSION_NOTE);
}

#[test]
fn invalid_explicit_url() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    source:
      registry-url: http://[invalid]
"#);

    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `dependencies.a.source.registry-url`",
                "`http://[invalid]` is not a valid URL",
                "invalid IPv6 address",
            ]
        )
    );
}

#[test]
fn invalid_implicit_url() {
    let (err, dir) = err(r#"
metadata:
  name: xd
  version: '0.1'

dependencies:
  a:
    source: http://[invalid]
"#);

    assert_eq!(
        err,
        make_errors_message(
            &dir,
            [
                "failed to parse the field `dependencies.a.source`",
                "`http://[invalid]` is not a valid URL",
                "invalid IPv6 address",
            ]
        )
    );
}
