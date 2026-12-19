#pragma once
#include "protocol.h"
#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

namespace ef::control {
// One request handed to the frame thread. The pipe thread waits for its reply.
struct Exchange {
    enum class State : uint8_t { Queued, Running, Done, Abandoned };
    Request request;
    std::string reply;
    State state=State::Queued;
};

struct Timeouts {
    DWORD idle=30000;     // a connected client sends nothing
    DWORD reply=10000;    // the frame thread has not answered
    DWORD reload=120000;  // a reload has not settled
    DWORD write=5000;     // the client does not read its reply
};

// The manager control pipe: one local client at a time, one message per
// request and reply. Its own thread reads, answers status and waits for the
// frame thread, which applies every other request between two frames.
class Server {
public:
    Server()=default;
    Server(const Server &)=delete;
    Server &operator=(const Server &)=delete;
    ~Server();
    // Creates the pipe on the calling thread and starts serving. Returns
    // zero or the Win32 error, ERROR_ACCESS_DENIED or ERROR_PIPE_BUSY if the name is taken.
    DWORD start(const std::wstring &name,std::string version,Timeouts timeouts={});
    void stop();
    // \\.\pipe\EFMR.Control.<process id>
    static std::wstring default_name();
    const std::string &version() const {return build;}

    // Frame thread. A single relaxed load while no request waits.
    bool waiting() const {return queued.load(std::memory_order_relaxed);}
    std::vector<std::shared_ptr<Exchange>> take();
    // False if the pipe thread has given up on the request.
    bool begin(Exchange &exchange);
    void complete(Exchange &exchange,std::string reply);
    void publish(const Status &status);
    Status status() const;
private:
    enum class Read { Message, TooLong, Closed };
    void run();
    bool connect();
    void serve();
    bool wait(OVERLAPPED &overlapped,DWORD timeout);
    Read read(std::string &message);
    bool write(const std::string &reply);
    std::string handle(std::string_view message);

    HANDLE pipe=INVALID_HANDLE_VALUE,io{},quit{};
    std::thread worker;
    std::atomic<bool> queued{};
    mutable std::mutex lock;
    std::condition_variable changed;
    std::vector<std::shared_ptr<Exchange>> queue;
    Status current;
    std::string build;
    Timeouts limits;
    bool stopping{};
};
}
