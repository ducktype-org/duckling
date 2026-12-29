// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

//! General HTTP client, backed by [`curl`], and the helpers shared with the
//! [`AsyncHttpClient`](super::http_async::AsyncHttpClient).

use curl::easy::{self, Easy2, Handler};
use http::header;
use thiserror::Error;
use tracing::{debug, trace, warn};

use self::handlers::Collector;
use crate::{DuckContext, QuackResult, QuackResultContext, try_curl};

pub mod defaults;
pub mod handlers;
pub mod traits_extensions;

pub type Request = http::Request<Vec<u8>>;
pub type Response = http::Response<Vec<u8>>;

const HTTP_DELIMITER: &str = "\r\n";

#[derive(Debug, Error)]
#[error("HTTP status {description} ({code}) for url `{path}`")]
pub struct HttpStatusCodeError {
    description: &'static str,
    code: u16,
    path: http::Uri,
}

#[derive(Debug, Error, Clone, PartialEq)]
pub enum HttpError {
    #[error("the curl easy interface failed")]
    Easy(#[from] curl::Error),

    #[error("the curl multi interface failed")]
    Multi(#[from] curl::MultiError),
}

#[derive(Debug, Clone)]
/// Our implementation of a curl-backed HTTP client.
pub struct HttpClient<'duck> {
    ctx: &'duck DuckContext,
}

impl<'duck> HttpClient<'duck> {
    /// Construct a new [`HttpClient`].
    pub fn new(ctx: &'duck DuckContext) -> Self {
        Self { ctx }
    }

    /// Get the underlying [`DuckContext`].
    pub fn ctx(&self) -> &DuckContext {
        self.ctx
    }

    /// Create a common [`Easy2`] handler.
    fn create_easy<H: Handler>(
        &self,
        handler: H,
        request: &Request,
    ) -> Result<Easy2<H>, curl::Error> {
        let mut easy = Easy2::new(handler);
        configure_easy2(&mut easy, self.ctx, request)?;
        Ok(easy)
    }

    /// Perform a generic HTTP request.
    pub fn request(&self, request: Request) -> QuackResult<Response> {
        let mut easy = self.create_easy(Collector::default(), &request)?;
        let (parts, body) = request.into_parts();
        if parts.method == http::Method::POST {
            easy.get_mut().set_request_body(body);
        }
        easy.perform()
            .context("failed to perform an HTTP request")?;
        let response = response_from_handler(easy);
        check_http_status_code(&response, &parts.uri)?;
        Ok(response)
    }
}

/// Configure an [`Easy2`] handler.
pub fn configure_easy2<H>(
    handler: &mut Easy2<H>,
    ctx: &DuckContext,
    request: &Request,
) -> Result<(), curl::Error> {
    let _ = ctx;
    let get_header_with_fallback = |key, fallback| {
        request
            .headers()
            .get(key)
            .and_then(|value| value.to_str().ok())
            .unwrap_or(fallback)
    };
    try_curl!(
        handler.useragent(get_header_with_fallback(
            header::USER_AGENT,
            defaults::DUCK_USER_AGENT,
        )),
        "failed to set user-agent"
    );
    // Accept all encodings.
    try_curl!(
        handler.accept_encoding(get_header_with_fallback(header::ACCEPT_ENCODING, "")),
        "failed to set accepted encodings"
    );
    if let Some(value) = request.headers().get(header::MAX_FORWARDS)
        && let Ok(value) = value.to_str()
        && let Ok(num) = value.parse()
    {
        try_curl!(
            handler.max_redirections(num),
            %num,
            "failed to set max-redirections",
        );
    } else {
        try_curl!(
            handler.max_redirections(defaults::MAX_REDIRECTS),
            "failed to set default max-redirections"
        );
    }
    try_curl!(
        handler.connect_timeout(defaults::CONNECT_TIMEOUT),
        "failed to set connection timeout"
    );
    try_curl!(
        handler.timeout(defaults::REQUEST_TIMEOUT),
        "failed to set timeout"
    );
    try_curl!(
        handler.follow_location(true),
        "failed to enable following redirects"
    );
    let headers = http_headers_to_curl_list(request.headers())?;
    try_curl!(handler.http_headers(headers), "failed to set HTTP headers");
    try_curl!(
        handler.url(&request.uri().to_string()),
        url = %request.uri(),
        "failed to set url",
    );
    set_http_method_on_curl(handler, request.method())?;
    set_http_version_on_curl(handler, request.version())?;
    try_curl!(handler.pipewait(true), "failed to set pipewait");
    Ok(())
}

/// Convert an [`http::header::HeaderMap`] into a [`curl::easy::List`] headers.
///
/// It's important to note that cURL has [three different syntaxes][curl-docs] for representing headers:
/// * normal `Header: Value` (with _non empty_ value) is the same as `headers.set(header, value);`.
/// * special empty `Header;` (note the semicolon) is the same as `headers.set(header, "");` (sets an
///   empty string as a value)
/// * special “disable internal header” `Header:` (note the colon) is the same as
///   `headers.remove(header)`.
///
/// As we can't express the third one (and we don't need) it's currently ignored and impossible to
/// use.
///
/// [curl-docs]: https://docs.rs/curl/latest/curl/easy/struct.Easy2.html#method.http_headers
fn http_headers_to_curl_list(headers: &header::HeaderMap) -> Result<easy::List, curl::Error> {
    let mut list = easy::List::new();
    for (header, value) in headers.iter() {
        let value = match value.to_str() {
            Ok(value) => value,
            Err(err) => {
                warn!(
                    error = %err,
                    ?value,
                    "skipping the `{header}` header, its value is not valid UTF-8"
                );
                continue;
            }
        };
        let value = value.trim();
        if !value.is_empty() {
            try_curl!(
                list.append(&format!("{header}: {value}")),
                %header,
                %value,
                "failed to append a header",
            );
        } else {
            try_curl!(
                list.append(&format!("{header};")),
                %header,
                "failed to marked a header as having no value"
            );
        }
    }

    Ok(list)
}

/// Set an HTTP method on the given handler.
///
/// Most methods map to [`custom_request`](Easy2::custom_request).
fn set_http_method_on_curl<H>(
    handler: &mut Easy2<H>,
    method: &http::Method,
) -> Result<(), curl::Error> {
    match *method {
        http::Method::GET => try_curl!(handler.get(true), "failed to set GET request"),
        http::Method::POST => try_curl!(handler.post(true), "failed to set POST request"),
        http::Method::PUT => try_curl!(handler.put(true), "failed to set PUT request"),
        _ => try_curl!(
            handler.custom_request(method.as_str()),
            %method,
            "failed to set custom request method",
        ),
    };
    Ok(())
}

/// Set an HTTP version on the given handler.
fn set_http_version_on_curl<H>(
    handler: &mut Easy2<H>,
    version: http::Version,
) -> Result<(), curl::Error> {
    let curl_v = curl::Version::get();
    match version {
        http::Version::HTTP_09 => {
            try_curl!(handler.http_09_allowed(true), "failed to enable HTTP/0.9")
        }
        http::Version::HTTP_10 => try_curl!(
            handler.http_version(curl::easy::HttpVersion::V10),
            "failed to enable HTTP/1"
        ),
        http::Version::HTTP_11 => try_curl!(
            handler.http_version(curl::easy::HttpVersion::V11),
            "failed to enable HTTP/1.1"
        ),
        // NOTE: cURL in CI is built without HTTP/2 nor HTTP/3.
        http::Version::HTTP_2 => {
            if curl_v.feature_http2() {
                try_curl!(
                    handler.http_version(curl::easy::HttpVersion::V2),
                    "failed to enable HTTP/2"
                )
            } else {
                warn!("built without HTTP/2 support, but tried to use it; ignoring")
            }
        }
        http::Version::HTTP_3 => {
            if curl_v.feature_http3() {
                try_curl!(
                    handler.http_version(curl::easy::HttpVersion::V3),
                    "failed to enable HTTP/3"
                )
            } else {
                warn!("built without HTTP/3 support, but tried to use it; ignoring")
            }
        }
        _ => warn!(?version, "unknown HTTP version"),
    };
    Ok(())
}

/// Helper for checking HTTP status codes.
pub fn check_http_status_code(
    response: &Response,
    path: &http::Uri,
) -> Result<(), HttpStatusCodeError> {
    let code = response.status().as_u16();
    debug!("got an HTTP response with status code {code}");
    let description = match code {
        100..200 => "informational",
        200..300 => return Ok(()),
        300..400 => "redirect",
        400..500 => "client error",
        500..600 => "server error",
        _ => "unknown error",
    };
    Err(HttpStatusCodeError {
        description,
        code,
        path: path.clone(),
    })
}

/// Try to parse an HTTP header-value pair.
/// It's mostly used as a callback.
///
/// Format is `HEADER: VALUE` or `HEADER: VALUE\r\n`.
pub fn try_parse_header_value(data: &[u8]) -> Option<(&str, &str)> {
    let data = data
        .strip_suffix(HTTP_DELIMITER.as_bytes())
        .unwrap_or_else(|| {
            trace!(?data, "the header does not end in `\\r\\n`");
            data
        });
    if data.is_empty() {
        return None;
    }
    let data = str::from_utf8(data).ok()?;
    let (header, value) = data.split_once(':')?;
    let value = value.trim();
    Some((header, value))
}

/// Extract a [`Response`] from an [`Easy2<Collector>`] handle.
pub fn response_from_handler(handler: Easy2<Collector>) -> Response {
    let mut response = handler.get_ref().response().clone();
    if let Ok(status) = handler.response_code()
        && status != 0
        && let Ok(status) = http::StatusCode::from_u16(status as u16)
    {
        *response.status_mut() = status;
    }
    response
}

#[macro_export]
/// Macro which logs an error in case of an `Err`.
/// Should be preferred over `?` when used on [`curl`] methods.
macro_rules! try_curl {
    ($expr:expr, $($ctx:tt)+) => {{
        match $expr {
            Ok(value) => value,
            Err(err) => {
                ::tracing::debug!(error = %err, $($ctx)+);
                return Err(err.into());
            }
        }
    }};
}
