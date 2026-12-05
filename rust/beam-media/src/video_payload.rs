use crate::VideoCodec;
use std::ops::Range;

/// The first packet's frame header varies with the host protocol version.
pub(super) struct FrameHeader {
    pub bytes: usize,
    pub frame_type: u8,
    pub host_tenths_ms: u16,
    pub last_payload_bytes: usize,
}

impl FrameHeader {
    pub fn parse(payload: &[u8], version: [i32; 3], sunshine: bool) -> Option<Self> {
        let bytes = match version {
            v if v >= [7, 1, 415] => match *payload.first()? {
                0x01 => 8,
                0x81 if v >= [7, 1, 450] => 44,
                0x81 if v >= [7, 1, 446] => 41,
                0x81 => 24,
                _ => return None,
            },
            v if v >= [7, 1, 350] => 8,
            v if v >= [7, 1, 320] => 12,
            v if v >= [5, 0, 0] => 8,
            _ => 0,
        };
        let header = payload.get(..bytes)?;
        let frame_type = if version >= [7, 1, 350] { header[3] } else { 0 };
        let host_tenths_ms = if sunshine && bytes != 0 {
            u16::from_le_bytes([header[1], header[2]])
        } else {
            0
        };
        let last_payload_bytes = if bytes != 0 {
            usize::from(u16::from_le_bytes([header[4], header[5]]))
        } else {
            0
        };
        Some(Self {
            bytes,
            frame_type,
            host_tenths_ms,
            last_payload_bytes,
        })
    }
}

fn start_code(bytes: &[u8]) -> Option<usize> {
    match bytes {
        [0, 0, 0, 1, _, ..] => Some(4),
        [0, 0, 1, _, ..] => Some(3),
        _ => None,
    }
}

fn next_nal(bytes: &[u8], from: usize) -> Option<usize> {
    (from..bytes.len()).find(|&offset| start_code(&bytes[offset..]).is_some())
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum NalKind {
    Parameter,
    SequenceStart,
    Reference,
    Metadata,
    Picture,
}

fn nal_kind(byte: u8, codec: VideoCodec) -> NalKind {
    match codec {
        VideoCodec::H264 => match byte & 0x1f {
            7 => NalKind::SequenceStart,
            8 => NalKind::Parameter,
            5 => NalKind::Reference,
            6 | 9 => NalKind::Metadata,
            _ => NalKind::Picture,
        },
        VideoCodec::Hevc => match (byte >> 1) & 0x3f {
            32 => NalKind::SequenceStart,
            33 | 34 => NalKind::Parameter,
            16..=21 => NalKind::Reference,
            35 | 39 => NalKind::Metadata,
            _ => NalKind::Picture,
        },
        VideoCodec::Av1 => NalKind::Picture,
    }
}

pub(super) struct AnnexB<'a> {
    payload: &'a [u8],
    codec: VideoCodec,
    next: usize,
    split_parameters: bool,
}

impl<'a> AnnexB<'a> {
    /// Plans spans from the first RTP payload. Remaining packets pass their
    /// picture data through, including start codes split across packets.
    pub fn first(payload: &'a [u8], codec: VideoCodec) -> Option<Self> {
        if codec == VideoCodec::Av1 {
            return None;
        }
        let mut next = next_nal(payload, 0)?;
        loop {
            let prefix = start_code(&payload[next..])?;
            let kind = nal_kind(payload[next + prefix], codec);
            if kind != NalKind::Metadata {
                // Some H.264 encoders prepend a PPS to every P-frame.
                if kind == NalKind::Parameter && codec == VideoCodec::H264 {
                    next = next_nal(payload, next + prefix)?;
                }
                return Some(Self {
                    payload,
                    codec,
                    next,
                    split_parameters: kind == NalKind::SequenceStart,
                });
            }
            next = next_nal(payload, next + prefix)?;
        }
    }
}

pub(super) struct Span {
    pub range: Range<usize>,
    pub reference: bool,
}

impl Iterator for AnnexB<'_> {
    type Item = Span;

    fn next(&mut self) -> Option<Self::Item> {
        loop {
            let start = self.next;
            let prefix = start_code(&self.payload[start..])?;
            let kind = nal_kind(self.payload[start + prefix], self.codec);
            if self.split_parameters {
                self.next = if kind == NalKind::Reference {
                    self.payload.len()
                } else {
                    next_nal(self.payload, start + prefix).unwrap_or(self.payload.len())
                };
                if kind == NalKind::Metadata {
                    continue;
                }
            } else {
                self.next = self.payload.len();
            }
            return Some(Span {
                range: start..self.next,
                reference: self.split_parameters && kind == NalKind::Reference,
            });
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn selects_the_host_frame_header_and_checks_its_length() {
        let mut packet = [0; 44];
        packet[0] = 0x81;
        for (version, bytes) in [([7, 1, 415], 24), ([7, 1, 446], 41), ([7, 1, 450], 44)] {
            assert_eq!(
                FrameHeader::parse(&packet, version, false).unwrap().bytes,
                bytes
            );
            assert!(FrameHeader::parse(&packet[..bytes - 1], version, false).is_none());
        }
        packet[..6].copy_from_slice(&[1, 0x34, 0x12, 5, 0x21, 0x01]);
        let header = FrameHeader::parse(&packet, [7, 1, 450], true).unwrap();
        assert_eq!(header.bytes, 8);
        assert_eq!(header.host_tenths_ms, 0x1234);
        assert_eq!(header.frame_type, 5);
        assert_eq!(header.last_payload_bytes, 0x121);
        assert_eq!(FrameHeader::parse(&[], [4, 0, 0], false).unwrap().bytes, 0);
    }

    #[test]
    fn drops_aud_and_sei_keeps_parameter_sets_and_retains_the_picture_tail() {
        let packet = [
            0, 0, 1, 70, 10, // AUD
            0, 0, 0, 1, 64, 11, // VPS
            0, 0, 1, 78, 12, // SEI
            0, 0, 1, 66, 13, // SPS
            0, 0, 1, 68, 14, // PPS
            0, 0, 1, 38, 15, 0, 0, 1, 38, 16, // Picture data
        ];
        let spans: Vec<_> = AnnexB::first(&packet, VideoCodec::Hevc).unwrap().collect();
        assert_eq!(
            spans
                .iter()
                .map(|span| span.range.clone())
                .collect::<Vec<_>>(),
            [5..11, 16..21, 21..26, 26..36]
        );
        assert!(spans.last().unwrap().reference);
    }

    #[test]
    fn skips_prepended_pps_and_rejects_a_prefix_without_a_nal_type() {
        let packet = [0, 0, 0, 1, 8, 1, 0, 0, 1, 1, 2];
        let spans: Vec<_> = AnnexB::first(&packet, VideoCodec::H264).unwrap().collect();
        assert_eq!(spans[0].range, 6..11);
        assert!(!spans[0].reference);
        assert!(AnnexB::first(&[0, 0, 1], VideoCodec::Hevc).is_none());
    }
}
