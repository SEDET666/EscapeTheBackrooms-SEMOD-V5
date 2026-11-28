use std::cell::RefCell;
use std::sync::{atomic::{AtomicBool, Ordering}, mpsc, Arc};
use windows_sys::Win32::Foundation::{LPARAM, LRESULT, WPARAM};
use windows_sys::Win32::System::LibraryLoader::GetModuleHandleW;
use windows_sys::Win32::UI::Input::KeyboardAndMouse::GetAsyncKeyState;
use windows_sys::Win32::UI::WindowsAndMessaging::{
    CallNextHookEx, DispatchMessageW, GetMessageW, SetWindowsHookExW, TranslateMessage,
    UnhookWindowsHookEx, KBDLLHOOKSTRUCT, MSG, WH_KEYBOARD_LL,
    WM_KEYDOWN, WM_KEYUP, WM_SYSKEYDOWN, WM_SYSKEYUP,
};

pub(crate) struct KeyEdge {
    pub(crate) key: i32,
    pub(crate) pressed: bool,
    pub(crate) captured: bool,
}

thread_local! {
    static EVENTS: RefCell<Option<(mpsc::Sender<KeyEdge>, Arc<AtomicBool>)>> = const { RefCell::new(None) };
}

unsafe extern "system" fn on_key(code: i32, message: WPARAM, data: LPARAM) -> LRESULT {
    if code >= 0 && data != 0 {
        let message = message as u32;
        if matches!(message, WM_KEYDOWN | WM_SYSKEYDOWN | WM_KEYUP | WM_SYSKEYUP) {
            let keyboard = &*(data as *const KBDLLHOOKSTRUCT);
            // The UI's game-key forwarding already observed this physical key.
            if keyboard.dwExtraInfo != 0x53454d4f4435 {
                let key = match keyboard.vkCode {
                    0xA0 | 0xA1 => 0x10,
                    0xA2 | 0xA3 => 0x11,
                    0xA4 | 0xA5 => 0x12,
                    other => other as i32,
                };
                let mut pressed = matches!(message, WM_KEYDOWN | WM_SYSKEYDOWN);
                if !pressed && matches!(keyboard.vkCode, 0xA0..=0xA5) {
                    // Generic Shift/Ctrl/Alt remains down while either side is
                    // held. The hook runs before the current key state updates.
                    let other_side = keyboard.vkCode ^ 1;
                    pressed = (GetAsyncKeyState(other_side as i32) as u16 & 0x8000) != 0;
                }
                EVENTS.with(|events| {
                    if let Some((sender, capture)) = events.borrow().as_ref() {
                        let _ = sender.send(KeyEdge {
                            key, pressed,
                            captured: capture.load(Ordering::Relaxed),
                        });
                    }
                });
            }
        }
    }
    CallNextHookEx(std::ptr::null_mut(), code, message, data)
}

pub(crate) fn listen(capture: Arc<AtomicBool>) -> Option<mpsc::Receiver<KeyEdge>> {
    let (sender, receiver) = mpsc::channel();
    let (ready_sender, ready_receiver) = mpsc::sync_channel(1);
    std::thread::spawn(move || unsafe {
        EVENTS.with(|events| *events.borrow_mut() = Some((sender, capture)));
        let hook = SetWindowsHookExW(WH_KEYBOARD_LL, Some(on_key), GetModuleHandleW(std::ptr::null()), 0);
        let _ = ready_sender.send(!hook.is_null());
        if hook.is_null() { return; }
        let mut message: MSG = std::mem::zeroed();
        while GetMessageW(&mut message, std::ptr::null_mut(), 0, 0) > 0 {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        UnhookWindowsHookEx(hook);
        EVENTS.with(|events| *events.borrow_mut() = None);
    });
    if ready_receiver.recv_timeout(std::time::Duration::from_secs(2)).ok()? {
        Some(receiver)
    } else {
        None
    }
}
