// Controller vibration on GDLoader-NX. Every event is off by default; each one has its own on/off switch and
// intensity in the mod settings (also reachable from the pause menu). The level events are the ones GD sends
// to its Event trigger (GJBaseGameLayer::gameEventTriggered). On a phone gdloader_rumble is null: nothing happens.
#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/FMODAudioEngine.hpp>
#include <Geode/modify/PauseLayer.hpp>

using namespace geode::prelude;

extern "C" __attribute__((weak)) void gdloader_rumble(int player, float amp, int ms);

namespace {
    // how long each event buzzes at 100 % duration (ms)
    int baseMs(int ev) {
        switch (ev) {
            case 1: return 30;  case 2: return 40;  case 3: return 60;  case 4: return 80;  case 5: return 120;
            case 65: return 60; case 66: return 90; case 67: return 130; case 68: return 180;
            case 60: case 64: return 120;
            case 69: case 70: case 71: case 72: case 73: case 74: return 35;
            default: return (ev >= 25 && ev <= 33) || (ev >= 50 && ev <= 59) ? 100 : 70;
        }
    }

    void buzz(std::string const& key, int player, int ms) {
        if (!gdloader_rumble) return;
        auto mod = Mod::get();
        if (!mod->getSettingValue<bool>(key)) return;
        int64_t power = mod->getSettingValue<int64_t>(key + "-power");
        int64_t dur = mod->getSettingValue<int64_t>("rumble-duration");
        gdloader_rumble(player, power / 100.f, (int)(ms * dur / 100));
    }
}

class $modify(RumbleGameLayer, GJBaseGameLayer) {
    void gameEventTriggered(GJGameEvent event, int material, int playerID) {
        GJBaseGameLayer::gameEventTriggered(event, material, playerID);
        int ev = (int)event;
        static int logged = 0;
        if (logged < 20) { logged++; log::info("game event {} (material {}, player {})", ev, material, playerID); }
        if (ev >= 1 && ev <= 74) buzz(fmt::format("ev-{}", ev), playerID == 2 ? 2 : 1, baseMs(ev));
    }
};

class $modify(RumblePlayer, PlayerObject) {
    void playerDestroyed(bool noEffects) {
        PlayerObject::playerDestroyed(noEffects);
        buzz("death", m_isSecondPlayer ? 2 : 1, 300);
    }
};

class $modify(RumblePlayLayer, PlayLayer) {
    void levelComplete() {
        PlayLayer::levelComplete();
        buzz("complete", 1, 600);
        buzz("complete", 2, 600);
    }
};

class $modify(RumbleAudio, FMODAudioEngine) {
    int playEffect(std::string path, float speed, float p1, float volume) {
        buzz("sfx", 1, 50);
        return FMODAudioEngine::playEffect(path, speed, p1, volume);
    }
};

class $modify(RumblePause, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        if (!gdloader_rumble) return;
        auto spr = ButtonSprite::create("Vibracion", "goldFont.fnt", "GJ_button_04.png", .7f);
        spr->setScale(.7f);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(RumblePause::onRumbleSettings));
        auto menu = CCMenu::create();
        menu->addChild(btn);
        auto win = CCDirector::get()->getWinSize();
        menu->setPosition({ win.width - 60.f, 25.f });
        menu->setID("switch-rumble-menu"_spr);
        this->addChild(menu, 10);
    }
    void onRumbleSettings(CCObject*) {
        openSettingsPopup(Mod::get(), false);
    }
};
