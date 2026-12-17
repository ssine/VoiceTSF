#pragma once

#include <windows.h>

namespace voice_tsf_poc {

// All pipe handles passed here must be opened with FILE_FLAG_OVERLAPPED.
// A cancelled operation must finish before its buffer/OVERLAPPED is destroyed.
inline bool FinishPipeIo(HANDLE pipe, OVERLAPPED &operation, HANDLE stop,
                         DWORD timeout, DWORD *transferred) {
    HANDLE events[] = {stop, operation.hEvent};
    const DWORD wait = WaitForMultipleObjects(2, events, FALSE, timeout);
    if (wait == WAIT_OBJECT_0 + 1) {
        return GetOverlappedResult(pipe, &operation, transferred, FALSE) != FALSE;
    }
    CancelIoEx(pipe, &operation);
    DWORD ignored = 0;
    GetOverlappedResult(pipe, &operation, &ignored, TRUE);
    SetLastError(wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : ERROR_OPERATION_ABORTED);
    return false;
}

inline bool PipeTransfer(HANDLE pipe, HANDLE stop, bool write, void *buffer,
                         DWORD size, DWORD *transferred, DWORD timeout) {
    *transferred = 0;
    if (WaitForSingleObject(stop, 0) != WAIT_TIMEOUT) {
        SetLastError(ERROR_OPERATION_ABORTED);
        return false;
    }
    OVERLAPPED operation = {};
    operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!operation.hEvent) return false;
    const BOOL immediate = write ? WriteFile(pipe, buffer, size, transferred, &operation)
                                 : ReadFile(pipe, buffer, size, transferred, &operation);
    bool ok = immediate != FALSE;
    if (!ok && GetLastError() == ERROR_IO_PENDING) {
        ok = FinishPipeIo(pipe, operation, stop, timeout, transferred);
    }
    const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(operation.hEvent);
    SetLastError(error);
    return ok;
}

inline bool PipeConnect(HANDLE pipe, HANDLE stop) {
    OVERLAPPED operation = {};
    operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!operation.hEvent) return false;
    bool ok = ConnectNamedPipe(pipe, &operation) != FALSE;
    if (!ok) {
        const DWORD error = GetLastError();
        if (error == ERROR_PIPE_CONNECTED) ok = true;
        else if (error == ERROR_IO_PENDING) {
            DWORD ignored = 0;
            ok = FinishPipeIo(pipe, operation, stop, INFINITE, &ignored);
        }
    }
    CloseHandle(operation.hEvent);
    return ok;
}

} // namespace voice_tsf_poc
