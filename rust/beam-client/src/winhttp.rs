use std::{
    ffi::c_void,
    io::{self, Error, Read},
    ptr::{null, null_mut},
};

use windows_sys::{Win32::Networking::WinHttp::*, core::w};

struct Handle(*mut c_void);

impl Handle {
    fn new(handle: *mut c_void) -> io::Result<Self> {
        if handle.is_null() {
            Err(Error::last_os_error())
        } else {
            Ok(Self(handle))
        }
    }
}

impl Drop for Handle {
    fn drop(&mut self) {
        unsafe { WinHttpCloseHandle(self.0) };
    }
}

pub struct Response {
    request: Handle,
    _connection: Handle,
    _session: Handle,
    pub status: u32,
}

impl Response {
    pub fn get(host: &str, path: &str, timeout_ms: i32) -> io::Result<Self> {
        let host: Vec<_> = host.encode_utf16().chain([0]).collect();
        let path: Vec<_> = path.encode_utf16().chain([0]).collect();
        let session = Handle::new(unsafe {
            WinHttpOpen(
                w!("Project Beam"),
                WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                null(),
                null(),
                0,
            )
        })?;
        if unsafe { WinHttpSetTimeouts(session.0, timeout_ms, timeout_ms, timeout_ms, timeout_ms) }
            == 0
        {
            return Err(Error::last_os_error());
        }
        let connection = Handle::new(unsafe { WinHttpConnect(session.0, host.as_ptr(), 443, 0) })?;
        let request = Handle::new(unsafe {
            WinHttpOpenRequest(
                connection.0,
                w!("GET"),
                path.as_ptr(),
                null(),
                null(),
                null(),
                WINHTTP_FLAG_SECURE,
            )
        })?;
        let redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        if unsafe {
            WinHttpSetOption(
                request.0,
                WINHTTP_OPTION_REDIRECT_POLICY,
                (&redirects as *const u32).cast(),
                size_of::<u32>() as u32,
            )
        } == 0
            || unsafe { WinHttpSendRequest(request.0, null(), 0, null(), 0, 0, 0) } == 0
            || unsafe { WinHttpReceiveResponse(request.0, null_mut()) } == 0
        {
            return Err(Error::last_os_error());
        }
        let mut status = 0_u32;
        let mut size = size_of::<u32>() as u32;
        if unsafe {
            WinHttpQueryHeaders(
                request.0,
                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                null(),
                (&mut status as *mut u32).cast(),
                &mut size,
                null_mut(),
            )
        } == 0
        {
            return Err(Error::last_os_error());
        }
        Ok(Self {
            request,
            _connection: connection,
            _session: session,
            status,
        })
    }

    pub fn location(&self) -> io::Result<String> {
        let mut value = [0_u16; 8192];
        let mut length = size_of_val(&value) as u32;
        if unsafe {
            WinHttpQueryHeaders(
                self.request.0,
                WINHTTP_QUERY_LOCATION,
                null(),
                value.as_mut_ptr().cast(),
                &mut length,
                null_mut(),
            )
        } == 0
        {
            return Err(Error::last_os_error());
        }
        let length = length as usize;
        if length > size_of_val(&value) || length % 2 != 0 {
            return Err(Error::other("Invalid HTTP redirect header"));
        }
        String::from_utf16(&value[..length / 2])
            .map(|value| value.trim_end_matches('\0').to_owned())
            .map_err(Error::other)
    }
}

impl Read for Response {
    fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
        let mut count = 0;
        let length = data.len().min(u32::MAX as usize) as u32;
        if length != 0
            && unsafe {
                WinHttpReadData(self.request.0, data.as_mut_ptr().cast(), length, &mut count)
            } == 0
        {
            return Err(Error::last_os_error());
        }
        Ok(count as usize)
    }
}
