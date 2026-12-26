#include "reload.h"
#include "compiler/compiler.h"
#include "vm/machine.h"
#include <atomic>
#include <chrono>
#include <thread>
#include <windows.h>

namespace ef {
struct ScriptReload::Job {
    enum Phase { Preparing, Prepared, Error, Retire, Done };
    std::filesystem::path mods;
    Build build;
    Scripts next;
    std::optional<script::Machine::LegacyValues> legacy;
    std::atomic<Phase> phase{Preparing};
    std::jthread worker;

    explicit Job(const std::filesystem::path &path) : mods(std::filesystem::absolute(path)),
        worker([this](std::stop_token stop){run(stop);}) {}

    void run(std::stop_token stop) {
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
        auto result=Error;
        try {
            const auto start=std::chrono::steady_clock::now();
            if (std::filesystem::is_directory(mods)) {
                script::Compiler(next.impl->program).load(mods,stop);
                if (!stop.stop_requested()) {
                    build.shaders=next.compute_files();
                    legacy=next.impl->preload_legacy(mods.parent_path());
                    build.backgroundMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
                    result=Prepared;
                }
            }
        } catch (...) {}
        // The ready state transfers exclusive access to the frame thread.
        // It either swaps VMs or declines the result, then returns ownership.
        auto expected=Preparing;
        if (phase.compare_exchange_strong(expected,result)) phase.wait(result);
        next.impl.reset();
        phase.store(Done);
    }

    void retire() {
        worker.request_stop();
        auto status=phase.load();
        while (status!=Done && status!=Retire && !phase.compare_exchange_weak(status,Retire)) {}
        phase.notify_one();
    }
    ~Job() {retire();} // worker joins before any of the above fields are destroyed
};

ScriptReload::ScriptReload()=default;
ScriptReload::~ScriptReload()=default;

ScriptReload::Status ScriptReload::poll(const std::filesystem::path &mods,bool request) {
    if (request) {
        // Coalesce another F10 into the latest request. Never publish an
        // older result after the user has asked to reload newer files.
        pending=true;
        discard();
    }
    if (job) {
        switch (job->phase.load()) {
        case Job::Prepared:return Status::Ready;
        case Job::Error:discard();return Status::Failed;
        case Job::Done:job.reset();break;
        default:return Status::Working;
        }
    }
    if (!pending) return Status::Idle;
    pending=false;
    try {job=std::make_unique<Job>(mods);}
    catch (...) {return Status::Failed;}
    return Status::Working;
}

bool ScriptReload::activate(Scripts &current,Build &build) {
    if (!job || job->phase.load()!=Job::Prepared) return false;
    try {
        auto &next=job->next.impl;
        next->dispatch=current.impl->dispatch;
        next->options=read_options(job->mods.parent_path(),current.impl->options);
        // Read persistent values after the last frame's writes, not when
        // the background scan began. Only this thread may dispatch commands.
        next->initialize(job->mods.parent_path(),job->legacy?&*job->legacy:nullptr);
        next->inherit_animations(*current.impl);
        job->build.rulesChanged=next->program.patches!=current.impl->program.patches;
        build=std::move(job->build);
        current.impl.swap(next);
    } catch (...) {discard();return false;}
    discard();
    return true;
}

void ScriptReload::discard() {if (job) job->retire();}
void ScriptReload::close() {pending=false;job.reset();}
}
