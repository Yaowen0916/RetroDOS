// mt32synth: RetroDOS MT-32 bridge (learned from RetroX68K/neetan munt wiring).
// MIDI bytes arrive on stdin (DOS engine pipes its MPU-401 output here when
// RETRODOS_MUSIC=MT32); munt_oxide (LGPL-2.1-or-later, thanks to the munt
// project and neetandev) renders 48 kHz stereo; output is waveOut on
// Windows, or a WAV file with --wav-out (headless self-test).
// ROMs are player-supplied in --rom-dir (engines\mt32), never bundled.
use std::io::{Read, Write};
use std::sync::mpsc;
use std::time::{Duration, Instant};

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let mut rom_dir = String::from("engines/mt32");
    let mut wav_out: Option<String> = None;
    let mut seconds: f64 = 0.0; // 0 = run until stdin closes (+2s tail)
    let mut i = 1;
    while i < args.len() {
        match args[i].as_str() {
            "--rom-dir" => { i += 1; rom_dir = args.get(i).cloned().unwrap_or(rom_dir); }
            "--wav-out" => { i += 1; wav_out = args.get(i).cloned(); }
            "--seconds" => { i += 1; seconds = args.get(i).and_then(|s| s.parse().ok()).unwrap_or(0.0); }
            _ => {}
        }
        i += 1;
    }
    if !munt_oxide::rom_set_present(std::path::Path::new(&rom_dir)) {
        eprintln!("mt32synth: no MT-32 ROM set in {rom_dir} (player-supplied, F4 Builder import); silent");
        std::process::exit(2);
    }
    let mut actor = match munt_oxide::MuntActor::start(std::path::Path::new(&rom_dir)) {
        Ok(a) => a,
        Err(e) => { eprintln!("mt32synth: munt start failed: {e:?}"); std::process::exit(3); }
    };
    eprintln!("mt32synth: munt ready, ROM dir={rom_dir}");
    let (tx, rx) = mpsc::channel::<Vec<u8>>();
    std::thread::spawn(move || {
        let mut stdin = std::io::stdin().lock();
        let mut buf = [0u8; 4096];
        loop {
            match stdin.read(&mut buf) {
                Ok(0) | Err(_) => break,
                Ok(n) => { if tx.send(buf[..n].to_vec()).is_err() { break; } }
            }
        }
    });
    let mut pending: Vec<u8> = Vec::new();
    let mut stdin_closed_at: Option<Instant> = None;
    let start = Instant::now();
    let frames_per_chunk = 240usize; // munt_oxide STEP_FRAMES
    let mut wav: Vec<i16> = Vec::new();
    let mut chunks: u64 = 0;
    let max_chunks: u64 = if seconds > 0.0 { (seconds * 48000.0 / 240.0) as u64 } else { 0 };
    #[cfg(windows)]
    let mut wave = waveout::WaveOut::open();
    loop {
        loop {
            match rx.try_recv() {
                Ok(mut v) => pending.append(&mut v),
                Err(mpsc::TryRecvError::Empty) => break,
                Err(mpsc::TryRecvError::Disconnected) => {
                    if stdin_closed_at.is_none() { stdin_closed_at = Some(Instant::now()); }
                    break;
                }
            }
        }
        let mut out = vec![0f32; frames_per_chunk * 2];
        let mut feed = std::mem::take(&mut pending);
        actor.exchange(1.0, &mut out, |buf| {
            let n = feed.len().min(buf.len());
            buf[..n].copy_from_slice(&feed[..n]);
            feed.drain(..n);
            n
        });
        pending = feed;
        if wav_out.is_some() {
            for s in &out { wav.push((s.clamp(-1.0, 1.0) * 32767.0) as i16); }
        } else {
            #[cfg(windows)]
            wave.write(&out);
            #[cfg(not(windows))]
            std::thread::sleep(Duration::from_millis(21));
        }
        chunks += 1;
        if std::env::var_os("MT32SYNTH_DEBUG").is_some() && chunks % 50 == 0 { eprintln!("chunk {chunks} elapsed {:.2}", start.elapsed().as_secs_f64()); }
        if max_chunks > 0 && chunks >= max_chunks { break; }
        if let Some(t) = stdin_closed_at {
            if seconds == 0.0 && t.elapsed() > Duration::from_secs(2) { break; }
        }
        if wav_out.is_none() && seconds == 0.0 && stdin_closed_at.is_none() {
            // waveOut write paces on Windows; nothing else to do
        }
    }
    if let Some(path) = wav_out {
        write_wav(&path, &wav, 48000);
        let peak = wav.iter().map(|s| s.unsigned_abs()).max().unwrap_or(0);
        eprintln!("mt32synth: wrote {} samples peak={peak}", wav.len());
    }
}
fn write_wav(path: &str, samples: &[i16], rate: u32) {
    let mut f = std::fs::File::create(path).expect("wav create");
    let data = (samples.len() * 2) as u32;
    let _ = f.write_all(b"RIFF");
    let _ = f.write_all(&(36 + data).to_le_bytes());
    let _ = f.write_all(b"WAVEfmt ");
    let _ = f.write_all(&16u32.to_le_bytes());
    let _ = f.write_all(&1u16.to_le_bytes());
    let _ = f.write_all(&2u16.to_le_bytes());
    let _ = f.write_all(&rate.to_le_bytes());
    let _ = f.write_all(&(rate * 4).to_le_bytes());
    let _ = f.write_all(&4u16.to_le_bytes());
    let _ = f.write_all(&16u16.to_le_bytes());
    let _ = f.write_all(b"data");
    let _ = f.write_all(&data.to_le_bytes());
    for s in samples { let _ = f.write_all(&s.to_le_bytes()); }
}
#[cfg(windows)]
mod waveout {
    // Minimal waveOut double-buffer FFI (winmm), no extra crates.
    #![allow(non_snake_case, dead_code)]
    use std::ffi::c_void;
    #[repr(C)]
    struct WaveFormatEx { wFormatTag: u16, nChannels: u16, nSamplesPerSec: u32,
        nAvgBytesPerSec: u32, nBlockAlign: u16, wBitsPerSample: u16, cbSize: u16 }
    #[repr(C)]
    struct WaveHdr { lpData: *mut u8, dwBufferLength: u32, dwBytesRecorded: u32,
        dwUser: usize, dwFlags: u32, dwLoops: u32, lpNext: *mut c_void, reserved: usize }
    extern "system" {
        fn waveOutOpen(phwo: *mut *mut c_void, uDeviceID: u32, pwfx: *const WaveFormatEx,
            dwCallback: usize, dwInstance: usize, fdwOpen: u32) -> u32;
        fn waveOutPrepareHeader(hwo: *mut c_void, pwh: *mut WaveHdr, cbwh: u32) -> u32;
        fn waveOutWrite(hwo: *mut c_void, pwh: *mut WaveHdr, cbwh: u32) -> u32;
        fn waveOutUnprepareHeader(hwo: *mut c_void, pwh: *mut WaveHdr, cbwh: u32) -> u32;
    }
    pub struct WaveOut { hwo: *mut c_void, bufs: [Vec<i16>; 4], hdrs: [WaveHdr; 4], idx: usize }
    impl WaveOut {
        pub fn open() -> Self {
            let fmt = WaveFormatEx { wFormatTag: 1, nChannels: 2, nSamplesPerSec: 48000,
                nAvgBytesPerSec: 48000 * 4, nBlockAlign: 4, wBitsPerSample: 16, cbSize: 0 };
            let mut hwo: *mut c_void = std::ptr::null_mut();
            let r = unsafe { waveOutOpen(&mut hwo, 0xFFFF_FFFF, &fmt, 0, 0, 0) };
            if r != 0 { eprintln!("mt32synth: waveOutOpen failed {r}"); }
            let mk = || WaveHdr { lpData: std::ptr::null_mut(), dwBufferLength: 0,
                dwBytesRecorded: 0, dwUser: 0, dwFlags: 0, dwLoops: 0,
                lpNext: std::ptr::null_mut(), reserved: 0 };
            Self { hwo, bufs: [Vec::new(), Vec::new(), Vec::new(), Vec::new()],
                   hdrs: [mk(), mk(), mk(), mk()], idx: 0 }
        }
        pub fn write(&mut self, samples: &[f32]) {
            if self.hwo.is_null() { std::thread::sleep(std::time::Duration::from_millis(21)); return; }
            let i = self.idx; self.idx = (self.idx + 1) % 4;
            unsafe {
                if self.hdrs[i].dwFlags & 1 != 0 { // WHDR_DONE: wait-free reuse after unprepare
                    waveOutUnprepareHeader(self.hwo, &mut self.hdrs[i], std::mem::size_of::<WaveHdr>() as u32);
                }
                while self.hdrs[i].dwFlags & 2 != 0 && self.hdrs[i].dwFlags & 1 == 0 {
                    std::thread::sleep(std::time::Duration::from_millis(2)); // WHDR_PREPARED, still playing
                }
            }
            self.bufs[i] = samples.iter().map(|s| (s.clamp(-1.0, 1.0) * 32767.0) as i16).collect();
            self.hdrs[i].lpData = self.bufs[i].as_mut_ptr() as *mut u8;
            self.hdrs[i].dwBufferLength = (self.bufs[i].len() * 2) as u32;
            self.hdrs[i].dwFlags = 0;
            unsafe {
                waveOutPrepareHeader(self.hwo, &mut self.hdrs[i], std::mem::size_of::<WaveHdr>() as u32);
                waveOutWrite(self.hwo, &mut self.hdrs[i], std::mem::size_of::<WaveHdr>() as u32);
            }
        }
    }
}
