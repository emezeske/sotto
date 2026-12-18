use crate::{BLOCK, SAMPLE_RATE};
use anyhow::Result;
use ogg::{PacketWriteEndInfo::*, PacketWriter};
use opus::{Application, Bitrate, Channels, Encoder};
use std::io::Write;

// Ogg Opus counts time in 48 kHz samples at every input rate.
const SCALE: usize = 48000 / SAMPLE_RATE;
const SERIAL: u32 = 0x536f7474;

pub fn encode(output: impl Write, samples: &[f32]) -> Result<()> {
    let mut encoder = Encoder::new(SAMPLE_RATE as u32, Channels::Mono, Application::Voip)?;
    encoder.set_bitrate(Bitrate::Bits(32000))?;
    let delay = usize::try_from(encoder.get_lookahead()?)?;
    let mut writer = PacketWriter::new(output);
    let mut head = b"OpusHead\x01\x01".to_vec();
    head.extend(u16::try_from(delay * SCALE)?.to_le_bytes());
    head.extend((SAMPLE_RATE as u32).to_le_bytes());
    head.extend([0; 3]); // No gain or mapping table for mono.
    writer.write_packet(head, SERIAL, EndPage, 0)?;
    writer.write_packet(
        b"OpusTags\x05\0\0\0Sotto\0\0\0\0".to_vec(),
        SERIAL,
        EndPage,
        0,
    )?;

    // Pad only the final frames. The last granule marks the true end after
    // the decoder drops the lookahead, including for an empty recording.
    let total = samples.len() + delay;
    for offset in (0..total).step_by(BLOCK) {
        let mut padded = [0.; BLOCK];
        let audio = &samples[offset.min(samples.len())..];
        let count = audio.len().min(BLOCK);
        padded[..count].copy_from_slice(&audio[..count]);
        let packet = encoder.encode_vec_float(&padded, 1500)?;
        let end = offset + BLOCK;
        let flag = if end >= total {
            EndStream
        } else if end.is_multiple_of(SAMPLE_RATE) {
            EndPage
        } else {
            NormalPacket
        };
        writer.write_packet(packet, SERIAL, flag, (end.min(total) * SCALE) as u64)?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use ogg::PacketReader;
    use std::io::Cursor;
    #[test]
    fn speech_empty_and_single_frame() -> Result<()> {
        let sentence = crate::speech::sample();
        for samples in [&sentence[..], &[], &sentence[..BLOCK]] {
            let mut bytes = vec![];
            encode(&mut bytes, samples)?;
            if samples.len() > SAMPLE_RATE {
                assert!(bytes.len() < samples.len() / 3);
            }
            let mut reader = PacketReader::new(Cursor::new(bytes));
            let head = reader.read_packet_expected()?;
            assert!(head.first_in_stream());
            assert_eq!(head.data.len(), 19);
            assert_eq!(&head.data[..8], b"OpusHead");
            let delay = u16::from_le_bytes(head.data[10..12].try_into()?) as usize / SCALE;
            assert!(reader.read_packet_expected()?.data.starts_with(b"OpusTags"));
            let mut decoder = opus::Decoder::new(SAMPLE_RATE as u32, Channels::Mono)?;
            let mut decoded = Vec::new();
            loop {
                let packet = reader.read_packet_expected()?;
                let mut frame = [0.; BLOCK];
                assert_eq!(
                    decoder.decode_float(&packet.data, &mut frame, false)?,
                    BLOCK
                );
                decoded.extend(frame);
                if packet.last_in_stream() {
                    assert_eq!(
                        packet.absgp_page() as usize,
                        (samples.len() + delay) * SCALE
                    );
                    break;
                }
            }
            let restored = &decoded[delay..delay + samples.len()];
            if samples.len() > SAMPLE_RATE {
                let dot = |a: &[f32], b: &[f32]| {
                    a.iter()
                        .zip(b)
                        .map(|(&x, &y)| f64::from(x) * f64::from(y))
                        .sum::<f64>()
                };
                assert!(
                    dot(samples, restored)
                        / (dot(samples, samples) * dot(restored, restored)).sqrt()
                        > 0.9
                );
            }
        }
        Ok(())
    }
}
