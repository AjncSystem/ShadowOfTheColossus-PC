//! Length-prefixed local CSDR blocks on stdin, decoded blocks or zero lengths on stdout.
use oozextract::Extractor;
use std::io::{self, Read, Write};
use std::panic::{catch_unwind, AssertUnwindSafe};

fn decode(decoder: &mut Extractor, block: &[u8], buf: &mut [u8]) -> bool {
    match catch_unwind(AssertUnwindSafe(|| decoder.read_from_slice(block, buf))) {
        Ok(Ok(n)) => n == buf.len(),
        Ok(Err(_)) => false,
        Err(_) => {
            *decoder = Extractor::new();
            false
        }
    }
}

fn main() -> io::Result<()> {
    // The decoder can assert on an unknown output size. A failed exact
    // decode is reported to the parent as a zero length.
    std::panic::set_hook(Box::new(|_| {}));
    let mut input = io::stdin().lock();
    let mut output = io::stdout().lock();
    let mut decoder = Extractor::new();
    let mut buf = vec![0u8; 256 * 1024];
    let mut size = [0; 4];
    while input.read_exact(&mut size).is_ok() {
        let n = u32::from_le_bytes(size) as usize;
        if !(12..=buf.len()).contains(&n) {
            return Err(io::ErrorKind::InvalidData.into());
        }
        let mut block = vec![0; n];
        input.read_exact(&mut block)?;
        // Compressed single-stage records have 240 bytes outside the payload. PSARC only
        // stores the compressed size. Probe the header, then require a
        // successful exact-size decode before returning any bytes.
        buf[..240].fill(0);
        decode(&mut decoder, &block, &mut buf[..65536]);
        let stages = buf[0];
        let first = u32::from_le_bytes(buf[8..12].try_into().unwrap()) as usize;
        let second = u32::from_le_bytes(buf[236..240].try_into().unwrap()) as usize;
        let len = if stages == 2 {
            464 + first.next_multiple_of(16) + second
        } else {
            first + 240
        };
        let valid = (252..=buf.len()).contains(&len)
            && decode(&mut decoder, &block, &mut buf[..len])
            && matches!(stages, 1 | 2)
            && buf[..4] == [stages, 0, 0, 0]
            && u32::from_le_bytes(buf[8..12].try_into().unwrap()) as usize == first;
        let len = if valid { len } else { 0 };
        output.write_all(&(len as u32).to_le_bytes())?;
        output.write_all(&buf[..len])?;
        output.flush()?;
    }
    Ok(())
}
