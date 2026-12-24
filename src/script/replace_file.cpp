#include "replace_file.h"
#include <windows.h>

namespace ef {
bool replace_file(const std::filesystem::path &path,std::string_view bytes) {
    auto tmp=path;
    tmp+=".tmp";
    const HANDLE file=CreateFileW(tmp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (file==INVALID_HANDLE_VALUE) return false;
    DWORD written=0;
    const bool stored=WriteFile(file,bytes.data(),DWORD(bytes.size()),&written,nullptr) &&
        written==bytes.size() && FlushFileBuffers(file);
    CloseHandle(file);
    if (!stored) return false;
    // A just-closed file can remain briefly locked on Windows. Retry
    // only this rename, without sleeping or rewriting the contents.
    for (unsigned attempt=0;attempt<5;++attempt) {
        if (MoveFileExW(tmp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) return true;
        const auto error=GetLastError();
        if (error!=ERROR_ACCESS_DENIED && error!=ERROR_SHARING_VIOLATION && error!=ERROR_LOCK_VIOLATION) break;
    }
    return false;
}
}
