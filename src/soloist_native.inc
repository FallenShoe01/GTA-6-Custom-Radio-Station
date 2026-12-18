// Check once on startup. The worker verifies the process tree again before touching any session.
static bool spotifast_running() {
    DWORD session=0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) return false;
    HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot==INVALID_HANDLE_VALUE) return false;
    bool found=false;
    PROCESSENTRY32W pe{};
    pe.dwSize=sizeof pe;
    for (BOOL ok=Process32FirstW(snapshot,&pe); ok; ok=Process32NextW(snapshot,&pe)) {
        if (_wcsicmp(pe.szExeFile,L"spotifast.exe")) continue;
        DWORD other=0;
        if (ProcessIdToSessionId(pe.th32ProcessID,&other) && session==other) {
            found=true;
            break;
        }
    }
    CloseHandle(snapshot);
    return found;
}

static void start_soloist_worker(const std::wstring& dir, const std::wstring& mdir) {
    if (!spotifast_running()) return;
    if (GetFileAttributesW((mdir+L"\\gta6-custom-radio-soloist.asi").c_str()) != INVALID_FILE_ATTRIBUTES) {
        logf("custom-radio: separate Soloist add-on present. Skipping the bundled worker.");
        return;
    }
    const auto program=dir+L"\\Soloist.Native.exe";
    STARTUPINFOW startup{};
    startup.cb=sizeof startup;
    PROCESS_INFORMATION proc{};
    if(!CreateProcessW(program.c_str(),nullptr,nullptr,nullptr,FALSE,CREATE_NO_WINDOW,
                       nullptr,dir.c_str(),&startup,&proc)) {
        logf("custom-radio: Soloist worker unavailable (%lu). Check the Soloist worker installation.",GetLastError());
        return;
    }
    CloseHandle(proc.hThread);
    CloseHandle(proc.hProcess);
    logf("custom-radio: started bundled Soloist worker");
}

// Signal only an accepted change. The worker reads radio.ini off the game thread.
// Restore preference changes must never trigger a new volume write.
static void notify_soloist(bool level) {
    const auto name=std::wstring(level ? L"Local\\CustomRadio.Soloist.Level." :
        L"Local\\CustomRadio.Soloist.Restore.")+std::to_wstring(GetCurrentProcessId());
    if(HANDLE event=OpenEventW(EVENT_MODIFY_STATE,FALSE,name.c_str())) {
        SetEvent(event);
        CloseHandle(event);
    } else logf("custom-radio: Soloist setting saved for next launch (worker inactive)");
}
