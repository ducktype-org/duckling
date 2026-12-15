// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! Schemas used by the user configuration file.

use std::ops::Deref;
use std::path::PathBuf;
use std::str::FromStr;
use std::time::Duration;

use serde::{Deserialize, de};

use crate::util::interning::InternedUrl;
use crate::{QuackError, QuackResultContext, qp_bail};

#[derive(Debug, Clone, Deserialize, Default)]
/// A struct for the `security:` config map.
#[serde(rename_all = "kebab-case")]
pub struct SecurityConfig {
    pub typos: Option<SecurityTyposConfig>,
}

#[derive(Debug, Clone, Deserialize, Default)]
/// A struct for the `security: typos:` config map.
#[serde(rename_all = "kebab-case")]
pub struct SecurityTyposConfig {
    /// Radius of Levenshtein distance in which we try to fix typos.
    pub max_distance: Option<u64>,
    /// Whether fixing typos if allowed. `None` has the same behaviour as `Some(false)`.
    pub enabled: Option<bool>,
}

#[derive(Debug, Clone, Deserialize, Default)]
#[serde(rename_all = "kebab-case")]
/// A struct for the `network:` config map.
pub struct NetworkConfig {
    /// If specified and set to `true`, QuackPack will use git CLI backend instead of libgit2.
    pub use_git_cli: Option<bool>,
    /// If specified, this overrides the default registry URL.
    pub default_registry_url: Option<InternedUrl>,
}

#[derive(Debug, Clone, Deserialize, Default)]
#[serde(rename_all = "kebab-case")]
/// A struct for the `storage:` config map.
pub struct StorageConfig {
    /// Maximal allowed lifetime of temporary venvs.
    pub temporary_lifetime: Option<HumanDuration>,
}

#[derive(Debug, Clone, Deserialize, Default)]
#[serde(rename_all = "kebab-case")]
/// A struct for the `build:` config map.
pub struct BuildConfig {
    /// Additional flags passed to the `duckc compile_packages`.
    /// Will be *appended*.
    pub duckcflags: Option<Vec<String>>,
    /// Explicit linker to use.
    pub linker: Option<PathBuf>,
    /// Additional flags passed to the linker.
    /// Will be *appended*.
    pub linkerflags: Option<Vec<String>>,
}

#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
/// Duration deserialized from format `<count> <unit>`.
/// Allowed units are: "second", "minute", "hour", "day", "week", and their plural forms.
pub struct HumanDuration {
    // `pub(crate)` to allow manual creation
    pub(crate) duration: Duration,
    pub(crate) original_input: String,
}

impl HumanDuration {
    /// Get the human friendly description of this duration.
    pub fn human_description(&self) -> &str {
        &self.original_input
    }
}

impl Default for HumanDuration {
    fn default() -> Self {
        Self {
            duration: Default::default(),
            original_input: "0 seconds".to_string(),
        }
    }
}

impl Deref for HumanDuration {
    type Target = Duration;

    fn deref(&self) -> &Self::Target {
        &self.duration
    }
}

impl FromStr for HumanDuration {
    type Err = QuackError;

    fn from_str(s: &str) -> Result<Self, Self::Err> {
        let Some((count, unit)) = s.split_once(' ') else {
            qp_bail!("expected a duration in format `<count> <unit>`")
        };
        let count = count.parse::<u64>().context("<count> wasn't a u64")?;
        // @TODO: #3318 Use `from_<unit>(count)`, after bumping rust's version in CI to 1.91.0.
        let seconds_in_unit = match unit {
            "second" | "seconds" => 1,
            "minute" | "minutes" => 60,
            "hour" | "hours" => 60 * 60,
            "day" | "days" => 24 * 60 * 60,
            "week" | "weeks" => 7 * 24 * 60 * 60,
            _ => {
                let mut err = QuackError::message(format!("unknown time format `{unit}`"));
                err.add_note(
                    "known formats are: second, minute, hour, day, week, and their plural forms",
                );
                return Err(err);
            }
        };
        let duration = Duration::from_secs(count * seconds_in_unit);
        Ok(Self {
            duration,
            original_input: s.to_string(),
        })
    }
}

impl<'de> Deserialize<'de> for HumanDuration {
    fn deserialize<D>(deserializer: D) -> Result<Self, D::Error>
    where
        D: serde::Deserializer<'de>,
    {
        serde_untagged::UntaggedEnumVisitor::new()
            .expecting("a duration in format `<count> <unit>`")
            .string(|s| {
                s.parse()
                    .map_err(|err: QuackError| de::Error::custom(err.display()))
            })
            .deserialize(deserializer)
    }
}

#[cfg(test)]
mod tests {
    use std::time::Duration;

    use super::HumanDuration;
    use crate::QuackResult;

    fn parse(s: &str) -> QuackResult<HumanDuration> {
        s.parse()
    }

    fn err(s: &str) -> String {
        parse(s).unwrap_err().display().to_string()
    }

    fn duration(s: &str) -> Duration {
        parse(s).unwrap().duration
    }

    #[test]
    fn human_duration_fails() {
        assert_eq!(err(""), "expected a duration in format `<count> <unit>`");
        assert_eq!(
            err("-1 u"),
            "<count> wasn't a u64
invalid digit found in string"
        );

        assert_eq!(
            err("1 u"),
            "unknown time format `u`
known formats are: second, minute, hour, day, week, and their plural forms"
        );
    }

    #[test]
    fn human_duration() {
        // Seconds
        assert_eq!(duration("0 seconds"), Duration::default());
        assert_eq!(duration("1 second"), Duration::from_secs(1));
        assert_eq!(duration("2 seconds"), Duration::from_secs(2));

        // Minutes
        assert_eq!(duration("1 minute"), Duration::from_secs(60));
        assert_eq!(duration("2 minutes"), Duration::from_secs(120));

        // Hours
        assert_eq!(duration("1 hour"), Duration::from_secs(3600));
        assert_eq!(duration("2 hours"), Duration::from_secs(7200));

        // Days
        assert_eq!(duration("1 day"), Duration::from_secs(86_400));
        assert_eq!(duration("2 days"), Duration::from_secs(172_800));

        // Weeks
        assert_eq!(duration("1 week"), Duration::from_secs(604_800));
        assert_eq!(duration("2 weeks"), Duration::from_secs(1_209_600));
    }
}
