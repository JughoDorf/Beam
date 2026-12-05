use std::{
    collections::HashMap,
    mem::MaybeUninit,
    net::{IpAddr, Ipv4Addr, Ipv6Addr},
    ptr,
    sync::{LazyLock, Mutex},
    time::{Duration, Instant},
};
use windows_sys::Win32::{
    Foundation::{ERROR_BUFFER_OVERFLOW, ERROR_SUCCESS},
    NetworkManagement::IpHelper::{
        GAA_FLAG_SKIP_ANYCAST, GAA_FLAG_SKIP_DNS_SERVER, GAA_FLAG_SKIP_FRIENDLY_NAME,
        GAA_FLAG_SKIP_MULTICAST, GetAdaptersAddresses, IP_ADAPTER_ADDRESSES_LH,
    },
    Networking::WinSock::{
        AF_INET, AF_INET6, AF_UNSPEC, SOCKADDR_IN, SOCKADDR_IN6, SOCKET_ADDRESS,
    },
};

const REFRESH_INTERVAL: Duration = Duration::from_secs(2);
const HEX: &[u8; 16] = b"0123456789abcdef";
const NO_ADDRESS: Mac = Mac {
    bytes: [0; 8],
    len: 6,
};

#[derive(Clone, Copy)]
pub(super) struct Mac {
    bytes: [u8; 8],
    len: usize,
}

impl Mac {
    pub(super) fn write(self, buffer: &mut [u8; 23]) -> &str {
        for (index, &byte) in self.bytes[..self.len].iter().enumerate() {
            let start = 3 * index;
            if start != 0 {
                buffer[start - 1] = b':';
            }
            buffer[start] = HEX[usize::from(byte >> 4)];
            buffer[start + 1] = HEX[usize::from(byte & 15)];
        }
        std::str::from_utf8(&buffer[..3 * self.len - 1]).expect("hex MAC address")
    }
}

#[derive(Default)]
struct Table {
    refreshed_at: Option<Instant>,
    addresses: HashMap<IpAddr, Mac>,
}

impl Table {
    fn lookup(
        &mut self,
        address: IpAddr,
        now: Instant,
        refresh: impl FnOnce() -> HashMap<IpAddr, Mac>,
    ) -> Mac {
        if self
            .refreshed_at
            .is_none_or(|at| now - at >= REFRESH_INTERVAL)
        {
            self.addresses = refresh();
            self.refreshed_at = Some(now);
        }
        self.addresses.get(&address).copied().unwrap_or(NO_ADDRESS)
    }
}

static TABLE: LazyLock<Mutex<Table>> = LazyLock::new(|| Mutex::new(Table::default()));

pub(super) fn mac_for(address: &str) -> Mac {
    let Ok(address) = address.parse::<IpAddr>() else {
        return NO_ADDRESS;
    };
    let mut table = TABLE.lock().expect("Windows adapter addresses");
    table.lookup(address, Instant::now(), adapter_addresses)
}

fn adapter_addresses() -> HashMap<IpAddr, Mac> {
    let mut request = 15_000_u32;
    let mut buffer = Vec::<MaybeUninit<IP_ADAPTER_ADDRESSES_LH>>::new();
    for _ in 0..3 {
        let count = (request as usize).div_ceil(size_of::<IP_ADAPTER_ADDRESSES_LH>());
        if buffer.try_reserve_exact(count).is_err() {
            break;
        }
        let first = buffer.as_mut_ptr().cast::<IP_ADAPTER_ADDRESSES_LH>();
        let result = unsafe {
            GetAdaptersAddresses(
                u32::from(AF_UNSPEC),
                GAA_FLAG_SKIP_ANYCAST
                    | GAA_FLAG_SKIP_MULTICAST
                    | GAA_FLAG_SKIP_DNS_SERVER
                    | GAA_FLAG_SKIP_FRIENDLY_NAME,
                ptr::null(),
                first,
                &mut request,
            )
        };
        if result == ERROR_SUCCESS {
            // Windows owns the layout. Copy the fields while the list and its
            // socket addresses still reside in the aligned caller-owned buffer.
            return unsafe { copy_addresses(first) };
        }
        if result != ERROR_BUFFER_OVERFLOW {
            break;
        }
    }
    HashMap::new()
}

unsafe fn copy_addresses(mut adapter: *const IP_ADAPTER_ADDRESSES_LH) -> HashMap<IpAddr, Mac> {
    let mut addresses = HashMap::new();
    while !adapter.is_null() {
        let node = adapter;
        adapter = unsafe { (*node).Next };
        let len = unsafe { (*node).PhysicalAddressLength } as usize;
        let bytes = unsafe { (*node).PhysicalAddress };
        if len == 0 || len > bytes.len() {
            continue;
        }
        let mac = Mac { bytes, len };
        let mut unicast = unsafe { (*node).FirstUnicastAddress };
        while !unicast.is_null() {
            let address = unsafe { (*unicast).Address };
            if let Some(address) = unsafe { socket_address(address) } {
                addresses.entry(address).or_insert(mac);
            }
            unicast = unsafe { (*unicast).Next };
        }
    }
    addresses
}

unsafe fn socket_address(address: SOCKET_ADDRESS) -> Option<IpAddr> {
    let raw = address.lpSockaddr;
    if raw.is_null() || address.iSockaddrLength < size_of::<u16>() as i32 {
        return None;
    }
    match unsafe { (*raw).sa_family } {
        AF_INET if address.iSockaddrLength >= size_of::<SOCKADDR_IN>() as i32 => {
            let octets = unsafe { (*raw.cast::<SOCKADDR_IN>()).sin_addr.S_un.S_addr }.to_ne_bytes();
            Some(Ipv4Addr::from(octets).into())
        }
        AF_INET6 if address.iSockaddrLength >= size_of::<SOCKADDR_IN6>() as i32 => {
            let octets = unsafe { (*raw.cast::<SOCKADDR_IN6>()).sin6_addr.u.Byte };
            Some(Ipv6Addr::from(octets).into())
        }
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn caches_adapter_snapshots_and_refreshes_after_network_changes() {
        let mut table = Table::default();
        let now = Instant::now();
        let address = IpAddr::V4(Ipv4Addr::new(192, 0, 2, 1));
        let mac = Mac {
            bytes: [0xAB, 0x12, 0, 1, 2, 3, 0, 0],
            len: 6,
        };
        let mut ascii = [0; 23];
        assert_eq!(
            table
                .lookup(address, now, || [(address, mac)].into())
                .write(&mut ascii),
            "ab:12:00:01:02:03"
        );
        assert_eq!(
            table
                .lookup(address, now + Duration::from_secs(1), || panic!(
                    "early refresh"
                ))
                .write(&mut ascii),
            "ab:12:00:01:02:03"
        );
        assert_eq!(
            table
                .lookup(address, now + REFRESH_INTERVAL, HashMap::new)
                .write(&mut ascii),
            "00:00:00:00:00:00"
        );
    }
}
