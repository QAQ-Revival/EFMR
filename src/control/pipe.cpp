#include "pipe.h"
#include <sddl.h>
#include <array>
#include <chrono>
#include <utility>

namespace ef::control {
namespace {
// Bytes of an oversized request discarded before the client is dropped.
constexpr size_t MaxDrain=size_t(1)<<20;

// Full access for SYSTEM, the game's own user and, when the game runs
// elevated, elevated administrators. A mandatory label at the game's own
// integrity level keeps out lower-integrity processes of the same user.
std::wstring descriptor() {
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)) return {};
    alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER)+SECURITY_MAX_SID_SIZE];
    alignas(TOKEN_MANDATORY_LABEL) BYTE label[sizeof(TOKEN_MANDATORY_LABEL)+SECURITY_MAX_SID_SIZE];
    DWORD size=0;
    const bool known=GetTokenInformation(token,TokenUser,user,sizeof user,&size) &&
                     GetTokenInformation(token,TokenIntegrityLevel,label,sizeof label,&size);
    CloseHandle(token);
    if (!known) return {};
    wchar_t *sid{};
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(user)->User.Sid,&sid)) return {};
    std::wstring text=L"D:P(A;;GA;;;SY)(A;;GA;;;";
    text+=sid;
    text+=L")";
    LocalFree(sid);
    const auto integrity=reinterpret_cast<TOKEN_MANDATORY_LABEL *>(label)->Label.Sid;
    const DWORD rid=*GetSidSubAuthority(integrity,DWORD(*GetSidSubAuthorityCount(integrity))-1);
    if (rid>=SECURITY_MANDATORY_HIGH_RID) text+=L"(A;;GA;;;BA)";
    text+=L"S:(ML;;NWNR;;;";
    text+=rid>=SECURITY_MANDATORY_SYSTEM_RID?L"SI":rid>=SECURITY_MANDATORY_HIGH_RID?L"HI":
          rid>=SECURITY_MANDATORY_MEDIUM_RID?L"ME":L"LW";
    text+=L")";
    return text;
}
}

Server::~Server() {stop();}

std::wstring Server::default_name() {
    return L"\\\\.\\pipe\\EFMR.Control."+std::to_wstring(GetCurrentProcessId());
}

DWORD Server::start(const std::wstring &name,std::string version,Timeouts timeouts) {
    if (worker.joinable()) return ERROR_ALREADY_INITIALIZED;
    build=std::move(version);
    limits=timeouts;
    const auto sddl=descriptor();
    PSECURITY_DESCRIPTOR sd{};
    if (sddl.empty() || !ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(),SDDL_REVISION_1,&sd,nullptr)) {
        const DWORD error=GetLastError();
        return error?error:ERROR_INVALID_SECURITY_DESCR;
    }
    SECURITY_ATTRIBUTES attributes{sizeof attributes,sd,FALSE};
    // A name that another process created first is refused, so a squatter
    // cannot pose as the game.
    pipe=CreateNamedPipeW(name.c_str(),PIPE_ACCESS_DUPLEX|FILE_FLAG_OVERLAPPED|FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE|PIPE_READMODE_MESSAGE|PIPE_WAIT|PIPE_REJECT_REMOTE_CLIENTS,1,65536,DWORD(MaxRequest+1),0,&attributes);
    DWORD error=pipe==INVALID_HANDLE_VALUE?GetLastError():ERROR_SUCCESS;
    LocalFree(sd);
    if (!error) {
        io=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        quit=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        if (!io || !quit) error=GetLastError();
    }
    if (!error) {
        {std::lock_guard hold(lock);stopping=false;}
        try {worker=std::thread([this]{run();});}
        catch (...) {error=ERROR_NOT_ENOUGH_MEMORY;}
    }
    if (error) stop();
    return error;
}

void Server::stop() {
    if (worker.joinable()) {
        {std::lock_guard hold(lock);stopping=true;}
        changed.notify_all();
        SetEvent(quit);
        worker.join();
    }
    if (pipe!=INVALID_HANDLE_VALUE) CloseHandle(pipe);
    if (io) CloseHandle(io);
    if (quit) CloseHandle(quit);
    pipe=INVALID_HANDLE_VALUE;
    io=quit=nullptr;
}

void Server::run() {
    while (WaitForSingleObject(quit,0)==WAIT_TIMEOUT) {
        if (connect()) serve();
        else if (WaitForSingleObject(quit,100)!=WAIT_TIMEOUT) break;
        DisconnectNamedPipe(pipe);
    }
}

// Waits for one overlapped operation. On timeout or stop it is cancelled
// and has finished before this returns.
bool Server::wait(OVERLAPPED &overlapped,DWORD timeout) {
    const std::array<HANDLE,2> events{overlapped.hEvent,quit};
    if (WaitForMultipleObjects(2,events.data(),FALSE,timeout)==WAIT_OBJECT_0) return true;
    CancelIoEx(pipe,&overlapped);
    DWORD unused=0;
    GetOverlappedResult(pipe,&overlapped,&unused,TRUE);
    return false;
}

bool Server::connect() {
    OVERLAPPED overlapped{};
    overlapped.hEvent=io;
    if (ConnectNamedPipe(pipe,&overlapped)) return true;
    const DWORD error=GetLastError();
    if (error==ERROR_PIPE_CONNECTED) return true;
    if (error!=ERROR_IO_PENDING || !wait(overlapped,INFINITE)) return false;
    DWORD unused=0;
    return GetOverlappedResult(pipe,&overlapped,&unused,FALSE)!=0;
}

Server::Read Server::read(std::string &message) {
    message.clear();
    std::array<char,MaxRequest+1> buffer;
    bool tooLong=false;
    size_t drained=0;
    DWORD timeout=limits.idle;
    for (;;) {
        OVERLAPPED overlapped{};
        overlapped.hEvent=io;
        DWORD bytes=0;
        BOOL done=ReadFile(pipe,buffer.data(),DWORD(buffer.size()),&bytes,&overlapped);
        DWORD error=done?ERROR_SUCCESS:GetLastError();
        if (error==ERROR_IO_PENDING) {
            if (!wait(overlapped,timeout)) return Read::Closed;
            done=GetOverlappedResult(pipe,&overlapped,&bytes,FALSE);
            error=done?ERROR_SUCCESS:GetLastError();
        }
        if (error!=ERROR_SUCCESS && error!=ERROR_MORE_DATA) return Read::Closed;
        if (!tooLong && error==ERROR_SUCCESS) {
            if (bytes>MaxRequest) return Read::TooLong;
            message.assign(buffer.data(),bytes);
            return Read::Message;
        }
        // Discard the rest of an oversized message, which has already arrived.
        tooLong=true;
        drained+=buffer.size();
        if (drained>MaxDrain) return Read::Closed;
        if (error==ERROR_SUCCESS) return Read::TooLong;
        timeout=limits.write;
    }
}

bool Server::write(const std::string &reply) {
    OVERLAPPED overlapped{};
    overlapped.hEvent=io;
    DWORD bytes=0;
    BOOL done=WriteFile(pipe,reply.data(),DWORD(reply.size()),&bytes,&overlapped);
    if (!done && GetLastError()==ERROR_IO_PENDING) {
        if (!wait(overlapped,limits.write)) return false;
        done=GetOverlappedResult(pipe,&overlapped,&bytes,FALSE);
    }
    return done && bytes==reply.size();
}

void Server::serve() {
    std::string message;
    for (;;) {
        const auto got=read(message);
        if (got==Read::Closed) return;
        const auto reply=got==Read::TooLong?error_reply({},Error::TooLong):handle(message);
        if (!write(reply)) return;
    }
}

std::string Server::handle(std::string_view message) {
    const auto parsed=parse(message);
    const auto &request=parsed.request;
    if (parsed.error!=Error::None) return error_reply(request.id,parsed.error);
    const auto now=status();
    if (request.command==Command::Status) return status_reply(request.id,build,now);
    if (!now.ready) return error_reply(request.id,Error::NotReady);
    auto exchange=std::make_shared<Exchange>();
    exchange->request=request;
    std::unique_lock hold(lock);
    if (stopping) return error_reply(request.id,Error::Closing);
    queue.push_back(exchange);
    queued.store(true,std::memory_order_relaxed);
    const auto limit=std::chrono::milliseconds(request.command==Command::Reload?limits.reload:limits.reply);
    changed.wait_for(hold,limit,[&]{return exchange->state==Exchange::State::Done || stopping;});
    if (exchange->state==Exchange::State::Done) return std::move(exchange->reply);
    // A request still queued never runs. One already running finishes,
    // but its reply is lost.
    exchange->state=Exchange::State::Abandoned;
    std::erase(queue,exchange);
    queued.store(!queue.empty(),std::memory_order_relaxed);
    return error_reply(request.id,stopping?Error::Closing:Error::Timeout);
}

std::vector<std::shared_ptr<Exchange>> Server::take() {
    std::lock_guard hold(lock);
    queued.store(false,std::memory_order_relaxed);
    return std::exchange(queue,{});
}

bool Server::begin(Exchange &exchange) {
    std::lock_guard hold(lock);
    if (exchange.state!=Exchange::State::Queued) return false;
    exchange.state=Exchange::State::Running;
    return true;
}

void Server::complete(Exchange &exchange,std::string reply) {
    {
        std::lock_guard hold(lock);
        if (exchange.state==Exchange::State::Abandoned || exchange.state==Exchange::State::Done) return;
        exchange.reply=std::move(reply);
        exchange.state=Exchange::State::Done;
    }
    changed.notify_all();
}

void Server::publish(const Status &status) {
    std::lock_guard hold(lock);
    current=status;
}

Status Server::status() const {
    std::lock_guard hold(lock);
    return current;
}
}
