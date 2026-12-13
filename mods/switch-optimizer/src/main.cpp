// Switch Optimizer: optimizations for Geometry Dash running on a Nintendo Switch through GDLoader-NX
// (Tegra X1: 4x Cortex-A57, plenty of RAM, PNG decoding on the main thread is the expensive part).
#include <Geode/Geode.hpp>
#include <Geode/modify/CCTextureCache.hpp>
#include <Geode/modify/CCParticleSystemQuad.hpp>

#include <deque>
#include <string>
#include <string_view>

using namespace geode::prelude;

namespace {
    // Level art GD unloads when a level ends and reloads (decoding the PNG again) for the next scene.
    bool isLevelArt(std::string_view key) {
        if (auto slash = key.find_last_of('/'); slash != std::string_view::npos) key.remove_prefix(slash + 1);
        return key.starts_with("game_bg_") || key.starts_with("groundSquare_") || key.starts_with("fg_") ||
               key.starts_with("PlayerExplosion_");
    }

    // Most recently "removed" level textures, kept in the cache; the oldest are really removed past the cap.
    std::deque<std::string> g_kept;
}

class $modify(SwitchTextureCache, CCTextureCache) {
    void removeTextureForKey(char const* key) {
        if (!key || !Mod::get()->getSettingValue<bool>("keep-level-textures") || !isLevelArt(key)) {
            CCTextureCache::removeTextureForKey(key);
            return;
        }
        std::string k = key;
        std::erase(g_kept, k);
        g_kept.push_back(std::move(k));
        auto cap = static_cast<size_t>(std::max<int64_t>(1, Mod::get()->getSettingValue<int64_t>("texture-cache-size")));
        while (g_kept.size() > cap) {
            std::string old = std::move(g_kept.front());
            g_kept.pop_front();
            CCTextureCache::removeTextureForKey(old.c_str());
        }
    }
};

class $modify(SwitchParticles, CCParticleSystemQuad) {
    bool initWithTotalParticles(unsigned int count, bool hasTexture) {
        auto cap = Mod::get()->getSettingValue<int64_t>("max-particles");
        if (cap > 0 && count > static_cast<unsigned int>(cap)) count = static_cast<unsigned int>(cap);
        return CCParticleSystemQuad::initWithTotalParticles(count, hasTexture);
    }
};

$on_mod(Loaded) {
    log::info("Switch Optimizer loaded (keep level textures: {}, cache: {}, max particles: {})",
              Mod::get()->getSettingValue<bool>("keep-level-textures"),
              Mod::get()->getSettingValue<int64_t>("texture-cache-size"),
              Mod::get()->getSettingValue<int64_t>("max-particles"));
}
