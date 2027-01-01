// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Joining a slice of [`StrId`]s into one [`String`].

use crate::StrId;

/// A minimal substitute to [`std::slice::Join`].
/// If [`std::slice::Join`] becomes stable, this can be changed to `impl Join`.
pub trait QpJoin {
    fn join(&self, sep: &str) -> String;
}

impl QpJoin for [StrId] {
    fn join(&self, sep: &str) -> String {
        if self.is_empty() {
            return String::new();
        }
        let mut len = self.iter().map(|x| x.len()).sum();
        len += (self.len() - 1) * sep.len();
        let mut result = String::with_capacity(len);
        for (i, x) in self.iter().enumerate() {
            if i > 0 {
                result.push_str(sep);
            }
            result.push_str(x.as_str());
        }
        result
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn join() {
        let to_join = [StrId::from("a"), StrId::from("bb"), StrId::from("ζξ")];
        assert_eq!(to_join.join(".😀"), "a.😀bb.😀ζξ");
    }

    #[test]
    fn join_empty() {
        let to_join: [StrId; 0] = [];
        assert_eq!(to_join.join(", "), "");
    }
}
