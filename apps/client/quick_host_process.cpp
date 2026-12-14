#include "quick_host_process.hpp"
#include "quick_host_digest.hpp"
#include "player_data.hpp"

#include <wintrust.h>
#include <softpub.h>
#include <wincrypt.h>

#include <array>
#include <atomic>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace aimval {
namespace {

struct HandleGuard {
    HANDLE handle{nullptr};
    ~HandleGuard()
    {
        if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    }
    HandleGuard() = default;
    explicit HandleGuard(HANDLE h) : handle(h) {}
    HandleGuard(const HandleGuard&) = delete;
    HandleGuard& operator=(const HandleGuard&) = delete;
    void reset()
    {
        if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
        handle = nullptr;
    }
    HANDLE release()
    {
        HANDLE h = handle;
        handle = nullptr;
        return h;
    }
};

struct SidGuard {
    PSID sid{nullptr};
    ~SidGuard()
    {
        if (sid) FreeSid(sid);
    }
};

LONG verify_authenticode(const std::filesystem::path& path)
{
    WINTRUST_FILE_INFO file_info{};
    file_info.cbStruct = sizeof(file_info);
    const std::wstring wpath = path.wstring();
    file_info.pcwszFilePath = wpath.c_str();

    WINTRUST_DATA trust_data{};
    trust_data.cbStruct = sizeof(trust_data);
    trust_data.dwUIChoice = WTD_UI_NONE;
    trust_data.fdwRevocationChecks = WTD_REVOKE_NONE;
    trust_data.dwUnionChoice = WTD_CHOICE_FILE;
    trust_data.pFile = &file_info;
    trust_data.dwStateAction = WTD_STATEACTION_VERIFY;
    trust_data.dwProvFlags = WTD_SAFER_FLAG;

    GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG status = WinVerifyTrust(nullptr, &policy, &trust_data);

    trust_data.dwStateAction = WTD_STATEACTION_CLOSE;
    (void)WinVerifyTrust(nullptr, &policy, &trust_data);
    return status;
}

std::vector<BYTE> signer_thumbprint(const std::filesystem::path& path)
{
    HCERTSTORE store = nullptr;
    HCRYPTMSG msg = nullptr;
    const std::wstring wpath = path.wstring();
    if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE, wpath.c_str(),
                          CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
                          CERT_QUERY_FORMAT_FLAG_BINARY, 0, nullptr, nullptr, nullptr,
                          &store, &msg, nullptr)) {
        return {};
    }
    struct StoreMsgGuard {
        HCERTSTORE s;
        HCRYPTMSG m;
        ~StoreMsgGuard()
        {
            if (m) CryptMsgClose(m);
            if (s) CertCloseStore(s, 0);
        }
    } guard{store, msg};

    DWORD signer_size = 0;
    if (!CryptMsgGetParam(msg, CMSG_SIGNER_INFO_PARAM, 0, nullptr, &signer_size) ||
        signer_size == 0) {
        return {};
    }
    std::vector<BYTE> signer_buf(signer_size);
    if (!CryptMsgGetParam(msg, CMSG_SIGNER_INFO_PARAM, 0, signer_buf.data(), &signer_size)) {
        return {};
    }
    const auto* signer = reinterpret_cast<const CMSG_SIGNER_INFO*>(signer_buf.data());
    CERT_INFO cert_info{};
    cert_info.Issuer = signer->Issuer;
    cert_info.SerialNumber = signer->SerialNumber;
    PCCERT_CONTEXT cert = CertFindCertificateInStore(
        store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0, CERT_FIND_SUBJECT_CERT, &cert_info, nullptr);
    if (!cert) return {};
    struct CertGuard {
        PCCERT_CONTEXT c;
        ~CertGuard() { CertFreeCertificateContext(c); }
    } cert_guard{cert};

    DWORD hash_size = 0;
    if (!CertGetCertificateContextProperty(cert, CERT_HASH_PROP_ID, nullptr, &hash_size) ||
        hash_size == 0) {
        return {};
    }
    std::vector<BYTE> hash(hash_size);
    if (!CertGetCertificateContextProperty(cert, CERT_HASH_PROP_ID, hash.data(), &hash_size)) {
        return {};
    }
    hash.resize(hash_size);
    return hash;
}

std::filesystem::path current_executable_path()
{
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) throw std::runtime_error("Could not query current executable path");
        if (len < buf.size() - 1) {
            buf.resize(len);
            return std::filesystem::path(buf);
        }
        buf.resize(buf.size() * 2);
    }
}

std::vector<wchar_t> build_minimal_environment()
{
    wchar_t win_dir[MAX_PATH]{};
    const UINT len = GetSystemWindowsDirectoryW(win_dir, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        throw std::runtime_error("Could not query Windows directory");
    }
    const std::wstring wdir(win_dir, len);
    std::wstring block;
    block += L"SystemRoot=" + wdir + L'\0';
    block += L"WINDIR=" + wdir + L'\0';
    block.push_back(L'\0');
    return {block.begin(), block.end()};
}

} // namespace

void verify_quick_host_binary(const std::filesystem::path& child_exe)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(child_exe, ec)) {
        throw std::runtime_error("Quick Host helper binary is missing");
    }
    const auto self_exe = current_executable_path();
    const LONG self_trust = verify_authenticode(self_exe);
    const LONG child_trust = verify_authenticode(child_exe);

    if (self_trust == ERROR_SUCCESS) {
        if (child_trust != ERROR_SUCCESS) {
            throw std::runtime_error("Quick Host helper signature verification failed");
        }
        const auto self_fp = signer_thumbprint(self_exe);
        const auto child_fp = signer_thumbprint(child_exe);
        if (self_fp.empty() || self_fp != child_fp) {
            throw std::runtime_error("Quick Host helper signer mismatch");
        }
        return;
    }

    if (self_trust == static_cast<LONG>(TRUST_E_NOSIGNATURE)) {
        if (child_trust != static_cast<LONG>(TRUST_E_NOSIGNATURE) ||
            sha256_file(child_exe) != AV_QUICK_HOST_SHA256) {
            throw std::runtime_error("Quick Host helper has untrusted or invalid signature");
        }
        return;
    }

    throw std::runtime_error("Client binary signature check failed");
}

struct QuickHostChildProcess::Impl {
    HANDLE job{nullptr};
    HANDLE process{nullptr};
    HANDLE pipe_write{nullptr};
    HANDLE pipe_read{nullptr};
    DWORD pid{0};
    std::mutex write_mutex;
    std::atomic_bool closed{false};
    std::jthread reader;
    CloseHandler on_close;

    void close()
    {
        closed.store(true);
        {
            std::lock_guard lock(write_mutex);
            if (pipe_write && pipe_write != INVALID_HANDLE_VALUE) {
                CloseHandle(pipe_write);
                pipe_write = nullptr;
            }
        }
        if (process) {
            if (WaitForSingleObject(process, 250) == WAIT_TIMEOUT && job) {
                TerminateJobObject(job, 0);
                WaitForSingleObject(process, 2000);
            }
            CloseHandle(process);
            process = nullptr;
        } else if (job) {
            TerminateJobObject(job, 0);
        }
        if (job) {
            CloseHandle(job);
            job = nullptr;
        }
        if (reader.joinable() && std::this_thread::get_id() != reader.get_id()) {
            reader.join();
        }
        if (pipe_read && pipe_read != INVALID_HANDLE_VALUE) {
            CloseHandle(pipe_read);
            pipe_read = nullptr;
        }
    }

    ~Impl() { close(); }
};

QuickHostChildProcess::QuickHostChildProcess() = default;

QuickHostChildProcess::~QuickHostChildProcess() { close(); }

void QuickHostChildProcess::launch(const std::filesystem::path& child_exe,
                                   const std::filesystem::path& working_dir,
                                   FrameHandler on_frame,
                                   CloseHandler on_close)
{
    close();
    HandleGuard image(CreateFileW(child_exe.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (image.handle == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot open Quick Host helper");
    verify_quick_host_binary(child_exe);

    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE raw_child_read = nullptr;
    HANDLE raw_parent_write = nullptr;
    HANDLE raw_parent_read = nullptr;
    HANDLE raw_child_write = nullptr;
    if (!CreatePipe(&raw_child_read, &raw_parent_write, &sa, 65536)) {
        throw std::runtime_error("Could not create Quick Host input pipe");
    }
    HandleGuard child_read(raw_child_read);
    HandleGuard parent_write(raw_parent_write);

    if (!CreatePipe(&raw_parent_read, &raw_child_write, &sa, 65536)) {
        throw std::runtime_error("Could not create Quick Host output pipe");
    }
    HandleGuard parent_read(raw_parent_read);
    HandleGuard child_write(raw_child_write);

    if (!SetHandleInformation(parent_write.handle, HANDLE_FLAG_INHERIT, 0) ||
        !SetHandleInformation(parent_read.handle, HANDLE_FLAG_INHERIT, 0)) {
        throw std::runtime_error("Could not secure Quick Host pipe inheritance");
    }

    HANDLE raw_self_token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ADJUST_DEFAULT | TOKEN_ASSIGN_PRIMARY,
                          &raw_self_token)) {
        throw std::runtime_error("Could not open process token for Quick Host isolation");
    }
    HandleGuard self_token(raw_self_token);

    HANDLE raw_restricted_token = nullptr;
    if (!CreateRestrictedToken(self_token.handle, DISABLE_MAX_PRIVILEGE, 0, nullptr, 0, nullptr,
                               0, nullptr, &raw_restricted_token)) {
        throw std::runtime_error("Could not create restricted token for Quick Host");
    }
    HandleGuard restricted_token(raw_restricted_token);

    SidGuard low_sid;
    SID_IDENTIFIER_AUTHORITY ml_auth = SECURITY_MANDATORY_LABEL_AUTHORITY;
    if (!AllocateAndInitializeSid(&ml_auth, 1, SECURITY_MANDATORY_LOW_RID,
                                  0, 0, 0, 0, 0, 0, 0, &low_sid.sid)) {
        throw std::runtime_error("Could not allocate Low integrity SID");
    }
    const DWORD sid_len = GetLengthSid(low_sid.sid);
    std::vector<BYTE> tml_buf(sizeof(TOKEN_MANDATORY_LABEL) + sid_len);
    auto* tml = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(tml_buf.data());
    tml->Label.Attributes = SE_GROUP_INTEGRITY;
    tml->Label.Sid = low_sid.sid;
    if (!SetTokenInformation(restricted_token.handle, TokenIntegrityLevel, tml,
                             static_cast<DWORD>(tml_buf.size()))) {
        throw std::runtime_error("Could not set Low integrity level on Quick Host token");
    }

    HandleGuard job(CreateJobObjectW(nullptr, nullptr));
    if (!job.handle) {
        throw std::runtime_error("Could not create Quick Host job object");
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION job_limits{};
    job_limits.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
        JOB_OBJECT_LIMIT_ACTIVE_PROCESS |
        JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    job_limits.BasicLimitInformation.ActiveProcessLimit = 1;
    if (!SetInformationJobObject(job.handle, JobObjectExtendedLimitInformation,
                                 &job_limits, sizeof(job_limits))) {
        throw std::runtime_error("Could not configure Quick Host job limits");
    }
    // UI restrictions: block clipboard, display settings, atom/handle/system parameter access.
    JOBOBJECT_BASIC_UI_RESTRICTIONS ui_limits{};
    ui_limits.UIRestrictionsClass =
        JOB_OBJECT_UILIMIT_DISPLAYSETTINGS |
        JOB_OBJECT_UILIMIT_EXITWINDOWS |
        JOB_OBJECT_UILIMIT_GLOBALATOMS |
        JOB_OBJECT_UILIMIT_HANDLES |
        JOB_OBJECT_UILIMIT_READCLIPBOARD |
        JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS |
        JOB_OBJECT_UILIMIT_WRITECLIPBOARD;
    if (!SetInformationJobObject(job.handle, JobObjectBasicUIRestrictions,
                                 &ui_limits, sizeof(ui_limits))) {
        throw std::runtime_error("Could not configure Quick Host UI restrictions");
    }

    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(nullptr, 2, 0, &attr_size);
    std::vector<BYTE> attr_buf(attr_size);
    auto* attr_list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
    if (!InitializeProcThreadAttributeList(attr_list, 2, 0, &attr_size)) {
        throw std::runtime_error("Could not initialize Quick Host process attributes");
    }
    struct AttrGuard {
        LPPROC_THREAD_ATTRIBUTE_LIST list;
        ~AttrGuard() { DeleteProcThreadAttributeList(list); }
    } attr_guard{attr_list};

    std::array<HANDLE, 2> inherit_handles{child_read.handle, child_write.handle};
    if (!UpdateProcThreadAttribute(attr_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   inherit_handles.data(),
                                   inherit_handles.size() * sizeof(HANDLE), nullptr, nullptr)) {
        throw std::runtime_error("Could not restrict Quick Host inherited handles");
    }

    DWORD64 mitigation =
        PROCESS_CREATION_MITIGATION_POLICY_HEAP_TERMINATE_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_BOTTOM_UP_ASLR_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_HIGH_ENTROPY_ASLR_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_DEP_ENABLE |
        PROCESS_CREATION_MITIGATION_POLICY_DEP_ATL_THUNK_ENABLE |
        PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_REMOTE_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_LOW_LABEL_ALWAYS_ON;
    if (!UpdateProcThreadAttribute(attr_list, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY,
                                   &mitigation, sizeof(mitigation), nullptr, nullptr)) {
        throw std::runtime_error("Could not configure Quick Host mitigation policy");
    }

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = nullptr;
    si.StartupInfo.hStdOutput = nullptr;
    si.StartupInfo.hStdError = nullptr;
    si.lpAttributeList = attr_list;

    auto env_block = build_minimal_environment();
    const std::wstring exe_w = child_exe.wstring();
    std::wstring cmd_line = L"\"" + exe_w + L"\" --ipc " +
        std::to_wstring(reinterpret_cast<std::uintptr_t>(child_read.handle)) + L"," +
        std::to_wstring(reinterpret_cast<std::uintptr_t>(child_write.handle));
    const std::wstring work_w = working_dir.empty() ? std::wstring{} : working_dir.wstring();

    PROCESS_INFORMATION pi{};
    if (!CreateProcessAsUserW(
            restricted_token.handle,
            exe_w.c_str(),
            cmd_line.data(),
            nullptr,
            nullptr,
            TRUE,
            CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
            env_block.data(),
            work_w.empty() ? nullptr : work_w.c_str(),
            &si.StartupInfo,
            &pi)) {
        throw std::runtime_error("Could not launch isolated Quick Host process");
    }
    HandleGuard proc(pi.hProcess);
    HandleGuard thread(pi.hThread);

    // Close child pipe ends in parent immediately.
    child_read.reset();
    child_write.reset();

    if (!AssignProcessToJobObject(job.handle, proc.handle)) {
        TerminateProcess(proc.handle, 1);
        throw std::runtime_error("Could not assign Quick Host process to job object");
    }
    if (ResumeThread(thread.handle) == static_cast<DWORD>(-1)) {
        TerminateProcess(proc.handle, 1);
        throw std::runtime_error("Could not resume Quick Host process");
    }

    auto impl = std::make_unique<Impl>();
    impl->job = job.release();
    impl->process = proc.release();
    impl->pipe_write = parent_write.release();
    impl->pipe_read = parent_read.release();
    impl->pid = pi.dwProcessId;
    impl->on_close = std::move(on_close);
    impl->reader = std::jthread([raw = impl.get(), on_frame = std::move(on_frame)](std::stop_token) {
        while (!raw->closed.load()) {
            auto frame = quick_host::read_ipc_frame(raw->pipe_read);
            if (!frame) break;
            if (on_frame) on_frame(std::move(*frame));
        }
        raw->closed.store(true);
        if (raw->on_close) raw->on_close();
    });
    impl_ = std::move(impl);
}

bool QuickHostChildProcess::send(quick_host::MsgType type, std::string_view payload)
{
    if (!impl_ || impl_->closed.load()) return false;
    std::lock_guard lock(impl_->write_mutex);
    if (!impl_->pipe_write || impl_->pipe_write == INVALID_HANDLE_VALUE) return false;
    return quick_host::write_ipc_frame(impl_->pipe_write, type, payload);
}

bool QuickHostChildProcess::is_alive() const
{
    if (!impl_ || impl_->closed.load() || !impl_->process) return false;
    return WaitForSingleObject(impl_->process, 0) == WAIT_TIMEOUT;
}

DWORD QuickHostChildProcess::process_id() const { return impl_ ? impl_->pid : 0; }
DWORD QuickHostChildProcess::exit_code() const
{
    if (!impl_ || !impl_->process) return 0;
    DWORD code = 0;
    if (!GetExitCodeProcess(impl_->process, &code)) return 0;
    return code;
}
HANDLE QuickHostChildProcess::process_handle() const { return impl_ ? impl_->process : nullptr; }
HANDLE QuickHostChildProcess::job_handle() const { return impl_ ? impl_->job : nullptr; }

void QuickHostChildProcess::close()
{
    if (!impl_) return;
    impl_->close();
    impl_.reset();
}

} // namespace aimval
