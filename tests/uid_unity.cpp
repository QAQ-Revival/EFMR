#include "uid/unity.h"
#include "uid/hud.h"
#include "uid/panels.h"
#include "script/scripts.h"
#include <algorithm>
#include <fstream>
#include <sstream>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace ef::uid;
#define CHECK(test) do { if (!(test)) { std::cerr<<__func__<<" failed at "<<__LINE__<<": "<<#test<<"\n";return false; } } while (0)

// Test objects have no text payload. Keep the game object, transform,
// renderer and text component distinct so incorrect receivers fail.
struct Node {
    std::u16string name;
    Node *parent{};
    Display display{23,false};
    bool active=true,alive=true;
    struct Part { Node *node; };
    Part go{this},transform{this},renderer{this},text{this};
};

// The UI camera uses the mask of the last entry in this list.
struct CameraManager {
    std::vector<std::string> configs;
    bool alive=true;
    unsigned calls{};
};

enum Type { None=0, Void=1, Boolean=2, Int=8, Float=12, String=14, Class=18 };
struct Method {
    const char *name;
    Type result,arg=None;
    bool stat=false;
    Type arg2=None;
};
struct Klass {
    const char *name;
    std::vector<Method> methods;
    Klass *parent{};
};

// Only the metadata used by discover() is modelled. GetComponent has a
// decoy overload, and the character limit belongs to a base class.
struct World {
    Klass classes[10]{
        {"Object",{{"get_name",String},{"op_Implicit",Boolean,Class,true}}},
        {"GameObject",{{"get_activeInHierarchy",Boolean},{"Find",Class,String,true},
                       {"GetComponent",Class,Class},{"GetComponent",Class,String},
                       {"get_activeSelf",Boolean},{"SetActive",Void,Boolean}}},
        {"Component",{{"get_gameObject",Class},{"get_transform",Class}}},
        {"Transform",{{"get_parent",Class}}},
        {"CanvasRenderer",{{"get_cull",Boolean},{"set_cull",Void,Boolean}}},
        {"Canvas",{{"SendWillRenderCanvases",Void,None,true}}},
        {"TMP_Text",{{"get_maxVisibleCharacters",Int},{"set_maxVisibleCharacters",Void,Int}}},
        {"TextMeshProUGUI",{{"get_canvasRenderer",Class},{"GenerateTextMesh",Void}},&classes[6]},
        {"CameraUtils",{{"get_cameraManager",Class,None,true}}},
        {"CameraManager",{{"AddUICamCullingMaskConfig",Boolean,String,false,Int},
                          {"AddUICamCullingMaskConfig",Boolean,String},
                          {"RemoveUICamCullingMaskConfig",Boolean,String}}}
    };
    UnityScene scene;
    CameraManager manager;
    bool yes=true,no=false;
    Object image=this, fault{};
    std::vector<Node *> open;
    std::map<Weak,Object> handles;
    std::string key;
    Weak last{};
    bool badCall{},refuseWatch{},ignoreWrite{};
    unsigned writes{},lookups{},released{};
    static inline World *current{};

    World() {
        current=this;
        auto &api=scene.api;
        api.domain_get_assemblies=[](Object domain,size_t *count)->Object*{
            *count=domain?1:0;
            return &current->image;
        };
        api.assembly_get_image=[](Object assembly){return assembly;};
        api.class_from_name=[](Object image,const char *ns,const char *name)->Object{
            if (image!=current) return nullptr;
            for (auto &c:current->classes) {
                const std::string_view type=c.name;
                std::string_view space=type=="TextMeshProUGUI"?"TMPro":
                                       type.starts_with("Camera")?"Beyond.Gameplay.View":"UnityEngine";
                if (space==ns && std::string_view(c.name)==name) return &c;
            }
            return nullptr;
        };
        api.class_get_parent=[](Object c)->Object{return static_cast<Klass *>(c)->parent;};
        api.class_get_methods=[](Object c,Object *iter)->Object{
            auto &all=static_cast<Klass *>(c)->methods;
            if (all.empty()) return nullptr;
            auto next=*iter?static_cast<Method *>(*iter)+1:all.data();
            if (next==all.data()+all.size()) return nullptr;
            return *iter=next;
        };
        api.method_get_name=[](Object m){return static_cast<Method *>(m)->name;};
        api.method_get_param_count=[](Object m)->uint32_t{
            auto &method=*static_cast<Method *>(m);
            return (method.arg!=None)+(method.arg2!=None);
        };
        api.method_get_param=[](Object m,uint32_t i)->Object{
            auto &method=*static_cast<Method *>(m);
            return i?&method.arg2:&method.arg;
        };
        api.method_get_return_type=[](Object m)->Object{return &static_cast<Method *>(m)->result;};
        api.method_get_flags=[](Object m,uint32_t *)->uint32_t{return static_cast<Method *>(m)->stat?0x10:0;};
        api.type_get_type=[](Object type)->int{return *static_cast<Type *>(type);};
        api.runtime_invoke=[](Object m,Object self,Object *args,Object *error){
            return current->invoke(m,self,args,error);
        };
        api.object_unbox=[](Object box){return box;};
        api.string_new=[](const char *value)->Object{current->key=value;return &current->key;};
        api.string_length=[](Object s)->int32_t{return int32_t(static_cast<std::u16string *>(s)->size());};
        api.string_chars=[](Object s){return static_cast<std::u16string *>(s)->c_str();};
        api.gchandle_new_weakref=[](Object object,bool resurrect)->Weak{
            if (current->refuseWatch || resurrect) return 0;
            current->handles[++current->last]=object;
            return current->last;
        };
        api.gchandle_get_target=[](Weak h)->Object{return current->handles.at(h);};
        api.gchandle_free=[](Weak h){
            if (!current->handles.erase(h)) current->badCall=true;
            ++current->released;
        };
    }
    ~World(){current=nullptr;}

    Object invoke(Object method,Object self,Object *args,Object *error) {
        if (method==fault) {*error=this;return nullptr;}
        const auto &m=scene.methods;
        if (method==m.find && !self && args && *args==&key) {
            ++lookups;
            for (auto p:open) {
                if (!p->alive || !p->active) continue;
                std::u16string path=p->name;
                if (key.find('/')!=key.npos)
                    for (auto q=p->parent;q;q=q->parent) path=q->name+u"/"+path;
                if (path==std::u16string(key.begin(),key.end())) return &p->go;
            }
            return nullptr;
        }
        if (method==m.alive && !self && args && *args)
            return &static_cast<Node::Part *>(*args)->node->alive;
        if (method==m.cameraManager && !self) {
            ++manager.calls;
            return manager.alive?&manager:nullptr;
        }
        if ((method==m.addUiMask || method==m.removeUiMask) && self==&manager && args && args[0]==&key) {
            ++manager.calls;
            auto &list=manager.configs;
            const auto found=std::find(list.begin(),list.end(),key);
            if (method==m.removeUiMask) {
                if (found==list.end()) return &no;
                list.erase(found);
                return &yes;
            }
            if (*static_cast<int *>(args[1])) {badCall=true;*error=this;return nullptr;}
            if (found!=list.end()) return &no;
            list.push_back(key);
            return &yes;
        }
        if (self) {
            auto &n=*static_cast<Node::Part *>(self)->node;
            if (method==m.activeSelf && self==&n.go) return &n.active;
            if (method==m.setActive && self==&n.go && args) {
                if (!ignoreWrite) n.active=*static_cast<bool *>(*args);
                ++writes;
                return nullptr;
            }
            if (method==m.component && self==&n.go && args && *args==&key && key=="TextMeshProUGUI")
                return &n.text;
            if (method==m.name && (self==&n.text || self==&n.transform)) return &n.name;
            if (method==m.parent && self==&n.transform) return n.parent?&n.parent->transform:nullptr;
            if (method==m.transform && self==&n.text) return &n.transform;
            if (method==m.gameObject && self==&n.text) return &n.go;
            if (method==m.active && self==&n.go) return &n.active;
            if (method==m.renderer && self==&n.text) return &n.renderer;
            if (method==m.limit && self==&n.text) return &n.display.limit;
            if (method==m.cull && self==&n.renderer) return &n.display.culled;
            if (method==m.setLimit && self==&n.text && args) {
                if (!ignoreWrite) n.display.limit=*static_cast<int *>(*args);
                ++writes;
                return nullptr;
            }
            if (method==m.setCull && self==&n.renderer && args) {
                if (!ignoreWrite) n.display.culled=*static_cast<bool *>(*args);
                ++writes;
                return nullptr;
            }
        }
        badCall=true;
        *error=this;
        return nullptr;
    }
};

#include "uid_hud.h"

bool discovery() {
    World w;
    auto &s=w.scene;
    CHECK(!s.discover(nullptr));
    CHECK(s.discover(&w));
    CHECK(s.methods.component==&w.classes[1].methods[3]);
    CHECK(s.methods.setLimit==&w.classes[6].methods[1]);
    w.classes[1].methods[1].stat=false; // Find(string) is optional.
    CHECK(s.discover(&w) && !s.methods.find && !s.find(Target::Card));
    Controller c;
    Node card{u"PlayerUidTxt"};
    c.frame(s,{4,4},1);
    CHECK(!c.controlled());
    c.before_mesh(s,&card.text);
    CHECK(c.controlled()==4 && card.display.culled);
    c.frame(s,{},2);
    CHECK(!card.display.culled && card.display.limit==23 && w.handles.empty());
    CHECK((c.observation()==Observation{0,0,4})); // Releasing to inherit.
    w.classes[6].methods[1].arg=Boolean;
    CHECK(!s.discover(&w));
    return true;
}

bool paths_and_restore() {
    World w;
    auto &s=w.scene;
    CHECK(s.discover(&w));
    Node ui{u"UINode"},root{u"UIRoot",&ui},panel{u"UIDPanelPanel",&root},main{u"Main",&panel};
    Node group{u"TextNode",&main},hud{u"Text",&group},ping{u"PingCon",&group},ms{u"Text",&ping};
    Node page{u"WatchPanel"},menu{u"ManagerNumber",&page},nickname{u"ManagerName",&page};
    Node profile{u"PersonalInfoNode"},card{u"PlayerUidTxt",&profile,{0,false}},name{u"NameText",&profile};
    Node avatar{u"AvatarPage"},other{u"Text",&avatar},wrong{u"ManagerNumber(Clone)",&avatar};
    Node misplaced{u"ManagerNumber",&ping},album{u"TextNode",&avatar},caption{u"Text",&album};
    CHECK(s.identify_object(&nickname.text)==Target::MenuName);
    CHECK(s.identify_object(&name.text)==Target::CardName);
    const auto nonTargets={&ms,&other,&wrong,&misplaced,&caption};
    for (auto *label:nonTargets)
        CHECK(s.identify_object(&label->text)==Target::Other);
    Node longName{std::u16string(49,u'X')},unknown{u"PlayerUidTxt",&longName};
    CHECK(s.identify_object(&unknown.text)==Target::Other);
    Node ancestor{u"PingCon"};
    ui.parent=&ancestor;
    CHECK(s.identify_object(&hud.text)==Target::Other);
    ui.parent=nullptr;
    // Already opened pages must be found before their next mesh update.
    w.open={&ms,&other,&hud,&menu,&card};
    Controller c;
    c.frame(s,{},1);
    CHECK(!w.lookups && !w.writes);
    c.frame(s,{7,7},2);
    CHECK(c.controlled()==7 && w.lookups==3 && w.handles.size()==3);
    CHECK(hud.display.limit==0 && menu.display.limit==0 && card.display.culled);
    const auto changed=w.writes;
    for (auto *label:nonTargets) c.before_mesh(s,&label->text);
    CHECK(w.writes==changed && w.handles.size()==3);
    menu.display={71,false};
    menu.name=u"ManagerName";
    c.before_mesh(s,&menu.text);
    CHECK(c.controlled()==5 && menu.display.limit==71 && !menu.display.culled);
    hud.display.limit=41;
    c.before_mesh(s,&hud.text);
    c.frame(s,{7,0},3);
    CHECK(hud.display.limit==41 && !hud.display.culled);
    CHECK(card.display.limit==0 && !card.display.culled);
    CHECK((c.observation()==Observation{5,0,1}));
    c.frame(s,{},4);
    CHECK(!c.tracking() && w.handles.empty() && w.released==3 && !w.badCall);
    return true;
}

bool names_and_reuse() {
    World w;
    auto &s=w.scene;
    CHECK(s.discover(&w));
    Node page{u"WatchPanel"},profile{u"PersonalInfoNode",&page},chat{u"ChatPanel"};
    Node id{u"ManagerNumber",&page},card{u"PlayerUidTxt",&profile};
    Node menu{u"ManagerName",&page},name{u"NameTxt",&profile},unrelated{u"NameText",&chat};
    w.open={&unrelated,&menu,&id,&card,&name};
    Controller c;
    c.frame(s,{31,10},1);
    CHECK(c.controlled()==30 && !card.display.culled && id.display.culled);
    CHECK(menu.display.culled && !name.display.culled && !unrelated.display.culled);
    c.frame(s,{24,16},2);
    CHECK(c.controlled()==24 && !id.display.culled && !menu.display.culled && name.display.culled);
    name.parent=&chat;
    c.before_mesh(s,&name.text);
    CHECK(!name.display.culled && name.display.limit==23 && c.controlled()==8);
    name.parent=&profile;
    c.before_mesh(s,&name.text);
    CHECK(c.controlled()==24 && name.display.culled);
    c.frame(s,{},3);
    CHECK(!name.display.culled && !c.tracking() && w.handles.empty() && !w.badCall);
    return true;
}

bool lifetime() {
    World w;
    auto &s=w.scene;
    CHECK(s.discover(&w));
    Node card{u"PlayerUidTxt"};
    Controller c;
    c.frame(s,{4,4},1);
    CHECK(!c.controlled());
    w.refuseWatch=true;
    c.before_mesh(s,&card.text);
    CHECK(!c.controlled() && !c.tracking() && w.writes==0);
    w.refuseWatch=false;
    c.frame(s,{4,4},2);
    c.before_mesh(s,&card.text);
    CHECK(c.controlled()==4 && w.handles.size()==1);
    card.active=false;
    c.before_mesh(s,&card.text);
    CHECK(!c.controlled());
    card.alive=false;
    c.frame(s,{4,4},3);
    CHECK(!c.tracking() && w.released==1);
    Node replacement{u"PlayerUidTxt",nullptr,{19,true}};
    c.before_mesh(s,&replacement.text);
    CHECK(c.controlled()==4);
    w.handles.begin()->second=nullptr; // Weak target collected.
    auto writes=w.writes;
    c.frame(s,{},4);
    CHECK(w.writes==writes && w.released==2 && w.handles.empty() && !w.badCall);
    return true;
}

bool invocation_errors() {
    World w;
    auto &s=w.scene;
    CHECK(s.discover(&w));
    const auto &m=s.methods;
    Node menu{u"ManagerNumber"};
    w.open={&menu};
    for (auto fault:{m.find,m.component,m.name,m.transform,m.limit,m.renderer,m.cull,
                     m.setLimit,m.setCull,m.gameObject,m.active}) {
        Controller c;
        w.fault=fault;
        c.frame(s,{2,2},1);
        CHECK(!c.controlled());
        w.fault=nullptr;
        c.frame(s,{},2);
        CHECK(menu.display.limit==23 && !menu.display.culled && w.handles.empty());
    }
    w.ignoreWrite=true;
    Controller c;
    c.frame(s,{2,2},3);
    CHECK(!c.controlled() && w.writes && !w.badCall && !c.observation().hidden);
    w.ignoreWrite=false;
    c.frame(s,{},4);
    CHECK(!c.tracking());
    // Ignore both restoration setters. Readback must fail and remain retryable.
    c.frame(s,{2,2},5);
    CHECK(c.observation().hidden==2);
    w.ignoreWrite=true;
    c.frame(s,{2,0},6);
    CHECK(!c.controlled() && !c.observation().restored);
    w.ignoreWrite=false;
    c.frame(s,{2,0},7);
    CHECK((c.observation()==Observation{2,0,2}));
    c.frame(s,{},8);
    s.api.object_unbox=[](Object)->Object{return nullptr;};
    Display out{};
    CHECK(!s.read(&menu.text,out) && !s.active(&menu.text));
    return true;
}

bool parent_error() {
    World w;
    auto &s=w.scene;
    CHECK(s.discover(&w));
    Node ping{u"PingCon"},bad{u"ManagerNumber",&ping};
    w.open={&bad};
    // A failed parent query must not be mistaken for the end of the path.
    w.fault=s.methods.parent;
    Controller c;
    c.frame(s,{2,2},1);
    CHECK(!c.controlled() && !w.writes && !c.tracking());
    return true;
}

bool alive_error() {
    World w;
    auto &s=w.scene;
    CHECK(s.discover(&w));
    Node menu{u"ManagerNumber"};
    w.open={&menu};
    Controller c;
    c.frame(s,{2,2},1);
    CHECK(c.controlled()==2);
    // The weak handle is still live. Retry a failed liveness query so that
    // the state saved before hiding can be restored on the next frame.
    w.fault=s.methods.alive;
    c.frame(s,{2,2},2);
    CHECK(!c.controlled() && c.tracking() && w.handles.size()==1);
    w.fault=nullptr;
    c.frame(s,{},3);
    CHECK(menu.display.limit==23 && !menu.display.culled && w.handles.empty() && w.released==1);
    return true;
}

bool watermark_panels() {
    World w;
    auto &s=w.scene;
    CHECK(s.discover(&w));
    Node grid{u"WaterMarkGridPanel"},cell{u"WaterMarkCell"},copy{u"WaterMarkCell"},bottom{u"BottomNodeWatermarkUI"};
    Node other{u"UIDPanelPanel"};
    w.open={&other,&grid,&cell,&copy,&bottom};
    WatermarkPanels panels;
    panels.frame(s,false,1);
    CHECK(!w.lookups && !panels.tracking());
    panels.frame(s,true,2);
    CHECK(panels.hidden()==4 && !grid.active && !cell.active && !copy.active && !bottom.active && other.active);
    // A page reactivates a panel. The next search hides it again with the same handle.
    cell.active=true;
    panels.frame(s,true,1000);
    CHECK(cell.active);
    panels.frame(s,true,2002);
    CHECK(!cell.active && panels.hidden()==4 && w.handles.size()==4);
    bottom.alive=false;
    panels.frame(s,true,2003);
    CHECK(panels.hidden()==3);
    // A failed restore keeps the handle for the next frame.
    w.fault=s.methods.setActive;
    panels.frame(s,false,2004);
    CHECK(panels.hidden()==3 && !grid.active);
    w.fault=nullptr;
    panels.frame(s,false,2005);
    CHECK(!panels.tracking() && grid.active && cell.active && copy.active && w.handles.empty() && !w.badCall);
    return true;
}
}

int main() {
    bool ok=true;
    for (auto test:{discovery,paths_and_restore,names_and_reuse,lifetime,invocation_errors,parent_error,alive_error,
                    hud_visibility,hud_input,watermark_panels})
        if (!test()) ok=false;
    return ok?0:1;
}
