"""Run a bounded native call in the verified game process."""

import ctypes as C
from ctypes import wintypes as W
import struct

from live import api, close_handle, kernel, open_process


DOMAIN_GET = 0x2784E0
THREAD_ATTACH = 0x2791E0
THREAD_DETACH = 0x279200
MAIN_THREAD = 0x279C00
OBJECT_NEW = 0x278C50
THREAD_CLASS_SLOT = 0x5FD60A0
UNITY_CONTEXT_CLASS_SLOT = 0x5FF27F0
SEND_CALLBACK_CLASS_SLOT = 0x5FBA470
UNITY_SEND = 0x51C95F0

allocate = api(kernel, "VirtualAllocEx", C.c_void_p, W.HANDLE, C.c_void_p, C.c_size_t, W.DWORD, W.DWORD)
protect = api(kernel, "VirtualProtectEx", W.BOOL, W.HANDLE, C.c_void_p, C.c_size_t, W.DWORD, C.POINTER(W.DWORD))
release = api(kernel, "VirtualFreeEx", W.BOOL, W.HANDLE, C.c_void_p, C.c_size_t, W.DWORD)
flush = api(kernel, "FlushInstructionCache", W.BOOL, W.HANDLE, C.c_void_p, C.c_size_t)
start = api(kernel, "CreateRemoteThread", W.HANDLE, W.HANDLE, C.c_void_p, C.c_size_t,
            C.c_void_p, C.c_void_p, W.DWORD, C.POINTER(W.DWORD))
wait = api(kernel, "WaitForSingleObject", W.DWORD, W.HANDLE, W.DWORD)
exit_code = api(kernel, "GetExitCodeThread", W.BOOL, W.HANDLE, C.POINTER(W.DWORD))


def unity_send_routine(callback):
    """Wrap a game callback with UnitySynchronizationContext.Send on this build."""
    code = bytearray()
    labels = {}
    jumps = []

    def emit(encoded):
        code.extend(bytes.fromhex(encoded))

    def relative(opcode, target):
        emit(opcode)
        jumps.append((len(code), target))
        code.extend(bytes(4))

    emit("53 56 57 48 83 EC 20 48 89 CB FF 13 48 85 C0")  # Find the IL2CPP domain.
    relative("0F 84", "unavailable")
    emit("48 89 C1 FF 53 08 48 89 C6 48 85 C0")  # Attach only the work thread.
    relative("0F 84", "unavailable")
    emit("FF 53 18 48 85 C0")  # Main managed thread.
    relative("0F 84", "detach")
    emit("48 8B 53 20 48 39 10")
    relative("0F 85", "detach")
    emit("48 8B 40 30 48 85 C0")  # Thread.m_ExecutionContext.
    relative("0F 84", "detach")
    emit("48 8B 78 18 48 85 FF")  # ExecutionContext._syncContextNoFlow.
    relative("0F 84", "detach")
    emit("48 8B 53 28 48 39 17")
    relative("0F 85", "detach")
    emit("48 8B 4B 30 FF 53 38 48 85 C0")  # Allocate a genuine SendOrPostCallback.
    relative("0F 84", "detach")
    relative("48 8D 15", "invoke")
    # WorkRequest.Invoke uses the delegate's invoke_impl and IntPtr method_code.
    # The callback uses method_code as a native pointer, not a managed object.
    emit("48 89 50 10 48 89 50 18 48 89 58 40 48 89 F9 48 89 C2 45 31 C0 45 31 C9 FF 53 40")
    labels["detach"] = len(code)
    emit("48 89 F1 FF 53 10 8B 43 48 48 83 C4 20 5F 5E 5B C3")
    labels["unavailable"] = len(code)
    emit("B8 03 00 00 00 48 83 C4 20 5F 5E 5B C3")
    labels["invoke"] = len(code)
    emit("53 48 83 EC 20 48 89 CB 31 C0 BA 01 00 00 00 F0 0F B1 53 4C")
    relative("0F 85", "invoke_return")
    emit("48 8D 49 50")
    relative("E8", "callback")
    emit("89 43 48")
    labels["invoke_return"] = len(code)
    emit("48 83 C4 20 5B C3")
    labels["callback"] = len(code)
    code.extend(callback)
    for offset, target in jumps:
        struct.pack_into("<i", code, offset, labels[target] - offset - 4)
    return bytes(code)


class RemoteRoutine:
    def __init__(self, game):
        self.game = game
        self.pending = None

    def execute_on_main(self, routine, context, *, reply=None):
        # Any timed-out request is cancelled before letting a fresh one start.
        if self.pending and wait(self.pending[1], 0) != 0:
            raise ValueError("游戏主线程尚未恢复，下一轮再检查。")
        self.finish_pending()
        game = self.game
        thread_class, unity_class, callback_class = (game.pointer(game.base + slot) for slot in (
            THREAD_CLASS_SLOT, UNITY_CONTEXT_CLASS_SLOT, SEND_CALLBACK_CLASS_SLOT))
        if not (thread_class and unity_class and callback_class):
            raise ValueError("游戏主线程尚未就绪，下轮再试。")
        header = struct.pack("<9QI4x",
                             *(game.base + rva for rva in (DOMAIN_GET, THREAD_ATTACH, THREAD_DETACH, MAIN_THREAD)),
                             thread_class, unity_class, callback_class, game.base + OBJECT_NEW,
                             game.base + UNITY_SEND, 3)
        readback = (len(header) + reply[0], reply[1]) if reply else None
        result = self.execute(unity_send_routine(routine), header + context, cancel_offset=0x4C,
                              reply=readback)
        if (result[0] if reply else result) == 3:
            raise ValueError("游戏主线程暂不可用，下轮再试。")
        return result

    def finish_pending(self):
        if not self.pending:
            return False
        handle, thread, code_page, data_page = self.pending
        if wait(thread, 0) != 0:
            raise ValueError("上一次游戏操作仍在运行，请稍后重试。")
        self.pending = None
        close_handle(thread)
        release(handle, code_page, 0, 0x8000)
        release(handle, data_page, 0, 0x8000)
        close_handle(handle)
        return True

    def close(self):
        if not self.pending:
            return
        handle, thread, _, _ = self.pending
        if wait(thread, 0) == 0:
            self.finish_pending()
            return
        # A Unity callback can still reference its code and data after a timeout.
        # Keep those pages in the game until it exits, but release our handles.
        self.pending = None
        close_handle(thread)
        close_handle(handle)

    def execute(self, routine, context, *, cancel_offset=None, reply=None):
        if self.finish_pending():
            raise ValueError("上一次游戏操作已结束，请先核对结果再操作。")
        game = self.game
        handle = open_process(0x043A, False, game.pid)
        if not handle:
            raise C.WinError(C.get_last_error())
        code_page = data_page = thread = None
        try:
            code_page = allocate(handle, None, len(routine), 0x3000, 0x04)
            data_page = allocate(handle, None, len(context), 0x3000, 0x04)
            if not code_page or not data_page:
                raise C.WinError(C.get_last_error())
            game.write(code_page, routine)
            game.write(data_page, context)
            previous = W.DWORD()
            if not protect(handle, code_page, len(routine), 0x20, C.byref(previous)):
                raise C.WinError(C.get_last_error())
            if not flush(handle, code_page, len(routine)):
                raise C.WinError(C.get_last_error())
            thread = start(handle, None, 0, code_page, data_page, 0, None)
            if not thread:
                raise C.WinError(C.get_last_error())
            if wait(thread, 4000) != 0:
                self.pending = handle, thread, code_page, data_page
                if cancel_offset is not None:
                    game.write(data_page + cancel_offset, struct.pack("<I", 2))
                    raise ValueError("游戏主线程尚未处理请求，本轮已取消，恢复运行后重试。")
                raise ValueError("等待游戏处理超时，请稍后核对结果。")
            result = W.DWORD()
            if not exit_code(thread, C.byref(result)):
                raise C.WinError(C.get_last_error())
            return (result.value, game.read(data_page + reply[0], reply[1])) if reply else result.value
        finally:
            if not self.pending:
                if thread:
                    close_handle(thread)
                if code_page:
                    release(handle, code_page, 0, 0x8000)
                if data_page:
                    release(handle, data_page, 0, 0x8000)
                close_handle(handle)
