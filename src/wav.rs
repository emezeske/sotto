use crate::SAMPLE_RATE;
use anyhow::{Context, Result, ensure};
use std::{fs, path::Path};

pub fn read(path: &Path) -> Result<Vec<f32>> {
    parse(&fs::read(path)?)
}

fn parse(bytes: &[u8]) -> Result<Vec<f32>> {
    ensure!(
        bytes.starts_with(b"RIFF") && bytes.get(8..12) == Some(b"WAVE"),
        "Expected RIFF/WAVE"
    );
    let mut format = None;
    let mut data = None;
    let mut offset = 12;
    while let Some(header) = bytes.get(offset..offset + 8) {
        let size = u32::from_le_bytes(header[4..].try_into()?) as usize;
        offset += 8;
        let chunk = bytes
            .get(offset..offset + size)
            .context("Truncated WAV chunk")?;
        match &header[..4] {
            b"fmt " if size >= 16 => format = Some(chunk),
            b"data" => data = Some(chunk),
            _ => {}
        }
        offset += size + (size & 1);
    }
    let format = format.context("Missing fmt chunk")?;
    let data = data.context("Missing data chunk")?;
    let mut tag = u16::from_le_bytes(format[..2].try_into()?);
    if tag == 0xfffe {
        // WAVE_FORMAT_EXTENSIBLE stores the tag in the subformat GUID.
        tag = u16::from_le_bytes(
            format
                .get(24..26)
                .context("Missing subformat")?
                .try_into()?,
        );
    }
    let channels = u16::from_le_bytes(format[2..4].try_into()?) as usize;
    let rate = u32::from_le_bytes(format[4..8].try_into()?) as usize;
    let bits = u16::from_le_bytes(format[14..16].try_into()?);
    ensure!(
        rate == SAMPLE_RATE && channels > 0 && matches!((tag, bits), (1, 16) | (3, 32)),
        "Expected 16 kHz 16-bit PCM or 32-bit float"
    );
    let width = bits as usize / 8;
    let stride = width * channels;
    ensure!(data.len().is_multiple_of(stride), "Incomplete frame");
    data.chunks_exact(stride)
        .map(|frame| {
            let mut sum = 0.;
            for value in frame.chunks_exact(width) {
                sum += if tag == 1 {
                    i16::from_le_bytes(value.try_into()?) as f32 / 32768.
                } else {
                    f32::from_le_bytes(value.try_into()?)
                };
            }
            ensure!(sum.is_finite(), "Nonfinite sample");
            Ok(sum / channels as f32)
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn pcm_and_malformed_audio() {
        let mut input =
            b"RIFF....WAVEfmt \x10\0\0\0\x01\0\x01\0\x80\x3e\0\0......\x10\0data\x0a\0\0\0"
                .to_vec();
        for value in [0i16, 16384, -16384, 32767, -32767] {
            input.extend(value.to_le_bytes());
        }
        let samples = parse(&input).unwrap();
        assert_eq!(samples.len(), 5);
        for (actual, expected) in samples.iter().zip([0., 0.5, -0.5, 1., -1.]) {
            assert!((actual - expected).abs() <= 1. / 32767.);
        }
        for length in 0..input.len() {
            assert!(parse(&input[..length]).is_err());
        }
        input[24..28].copy_from_slice(&44100u32.to_le_bytes());
        assert!(parse(&input).is_err());
        assert!(parse(b"not a wav file at all").is_err());
    }
    #[test]
    fn extensible_float_stereo_skips_padded_chunks() {
        let mut input=b"RIFF....WAVEJUNK\x01\0\0\0..fmt \x1a\0\0\0\xfe\xff\x02\0\x80\x3e\0\0......\x20\0........\x03\0data\x08\0\0\0".to_vec();
        input.extend(0.75f32.to_le_bytes());
        input.extend((-0.25f32).to_le_bytes());
        assert_eq!(parse(&input).unwrap(), [0.25]);
    }
}
