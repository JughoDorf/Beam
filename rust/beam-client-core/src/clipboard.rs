use std::{
    io::{Error, ErrorKind},
    time::Duration,
};

use beam_protocol::Result;
use http_body_util::Full;
use hyper::{Method, Request, body::Bytes, header, http::uri::Authority};

use crate::net::{VerifiedHost, connect_paired, request_body};

pub const LIMIT: usize = 4 * 1024 * 1024;
pub const REQUEST_TIMEOUT: Duration = Duration::from_secs(2);

pub fn valid_text(text: &str) -> bool {
    !text.is_empty() && text.len() <= LIMIT && !text.contains('\0')
}

pub fn normalize(text: &str) -> String {
    text.replace("\r\n", "\n")
}

pub fn request(
    route: &Authority,
    path: &str,
    text: Option<&str>,
) -> beam_protocol::Result<Request<Full<Bytes>>> {
    let mut builder = Request::builder()
        .uri(path)
        .header(header::HOST, route.as_str())
        .header(header::CONNECTION, "close");
    let body = match text {
        None => {
            builder = builder.method(Method::GET);
            Bytes::new()
        }
        Some(text) => {
            builder = builder
                .method(Method::POST)
                .header(header::CONTENT_TYPE, "text/plain; charset=utf-8");
            Bytes::copy_from_slice(text.as_bytes())
        }
    };
    Ok(builder.body(Full::new(body))?)
}

pub fn clipboard_path(client_id: &str, channel: Option<&str>) -> String {
    let base = format!("/actions/clipboard?type=text&uniqueid={client_id}");
    match channel {
        Some(channel) => format!("{base}&beamchannel={channel}"),
        None => base,
    }
}

pub async fn exchange(
    host: &VerifiedHost,
    channel: Option<&str>,
    text: Option<&str>,
) -> Result<Option<String>> {
    if text.is_some_and(|text| !valid_text(text))
        || channel.is_some_and(|channel| {
            channel.is_empty()
                || !channel
                    .bytes()
                    .all(|byte| byte.is_ascii_alphanumeric() || b"-_".contains(&byte))
        })
    {
        return Err(
            Error::new(ErrorKind::InvalidInput, "Некорректный запрос буфера обмена").into(),
        );
    }
    tokio::time::timeout(REQUEST_TIMEOUT, async {
        let path = clipboard_path(&host.client_id, channel);
        let (stream, _) = connect_paired(&host.route, &host.connector).await?;
        let bytes = request_body(stream, request(&host.route, &path, text)?, LIMIT, true).await?;
        if text.is_some() {
            return Ok(None);
        }
        let text = normalize(std::str::from_utf8(&bytes)?);
        Ok(valid_text(&text).then_some(text))
    })
    .await?
}
