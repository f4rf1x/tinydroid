//! Optional Windows H.264 fallback. The DLL and COM session live on one OS thread.
//! Only copied pixel buffers cross the worker boundary; Frame is constructed on the VM thread.
use crate::video::{Frame, Shot};
use std::{collections::VecDeque, ffi::c_void, os::windows::ffi::OsStrExt, rc::Rc, sync::mpsc, thread};

#[link(name = "kernel32")]
extern "system" {
    fn LoadLibraryExW(name: *const u16, file: usize, flags: u32) -> usize;
    fn GetProcAddress(module: usize, name: *const u8) -> usize;
    fn FreeLibrary(module: usize) -> i32;
}
type Callback = unsafe extern "C" fn(*mut c_void, *const u8, *const u8, u32, u32, u32, u32, i64, u32, u32) -> i32;
type Open = unsafe extern "C" fn(u32, u32, *const u8, u32, *mut *mut c_void) -> i32;
type Push = unsafe extern "C" fn(*mut c_void, *const u8, u32, i64, Callback, *mut c_void) -> i32;
type Drain = unsafe extern "C" fn(*mut c_void, Callback, *mut c_void) -> i32;
type Close = unsafe extern "C" fn(*mut c_void) -> i32;
type Version = unsafe extern "C" fn() -> u32;
struct Module(usize);
impl Drop for Module { fn drop(&mut self) { unsafe { FreeLibrary(self.0); } } }
struct Api { _module: Module, open: Open, push: Push, drain: Drain, close: Close }
impl Api {
    fn load() -> Option<Self> {
        let path = std::env::current_exe().ok()?.with_file_name("td-mf.dll");
        let name: Vec<u16> = path.as_os_str().encode_wide().chain([0]).collect();
        // Use only the absolute executable directory and System32 for dependencies.
        let m = unsafe { LoadLibraryExW(name.as_ptr(), 0, 0x100 | 0x800) };
        if m == 0 { return None; }
        let module = Module(m);
        macro_rules! sym { ($name:literal, $ty:ty) => {{
            let p = unsafe { GetProcAddress(m, concat!($name, "\0").as_ptr()) };
            if p == 0 { return None; }
            unsafe { std::mem::transmute::<usize, $ty>(p) }
        }}; }
        let version = sym!("td_mf_version", Version);
        if unsafe { version() } != 1 { return None; }
        Some(Self { _module: module, open: sym!("td_mf_open", Open),
            push: sym!("td_mf_push", Push), drain: sym!("td_mf_drain", Drain), close: sym!("td_mf_close", Close) })
    }
}

struct Pixels { w: usize, h: usize, vw: usize, vh: usize, pts: i64, data: Vec<u8> }
const MAX_FRAMES: usize = 16;
unsafe extern "C" fn collect(user: *mut c_void, y: *const u8, uv: *const u8,
    w: u32, h: u32, vw: u32, vh: u32, pts: i64, _interlaced: u32, _bottom: u32) -> i32 {
    let list = &mut *(user as *mut Vec<Pixels>);
    let (w,h,vw,vh) = (w as usize,h as usize,vw as usize,vh as usize);
    if y.is_null() || uv.is_null() || w == 0 || h == 0 || w > 4096 || h > 4096
        || (w | h | vw | vh) & 1 != 0 || vw == 0 || vh == 0 || vw > w || vh > h
        || list.len() >= MAX_FRAMES { return 1; }
    let len = w*h;
    let mut data = Vec::new();
    if data.try_reserve_exact(len + len/2).is_err() { return 1; }
    data.extend_from_slice(std::slice::from_raw_parts(y,len));
    data.extend_from_slice(std::slice::from_raw_parts(uv,len/2));
    list.push(Pixels {w,h,vw,vh,pts,data});
    0
}

enum Command { Push(Vec<u8>,i64), Drain, Reset, Close }
type Reply = Result<Vec<Pixels>, i32>;
fn worker(w: u32, h: u32, csd: Vec<u8>, rx: mpsc::Receiver<Command>, tx: mpsc::Sender<Reply>) {
    let Some(api) = Api::load() else { let _ = tx.send(Err(-1)); return; };
    let mut session = std::ptr::null_mut();
    let open = |session: &mut *mut c_void| unsafe { (api.open)(w,h,csd.as_ptr(),csd.len() as u32,session) };
    let hr = open(&mut session);
    if hr < 0 || session.is_null() { let _ = tx.send(Err(if hr < 0 { hr } else { -1 })); return; }
    if tx.send(Ok(Vec::new())).is_ok() {
        while let Ok(cmd) = rx.recv() {
            let mut out = Vec::<Pixels>::new();
            let ctx = (&mut out as *mut Vec<Pixels>).cast();
            let hr = match cmd {
                Command::Close => break,
                Command::Reset => {
                    if !session.is_null() { unsafe { (api.close)(session); } }
                    session = std::ptr::null_mut();
                    open(&mut session)
                }
                Command::Push(d,pts) => if session.is_null() { -1 } else { unsafe { (api.push)(session,d.as_ptr(),d.len() as u32,pts,collect,ctx) } },
                Command::Drain => if session.is_null() { -1 } else { unsafe { (api.drain)(session,collect,ctx) } },
            };
            if tx.send(if hr < 0 { Err(hr) } else { Ok(out) }).is_err() { break; }
        }
    }
    if !session.is_null() { unsafe { (api.close)(session); } }
}

pub(crate) struct MfDecoder {
    tx: mpsc::Sender<Command>, rx: mpsc::Receiver<Reply>, worker: Option<thread::JoinHandle<()>>,
    ready: VecDeque<Rc<Shot>>, pub(crate) failed: bool,
}
impl MfDecoder {
    pub(crate) fn new(w:u32,h:u32,csd:&[u8]) -> Option<Self> {
        if csd.is_empty() || csd.len()>65536 || w==0 || h==0 || w>4096 || h>4096 { return None; }
        let (tx,requests)=mpsc::channel(); let (replies,rx)=mpsc::channel();
        let csd=csd.to_vec();
        let worker=thread::Builder::new().name("td-mf".into()).spawn(move || worker(w,h,csd,requests,replies)).ok()?;
        let mut d=Self {tx,rx,worker:Some(worker),ready:VecDeque::new(),failed:false};
        if !d.receive() { return None; }
        Some(d)
    }
    fn receive(&mut self) -> bool {
        let frames=match self.rx.recv() {
            Ok(Ok(f)) => f,
            Ok(Err(e)) => { eprintln!("td-mf: HRESULT 0x{:08x}",e as u32); self.failed=true; return false; },
            Err(_) => { self.failed=true; return false; }
        };
        if self.ready.len()+frames.len()>MAX_FRAMES { self.failed=true; return false; }
        for f in frames {
            let (y,uv)=f.data.split_at(f.w*f.h);
            // Experimental: retain both fields, no deinterlacing yet. HD defaults to limited BT.709.
            let Some(frame)=Frame::from_nv12(f.w,f.h,[0,0,f.vw,f.vh],f.w,f.w,y,uv,f.pts,false,crate::video::wide(f.vw,f.vh)) else {
                self.failed=true; return false;
            };
            self.ready.push_back(frame.shot());
        }
        true
    }
    fn request(&mut self,cmd:Command) {
        if self.tx.send(cmd).is_err() { self.failed=true; return; }
        self.receive();
    }
    pub(crate) fn push(&mut self,d:&[u8],pts:i64) {
        if self.failed { return; }
        if d.len()>16*1024*1024 { self.failed=true; return; }
        self.request(Command::Push(d.to_vec(),pts));
    }
    pub(crate) fn drain(&mut self) { if !self.failed { self.request(Command::Drain); } }
    pub(crate) fn flush(&mut self) { self.ready.clear(); self.failed=false; self.request(Command::Reset); }
    pub(crate) fn frame(&mut self) -> Option<Rc<Shot>> { self.ready.pop_front() }
}
impl Drop for MfDecoder {
    fn drop(&mut self) {
        let _=self.tx.send(Command::Close);
        if let Some(w)=self.worker.take() { let _=w.join(); }
    }
}
