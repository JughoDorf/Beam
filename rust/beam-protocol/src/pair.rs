use std::io::{Error, ErrorKind};

use serde::Deserialize;

use crate::{Result, check_status, decode_reply};

pub const MAX_PAIR_BYTES: usize = 32 * 1024;

#[derive(Deserialize)]
pub struct Reply {
    #[serde(rename = "@status_code")]
    status_code: u16,
    #[serde(default)]
    paired: u8,
    pub plaincert: Option<String>,
    pub beamsalt: Option<String>,
    pub beamiterations: Option<u32>,
    pub challengeresponse: Option<String>,
    pub pairingsecret: Option<String>,
}

impl Reply {
    pub fn from_xml(xml: &str) -> Result<Self> {
        let reply: Self = decode_reply(xml, MAX_PAIR_BYTES)?;
        if reply.status_code == 429 {
            return Err(
                Error::other("Слишком много попыток входа. Подождите несколько минут.").into(),
            );
        }
        check_status(reply.status_code)?;
        if reply.paired != 1 {
            return Err(
                Error::new(ErrorKind::PermissionDenied, "Сервер отклонил сопряжение").into(),
            );
        }
        Ok(reply)
    }
}
