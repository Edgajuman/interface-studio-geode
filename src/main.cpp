#include <Geode/Geode.hpp>
#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/CCMenuItemSpriteExtra.hpp>
#include <Geode/binding/EditorPauseLayer.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/MenuLayer.hpp>
#include <Geode/binding/PauseLayer.hpp>
#include <Geode/cocos/touch_dispatcher/CCTouchDispatcher.h>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <memory>
#include <ranges>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace geode::prelude;

namespace interface_studio {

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
        if (!found.empty()) meters=std::move(found);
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
};
struct SavedTemplate {
    std::string name,screen;
    std::vector<LayoutItem> items;
};

class DataStore {
    static matjson::Value data() {
        return Mod::get()->getSavedValue<matjson::Value>("interface-data-v1",matjson::Value::object());
    }
    static matjson::Value encode(std::vector<LayoutItem> const& items) {
        auto rows=matjson::Value::array();
        for (auto const& item:items) {
            auto row=matjson::Value::object();
            row["key"]=item.key;row["x"]=item.x;row["y"]=item.y;row["sx"]=item.sx;row["sy"]=item.sy;row["pulse"]=item.pulse;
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
            if (!item.key.empty() && std::isfinite(item.x) && std::isfinite(item.y) && std::isfinite(item.sx) && std::isfinite(item.sy))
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
    static void saveScreen(std::string const& name,std::vector<LayoutItem> const& items) {
        auto root=data();
        auto all=matjson::Value::object();
        if (auto stored=root.get("screens");stored.isOk()) all=stored.unwrap();
        all[name]=encode(items);root["screens"]=all;
        Mod::get()->setSavedValue("interface-data-v1",root);
    }
    static std::vector<SavedTemplate> templates() {
        std::vector<SavedTemplate> result;
        auto value=data().get("templates");
        if (!value.isOk()) return result;
        auto rows=value.unwrap().asArray();
        if (!rows.isOk()) return result;
        for (auto const& row:rows.unwrap()) {
            SavedTemplate item;
            item.name=row.get<std::string>("name").unwrapOrDefault();
            item.screen=row.get<std::string>("screen").unwrapOrDefault();
            item.items=decode(row["items"]);
            if (!item.name.empty() && !item.items.empty()) result.push_back(std::move(item));
        }
        return result;
    }
    static bool saveTemplate(std::string name,std::string const& screen,std::vector<LayoutItem> const& items) {
        if (items.empty()) return false;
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
        auto root=data();root["templates"]=array;Mod::get()->setSavedValue("interface-data-v1",root);
        return true;
    }
    static bool removeTemplate(std::string const& name,std::string const& screen) {
        auto all=templates();auto old=all.size();
        std::erase_if(all,[&](auto const& item){return item.name==name && item.screen==screen;});
        if (all.size()==old) return false;
        auto array=matjson::Value::array();
        for (auto const& item:all) {auto row=matjson::Value::object();row["name"]=item.name;row["screen"]=item.screen;row["items"]=encode(item.items);array.push(row);}
        auto root=data();root["templates"]=array;Mod::get()->setSavedValue("interface-data-v1",root);return true;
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
public:
    static void open(InterfaceController* owner) {
        auto popup=new TemplatesPopup;
        if (!popup->init(owner)) {delete popup;return;}
        popup->autorelease();popup->show();
    }
};

class InterfaceOverlay final : public cocos2d::CCNode, public cocos2d::CCTouchDelegate {
    struct Target {
        std::string key;
        WeakRef<cocos2d::CCNode> node;
        CCPoint original{};
        float originalX=1.f,originalY=1.f,lastX=1.f,lastY=1.f;
        bool pulse=false,managed=false,title=false;
    };
    InterfaceController* controller=nullptr;
    WeakRef<cocos2d::CCNode> scene;
    std::vector<Target> targets;
    CCDrawNode* marks=nullptr;
    CCMenu* toolbar=nullptr;
    CCLabelTTF* stateLabel=nullptr;
    std::string screenName="screen";
    std::string selectedKey;
    std::string draggingKey;
    CCPoint dragOffset{};
    BeatPulse beat;
    OutputMeter meter;
    float scanClock=0.f,meterClock=.5f,quietClock=0.f,signal=0.f;
    bool editing=false;

    static std::string screenOf(cocos2d::CCNode* root);
    static bool titleSprite(cocos2d::CCNode* node) {
        auto sprite=typeinfo_cast<CCSprite*>(node);
        if (!sprite) return false;
        auto frame=CCSpriteFrameCache::sharedSpriteFrameCache()->spriteFrameByName("GJ_logo_001.png");
        return frame && sprite->getTexture()==frame->getTexture() && sprite->getTextureRect().equals(frame->getRect());
    }
    static std::string pathKey(cocos2d::CCNode* root,cocos2d::CCNode* node) {
        std::vector<std::string> parts;
        for (auto current=node;current && current!=root;current=current->getParent()) {
            auto parent=current->getParent();if (!parent) break;
            int index=0;
            auto children=parent->getChildren();
            for (unsigned i=0;children && i<children->count();++i) if (children->objectAtIndex(i)==current) {index=static_cast<int>(i);break;}
            auto id=current->getID();
            parts.push_back(fmt::format("{}:{}",index,id.empty()?"_":id));
        }
        std::ranges::reverse(parts);
        std::string out;
        for (auto const& part:parts) {out.push_back('/');out+=part;}
        return out;
    }
    static void gather(cocos2d::CCNode* root,cocos2d::CCNode* node,std::vector<Target>& found) {
        if (!node || !node->isVisible()) return;
        if (node->getID()=="akiomae.interface-studio/overlay") return;
        if (typeinfo_cast<CCMenuItem*>(node) || titleSprite(node)) {
            auto key=pathKey(root,node);
            if (!key.empty()) {
                Target item;item.key=std::move(key);item.node=WeakRef<cocos2d::CCNode>(node);item.title=titleSprite(node);
                found.push_back(std::move(item));
            }
        }
        auto children=node->getChildren();
        for (unsigned i=0;children && i<children->count();++i)
            if (auto child=typeinfo_cast<cocos2d::CCNode*>(children->objectAtIndex(i))) gather(root,child,found);
    }
    void buildToolbar();
    void scan();
    void paint();
    bool touchBegan(cocos2d::CCTouch*,cocos2d::CCEvent*);
    void touchMoved(cocos2d::CCTouch*,cocos2d::CCEvent*);
    void touchEnded(cocos2d::CCTouch*,cocos2d::CCEvent*);
    void touchCancelled(cocos2d::CCTouch*,cocos2d::CCEvent*) { touchEnded(nullptr,nullptr); }
    Target* find(std::string const& key) {
        auto found=std::ranges::find_if(targets,[&](auto const& item){return item.key==key;});
        return found==targets.end()?nullptr:&*found;
    }
    static CCMenuItemSpriteExtra* button(char const* title,CCObject* target,SEL_MenuHandler callback,float scale=.62f) {
        auto sprite=ButtonSprite::create(title,"goldFont.fnt","GJ_button_04.png",scale);
        return sprite?CCMenuItemSpriteExtra::create(sprite,target,callback):nullptr;
    }
public:
    void onEnter() override {
        cocos2d::CCNode::onEnter();
        cocos2d::CCTouchDispatcher::get()->addTargetedDelegate(this,-500,true);
    }
    void onExit() override {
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
        editing=value;selectedKey.clear();draggingKey.clear();
        if (toolbar) toolbar->setVisible(editing);
        if (stateLabel) {stateLabel->setString(editing?"LAYOUT EDITOR ON":"INTERFACE STUDIO");stateLabel->setVisible(editing);}
        paint();
    }
    bool isEditing() const {return editing;}
    void togglePulse();
    void restore();
    void persist();
    void toggleEditing(CCObject*) {setEditing(!editing);}
    void pulseTap(CCObject*) {togglePulse();}
    void restoreTap(CCObject*) {restore();}
    void templatesTap(CCObject*) {TemplatesPopup::open(controller);}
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
        if (!current || old.data()==current) return;
        if (auto previous=overlay.lock();previous.data()) previous->removeFromParentAndCleanup(true);
        currentScene=WeakRef<cocos2d::CCNode>(current);
        auto child=new InterfaceOverlay;
        if (!child->init(this,current)) {delete child;return;}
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
        instance=node;node->retain();node->schedule(schedule_selector(InterfaceController::update),.12f);
        node->attach();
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

std::string InterfaceOverlay::screenOf(cocos2d::CCNode* root) {
    std::function<std::string(cocos2d::CCNode*)> visit;
    visit=[&](cocos2d::CCNode* node) -> std::string {
        if (!node) return {};
        if (typeinfo_cast<MenuLayer*>(node)) return "main-menu";
        if (typeinfo_cast<PauseLayer*>(node)) return "game-pause";
        if (typeinfo_cast<EditorPauseLayer*>(node)) return "editor-pause";
        if (typeinfo_cast<LevelEditorLayer*>(node)) return "level-editor";
        auto children=node->getChildren();
        for (unsigned i=0;children && i<children->count();++i)
            if (auto child=typeinfo_cast<cocos2d::CCNode*>(children->objectAtIndex(i))) if (auto found=visit(child);!found.empty()) return found;
        return {};
    };
    if (auto known=visit(root);!known.empty()) return known;
    return "scene-layout";
}

bool InterfaceOverlay::init(InterfaceController* owner,cocos2d::CCNode* root) {
    if (!cocos2d::CCNode::init()) return false;
    controller=owner;scene=WeakRef<cocos2d::CCNode>(root);setID("akiomae.interface-studio/overlay");
    setContentSize(CCDirector::sharedDirector()->getWinSize());
    marks=CCDrawNode::create();addChild(marks,100);
    buildToolbar();
    screenName=screenOf(root);scan();schedule(schedule_selector(InterfaceOverlay::update),1.f/30.f);
    return true;
}

void InterfaceOverlay::buildToolbar() {
    auto size=CCDirector::sharedDirector()->getWinSize();
    toolbar=CCMenu::create();toolbar->setPosition({0,0});toolbar->setID("akiomae.interface-studio/toolbar");addChild(toolbar,200);
    auto add=[&](char const* text,float fraction,SEL_MenuHandler handler) {
        if (auto item=button(text,this,handler,.48f)) {item->setPosition({std::clamp(size.width*fraction,40.f,size.width-40.f),size.height-25.f});toolbar->addChild(item);}
    };
    add("Editar",.12f,menu_selector(InterfaceOverlay::toggleEditing));
    add("Pulso",.30f,menu_selector(InterfaceOverlay::pulseTap));
    add("Plantillas",.50f,menu_selector(InterfaceOverlay::templatesTap));
    add("Restaurar",.72f,menu_selector(InterfaceOverlay::restoreTap));
    add("Listo",.89f,menu_selector(InterfaceOverlay::finishTap));
    toolbar->setVisible(false);
    stateLabel=CCLabelTTF::create("INTERFACE STUDIO","Arial",9.f);
    if (stateLabel) {stateLabel->setAnchorPoint({0,1});stateLabel->setPosition({15,size.height-42});stateLabel->setColor({194,166,255});addChild(stateLabel,201);stateLabel->setVisible(false);}
}

void InterfaceOverlay::scan() {
    auto root=scene.lock();if (!root.data()) return;
    screenName=screenOf(root.data());
    std::vector<Target> found;gather(root.data(),root.data(),found);
    auto saved=DataStore::screen(screenName);
    std::unordered_map<std::string,LayoutItem> byKey;
    for (auto const& row:saved) byKey.emplace(row.key,row);
    for (auto& item:found) {
        auto node=item.node.lock();if (!node.data()) continue;
        auto old=std::ranges::find_if(targets,[&](auto const& previous){return previous.key==item.key;});
        if (old!=targets.end()) {
            item.original=old->original;item.originalX=old->originalX;item.originalY=old->originalY;
            item.pulse=old->pulse;item.managed=old->managed;item.lastX=old->lastX;item.lastY=old->lastY;
        } else {
            item.original=node->getPosition();item.originalX=node->getScaleX();item.originalY=node->getScaleY();
            if (auto stored=byKey.find(item.key);stored!=byKey.end()) {
                node->setPosition({stored->second.x,stored->second.y});node->setScaleX(stored->second.sx);node->setScaleY(stored->second.sy);
                item.pulse=stored->second.pulse;item.managed=true;item.lastX=stored->second.sx;item.lastY=stored->second.sy;
            }
        }
    }
    targets=std::move(found);
    if (!selectedKey.empty() && !find(selectedKey)) selectedKey.clear();
    paint();
}

void InterfaceOverlay::paint() {
    if (!marks) return;
    marks->clear();
    if (!editing) return;
    auto root=scene.lock();if (!root.data()) return;
    auto convert=[&](CCPoint point){return convertToNodeSpace(point);};
    for (auto const& target:targets) {
        auto node=target.node.lock();if (!node.data() || !node->getParent()) continue;
        auto center=node->getParent()->convertToWorldSpace(node->getPosition());
        auto content=node->getContentSize();
        auto sx=std::max(.2f,std::abs(node->getScaleX())),sy=std::max(.2f,std::abs(node->getScaleY()));
        auto halfW=std::max(8.f,content.width*sx*.5f),halfH=std::max(8.f,content.height*sy*.5f);
        auto a=convert({center.x-halfW,center.y-halfH}),b=convert({center.x+halfW,center.y+halfH});
        auto color=target.key==selectedKey?ccc4f(.76f,.56f,1.f,.96f):target.pulse?ccc4f(.35f,.9f,.83f,.88f):ccc4f(.9f,.88f,1.f,.58f);
        marks->drawSegment({a.x,a.y},{b.x,a.y},1.25f,color);
        marks->drawSegment({b.x,a.y},{b.x,b.y},1.25f,color);
        marks->drawSegment({b.x,b.y},{a.x,b.y},1.25f,color);
        marks->drawSegment({a.x,b.y},{a.x,a.y},1.25f,color);
    }
}

bool InterfaceOverlay::touchBegan(cocos2d::CCTouch* touch,cocos2d::CCEvent*) {
    if (!editing || !touch || !scene.lock().data()) return false;
    auto world=touch->getLocation();
    auto size=CCDirector::sharedDirector()->getWinSize();
    if (world.y>size.height-56.f && world.x<470.f) return false;
    for (auto it=targets.rbegin();it!=targets.rend();++it) {
        auto node=it->node.lock();if (!node.data() || !node->getParent()) continue;
        auto center=node->getParent()->convertToWorldSpace(node->getPosition());
        auto content=node->getContentSize();
        auto w=std::max(22.f,content.width*std::abs(node->getScaleX())),h=std::max(22.f,content.height*std::abs(node->getScaleY()));
        CCRect bounds=CCRectMake(center.x-w*.5f,center.y-h*.5f,w,h);
        if (!bounds.containsPoint(world)) continue;
        selectedKey=it->key;draggingKey=it->key;
        auto local=node->getParent()->convertToNodeSpace(world);
        dragOffset.x=node->getPositionX()-local.x;dragOffset.y=node->getPositionY()-local.y;
        paint();return true;
    }
    return false;
}

void InterfaceOverlay::touchMoved(cocos2d::CCTouch* touch,cocos2d::CCEvent*) {
    if (draggingKey.empty() || !touch) return;
    auto target=find(draggingKey);auto node=target?target->node.lock():Ref<cocos2d::CCNode>{};
    if (!node.data() || !node->getParent()) return;
    auto local=node->getParent()->convertToNodeSpace(touch->getLocation());
    node->setPosition(local+dragOffset);target->managed=true;paint();
}

void InterfaceOverlay::touchEnded(cocos2d::CCTouch*,cocos2d::CCEvent*) {
    if (!draggingKey.empty()) persist();
    draggingKey.clear();
}

void InterfaceOverlay::persist() {
    std::vector<LayoutItem> values;
    for (auto& target:targets) if (auto node=target.node.lock();node.data()) {
        target.managed=true;
        values.push_back({target.key,node->getPositionX(),node->getPositionY(),target.pulse?target.originalX:node->getScaleX(),target.pulse?target.originalY:node->getScaleY(),target.pulse});
    }
    DataStore::saveScreen(screenName,values);
}

std::vector<LayoutItem> InterfaceOverlay::snapshot() const {
    std::vector<LayoutItem> values;
    for (auto const& target:targets) if (auto node=target.node.lock();node.data())
        values.push_back({target.key,node->getPositionX(),node->getPositionY(),target.pulse?target.originalX:node->getScaleX(),target.pulse?target.originalY:node->getScaleY(),target.pulse});
    return values;
}

void InterfaceOverlay::apply(std::vector<LayoutItem> const& values) {
    for (auto const& value:values) if (auto target=find(value.key);target) if (auto node=target->node.lock();node.data()) {
        node->setPosition({value.x,value.y});node->setScaleX(value.sx);node->setScaleY(value.sy);
        target->pulse=value.pulse;target->managed=true;target->lastX=value.sx;target->lastY=value.sy;
    }
    selectedKey.clear();persist();paint();
}

void InterfaceOverlay::togglePulse() {
    auto target=find(selectedKey);
    if (!target) {Notification::create("Selecciona un control en modo Editar para activar su pulso.",NotificationIcon::Info,2.5f)->show();return;}
    target->pulse=!target->pulse;
    if (!target->pulse) if (auto node=target->node.lock();node.data()) {node->setScaleX(target->originalX);node->setScaleY(target->originalY);target->lastX=target->originalX;target->lastY=target->originalY;}
    persist();paint();
}

void InterfaceOverlay::restore() {
    for (auto& target:targets) if (auto node=target.node.lock();node.data()) {
        node->setPosition(target.original);node->setScaleX(target.originalX);node->setScaleY(target.originalY);target.pulse=false;target.managed=false;
    }
    selectedKey.clear();persist();paint();
    Notification::create("Se restauró la posición original de los controles visibles.",NotificationIcon::Success,2.5f)->show();
}

void InterfaceOverlay::update(float dt) {
    scanClock+=dt;meterClock+=dt;
    if (scanClock>=.45f) {scanClock=0.f;scan();}
    if (meterClock>=.025f) {meterClock=0.f;signal=meter.peak();quietClock=signal>.0005f?0.f:quietClock+dt;}
    if (meter.empty() || quietClock>1.1f) {meter.refresh();quietClock=0.f;}
    float strength=float(Mod::get()->getSettingValue<int64_t>("pulse-strength"))*.01f;
    float sensitivity=float(Mod::get()->getSettingValue<int64_t>("pulse-sensitivity"))*.01f;
    auto scale=beat.advance(signal,dt,strength,sensitivity);
    bool changed=false;
    for (auto& target:targets) {
        auto node=target.node.lock();if (!node.data() || !target.pulse) continue;
        auto x=node->getScaleX(),y=node->getScaleY();
        if (!target.managed || std::abs(x-target.lastX)>.002f) target.originalX=x;
        if (!target.managed || std::abs(y-target.lastY)>.002f) target.originalY=y;
        target.lastX=target.originalX*scale;target.lastY=target.originalY*scale;
        node->setScaleX(target.lastX);node->setScaleY(target.lastY);target.managed=true;changed=true;
    }
    if (changed) paint();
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
    auto save=CCMenuItemSpriteExtra::create(ButtonSprite::create("Save current","goldFont.fnt","GJ_button_01.png",.55f),this,menu_selector(TemplatesPopup::saveTap));
    save->setPosition({296,221});m_buttonMenu->addChild(save);
    for (std::size_t i=0;i<rows.size();++i) {
        rows[i]=CCMenuItemSpriteExtra::create(ButtonSprite::create("","goldFont.fnt","GJ_button_04.png",.48f),this,menu_selector(TemplatesPopup::pickTap));
        rows[i]->setTag(static_cast<int>(i));rows[i]->setPosition({195,184.f-28.f*float(i)});m_buttonMenu->addChild(rows[i]);
        rowLabels[i]=CCLabelTTF::create("","Arial",9.f);rowLabels[i]->setPosition({195,184.f-28.f*float(i)});m_mainLayer->addChild(rowLabels[i],5);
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
