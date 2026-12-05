use std::{
    convert::Infallible,
    env,
    io::{Error, ErrorKind},
    net::Ipv4Addr,
    path::Path,
    process::ExitCode,
    sync::Arc,
    time::Duration,
};

use beam_protocol::{Result, SERVER_INFO_PATH, ServerInfo, tls, valid_client_id};
use http_body_util::Full;
use hyper::{
    Method, Request, Response, StatusCode,
    body::{Bytes, Incoming},
    header,
    server::conn::http1,
    service::service_fn,
};
use hyper_util::rt::TokioIo;
use tokio::{
    io::{AsyncRead, AsyncWrite},
    net::TcpListener,
    sync::Semaphore,
    time::timeout,
};
use tokio_rustls::TlsAcceptor;

const DEFAULT_PORT: u16 = 49100;
const DEFAULT_PAIRED_PORT: u16 = 49101;
const CONNECTION_TIMEOUT: Duration = Duration::from_secs(5);
const MAX_CONNECTIONS: usize = 16;
const USAGE: &str = "beam-rust-server <имя> <id> [порт]\nbeam-rust-server paired <имя> <id> <server.pem> <server-key.pem> <trusted-client.pem> [порт]";

fn serve_info(request: Request<Incoming>, body: Bytes, paired: bool) -> Response<Full<Bytes>> {
    let status = if request.uri().path() != SERVER_INFO_PATH {
        StatusCode::NOT_FOUND
    } else if request.method() != Method::GET {
        StatusCode::METHOD_NOT_ALLOWED
    } else if paired && !request.uri().query().is_some_and(has_client_id) {
        StatusCode::BAD_REQUEST
    } else {
        StatusCode::OK
    };
    if status == StatusCode::OK {
        let mut response = Response::new(Full::new(body));
        response.headers_mut().insert(
            header::CONTENT_TYPE,
            "application/xml; charset=utf-8"
                .parse()
                .expect("static header"),
        );
        response
    } else {
        let mut response = Response::new(Full::default());
        *response.status_mut() = status;
        response
    }
}

fn has_client_id(query: &str) -> bool {
    let mut ids = query
        .split('&')
        .filter_map(|param| param.strip_prefix("uniqueid="));
    ids.next().is_some_and(valid_client_id) && ids.next().is_none()
}

async fn serve_connection(
    stream: impl AsyncRead + AsyncWrite + Unpin,
    body: Bytes,
    paired: bool,
) -> Result<()> {
    let service = service_fn(move |request| {
        std::future::ready(Ok::<_, Infallible>(serve_info(
            request,
            body.clone(),
            paired,
        )))
    });
    http1::Builder::new()
        .keep_alive(false)
        .max_buf_size(16 * 1024)
        .header_read_timeout(None)
        .serve_connection(TokioIo::new(stream), service)
        .await?;
    Ok(())
}

async fn serve(
    hostname: String,
    uniqueid: String,
    port: u16,
    acceptor: Option<TlsAcceptor>,
) -> Result<()> {
    let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, port)).await?;
    let address = listener.local_addr()?;
    let info = if acceptor.is_some() {
        ServerInfo::paired_response(hostname, uniqueid, address.port())?
    } else {
        ServerInfo::discovery_response(hostname, uniqueid, address.port())?
    };
    let body = Bytes::from(info.to_xml()?);
    let slots = Arc::new(Semaphore::new(MAX_CONNECTIONS));
    let scheme = if acceptor.is_some() { "https" } else { "http" };
    println!("{scheme}://{address}{SERVER_INFO_PATH}");
    loop {
        let slot = slots.clone().acquire_owned().await?;
        let (socket, _) = match listener.accept().await {
            Ok(accepted) => accepted,
            Err(error)
                if matches!(
                    error.kind(),
                    ErrorKind::ConnectionAborted
                        | ErrorKind::ConnectionReset
                        | ErrorKind::Interrupted
                ) =>
            {
                continue;
            }
            Err(error) => return Err(error.into()),
        };
        let acceptor = acceptor.clone();
        let body = body.clone();
        tokio::spawn(async move {
            let _slot = slot;
            let result = timeout(CONNECTION_TIMEOUT, async {
                socket.set_nodelay(true)?;
                if let Some(acceptor) = acceptor {
                    let tls_stream = acceptor.accept(socket).await?;
                    serve_connection(tls_stream, body, true).await
                } else {
                    serve_connection(socket, body, false).await
                }
            })
            .await;
            match result {
                Ok(Ok(())) => {}
                Ok(Err(error)) => eprintln!("Ошибка соединения serverinfo: {error}"),
                Err(_) => eprintln!("Истекло время соединения serverinfo"),
            }
        });
    }
}

fn port_argument(args: &[String], default: u16) -> Result<u16> {
    match args {
        [] => Ok(default),
        [port] => Ok(port.parse()?),
        _ => Err(Error::new(ErrorKind::InvalidInput, USAGE).into()),
    }
}

async fn run() -> Result<()> {
    let args: Vec<_> = env::args().skip(1).collect();
    match args.as_slice() {
        [flag] if flag == "--version" => println!("beam-rust-server {}", env!("CARGO_PKG_VERSION")),
        [flag] if flag == "--help" => println!("{USAGE}"),
        [command, name, id, cert, key, pin, rest @ ..] if command == "paired" => {
            let port = port_argument(rest, DEFAULT_PAIRED_PORT)?;
            let config = tls::server_config(Path::new(pin), Path::new(cert), Path::new(key))?;
            let acceptor = TlsAcceptor::from(Arc::new(config));
            serve(name.clone(), id.clone(), port, Some(acceptor)).await?;
        }
        [name, id, rest @ ..] if name != "paired" => {
            let port = port_argument(rest, DEFAULT_PORT)?;
            serve(name.clone(), id.clone(), port, None).await?;
        }
        _ => return Err(Error::new(ErrorKind::InvalidInput, USAGE).into()),
    }
    Ok(())
}

#[tokio::main(flavor = "current_thread")]
async fn main() -> ExitCode {
    match run().await {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("Beam Rust: {error}");
            ExitCode::FAILURE
        }
    }
}
