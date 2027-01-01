// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Utilities for validating a package name.

use thiserror::Error;

use crate::util::duckling_consts::{DUCKLING_KEYWORDS, DUCKLING_STD_PACKAGES};

#[derive(Debug, Error, Clone, Eq, PartialEq)]
pub enum NameError {
    #[error("{what} name is empty")]
    Empty { what: &'static str },
    #[error("{what} name `{name}` starts with an illegal character `{char}`")]
    StartsWithIllegalCharacter {
        what: &'static str,
        name: String,
        char: char,
    },
    #[error("{what} name `{name}` contains an illegal character `{char}`")]
    ContainsIllegalCharacter {
        what: &'static str,
        name: String,
        char: char,
    },
}

/// Wrapper on [`validate_name`] for packages.
pub fn validate_package_name(name: &str) -> Result<(), NameError> {
    validate_name(name, "package")
}

/// Wrapper on [`validate_name`] for scripts.
pub fn validate_script_name(name: &str) -> Result<(), NameError> {
    validate_name(name, "script")
}

/// Wrapper on [`validate_name`] for dependencies.
pub fn validate_dependency_name(name: &str) -> Result<(), NameError> {
    validate_name(name, "dependency")
}

/// Wrapper on [`validate_name`] for profiles.
pub fn validate_profile_name(name: &str) -> Result<(), NameError> {
    validate_name(name, "profile")
}

/// Wrapper on [`validate_name`] for features.
pub fn validate_feature_name(name: &str) -> Result<(), NameError> {
    validate_name(name, "feature")
}

/// Validate a name.
fn validate_name(name: &str, what: &'static str) -> Result<(), NameError> {
    let Some(first) = name.chars().next() else {
        return Err(NameError::Empty { what });
    };
    if !is_valid_first_package_character(first) {
        return Err(NameError::StartsWithIllegalCharacter {
            what,
            name: name.to_string(),
            char: first,
        });
    }
    for char in name.chars() {
        if !is_valid_package_character(char) {
            return Err(NameError::ContainsIllegalCharacter {
                what,
                name: name.to_string(),
                char,
            });
        }
    }
    Ok(())
}

/// Normalise previously validated package name into a duckling identifier.
pub fn normalise_package_name(name: &str) -> String {
    // To become a valid duckling identifier, we need to convert all illegal identifier characters
    // present in a package name into valid ones. Because the only one is a dash (`-`), we replace
    // it with an underscore (`_`).
    name.replace('-', "_")
}

/// Turn any string (such as `name-version-hash`) into a valid duckc package id:
/// `[A-Za-z_][A-Za-z0-9_]*`. Every character other than an ASCII letter, a digit or `_` becomes
/// `_`, and `_` is prepended when the result would not start with a letter or `_`.
///
/// Unlike [`normalise_package_name`], which turns an already validated package name into a
/// Duckling identifier (only `-` needs replacing there), this accepts any string, e.g. one with a
/// version containing `.` and `+`. duckc checks package ids the same way (`isValidPackageID`),
/// because it mangles them into symbol names.
pub fn sanitize_duckc_package_id(raw: &str) -> String {
    let id: String = raw
        .chars()
        .map(|c| {
            if is_valid_duckc_package_id_char(c) {
                c
            } else {
                '_'
            }
        })
        .collect();
    // Every character is valid now, so only an empty id or a leading digit breaks the first one.
    if id.is_empty() || id.starts_with(|c: char| c.is_ascii_digit()) {
        format!("_{id}")
    } else {
        id
    }
}

/// Check if a name is a Duckling std package name.
pub fn is_duckling_std_name(name: &str) -> bool {
    DUCKLING_STD_PACKAGES.contains(&name)
}

/// Check if a name is a Duckling keyword.
pub fn is_duckling_keyword(name: &str) -> bool {
    DUCKLING_KEYWORDS.contains(&name)
}

/// Check if a given char is a valid package name character.
/// Allowed values are:
/// - lowercase ASCII letters,
/// - uppercase ASCII letters,
/// - ASCII digits,
/// - `-` ASCII char,
/// - `_` ASCII char.
fn is_valid_package_character(char: char) -> bool {
    is_valid_duckc_package_id_char(char) || char == '-'
}

/// Check if a given char is a valid duckc package id character.
/// Allowed values are:
/// - lowercase ASCII letters,
/// - uppercase ASCII letters,
/// - ASCII digits,
/// - `_` ASCII char.
fn is_valid_duckc_package_id_char(char: char) -> bool {
    char.is_ascii_alphanumeric() || char == '_'
}

/// Check if a given char is a valid __first__ package name character.
/// Allowed values are:
/// - lowercase ASCII letters,
/// - uppercase ASCII letters,
/// - `_` ASCII char.
fn is_valid_first_package_character(char: char) -> bool {
    is_valid_package_character(char) && !char.is_ascii_digit() && char != '-'
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn duckc_package_ids_are_valid_identifiers() {
        let hash = "7a2344d81bcc8af19079401bbdf3db452a371ace17798f014d2dbc2db6046b60";
        assert_eq!(
            sanitize_duckc_package_id(&format!("my-cool-dep-1.0.0-{hash}")),
            format!("my_cool_dep_1_0_0_{hash}")
        );
        assert_eq!(
            sanitize_duckc_package_id("foo-1.0.0-rc.1+build"),
            "foo_1_0_0_rc_1_build"
        );
        assert_eq!(sanitize_duckc_package_id("_foo"), "_foo");
        assert_eq!(sanitize_duckc_package_id("1foo"), "_1foo");
        assert_eq!(sanitize_duckc_package_id("ą"), "_");
        assert_eq!(sanitize_duckc_package_id(""), "_");
    }

    #[test]
    fn valid_package_names() {
        let valid_package_names = [
            "a",
            "a-",
            "_a",
            "Windows",
            "_a",
            "a-b",
            "foo-bar",
            "foo_Bar",
            "f4bar",
            "xd",
            "dXX",
            "_",
            "b3-aWagagkahgjka-_",
        ];
        for name in valid_package_names {
            validate_package_name(name).unwrap();
        }
    }

    #[test]
    fn invalid_package_names() {
        let test_errors = [
            ("", NameError::Empty { what: "package" }),
            (
                "-",
                NameError::StartsWithIllegalCharacter {
                    what: "package",
                    name: "-".to_string(),
                    char: '-',
                },
            ),
            (
                "3",
                NameError::StartsWithIllegalCharacter {
                    what: "package",
                    name: "3".to_string(),
                    char: '3',
                },
            ),
            (
                "abą",
                NameError::ContainsIllegalCharacter {
                    what: "package",
                    name: "abą".to_string(),
                    char: 'ą',
                },
            ),
            (
                "ab(",
                NameError::ContainsIllegalCharacter {
                    what: "package",
                    name: "ab(".to_string(),
                    char: '(',
                },
            ),
            (
                "a!",
                NameError::ContainsIllegalCharacter {
                    what: "package",
                    name: "a!".to_string(),
                    char: '!',
                },
            ),
        ];
        for (name, err) in test_errors {
            assert_eq!(err, validate_package_name(name).unwrap_err());
        }
    }
}
