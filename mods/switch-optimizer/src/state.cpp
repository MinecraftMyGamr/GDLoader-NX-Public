// Tells GDLoader-NX what the game is doing so it can adapt the controls: whether a level is running, whether
// a menu is shown over it (pause / end screen), and whether the level is 2-player and/or platformer.
// On a normal Android phone the loader function does not exist (weak symbol = null) and nothing happens.
#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>

using namespace geode::prelude;

extern "C" __attribute__((weak)) void gdloader_game_state(int inLevel, int menuOverlay, int twoPlayer, int platformer);
// GDLoader-NX asks to leave the level (2-player level started without one Joy-Con per player)
extern "C" __attribute__((weak)) int gdloader_poll_quit();
// GDLoader-NX: controller buttons for the level (GD's Android build has no keyboard platformer controls)
extern "C" __attribute__((weak)) int gdloader_level_input();

namespace {
    int g_two = 0, g_plat = 0, g_prev = 0;

    void report(int inLevel, int overlay) {
        if (gdloader_game_state) gdloader_game_state(inLevel, overlay, g_two, g_plat);
    }
}

class $modify(SwitchStatePlayLayer, PlayLayer) {
    bool init(GJGameLevel* level, bool dontCreateObjects) {
        if (!PlayLayer::init(level, dontCreateObjects)) return false;
        g_two = m_levelSettings && m_levelSettings->m_twoPlayerMode ? 1 : 0;
        g_plat = m_isPlatformer ? 1 : 0;
        report(1, 0);
        if (gdloader_poll_quit) this->schedule(schedule_selector(SwitchStatePlayLayer::switchPoll), 0.1f);
        g_prev = 0;
        if (gdloader_level_input) this->schedule(schedule_selector(SwitchStatePlayLayer::switchInput));
        return true;
    }
    // press / release GD's buttons like the touch controls do: 1 jump, 2 left, 3 right
    void switchInput(float) {
        int now = gdloader_level_input();
        int changed = now ^ g_prev;
        if (!changed) return;
        g_prev = now;
        static const struct { int bit, button; bool p1; } map[] = {
            {1, 1, true}, {2, 2, true}, {4, 3, true}, {16, 1, false}, {32, 2, false}, {64, 3, false},
        };
        for (auto const& m : map)
            if (changed & m.bit) this->handleButton((now & m.bit) != 0, m.button, m.p1);
    }
    void switchPoll(float) {
        if (!gdloader_poll_quit()) return;
        this->unschedule(schedule_selector(SwitchStatePlayLayer::switchPoll));
        Loader::get()->queueInMainThread([] { if (auto pl = PlayLayer::get()) pl->onQuit(); });
    }
    void onQuit() {
        report(0, 0);
        g_two = g_plat = 0;
        PlayLayer::onQuit();
    }
    void pauseGame(bool unfocused) {
        PlayLayer::pauseGame(unfocused);
        report(1, 1);
    }
    void resume() {
        PlayLayer::resume();
        report(1, 0);
    }
    void resumeAndRestart(bool fromStart) {
        PlayLayer::resumeAndRestart(fromStart);
        report(1, 0);
    }
    void showEndLayer() {
        PlayLayer::showEndLayer();
        report(1, 1);
    }
    void resetLevel() {
        PlayLayer::resetLevel();
        report(1, 0);
    }
};
