#include <Geode/Geode.hpp>
#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/CCMenuItemSpriteExtra.hpp>
#include <Geode/binding/EditorPauseLayer.hpp>
#include <Geode/binding/EditorUI.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/MenuLayer.hpp>
#include <Geode/binding/PauseLayer.hpp>
#include <Geode/binding/PlayLayer.hpp>
#include <Geode/cocos/touch_dispatcher/CCTouchDispatcher.h>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <typeinfo>
#include <vector>

using namespace geode::prelude;

namespace interface_studio {

static bool isStudioNode(cocos2d::CCNode* node) {
    auto const& id=node->getID();
    constexpr std::string_view prefix="akiomae.interface-studio/";
    return id.size()>=prefix.size() && std::string_view(id.data(),prefix.size())==prefix;
}
static void plate(CCDrawNode* draw,float w,float h,ccColor4F fill,ccColor4F border) {
    CCPoint shape[]={{0,5},{5,0},{w-5,0},{w,5},{w,h-5},{w-5,h},{5,h},{0,h-5}};
    draw->drawPolygon(shape,8,fill,.5f,border);
}

static CCMenuItemSpriteExtra* chip(CCMenu* menu,CCObject* owner,SEL_MenuHandler callback,
    char const* text,CCPoint point,float w,float h,CCLabelTTF** label=nullptr) {
    auto body=CCNode::create();body->setContentSize({w,h});
    auto background=CCDrawNode::create();body->addChild(background);
    plate(background,w,h,ccc4f(.18f,.135f,.27f,1.f),ccc4f(.47f,.36f,.64f,1.f));
    auto caption=CCLabelTTF::create(text,"Arial",9.f);
    caption->setPosition({w*.5f,h*.5f});caption->setColor({239,231,255});
    body->addChild(caption);
    auto item=CCMenuItemSpriteExtra::create(body,owner,callback);
    item->m_animationEnabled=false;item->setPosition(point);menu->addChild(item);
    if (label) *label=caption;
    return item;
}

struct AudioRelease {
    template<class T> void operator()(T* value) const { if (value) value->Release(); }
};
template<class T> using AudioPtr = std::unique_ptr<T,AudioRelease>;

class OutputMeter {
    std::vector<AudioPtr<IAudioMeterInformation>> meters;
    bool initialized=false,uninitialize=false;
    static void collect(IMMDevice* device,std::vector<AudioPtr<IAudioMeterInformation>>& found) {
        IAudioSessionManager2* raw=nullptr;
        if (FAILED(device->Activate(__uuidof(IAudioSessionManager2),CLSCTX_INPROC_SERVER,nullptr,
            reinterpret_cast<void**>(&raw))) || !raw) return;
        AudioPtr<IAudioSessionManager2> manager(raw);
        IAudioSessionEnumerator* sessionsRaw=nullptr;
        if (FAILED(manager->GetSessionEnumerator(&sessionsRaw)) || !sessionsRaw) return;
        AudioPtr<IAudioSessionEnumerator> sessions(sessionsRaw);
        int count=0;
        if (FAILED(sessions->GetCount(&count))) return;
        auto process=GetCurrentProcessId();
        for (int i=0;i<std::min(count,256) && found.size()<12;++i) {
            IAudioSessionControl* controlRaw=nullptr;
            if (FAILED(sessions->GetSession(i,&controlRaw)) || !controlRaw) continue;
            AudioPtr<IAudioSessionControl> control(controlRaw);
            IAudioSessionControl2* infoRaw=nullptr;
            if (FAILED(control->QueryInterface(__uuidof(IAudioSessionControl2),reinterpret_cast<void**>(&infoRaw))) || !infoRaw) continue;
            AudioPtr<IAudioSessionControl2> info(infoRaw);
            DWORD owner=0;
            if (FAILED(info->GetProcessId(&owner)) || owner!=process) continue;
            IAudioMeterInformation* meter=nullptr;
            if (SUCCEEDED(control->QueryInterface(__uuidof(IAudioMeterInformation),reinterpret_cast<void**>(&meter))) && meter)
                found.emplace_back(meter);
        }
    }
public:
    void refresh() {
        if (!initialized) {
            auto result=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
            if (FAILED(result) && result!=RPC_E_CHANGED_MODE) return;
            initialized=true;uninitialize=SUCCEEDED(result);
        }
        IMMDeviceEnumerator* raw=nullptr;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_INPROC_SERVER,
            __uuidof(IMMDeviceEnumerator),reinterpret_cast<void**>(&raw))) || !raw) return;
        AudioPtr<IMMDeviceEnumerator> devices(raw);
        IMMDeviceCollection* collectionRaw=nullptr;
        if (FAILED(devices->EnumAudioEndpoints(eRender,DEVICE_STATE_ACTIVE,&collectionRaw)) || !collectionRaw) return;
        AudioPtr<IMMDeviceCollection> collection(collectionRaw);
        UINT count=0;
        if (FAILED(collection->GetCount(&count))) return;
        std::vector<AudioPtr<IAudioMeterInformation>> found;
        for (UINT i=0;i<std::min(count,8u);++i) {
            IMMDevice* item=nullptr;
            if (SUCCEEDED(collection->Item(i,&item)) && item) {
                AudioPtr<IMMDevice> device(item);collect(device.get(),found);
            }
        }
        meters=std::move(found);
    }
    float peak() {
        float result=0.f;
        std::erase_if(meters,[&](auto const& meter) {
            float value=0.f;
            if (FAILED(meter->GetPeakValue(&value))) return true;
            if (std::isfinite(value)) result=std::max(result,value);
            return false;
        });
        return std::clamp(result,0.f,1.f);
    }
    bool empty() const { return meters.empty(); }
    void reset() {
        meters.clear();
        if (std::exchange(uninitialize,false)) CoUninitialize();
        initialized=false;
    }
    ~OutputMeter() { reset(); }
};

class BeatPulse {
    float envelope=0.f,flux=0.f,pulse=0.f,visible=0.f,quiet=1.f,audible=0.f;
    float sinceBeat=10.f,sinceOnset=10.f,period=.5f;
    bool active=false;
    static float approach(float a,float b,float dt,float speed) {
        return std::lerp(a,b,1.f-std::exp(-dt*speed));
    }
public:
    float advance(float peak,float dt,float strength,float sensitivity) {
        if (!std::isfinite(dt) || dt<=0.f) return 1.f+visible*.15f*strength;
        dt=std::min(dt,.08f);
        peak=std::isfinite(peak)?std::clamp(peak,0.f,1.f):0.f;
        strength=std::clamp(strength,0.f,2.f);sensitivity=std::clamp(sensitivity,.1f,1.f);
        auto level=std::sqrt(peak),old=envelope;
        envelope=approach(envelope,level,dt,level>envelope?24.f:14.f);
        auto edge=std::max(0.f,envelope-old)/dt;
        auto threshold=std::max(std::lerp(.88f,.24f,sensitivity),flux*std::lerp(3.f,1.8f,sensitivity));
        flux=approach(flux,edge,dt,2.8f);sinceBeat+=dt;sinceOnset+=dt;
        pulse*=std::exp(-dt*5.8f);
        bool detected=peak>=std::lerp(.004f,.0007f,sensitivity);
        if (detected) { audible=std::min(.25f,audible+dt);quiet=0.f; }
        else { quiet+=dt;if (quiet>.23f) {active=false;audible=0.f;} }
        if (!active && audible>=.075f && detected) {active=true;sinceBeat=0.f;pulse=.68f;}
        if (active && detected && edge>threshold && sinceOnset>.24f) {
            if (sinceOnset<1.55f) {
                auto interval=sinceOnset;
                if (interval>period*1.66f) interval*=.5f;
                if (interval>=.28f && interval<=.85f) period=std::lerp(period,interval,.26f);
            }
            sinceOnset=0.f;
            if (sinceBeat>.2f) {sinceBeat=0.f;pulse=std::max(pulse,std::clamp(.64f+edge*.16f,.68f,1.f));}
        }
        if (active && detected && sinceBeat>=period+.04f) {sinceBeat=0.f;pulse=std::max(pulse,.7f+envelope*.2f);}
        if (!active && quiet>1.75f) {period=.5f;sinceOnset=10.f;}
        visible=approach(visible,active?pulse:0.f,dt,active?42.f:14.f);
        if (!active && visible<.0001f) visible=0.f;
        return 1.f+visible*.15f*strength;
    }
};

struct LayoutItem {
    std::string key;
    float x=0.f,y=0.f,sx=1.f,sy=1.f;
    bool pulse=false;
    float rx=0.f,ry=0.f;
    bool rotated=false;
};
struct SavedTemplate {
    std::string name,screen;
    std::vector<LayoutItem> items;
};

class DataStore {
    static matjson::Value data() {
        auto root=Mod::get()->getSavedValue<matjson::Value>("interface-data-v1",matjson::Value::object());
        return root.isObject()?root:matjson::Value::object();
    }
    static bool write(matjson::Value const& root) {
        auto mod=Mod::get();mod->setSavedValue("interface-data-v1",root);
        if (mod->saveData().isOk()) return true;
        log::warn("Interface Studio could not write its local layouts.");
        return false;
    }
    static matjson::Value encode(std::vector<LayoutItem> const& items) {
        auto rows=matjson::Value::array();
        for (auto const& item:items) {
            auto row=matjson::Value::object();
            row["key"]=item.key;row["x"]=item.x;row["y"]=item.y;row["sx"]=item.sx;row["sy"]=item.sy;row["pulse"]=item.pulse;
            if (item.rotated) {row["rx"]=item.rx;row["ry"]=item.ry;}
            rows.push(row);
        }
        return rows;
    }
    static std::vector<LayoutItem> decode(matjson::Value const& rows) {
        std::vector<LayoutItem> result;
        auto array=rows.asArray();
        if (!array.isOk()) return result;
        for (auto const& row:array.unwrap()) {
            LayoutItem item;
            item.key=row.get<std::string>("key").unwrapOrDefault();
            item.x=static_cast<float>(row.get<double>("x").unwrapOrDefault());
            item.y=static_cast<float>(row.get<double>("y").unwrapOrDefault());
            item.sx=static_cast<float>(row.get<double>("sx").unwrapOr(1.));
            item.sy=static_cast<float>(row.get<double>("sy").unwrapOr(1.));
            item.pulse=row.get<bool>("pulse").unwrapOr(false);
            item.rotated=row.contains("rx") && row.contains("ry");
            item.rx=static_cast<float>(row.get<double>("rx").unwrapOrDefault());
            item.ry=static_cast<float>(row.get<double>("ry").unwrapOrDefault());
            if (!item.key.empty() && item.key.size()<1024 && std::isfinite(item.x) && std::isfinite(item.y) &&
                std::isfinite(item.sx) && std::isfinite(item.sy) && std::isfinite(item.rx) && std::isfinite(item.ry))
                result.push_back(std::move(item));
        }
        return result;
    }
public:
    static std::vector<LayoutItem> screen(std::string const& name) {
        auto root=data();auto all=root.get("screens");
        if (!all.isOk()) return {};
        auto value=all.unwrap().get(name);
        return value.isOk()?decode(value.unwrap()):std::vector<LayoutItem>{};
    }
    static bool saveScreen(std::string const& name,std::vector<LayoutItem> const& items) {
        auto root=data();
        auto all=matjson::Value::object();
        if (auto stored=root.get("screens");stored.isOk()) all=stored.unwrap();
        all[name]=encode(items);root["screens"]=all;
        return write(root);
    }
    static std::vector<SavedTemplate> templates() {
        std::vector<SavedTemplate> result;
        auto root=data();
        auto value=root.get("templates");
        if (!value.isOk()) return result;
        auto rows=value.unwrap().asArray();
        if (!rows.isOk()) return result;
        for (auto const& row:rows.unwrap()) {
            SavedTemplate item;
            item.name=row.get<std::string>("name").unwrapOrDefault();
            item.screen=row.get<std::string>("screen").unwrapOrDefault();
            item.items=decode(row["items"]);
            if (!item.name.empty() && !item.screen.empty()) result.push_back(std::move(item));
        }
        return result;
    }
    static bool saveTemplate(std::string name,std::string const& screen,std::vector<LayoutItem> const& items) {
        auto notSpace=[](unsigned char value){return !std::isspace(value);};
        auto first=std::ranges::find_if(name,notSpace);
        auto last=std::ranges::find_if(name|std::views::reverse,notSpace).base();
        if (first>=last) return false;
        name=std::string(first,last);
        if (name.size()>36) name.resize(36);
        auto all=templates();
        auto found=std::ranges::find_if(all,[&](auto const& item){return item.name==name && item.screen==screen;});
        if (found==all.end()) {
            if (all.size()>=40) return false;
            all.push_back({name,screen,items});
        } else found->items=items;
        auto array=matjson::Value::array();
        for (auto const& item:all) {
            auto row=matjson::Value::object();row["name"]=item.name;row["screen"]=item.screen;row["items"]=encode(item.items);array.push(row);
        }
        auto root=data();root["templates"]=array;return write(root);
    }
    static bool removeTemplate(std::string const& name,std::string const& screen) {
        auto all=templates();auto old=all.size();
        std::erase_if(all,[&](auto const& item){return item.name==name && item.screen==screen;});
        if (all.size()==old) return false;
        auto array=matjson::Value::array();
        for (auto const& item:all) {auto row=matjson::Value::object();row["name"]=item.name;row["screen"]=item.screen;row["items"]=encode(item.items);array.push(row);}
        auto root=data();root["templates"]=array;return write(root);
    }
};

class InterfaceController;

class TemplatesPopup final : public Popup {
    InterfaceController* controller=nullptr;
    TextInput* nameField=nullptr;
    CCLabelTTF* status=nullptr;
    std::array<CCMenuItemSpriteExtra*,5> rows{};
    std::vector<SavedTemplate> entries;
    std::size_t page=0;
    std::optional<std::size_t> picked;
    std::array<CCLabelTTF*,5> rowLabels{};
    bool init(InterfaceController* owner);
    void refresh();
    void saveTap(CCObject*);
    void pickTap(CCObject*);
    void removeTap(CCObject*);
    void prevTap(CCObject*);
    void nextTap(CCObject*);
    void closeTap(CCObject* sender) { onClose(sender); }
    void onExit() override;
public:
    static bool open(InterfaceController* owner) {
        auto popup=new TemplatesPopup;
        if (!popup->init(owner)) {delete popup;return false;}
        popup->setID("akiomae.interface-studio/templates");
        popup->autorelease();popup->show();
        return true;
    }
};

class InterfaceOverlay final : public cocos2d::CCNode, public cocos2d::CCTouchDelegate {
    struct Target {
        std::string key;
        WeakRef<cocos2d::CCNode> node;
        CCPoint original{};
        float originalX=1.f,originalY=1.f,originalRX=0.f,originalRY=0.f;
        bool text=false,title=false;
    };
    InterfaceController* controller=nullptr;
    WeakRef<cocos2d::CCNode> scene;
    WeakRef<cocos2d::CCNode> scope;
    std::vector<Target> targets;
    std::unordered_map<std::string,LayoutItem> layout;
    CCDrawNode* marks=nullptr;
    CCMenu* toolbar=nullptr;
    CCLabelTTF* stateLabel=nullptr;
    CCNode* transformPanel=nullptr;
    TextInput *width=nullptr,*height=nullptr,*angle=nullptr;
    CCLabelTTF *pulseLabel=nullptr,*transformLabel=nullptr,*filterLabel=nullptr;
    CCRect toolbarRect{},transformRect{};
    std::string screenName="screen";
    std::string selectedKey;
    std::string draggingKey;
    CCPoint dragOffset{};
    BeatPulse beat;
    OutputMeter meter;
    float scanClock=0.f,refreshMeter=0.f;
    bool editing=false,transforming=false,modal=false,dirty=false,fieldsChanged=false;
    unsigned filter=0;

    static std::pair<CCNode*,std::string> resolve(cocos2d::CCNode* root);
    static bool titleSprite(cocos2d::CCNode* node) {
        auto sprite=typeinfo_cast<CCSprite*>(node);
        if (!sprite) return false;
        auto frame=CCSpriteFrameCache::sharedSpriteFrameCache()->spriteFrameByName("GJ_logo_001.png");
        return frame && sprite->getTexture()==frame->getTexture() && sprite->getTextureRect().equals(frame->getRect());
    }
    static std::string pathKey(cocos2d::CCNode* root,cocos2d::CCNode* node,bool legacy=false) {
        std::vector<std::string> parts;
        for (auto current=node;current && current!=root;current=current->getParent()) {
            auto parent=current->getParent();if (!parent) break;
            unsigned index=0;
            auto id=current->getID();
            auto kind=std::string(typeid(*current).name());
            auto children=parent->getChildren();
            for (unsigned i=0;children && i<children->count();++i) {
                auto sibling=typeinfo_cast<CCNode*>(children->objectAtIndex(i));
                if (sibling==current) {if (legacy) index=i;break;}
                if (!legacy && sibling && ((!id.empty() && sibling->getID()==id) ||
                    (id.empty() && sibling->getID().empty() && typeid(*sibling)==typeid(*current)))) ++index;
            }
            parts.push_back(legacy?fmt::format("{}:{}",index,id.empty()?"_":id):
                fmt::format("{}{}:{}:{}",id.empty()?'t':'i',id.empty()?kind.size():id.size(),id.empty()?kind:std::string(id),index));
        }
        std::ranges::reverse(parts);
        std::string out;
        for (auto const& part:parts) {out.push_back('/');out+=part;}
        return out;
    }
    static void gather(cocos2d::CCNode* root,cocos2d::CCNode* node,std::vector<Target>& found,unsigned depth=0) {
        if (!node || !node->isVisible() || depth>18 || found.size()>=700) return;
        if (isStudioNode(node) || typeinfo_cast<CCTextInputNode*>(node)) return;
        auto text=typeinfo_cast<CCLabelBMFont*>(node) || typeinfo_cast<CCLabelTTF*>(node) || typeinfo_cast<CCLabelAtlas*>(node);
        auto title=!text && titleSprite(node);
        if (typeinfo_cast<CCMenuItem*>(node) || text || title) {
            auto key=pathKey(root,node);
            if (!key.empty()) {
                Target item;item.key=std::move(key);item.node=WeakRef<cocos2d::CCNode>(node);item.title=title;item.text=text;
                found.push_back(std::move(item));
            }
        }
        auto children=node->getChildren();
        for (unsigned i=0;children && i<children->count();++i)
            if (auto child=typeinfo_cast<cocos2d::CCNode*>(children->objectAtIndex(i))) gather(root,child,found,depth+1);
    }
    void buildToolbar();
    void scan();
    void paint();
    bool visible(Target const& target) const {return filter==0 || (filter==1 && !target.text) || (filter==2 && target.text);}
    static std::array<CCPoint,4> corners(CCNode* node);
    static void restoreNode(Target const& item);
    void render(Target const& item,float pulse=1.f);
    LayoutItem& edit(Target const& item);
    void buildTransform();
    void syncToolbar();
    void syncTransform();
    void commitTransform();
    void transformTap(CCObject*);
    void resetSelectedTap(CCObject*);
    void filterTap(CCObject*);
    bool touchBegan(cocos2d::CCTouch*,cocos2d::CCEvent*);
    void touchMoved(cocos2d::CCTouch*,cocos2d::CCEvent*);
    void touchEnded(cocos2d::CCTouch*,cocos2d::CCEvent*);
    void touchCancelled(cocos2d::CCTouch*,cocos2d::CCEvent*) { touchEnded(nullptr,nullptr); }
    Target* find(std::string const& key) {
        auto found=std::ranges::find_if(targets,[&](auto const& item){return item.key==key;});
        return found==targets.end()?nullptr:&*found;
    }
public:
    void onEnter() override {
        cocos2d::CCNode::onEnter();
        cocos2d::CCTouchDispatcher::get()->addTargetedDelegate(this,-500,true);
    }
    void onExit() override {
        if (editing) commitTransform();
        if (dirty) persist();
        for (auto const& target:targets) if (layout.contains(target.key)) restoreNode(target);
        cocos2d::CCTouchDispatcher::get()->removeDelegate(this);
        cocos2d::CCNode::onExit();
    }
    bool ccTouchBegan(cocos2d::CCTouch* touch,cocos2d::CCEvent* event) override {return touchBegan(touch,event);}
    void ccTouchMoved(cocos2d::CCTouch* touch,cocos2d::CCEvent* event) override {touchMoved(touch,event);}
    void ccTouchEnded(cocos2d::CCTouch* touch,cocos2d::CCEvent* event) override {touchEnded(touch,event);}
    void ccTouchCancelled(cocos2d::CCTouch* touch,cocos2d::CCEvent* event) override {touchCancelled(touch,event);}
    bool init(InterfaceController* owner,cocos2d::CCNode* root);
    void update(float dt);
    void setEditing(bool value) {
        if (!value) {commitTransform();persist();}
        if (value) {scan();if (!scope.lock().data()) return;}
        editing=value;selectedKey.clear();draggingKey.clear();transforming=false;
        if (toolbar) toolbar->setVisible(editing);
        if (stateLabel) stateLabel->setVisible(editing);
        syncToolbar();syncTransform();
        paint();
    }
    bool isEditing() const {return editing;}
    void togglePulse();
    void restore();
    void persist();
    void toggleEditing(CCObject*) {setEditing(!editing);}
    void pulseTap(CCObject*) {togglePulse();}
    void restoreTap(CCObject*) {restore();}
    void templatesTap(CCObject*) {
        commitTransform();
        if (TemplatesPopup::open(controller)) setModal(true);
    }
    void setModal(bool value) {modal=value;setVisible(!value);}
    void finishTap(CCObject*) {setEditing(false);}
    void apply(std::vector<LayoutItem> const& values);
    std::vector<LayoutItem> snapshot() const;
    std::string const& screen() const {return screenName;}
};

class InterfaceController final : public cocos2d::CCNode {
    static inline InterfaceController* instance=nullptr;
    WeakRef<cocos2d::CCNode> currentScene;
    WeakRef<InterfaceOverlay> overlay;
    void attach() {
        auto current=CCDirector::sharedDirector()->getRunningScene();
        auto old=currentScene.lock();
        if (!current || typeinfo_cast<CCTransitionScene*>(current) || (old.data()==current && overlay.lock().data())) return;
        if (auto previous=overlay.lock();previous.data()) previous->removeFromParentAndCleanup(true);
        auto child=new InterfaceOverlay;
        if (!child->init(this,current)) {delete child;return;}
        currentScene=WeakRef<cocos2d::CCNode>(current);
        current->addChild(child,1000000);
        overlay=WeakRef<InterfaceOverlay>(child);
        child->release();
    }
public:
    static InterfaceController* get() {return instance;}
    static void start() {
        if (instance) return;
        auto node=new InterfaceController;
        if (!node->init()) {delete node;return;}
        instance=node;
        CCDirector::sharedDirector()->getScheduler()->scheduleSelector(
            schedule_selector(InterfaceController::update),node,.12f,false);
        node->attach();
    }
    static void stop() {
        auto node=std::exchange(instance,nullptr);
        if (!node) return;
        CCDirector::sharedDirector()->getScheduler()->unscheduleSelector(schedule_selector(InterfaceController::update),node);
        if (auto child=node->overlay.lock();child.data()) child->removeFromParentAndCleanup(true);
        node->release();
    }
    static bool toggleEditor() {
        if (!instance) start();
        if (!instance) return false;
        instance->attach();
        auto current=instance->overlay.lock();
        if (!current.data()) return false;
        current->setEditing(!current->isEditing());
        return true;
    }
    void update(float) {attach();}
    InterfaceOverlay* current() {auto value=overlay.lock();return value.data();}
};

std::pair<CCNode*,std::string> InterfaceOverlay::resolve(CCNode* root) {
    CCNode* base=nullptr;
    for (auto children=root->getChildren();children && children->count();) {
        for (unsigned i=children->count();i>0;--i) {
            auto node=typeinfo_cast<CCLayer*>(children->objectAtIndex(i-1));
            if (!node || !node->isVisible() || typeinfo_cast<FLAlertLayer*>(node)) continue;
            if (!base) base=node;
            if (typeinfo_cast<MenuLayer*>(node)) base=node;
        }
        break;
    }
    auto pause=[&](auto&& self,CCNode* parent,unsigned depth)->std::pair<CCNode*,std::string> {
        if (!parent || !parent->isVisible()) return {};
        if (typeinfo_cast<PauseLayer*>(parent)) return {parent,"game-pause"};
        if (typeinfo_cast<EditorPauseLayer*>(parent)) return {parent,"editor-pause"};
        if (!depth) return {};
        auto children=parent->getChildren();
        for (unsigned i=children?children->count():0;i>0;--i) {
            auto child=typeinfo_cast<CCLayer*>(children->objectAtIndex(i-1));
            if (!child || isStudioNode(child)) continue;
            auto found=self(self,child,depth-1);
            if (found.first) return found;
        }
        return {};
    };
    if (auto result=pause(pause,root,3);result.first) return result;
    if (typeinfo_cast<PlayLayer*>(base)) return {nullptr,"gameplay"};
    if (typeinfo_cast<MenuLayer*>(base)) return {base,"main-menu"};
    if (auto level=typeinfo_cast<LevelEditorLayer*>(base);level && level->m_editorUI)
        return {level->m_editorUI,"level-editor"};
    if (base) return {base,fmt::format("menu:{}",typeid(*base).name())};
    return {root,"scene:root"};
}

bool InterfaceOverlay::init(InterfaceController* owner,cocos2d::CCNode* root) {
    if (!cocos2d::CCNode::init()) return false;
    controller=owner;scene=WeakRef<cocos2d::CCNode>(root);setID("akiomae.interface-studio/overlay");
    setContentSize(CCDirector::sharedDirector()->getWinSize());
    marks=CCDrawNode::create();addChild(marks,100);
    buildToolbar();
    buildTransform();scan();schedule(schedule_selector(InterfaceOverlay::update),1.f/30.f);
    return true;
}

void InterfaceOverlay::buildToolbar() {
    auto size=CCDirector::sharedDirector()->getWinSize();
    float scale=std::min(1.f,(size.width-12.f)/366.f);
    auto left=(size.width-366.f*scale)/2.f;
    auto top=size.height-6.f-47.f*scale;
    toolbar=CCMenu::create();toolbar->setPosition({left,top});toolbar->setScale(scale);
    toolbar->setID("akiomae.interface-studio/toolbar");addChild(toolbar,200);
    auto backdrop=CCDrawNode::create();toolbar->addChild(backdrop,-1);
    plate(backdrop,366,47,ccc4f(.095f,.074f,.154f,.97f),ccc4f(.46f,.36f,.63f,1.f));
    toolbarRect=CCRectMake(left,top,366.f*scale,47.f*scale);
    chip(toolbar,this,menu_selector(InterfaceOverlay::filterTap),"Todo",{31,14},51,18,&filterLabel);
    chip(toolbar,this,menu_selector(InterfaceOverlay::pulseTap),"Pulso",{87,14},52,18,&pulseLabel);
    chip(toolbar,this,menu_selector(InterfaceOverlay::transformTap),"Transformar",{154,14},76,18,&transformLabel);
    chip(toolbar,this,menu_selector(InterfaceOverlay::templatesTap),"Plantillas",{225,14},59,18);
    chip(toolbar,this,menu_selector(InterfaceOverlay::restoreTap),"Restaurar",{287,14},58,18);
    chip(toolbar,this,menu_selector(InterfaceOverlay::finishTap),"Listo",{340,14},40,18);
    toolbar->setVisible(false);
    stateLabel=CCLabelTTF::create("INTERFACE STUDIO","Arial",9.f);
    if (stateLabel) {
        stateLabel->setAnchorPoint({0,.5f});stateLabel->setPosition({11,34});stateLabel->setColor({200,177,248});
        toolbar->addChild(stateLabel,201);
    }
}

void InterfaceOverlay::buildTransform() {
    auto view=CCDirector::sharedDirector()->getWinSize();
    float scale=std::min(1.f,(view.width-12.f)/306.f);
    auto position=CCPoint{(view.width-306.f*scale)*.5f,7.f};
    transformRect=CCRectMake(position.x,position.y,306.f*scale,76.f*scale);
    transformPanel=CCNode::create();transformPanel->setPosition(position);transformPanel->setScale(scale);
    addChild(transformPanel,210);
    auto background=CCDrawNode::create();transformPanel->addChild(background);
    plate(background,306,76,ccc4f(.095f,.074f,.154f,.98f),ccc4f(.46f,.36f,.63f,1.f));
    auto label=[&](char const* text,float x,float y) {
        auto node=CCLabelTTF::create(text,"Arial",9.f);node->setPosition({x,y});node->setColor({213,193,249});
        transformPanel->addChild(node);
    };
    label("Ancho (%)",54,63);label("Alto (%)",152,63);label("Giro (grados)",251,63);
    auto field=[&](float x) {
        auto input=TextInput::create(85,"0","chatFont.fnt");
        input->setScale(.84f);input->setFilter("-0123456789.,");input->setMaxCharCount(8);
        input->setPosition({x,43});transformPanel->addChild(input,1);
        input->setCallback([this](std::string const&){fieldsChanged=true;});
        return input;
    };
    width=field(54);height=field(152);angle=field(251);
    auto menu=CCMenu::create();menu->setPosition({0,0});transformPanel->addChild(menu,2);
    chip(menu,this,menu_selector(InterfaceOverlay::resetSelectedTap),"Restaurar elemento",{82,15},143,18);
    chip(menu,this,menu_selector(InterfaceOverlay::transformTap),"Aplicar / cerrar",{226,15},130,18);
    transformPanel->setVisible(false);
}

void InterfaceOverlay::syncToolbar() {
    auto target=find(selectedKey);
    auto stored=layout.find(selectedKey);
    if (stateLabel) stateLabel->setString(!target?"INTERFACE STUDIO   /   SELECCIONA PARA EDITAR":
        target->text?"TEXTO SELECCIONADO   /   ARRASTRA PARA MOVER":
        target->title?"TITULO SELECCIONADO   /   ARRASTRA PARA MOVER":"BOTON SELECCIONADO   /   ARRASTRA PARA MOVER");
    if (filterLabel) filterLabel->setString(filter==0?"Todo":filter==1?"Botones":"Textos");
    if (pulseLabel) pulseLabel->setString(stored!=layout.end() && stored->second.pulse?"Pulso ON":"Pulso");
    if (transformLabel) transformLabel->setString(transforming?"Transformar *":"Transformar");
}

void InterfaceOverlay::syncTransform() {
    if (!transformPanel) return;
    auto item=find(selectedKey);
    auto node=item?item->node.lock():Ref<CCNode>{};
    auto show=editing && transforming && node.data();
    transformPanel->setVisible(show);
    if (!show) return;
    auto stored=layout.find(item->key);
    auto baseX=stored==layout.end()?node->getScaleX():stored->second.sx;
    auto baseY=stored==layout.end()?node->getScaleY():stored->second.sy;
    auto rotation=stored==layout.end() || !stored->second.rotated?node->getRotationX():stored->second.rx;
    width->setString(fmt::format("{:.1f}",std::abs(baseX)*100.f/std::max(.001f,std::abs(item->originalX))).c_str());
    height->setString(fmt::format("{:.1f}",std::abs(baseY)*100.f/std::max(.001f,std::abs(item->originalY))).c_str());
    angle->setString(fmt::format("{:.1f}",rotation).c_str());
    fieldsChanged=false;
}

void InterfaceOverlay::commitTransform() {
    if (!transforming || !fieldsChanged) return;
    fieldsChanged=false;
    auto item=find(selectedKey);
    if (!item || !item->node.lock().data()) return;
    auto parse=[](TextInput* input,float fallback,float min,float max) {
        auto text=std::string(input->getString());
        std::ranges::replace(text,',','.');
        float value=0.f;
        auto result=std::from_chars(text.data(),text.data()+text.size(),value);
        return result.ec==std::errc{} && result.ptr==text.data()+text.size() && std::isfinite(value)?
            std::clamp(value,min,max):fallback;
    };
    auto& row=edit(*item);
    auto baseX=std::max(.001f,std::abs(item->originalX)),baseY=std::max(.001f,std::abs(item->originalY));
    row.sx=std::copysign(parse(width,std::abs(row.sx)*100.f/baseX,5.f,800.f)*.01f*baseX,row.sx);
    row.sy=std::copysign(parse(height,std::abs(row.sy)*100.f/baseY,5.f,800.f)*.01f*baseY,row.sy);
    auto rotation=parse(angle,row.rotated?row.rx:item->originalRX,-360.f,360.f);
    if (std::abs(rotation-(row.rotated?row.rx:item->originalRX))>.0001f) {
        row.rx=row.ry=rotation;row.rotated=true;
    }
    dirty=true;render(*item);persist();paint();
}

void InterfaceOverlay::transformTap(CCObject*) {
    if (!find(selectedKey)) {
        Notification::create("Selecciona un elemento para transformarlo.",NotificationIcon::Info,2.f)->show();return;
    }
    commitTransform();transforming=!transforming;syncTransform();syncToolbar();paint();
}

void InterfaceOverlay::resetSelectedTap(CCObject*) {
    fieldsChanged=false;
    if (auto item=find(selectedKey)) {
        restoreNode(*item);layout.erase(item->key);dirty=true;
        persist();syncTransform();syncToolbar();paint();
    }
}

void InterfaceOverlay::filterTap(CCObject*) {
    commitTransform();filter=(filter+1)%3;
    if (auto item=find(selectedKey);!item || !visible(*item)) {
        selectedKey.clear();transforming=false;syncTransform();
    }
    syncToolbar();paint();
}

void InterfaceOverlay::restoreNode(Target const& item) {
    if (auto node=item.node.lock();node.data()) {
        node->setPosition(item.original);
        node->setScaleX(item.originalX);node->setScaleY(item.originalY);
        node->setRotationX(item.originalRX);node->setRotationY(item.originalRY);
    }
}

LayoutItem& InterfaceOverlay::edit(Target const& item) {
    if (auto found=layout.find(item.key);found!=layout.end()) return found->second;
    auto node=item.node.lock();
    return layout.emplace(item.key,LayoutItem{item.key,node->getPositionX(),node->getPositionY(),
        node->getScaleX(),node->getScaleY(),false,node->getRotationX(),node->getRotationY(),true}).first->second;
}

void InterfaceOverlay::render(Target const& item,float pulse) {
    auto found=layout.find(item.key);
    if (found==layout.end()) return;
    auto node=item.node.lock();
    if (!node.data()) return;
    auto const& value=found->second;
    if (!node->getPosition().equals({value.x,value.y})) node->setPosition({value.x,value.y});
    auto scale=value.pulse && draggingKey!=item.key && !(transforming && selectedKey==item.key)?pulse:1.f;
    if (std::abs(node->getScaleX()-value.sx*scale)>.0001f) node->setScaleX(value.sx*scale);
    if (std::abs(node->getScaleY()-value.sy*scale)>.0001f) node->setScaleY(value.sy*scale);
    if (value.rotated) {
        if (node->getRotationX()!=value.rx) node->setRotationX(value.rx);
        if (node->getRotationY()!=value.ry) node->setRotationY(value.ry);
    }
}

void InterfaceOverlay::scan() {
    auto root=scene.lock();if (!root.data() || modal) return;
    auto [parent,name]=resolve(root.data());
    if (scope.lock().data()!=parent || screenName!=name) {
        if (editing) commitTransform();
        if (dirty) persist();
        for (auto const& item:targets) if (layout.contains(item.key)) restoreNode(item);
        targets.clear();layout.clear();selectedKey.clear();draggingKey.clear();
        transforming=false;fieldsChanged=false;dirty=false;
        scope=WeakRef<CCNode>(parent);screenName=std::move(name);
        auto stored=DataStore::screen(screenName);
        for (auto& row:stored) {auto key=row.key;layout.insert_or_assign(std::move(key),std::move(row));}
        syncToolbar();syncTransform();
    }
    std::unordered_map<CCNode*,Target const*> byNode;
    for (auto const& item:targets) if (auto node=item.node.lock()) byNode.emplace(node.data(),&item);
    std::vector<Target> found;gather(parent,parent,found);
    for (auto& item:found) {
        auto node=item.node.lock();if (!node.data()) continue;
        if (auto prior=byNode.find(node.data());prior!=byNode.end()) {
            auto old=prior->second;
            item.original=old->original;item.originalX=old->originalX;item.originalY=old->originalY;
            item.originalRX=old->originalRX;item.originalRY=old->originalRY;
            if (auto entry=layout.find(old->key);old->key!=item.key && entry!=layout.end() && !layout.contains(item.key)) {
                auto translated=entry->second;layout.erase(entry);translated.key=item.key;
                layout.emplace(item.key,std::move(translated));dirty=true;
            }
            if (selectedKey==old->key) selectedKey=item.key;
            if (draggingKey==old->key) draggingKey=item.key;
            byNode.erase(prior);
        } else {
            item.original=node->getPosition();item.originalX=node->getScaleX();item.originalY=node->getScaleY();
            item.originalRX=node->getRotationX();item.originalRY=node->getRotationY();
            if (!layout.contains(item.key) && !item.text) {
                auto legacy=layout.find(pathKey(root.data(),node.data(),true));
                if (legacy!=layout.end()) {
                    auto patch=legacy->second;
                    layout.erase(legacy);patch.key=item.key;
                    if (patch.pulse || patch.x!=item.original.x || patch.y!=item.original.y ||
                        patch.sx!=item.originalX || patch.sy!=item.originalY) layout.emplace(item.key,std::move(patch));
                    dirty=true;
                }
            }
        }
    }
    for (auto const& [node,old]:byNode) if (layout.contains(old->key)) restoreNode(*old);
    targets=std::move(found);
    if (!selectedKey.empty() && !find(selectedKey)) {
        selectedKey.clear();draggingKey.clear();transforming=false;fieldsChanged=false;syncTransform();syncToolbar();
    }
    if (dirty && !editing) persist();
    if (editing) paint();
}

std::array<CCPoint,4> InterfaceOverlay::corners(CCNode* node) {
    auto s=node->getContentSize();
    return {node->convertToWorldSpace({0,0}),node->convertToWorldSpace({s.width,0}),
        node->convertToWorldSpace({s.width,s.height}),node->convertToWorldSpace({0,s.height})};
}

void InterfaceOverlay::paint() {
    if (!marks) return;
    marks->clear();
    if (!editing || modal) return;
    for (auto const& target:targets) {
        if (!visible(target)) continue;
        auto node=target.node.lock();if (!node.data() || !node->getParent()) continue;
        auto bounds=corners(node.data());
        for (auto& point:bounds) point=convertToNodeSpace(point);
        auto stored=layout.find(target.key);
        bool selected=target.key==selectedKey;
        auto color=selected?ccc4f(.81f,.66f,1.f,.98f):stored!=layout.end() && stored->second.pulse?
            ccc4f(.45f,.94f,.83f,.77f):ccc4f(.82f,.79f,1.f,.34f);
        for (unsigned i=0;i<bounds.size();++i) {
            marks->drawSegment(bounds[i],bounds[(i+1)%bounds.size()],selected?.85f:.38f,color);
            if (selected && transforming) marks->drawDot(bounds[i],2.f,color);
        }
    }
}

bool InterfaceOverlay::touchBegan(cocos2d::CCTouch* touch,cocos2d::CCEvent*) {
    if (!editing || modal || !touch || !scene.lock().data()) return false;
    auto world=touch->getLocation();
    auto overlayPoint=convertToNodeSpace(world);
    if (toolbarRect.containsPoint(overlayPoint) ||
        (transformPanel && transformPanel->isVisible() && transformRect.containsPoint(overlayPoint))) return false;
    for (auto it=targets.rbegin();it!=targets.rend();++it) {
        if (!visible(*it)) continue;
        auto node=it->node.lock();if (!node.data() || !node->getParent()) continue;
        if (it->text && !filter) {
            bool belongsToButton=false;
            for (auto p=node->getParent();p;p=p->getParent())
                if (typeinfo_cast<CCMenuItem*>(p)) {belongsToButton=true;break;}
            if (belongsToButton) continue;
        }
        auto point=node->convertToNodeSpace(world);
        auto content=node->getContentSize();
        if (content.width<=0.f || content.height<=0.f || !CCRectMake(0,0,content.width,content.height).containsPoint(point))
            continue;
        commitTransform();
        selectedKey=it->key;draggingKey=it->key;
        auto local=node->getParent()->convertToNodeSpace(world);
        dragOffset.x=node->getPositionX()-local.x;dragOffset.y=node->getPositionY()-local.y;
        syncToolbar();syncTransform();paint();return true;
    }
    return false;
}

void InterfaceOverlay::touchMoved(cocos2d::CCTouch* touch,cocos2d::CCEvent*) {
    if (draggingKey.empty() || !touch) return;
    auto target=find(draggingKey);auto node=target?target->node.lock():Ref<cocos2d::CCNode>{};
    if (!node.data() || !node->getParent()) return;
    auto local=node->getParent()->convertToNodeSpace(touch->getLocation())+dragOffset;
    auto& row=edit(*target);row.x=local.x;row.y=local.y;dirty=true;
    render(*target);paint();
}

void InterfaceOverlay::touchEnded(cocos2d::CCTouch*,cocos2d::CCEvent*) {
    if (!draggingKey.empty()) persist();
    draggingKey.clear();
}

void InterfaceOverlay::persist() {
    if (!dirty) return;
    dirty=!DataStore::saveScreen(screenName,snapshot());
    if (dirty) Notification::create("No se pudo guardar la interfaz en disco.",NotificationIcon::Warning,3.f)->show();
}

std::vector<LayoutItem> InterfaceOverlay::snapshot() const {
    std::vector<LayoutItem> values;
    values.reserve(layout.size());
    for (auto const& [key,value]:layout) values.push_back(value);
    std::ranges::sort(values,{},&LayoutItem::key);
    return values;
}

void InterfaceOverlay::apply(std::vector<LayoutItem> const& values) {
    fieldsChanged=false;
    for (auto const& target:targets) if (layout.contains(target.key)) restoreNode(target);
    layout.clear();
    for (auto const& value:values) layout.insert_or_assign(value.key,value);
    if (auto root=scene.lock()) for (auto const& item:targets) {
        if (auto node=item.node.lock();node.data() && !layout.contains(item.key) && !item.text) {
            auto alias=layout.find(pathKey(root.data(),node.data(),true));
            if (alias==layout.end()) continue;
            auto value=alias->second;layout.erase(alias);value.key=item.key;
            layout.emplace(item.key,std::move(value));
        }
    }
    scan();
    for (auto const& target:targets) render(target);
    dirty=true;selectedKey.clear();transforming=false;syncToolbar();syncTransform();persist();paint();
}

void InterfaceOverlay::togglePulse() {
    commitTransform();
    auto target=find(selectedKey);
    if (!target || !target->node.lock().data()) {
        Notification::create("Selecciona un boton o texto para activar su pulso.",NotificationIcon::Info,2.5f)->show();
        return;
    }
    auto& row=edit(*target);row.pulse=!row.pulse;dirty=true;
    persist();syncToolbar();paint();
}

void InterfaceOverlay::restore() {
    fieldsChanged=false;
    for (auto const& target:targets) if (layout.contains(target.key)) restoreNode(target);
    layout.clear();dirty=true;
    selectedKey.clear();draggingKey.clear();transforming=false;
    syncToolbar();syncTransform();persist();paint();
    Notification::create("Se restauro la interfaz original de esta pantalla.",NotificationIcon::Success,2.5f)->show();
}

void InterfaceOverlay::update(float dt) {
    scanClock+=dt;
    if (scanClock>=.30f) {scanClock=0.f;scan();}
    bool pulsing=false;
    for (auto const& target:targets) {
        auto found=layout.find(target.key);
        pulsing|=found!=layout.end() && found->second.pulse;
    }
    float scale=1.f;
    if (pulsing) {
        auto signal=meter.peak();
        refreshMeter-=dt;
        if (refreshMeter<=0.f && (meter.empty() || signal<.0005f)) {meter.refresh();refreshMeter=1.5f;}
        float strength=float(Mod::get()->getSettingValue<int64_t>("pulse-strength"))*.01f;
        float sensitivity=float(Mod::get()->getSettingValue<int64_t>("pulse-sensitivity"))*.01f;
        scale=beat.advance(signal,dt,strength,sensitivity);
    } else {
        refreshMeter=0.f;
        if (!meter.empty()) meter.reset();
        beat.advance(0.f,dt,0.f,.65f);
    }
    for (auto const& target:targets) render(target,scale);
    if (editing) paint();
}

bool TemplatesPopup::init(InterfaceController* owner) {
    controller=owner;
    if (!Popup::init(390.f,286.f)) return false;
    m_bgSprite->setVisible(false);
    auto draw=CCDrawNode::create();m_mainLayer->addChild(draw,-1);
    std::array<CCPoint,4> corners {{{0,0},{390,0},{390,286},{0,286}}};
    draw->drawPolygon(corners.data(),4,ccc4f(.075f,.06f,.11f,.98f),1.f,ccc4f(.45f,.36f,.59f,1.f));
    auto title=CCLabelTTF::create("INTERFACE TEMPLATES","Arial",17.f);title->setPosition({195,255});m_mainLayer->addChild(title);
    nameField=TextInput::create(186,"Template name","chatFont.fnt");nameField->setPosition({106,221});nameField->setMaxCharCount(36);m_mainLayer->addChild(nameField);
    chip(m_buttonMenu,this,menu_selector(TemplatesPopup::saveTap),"Guardar actual",{296,221},138,21);
    for (std::size_t i=0;i<rows.size();++i) {
        rows[i]=chip(m_buttonMenu,this,menu_selector(TemplatesPopup::pickTap),"",
            {195,184.f-28.f*float(i)},350,22,&rowLabels[i]);
        rows[i]->setTag(static_cast<int>(i));
    }
    auto previous=CCMenuItemSpriteExtra::create(ButtonSprite::create("<","goldFont.fnt","GJ_button_04.png",.48f),this,menu_selector(TemplatesPopup::prevTap));
    previous->setPosition({113,43});m_buttonMenu->addChild(previous);
    auto next=CCMenuItemSpriteExtra::create(ButtonSprite::create(">","goldFont.fnt","GJ_button_04.png",.48f),this,menu_selector(TemplatesPopup::nextTap));
    next->setPosition({159,43});m_buttonMenu->addChild(next);
    auto remove=CCMenuItemSpriteExtra::create(ButtonSprite::create("Delete","goldFont.fnt","GJ_button_06.png",.5f),this,menu_selector(TemplatesPopup::removeTap));
    remove->setPosition({320,43});m_buttonMenu->addChild(remove);
    auto close=CCMenuItemSpriteExtra::create(ButtonSprite::create("Close","goldFont.fnt","GJ_button_04.png",.5f),this,menu_selector(TemplatesPopup::closeTap));
    close->setPosition({72,43});m_buttonMenu->addChild(close);
    status=CCLabelTTF::create("Templates are stored on this device.","Arial",9.f);status->setPosition({195,18});m_mainLayer->addChild(status);
    refresh();return true;
}

void TemplatesPopup::onExit() {
    auto active=InterfaceController::get();
    if (auto current=active?active->current():nullptr) current->setModal(false);
    Popup::onExit();
}

void TemplatesPopup::refresh() {
    entries=DataStore::templates();
    auto pages=std::max<std::size_t>(1,(entries.size()+rows.size()-1)/rows.size());page=std::min(page,pages-1);
    for (std::size_t i=0;i<rows.size();++i) {
        auto at=page*rows.size()+i;bool valid=at<entries.size();rows[i]->setVisible(valid);rows[i]->setEnabled(valid);
        rowLabels[i]->setVisible(valid);
        if (!valid) {continue;}
        auto const& value=entries[at];
        rowLabels[i]->setString(fmt::format("{}   /   {}",value.name,value.screen).c_str());
    }
    if (picked && *picked>=entries.size()) picked.reset();
}

void TemplatesPopup::saveTap(CCObject*) {
    auto overlay=controller?controller->current():nullptr;
    if (!overlay) return;
    if (!DataStore::saveTemplate(nameField->getString(),overlay->screen(),overlay->snapshot())) {
        status->setString("Enter a name and keep up to 40 templates.");return;
    }
    status->setString("Template saved for this screen.");refresh();
}

void TemplatesPopup::pickTap(CCObject* sender) {
    auto at=page*rows.size()+std::size_t(static_cast<cocos2d::CCNode*>(sender)->getTag());
    if (at>=entries.size()) return;
    picked=at;
    auto overlay=controller?controller->current():nullptr;
    if (!overlay || entries[at].screen!=overlay->screen()) {
        status->setString("This template belongs to a different screen.");return;
    }
    overlay->apply(entries[at].items);status->setString("Template applied.");
}

void TemplatesPopup::removeTap(CCObject*) {
    if (!picked || *picked>=entries.size()) {status->setString("Select a template first.");return;}
    DataStore::removeTemplate(entries[*picked].name,entries[*picked].screen);picked.reset();refresh();
    status->setString("Template deleted.");
}

void TemplatesPopup::prevTap(CCObject*) {if(page) --page;refresh();}
void TemplatesPopup::nextTap(CCObject*) {if((page+1)*rows.size()<entries.size()) ++page;refresh();}

}

$on_mod(Loaded) {
    Loader::get()->queueInMainThread([] {
        interface_studio::InterfaceController::start();
        listenForKeybindSettingPresses("open-editor",[](Keybind const&,bool down,bool repeat,double) {
            if (!down || repeat) return false;
            return interface_studio::InterfaceController::toggleEditor();
        });
    });
}

$on_game(Exiting) {
    interface_studio::InterfaceController::stop();
}
