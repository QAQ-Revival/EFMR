#include "control.h"
#include "game/camera.h"
#include "game/squad_fx.h"
#include "uid/service.h"
#include "vulkan/runtime_state.h"

namespace ef::vk {
using control::Error;
namespace {
void reply(control::Exchange &exchange,std::string text) {rt->control.server.complete(exchange,std::move(text));}

control::Status current() {
    const auto &c=rt->control;
    const auto &stats=rt->scripts.stats();
    return {true,rt->mods.hidden(),rt->scripts.options().menuOnly,rt->scriptReload.active(),c.generation,
            uint32_t(stats.files),uint32_t(stats.nativeEntries),uint32_t(stats.fallbackPacks),c.failures};
}

void note(const control::Request &request,Error error) {
    if (!rt->diagnostics.controls) return;
    rt->log<<"Control "<<control::command_name(request.command)<<" request="<<request.id
           <<" result="<<(error==Error::None?std::string_view("ok"):control::error_name(error))<<'\n';
}
}

void start_control(const char *version) {
    if (const auto error=rt->control.server.start(control::Server::default_name(),version))
        rt->log<<"Control pipe unavailable error="<<error<<std::endl;
    else rt->log<<"Control pipe EFMR.Control."<<GetCurrentProcessId()<<std::endl;
}

bool take_control() {
    auto &c=rt->control;
    bool reload=false;
    const auto status=current();
    for (const auto &exchange:c.server.take()) {
        if (!c.server.begin(*exchange)) continue;
        const auto &request=exchange->request;
        if (const auto error=control::admit(request,status);error!=Error::None) {
            note(request,error);
            reply(*exchange,control::error_reply(request.id,error));
            continue;
        }
        switch (request.command) {
        case control::Command::Status:
            reply(*exchange,control::status_reply(request.id,c.server.version(),status));
            break;
        case control::Command::Diagnostics: {
            bool ok=false;
            try {ok=configure_diagnostics(request.diagnostics);} catch (...) {}
            reply(*exchange,ok?control::done_reply(request.id):control::error_reply(request.id,Error::Failed));
            break;
        }
        case control::Command::Reload:
            if (rt->diagnostics.controls) rt->log<<"Control reload request="<<request.id<<'\n';
            c.reloads.push_back(exchange);
            reload=true;
            break;
        case control::Command::Mods: {
            const bool changed=rt->mods.set(request.alternate,rt->log);
            note(request,Error::None);
            reply(*exchange,control::mods_reply(request.id,rt->mods.hidden(),changed));
            break;
        }
        case control::Command::Files: {
            try {
                reply(*exchange,control::files_reply(request.id,c.generation,request.target,rt->scripts.loaded_files()));
            } catch (...) {reply(*exchange,control::error_reply(request.id,Error::Failed));}
            break;
        }
        case control::Command::Hotkeys: {
            try {
                control::Hotkeys snapshot;
                rt->scripts.hotkeys(snapshot,{uid::hud_shortcut_enabled(),rt->mods.enabled(),squad::shortcut_enabled(),
                                              camera::published_settings(),rt->hunting.enabled(),
                                              rt->shortcuts.capture.code!=0,rt->shortcuts.skip.code!=0});
                snapshot.outline=squad::outline_shown();
                reply(*exchange,control::hotkeys_reply(request.id,c.generation,rt->mods.hidden(),snapshot));
            } catch (...) {reply(*exchange,control::error_reply(request.id,Error::Failed));}
            break;
        }
        case control::Command::Play:
        case control::Command::Pause:
        case control::Command::Speed: {
            const auto error=control::animate(rt->scripts,request);
            note(request,error);
            reply(*exchange,error==Error::None?control::done_reply(request.id):control::error_reply(request.id,error));
            break;
        }
        case control::Command::List: {
            control::Snapshot snapshot;
            try {
                rt->scripts.describe(snapshot);
                reply(*exchange,control::list_reply(request.id,c.generation,snapshot));
            } catch (...) {reply(*exchange,control::error_reply(request.id,Error::Failed));}
            break;
        }
        default:
            c.actions.push_back(exchange);
            break;
        }
    }
    return reload;
}

std::span<ControlAction> control_actions(bool hidden) {
    auto &c=rt->control;
    c.applied.clear();
    if (c.actions.empty()) return {};
    // A reload or the mods shortcut since admission also rejects them.
    std::erase_if(c.actions,[&](const auto &exchange) {
        const auto &request=exchange->request;
        const auto error=hidden?Error::ModsHidden:request.generation!=c.generation?Error::Stale:Error::None;
        if (error==Error::None) return false;
        note(request,error);
        reply(*exchange,control::error_reply(request.id,error));
        return true;
    });
    for (const auto &exchange:c.actions) c.applied.push_back(control::action(exchange->request));
    return c.applied;
}

void finish_control() {
    auto &c=rt->control;
    size_t kept=0;
    for (size_t i=0;i<c.actions.size();++i) {
        const auto outcome=i<c.applied.size()?c.applied[i].outcome:ControlAction::Pending;
        if (outcome==ControlAction::Pending) {
            if (kept!=i) c.actions[kept]=std::move(c.actions[i]);
            ++kept;
            continue;
        }
        auto &exchange=*c.actions[i];
        const auto error=control::outcome_error(outcome);
        note(exchange.request,error);
        reply(exchange,error==Error::None?control::done_reply(exchange.request.id):
                                          control::error_reply(exchange.request.id,error));
    }
    c.actions.resize(kept);
    c.applied.clear();
}

void control_loaded() {
    auto &c=rt->control;
    ++c.generation;
    c.failures=uint32_t(rt->scripts.failure_count());
}

void control_settled(control::Reload reload) {
    auto &c=rt->control;
    reload.generation=c.generation;
    std::string requests;
    for (const auto &exchange:c.reloads) {
        if (!requests.empty()) requests+=',';
        requests+=exchange->request.id;
    }
    rt->log<<control::settled_line(requests,reload)<<std::endl;
    for (const auto &exchange:c.reloads) reply(*exchange,control::reload_reply(exchange->request.id,reload));
    c.reloads.clear();
}

void publish_control() {
    auto &c=rt->control;
    const auto status=current();
    if (status==c.published) return;
    c.published=status;
    c.server.publish(status);
}

void close_control() {
    auto &c=rt->control;
    for (auto *list:{&c.reloads,&c.actions})
        for (const auto &exchange:*list) reply(*exchange,control::error_reply(exchange->request.id,Error::NotReady));
    c.reloads.clear();
    c.actions.clear();
    c.applied.clear();
    c.published={};
    c.server.publish(c.published);
}
}
