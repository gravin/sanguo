"""Run a bounded native call in the verified game process."""

import ctypes as C
from ctypes import wintypes as W

from live import api, close_handle, kernel, open_process


DOMAIN_GET = 0x2784E0
THREAD_ATTACH = 0x2791E0
THREAD_DETACH = 0x279200

allocate = api(kernel, "VirtualAllocEx", C.c_void_p, W.HANDLE, C.c_void_p, C.c_size_t, W.DWORD, W.DWORD)
protect = api(kernel, "VirtualProtectEx", W.BOOL, W.HANDLE, C.c_void_p, C.c_size_t, W.DWORD, C.POINTER(W.DWORD))
release = api(kernel, "VirtualFreeEx", W.BOOL, W.HANDLE, C.c_void_p, C.c_size_t, W.DWORD)
flush = api(kernel, "FlushInstructionCache", W.BOOL, W.HANDLE, C.c_void_p, C.c_size_t)
start = api(kernel, "CreateRemoteThread", W.HANDLE, W.HANDLE, C.c_void_p, C.c_size_t,
            C.c_void_p, C.c_void_p, W.DWORD, C.POINTER(W.DWORD))
wait = api(kernel, "WaitForSingleObject", W.DWORD, W.HANDLE, W.DWORD)
exit_code = api(kernel, "GetExitCodeThread", W.BOOL, W.HANDLE, C.POINTER(W.DWORD))


class RemoteRoutine:
    def __init__(self, game):
        self.game = game
        self.pending = None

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

    def execute(self, routine, context):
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
                raise ValueError("等待游戏处理超时，请稍后核对结果。")
            result = W.DWORD()
            if not exit_code(thread, C.byref(result)):
                raise C.WinError(C.get_last_error())
            return result.value
        finally:
            if not self.pending:
                if thread:
                    close_handle(thread)
                if code_page:
                    release(handle, code_page, 0, 0x8000)
                if data_page:
                    release(handle, data_page, 0, 0x8000)
                close_handle(handle)
