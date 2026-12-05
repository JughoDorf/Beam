use std::{
    io::{Error, ErrorKind},
    net::{Ipv6Addr, SocketAddr},
    path::Path,
    sync::Arc,
    time::{Duration, Instant},
};

use beam_protocol::{
    DEFAULT_HTTP_PORT, DEFAULT_HTTPS_PORT, MAX_SERVER_INFO_BYTES, Result, SERVER_INFO_PATH,
    ServerInfo,
    applist::{self, APP_LIST_PATH, MAX_APP_LIST_BYTES},
    tls, valid_client_id,
};
use http_body_util::{BodyExt, Empty, Limited};
use hyper::{Request, StatusCode, body::Bytes, client::conn::http1, header, http::uri::Authority};
use hyper_util::rt::TokioIo;
use rustls::pki_types::ServerName;
use tokio::{
    io::{AsyncRead, AsyncWrite},
    net::TcpStream,
    task::JoinSet,
    time::{sleep, timeout},
};
use tokio_rustls::{TlsConnector, client::TlsStream};
use zeroize::Zeroizing;

use crate::credentials::CredentialRef;

const REQUEST_TIMEOUT: Duration = Duration::from_secs(4);
const ROUTE_DELAY: Duration = Duration::from_millis(150);

pub fn endpoint(input: &str, default_port: u16) -> Result<Authority> {
    let input = input.trim();
    let ip = input.split_once('%').map_or(input, |(ip, _)| ip);
    let authority: Authority = if ip.parse::<Ipv6Addr>().is_ok() {
        format!("[{input}]").parse()?
    } else {
        input.parse()?
    };
    if input.contains('@') || authority.host().is_empty() {
        return Err(Error::new(ErrorKind::InvalidInput, "expected a host or host:port").into());
    }
    let port = match authority.as_str().strip_prefix(authority.host()) {
        Some("") => default_port,
        Some(suffix) => suffix.strip_prefix(':').unwrap_or("").parse::<u16>()?,
        None => return Err(Error::new(ErrorKind::InvalidInput, "invalid host").into()),
    };
    if port == 0 {
        return Err(Error::new(ErrorKind::InvalidInput, "port must be greater than zero").into());
    }
    Ok(format!("{}:{port}", authority.host()).parse()?)
}

async fn connect(endpoint: &Authority) -> Result<TcpStream> {
    let host = endpoint.host().trim_matches(['[', ']']);
    let port = endpoint
        .port_u16()
        .ok_or_else(|| Error::other("missing port"))?;
    let socket = match endpoint.as_str().parse::<SocketAddr>() {
        Ok(address) => TcpStream::connect(address).await?,
        Err(_) => TcpStream::connect((host, port)).await?,
    };
    socket.set_nodelay(true)?;
    Ok(socket)
}

pub async fn request_xml(
    stream: impl AsyncRead + AsyncWrite + Unpin,
    endpoint: &Authority,
    path: &str,
    byte_limit: usize,
) -> Result<Bytes> {
    request_bytes(stream, endpoint, path, byte_limit, false).await
}

pub async fn request_bytes(
    stream: impl AsyncRead + AsyncWrite + Unpin,
    endpoint: &Authority,
    path: &str,
    byte_limit: usize,
    allow_no_content: bool,
) -> Result<Bytes> {
    let request = Request::get(path)
        .header(header::HOST, endpoint.as_str())
        .header(header::CONNECTION, "close")
        .body(Empty::<Bytes>::new())?;
    request_body(stream, request, byte_limit, allow_no_content).await
}

pub async fn request_body<B: hyper::body::Body<Data = Bytes> + Send + 'static>(
    stream: impl AsyncRead + AsyncWrite + Unpin,
    request: Request<B>,
    byte_limit: usize,
    allow_no_content: bool,
) -> Result<Bytes>
where
    B::Error: Into<Box<dyn std::error::Error + Send + Sync>>,
{
    let (mut sender, connection) = http1::Builder::new()
        .max_buf_size(16 * 1024)
        .handshake(TokioIo::new(stream))
        .await?;
    let transfer = async {
        let response = sender.send_request(request).await?;
        if allow_no_content && response.status() == StatusCode::NO_CONTENT {
            return Ok(Bytes::new());
        }
        if response.status() != StatusCode::OK {
            return Err(
                Error::other(format!("unexpected HTTP status {}", response.status())).into(),
            );
        }
        Ok(Limited::new(response.into_body(), byte_limit)
            .collect()
            .await?
            .to_bytes())
    };
    tokio::pin!(transfer);
    // The body reports truncation. An error closing the socket after a
    // complete response must not replace the response or its application status.
    let drive_connection = async move { connection.await };
    tokio::select! {
        result = &mut transfer => result,
        _ = drive_connection => transfer.await,
    }
}

pub async fn probe(host: &str) -> Result<ServerInfo> {
    let endpoint = endpoint(host, DEFAULT_HTTP_PORT)?;
    timeout(REQUEST_TIMEOUT, async {
        let socket = connect(&endpoint).await?;
        let bytes = request_xml(socket, &endpoint, SERVER_INFO_PATH, MAX_SERVER_INFO_BYTES).await?;
        ServerInfo::from_xml(std::str::from_utf8(&bytes)?)
    })
    .await?
}

pub async fn probe_paired(
    host: &str,
    server_pin: &Path,
    client_cert: &Path,
    client_key: &Path,
    client_id: &str,
) -> Result<ServerInfo> {
    if !valid_client_id(client_id) {
        return Err(Error::new(
            ErrorKind::InvalidInput,
            "client-id must contain 1 to 16 hexadecimal characters",
        )
        .into());
    }
    let endpoint = endpoint(host, DEFAULT_HTTPS_PORT)?;
    let connector = TlsConnector::from(Arc::new(tls::client_config(
        server_pin,
        client_cert,
        client_key,
    )?));
    timeout(
        REQUEST_TIMEOUT,
        paired_server_info(&endpoint, &connector, client_id),
    )
    .await?
    .map(|(info, _, _)| info)
}

pub async fn paired_server_info(
    endpoint: &Authority,
    connector: &TlsConnector,
    client_id: &str,
) -> Result<(ServerInfo, SocketAddr, Duration)> {
    let (stream, peer) = connect_paired(endpoint, connector).await?;
    let path = format!("{SERVER_INFO_PATH}?uniqueid={client_id}");
    let started = Instant::now();
    let bytes = request_xml(stream, endpoint, &path, MAX_SERVER_INFO_BYTES).await?;
    let response_time = started.elapsed();
    let info = ServerInfo::from_xml(std::str::from_utf8(&bytes)?)?;
    if info.pair_status != 1 {
        return Err(Error::new(
            ErrorKind::PermissionDenied,
            "Сервер не подтвердил сопряжение этого устройства",
        )
        .into());
    }
    Ok((info, peer, response_time))
}

async fn paired_xml(
    endpoint: &Authority,
    connector: &TlsConnector,
    client_id: &str,
    path: &str,
    byte_limit: usize,
) -> Result<Bytes> {
    let (stream, _) = connect_paired(endpoint, connector).await?;
    let path = format!("{path}?uniqueid={client_id}");
    request_xml(stream, endpoint, &path, byte_limit).await
}

pub async fn connect_paired(
    endpoint: &Authority,
    connector: &TlsConnector,
) -> Result<(TlsStream<TcpStream>, SocketAddr)> {
    let host = endpoint.host().trim_matches(['[', ']']);
    // An IPv6 scope selects the network interface, not the TLS identity.
    let name = host.split_once('%').map_or(host, |(ip, _)| ip);
    let name = ServerName::try_from(name.to_owned())?;
    let socket = connect(endpoint).await?;
    let peer = socket.peer_addr()?;
    let stream = connector.connect(name, socket).await?;
    Ok((stream, peer))
}

pub struct VerifiedHost {
    pub route: Authority,
    pub peer: SocketAddr,
    pub response_time: Duration,
    pub info: ServerInfo,
    pub connector: TlsConnector,
    pub client_id: Zeroizing<String>,
}

impl VerifiedHost {
    pub async fn preview(&self, app: i32) -> Result<Bytes> {
        timeout(Duration::from_secs(2), async {
            let (stream, _) = connect_paired(&self.route, &self.connector).await?;
            let path = format!(
                "/beam/preview?uniqueid={}&appid={app}",
                self.client_id.as_str()
            );
            request_bytes(stream, &self.route, &path, 128 * 1024, true).await
        })
        .await?
    }

    pub async fn apps(&self) -> Result<Vec<applist::App>> {
        let bytes = timeout(
            REQUEST_TIMEOUT,
            paired_xml(
                &self.route,
                &self.connector,
                &self.client_id,
                APP_LIST_PATH,
                MAX_APP_LIST_BYTES,
            ),
        )
        .await??;
        applist::from_xml(std::str::from_utf8(&bytes)?)
    }
}

pub async fn verify_profile(
    expected_id: &str,
    routes: &[(String, u16)],
    credentials: CredentialRef<'_>,
) -> Result<VerifiedHost> {
    if !valid_client_id(credentials.client_id) {
        return Err(Error::new(ErrorKind::InvalidInput, "Некорректный ID клиента").into());
    }
    let connector = TlsConnector::from(Arc::new(tls::client_config_from_pem(
        credentials.server_pin.as_bytes(),
        credentials.client_cert.as_bytes(),
        credentials.client_key.as_bytes(),
    )?));
    let mut endpoints = Vec::with_capacity(routes.len());
    for (address, http_port) in routes {
        let Some(port) = http_port.checked_sub(DEFAULT_HTTP_PORT - DEFAULT_HTTPS_PORT) else {
            continue;
        };
        if let Ok(route) = endpoint(address, port) {
            if route.port_u16() == Some(port) && !endpoints.contains(&route) {
                endpoints.push(route);
            }
        }
    }
    if endpoints.is_empty() {
        return Err(Error::new(
            ErrorKind::InvalidData,
            "В профиле нет допустимых адресов HTTPS",
        )
        .into());
    }

    let client_id = Zeroizing::new(credentials.client_id.to_owned());
    let result: Result<_> = timeout(REQUEST_TIMEOUT, async {
        let mut attempts = JoinSet::new();
        for (index, route) in endpoints.into_iter().enumerate() {
            let connector = connector.clone();
            let client_id = client_id.clone();
            attempts.spawn(async move {
                if index != 0 {
                    sleep(ROUTE_DELAY * index as u32).await;
                }
                let result = paired_server_info(&route, &connector, &client_id).await;
                (route, result)
            });
        }
        let mut error = None;
        while let Some(result) = attempts.join_next().await {
            let (route, result) = result?;
            match result {
                Ok((info, peer, response_time)) if info.uniqueid == expected_id => {
                    return Ok((route, peer, info, response_time));
                }
                Ok(_) => error = Some(format!("{route} — ID хоста изменился")),
                Err(cause) => error = Some(format!("{route} — {cause}")),
            }
        }
        Err(Error::other(format!(
            "Ни один сохранённый адрес не подтвердил подключение. {}",
            error.unwrap_or_default()
        ))
        .into())
    })
    .await?;
    let (route, peer, info, response_time) = result?;
    Ok(VerifiedHost {
        route,
        peer,
        response_time,
        info,
        connector,
        client_id,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn handles_default_and_explicit_ports() {
        for (input, default, expected) in [
            ("beam.local", DEFAULT_HTTP_PORT, "beam.local:49000"),
            ("beam.local", DEFAULT_HTTPS_PORT, "beam.local:48995"),
            ("192.0.2.12:47989", DEFAULT_HTTP_PORT, "192.0.2.12:47989"),
            ("::1", DEFAULT_HTTP_PORT, "[::1]:49000"),
            (
                "[2001:db8::1]:49100",
                DEFAULT_HTTP_PORT,
                "[2001:db8::1]:49100",
            ),
        ] {
            assert_eq!(endpoint(input, default).unwrap().as_str(), expected);
        }
        for invalid in [
            "",
            "beam.local:0",
            "beam.local:",
            "beam.local:xyz",
            "beam.local:65536",
            "beam.local/path",
            "http://beam.local",
            "user@beam.local",
        ] {
            assert!(endpoint(invalid, DEFAULT_HTTP_PORT).is_err(), "{invalid}");
        }
    }
}
