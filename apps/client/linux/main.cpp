#include "draw.hpp"
#include "av/core/json.hpp"

#include <SDL3/SDL.h>
#include <GL/gl.h>
#include <chrono>
#include <format>
#include <iostream>

using namespace av::sim;
namespace fs = std::filesystem;

namespace {

void check(bool ok)
{
    if (!ok) throw std::runtime_error(SDL_GetError());
}

struct Display {
    SDL_Window* window{};
    SDL_GLContext context{};
    ~Display()
    {
        if (context) SDL_GL_DestroyContext(context);
        if (window) SDL_DestroyWindow(window);
        SDL_Quit();
    }
    void open(bool smoke)
    {
        check(SDL_Init(SDL_INIT_VIDEO));
        check(SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24));
        check(SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1));
        window = SDL_CreateWindow("AimVal", 1100, 700, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE |
                                  (smoke ? SDL_WINDOW_HIDDEN : 0));
        check(window);
        context = SDL_GL_CreateContext(window);
        check(context);
        SDL_GL_SetSwapInterval(1);
        if (!smoke) check(SDL_SetWindowRelativeMouseMode(window, true));
    }
};

// SDL's built-in bitmap font keeps the offline drills independent of downloaded UI packs.
struct Hud {
    SDL_Surface* surface{};
    SDL_Renderer* painter{};
    GLuint texture{};

    ~Hud()
    {
        if (texture) glDeleteTextures(1, &texture);
        SDL_DestroyRenderer(painter);
        SDL_DestroySurface(surface);
    }
    void initialize()
    {
        surface = SDL_CreateSurface(720, 36, SDL_PIXELFORMAT_RGBA32);
        check(surface);
        painter = SDL_CreateSoftwareRenderer(surface);
        check(painter);
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    void update(std::string_view stats, std::string_view controls)
    {
        SDL_SetRenderDrawColor(painter, 23, 30, 37, 255);
        SDL_RenderClear(painter);
        SDL_SetRenderDrawColor(painter, 247, 248, 249, 255);
        SDL_RenderDebugText(painter, 8, 5, std::string(stats).c_str());
        SDL_SetRenderDrawColor(painter, 191, 210, 220, 255);
        SDL_RenderDebugText(painter, 8, 21, std::string(controls).c_str());
        check(SDL_RenderPresent(painter));
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, surface->w, surface->h, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, surface->pixels);
    }
    void draw(SDL_Window* window) const
    {
        int w, h;
        if (!SDL_GetWindowSizeInPixels(window, &w, &h) || w < 1 || h < 1) return;
        const double left = -w * .5, top = h * .5;
        const double scale = std::min(1.0, double(w) / surface->w);
        const double right = left + scale * surface->w, bottom = top - scale * surface->h;
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, texture);
        glColor3f(1, 1, 1);
        glBegin(GL_QUADS);
        glTexCoord2f(0, 0); glVertex2d(left, top);
        glTexCoord2f(1, 0); glVertex2d(right, top);
        glTexCoord2f(1, 1); glVertex2d(right, bottom);
        glTexCoord2f(0, 1); glVertex2d(left, bottom);
        glEnd();
        glDisable(GL_TEXTURE_2D);
    }
};

enum class Next { quit, arena, surge };

Next play(Display& display, const fs::path& data, Next mode, bool smoke)
{
    const auto rules = data / "rulesets";
    auto bodies = DrillBodies::load(rules / "upstream-drills.json");
    auto movement = MovementRules::load_ruleset(rules, "valorant");
    auto weapons = WeaponRules::load(rules / "upstream-weapons.json", rules / "upstream.json");
    DrillFile drill;
    if (mode == Next::arena) {
        drill.doc = parse_scene_doc(av::read_json(data / "drills/arena.json"), "arena");
        drill.item.shareCode = "aimval-arena";
    } else {
        drill = load_shipped_drill(data, "surge-tracking.json");
    }
    const auto name = drill.doc.meta.name;
    const auto duration = drill.doc.rules.duration;
    const auto geometry = drill_render_blocks(drill.doc);
    const auto blocks = drill_blocks(drill.doc, false);
    CollisionWorld collision(blocks);
    std::vector<ProjectileTriangle> walls;
    for (const auto& t : drill_blocks(drill.doc, true))
        walls.push_back({t, ShotSurface::impenetrable});
    ProjectileWorld projectiles(walls);
    auto ground = drill_ground({}, blocks, movement.capsule().walkableNormal);
    DrillRound round(std::move(drill), rules / "upstream-drills.json", bodies, movement,
                     weapons, collision, projectiles, {.botGround = &ground});
    DrillInput input;
    input.movement.view = round.player().view;
    bool pressed = false;
    bool focused = SDL_GetWindowFlags(display.window) & SDL_WINDOW_INPUT_FOCUS;
    auto last = std::chrono::steady_clock::now();
    double budget = 0;
    Hud hud;
    hud.initialize();
    std::string title;
    bool sawTarget = false;
    for (;;) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
                return Next::quit;
            if (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED) focused = true;
            if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
                focused = false;
                pressed = false;
                input.shotView.reset();
                budget = 0;
            }
            if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
                switch (event.key.scancode) {
                case SDL_SCANCODE_ESCAPE: return Next::quit;
                case SDL_SCANCODE_RETURN: return mode;
                case SDL_SCANCODE_F1: return Next::arena;
                case SDL_SCANCODE_F2: return Next::surge;
                }
            }
            if (!focused) continue;
            if (event.type == SDL_EVENT_MOUSE_MOTION) {
                constexpr double radiansPerCount = glm::radians(.07 * .35);
                input.movement.view.yaw -= event.motion.xrel * radiansPerCount;
                input.movement.view.pitch = std::clamp(input.movement.view.pitch -
                    event.motion.yrel * radiansPerCount, -1.55, 1.55);
            }
            if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_LEFT) {
                pressed = true;
                input.shotView = input.movement.view;
            }
        }
        const auto now = std::chrono::steady_clock::now();
        if (focused) budget += std::min(.1, std::chrono::duration<double>(now - last).count());
        last = now;
        if (smoke) budget = 32 * tick_seconds;
        const auto keys = SDL_GetKeyboardState(nullptr);
        input.movement.forward = keys[SDL_SCANCODE_W] - keys[SDL_SCANCODE_S];
        input.movement.strafe = keys[SDL_SCANCODE_D] - keys[SDL_SCANCODE_A];
        input.movement.jump = keys[SDL_SCANCODE_SPACE];
        input.movement.crouch = keys[SDL_SCANCODE_LCTRL];
        input.movement.walk = keys[SDL_SCANCODE_LSHIFT];
        input.reload = keys[SDL_SCANCODE_R];
        while (budget >= tick_seconds && !round.result().complete) {
            input.fire = pressed || (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_LMASK);
            if (smoke) input.fire = round.tick() % 32 == 31;
            round.step(input);
            input.shotView.reset();
            pressed = false;
            budget -= tick_seconds;
        }
        const auto& result = round.result();
        const auto status = std::format("AimVal | {} | {} s | Score {:.0f} | Hits {} / {}",
            name, std::max(0, int(std::ceil(duration - round.tick()*tick_seconds))), result.score,
            result.hits, result.shots);
        if (status != title) {
            SDL_SetWindowTitle(display.window, status.c_str());
            hud.update(status, result.complete ? "Round complete   Enter: retry   F1/F2: change drill   Esc: quit"
                : "Mouse: aim/fire   WASD: move   R: reload   F1/F2: drills   Enter: restart   Esc: quit");
            title = status;
        }
        draw_round(display.window, round, bodies, geometry, input.movement.view);
        if (smoke && !sawTarget) {
            int w, h;
            check(SDL_GetWindowSizeInPixels(display.window, &w, &h));
            std::vector<unsigned char> pixels(static_cast<size_t>(w) * h * 4);
            glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            for (size_t i = 0; i < pixels.size(); i += 4) {
                if (pixels[i] > 240 && pixels[i+1] < 210 && pixels[i+2] < 90) {
                    sawTarget = true;
                    break;
                }
            }
        }
        hud.draw(display.window);
        if (smoke && result.complete) {
            if (!sawTarget || glGetError() != GL_NO_ERROR ||
                (mode == Next::arena && result.hits == 0))
                throw std::runtime_error("Drill smoke check failed: " + title);
            std::cout << title << '\n';
            return Next::quit;
        }
        check(SDL_GL_SwapWindow(display.window));
        SDL_Delay(focused || smoke ? 1 : 50);
    }
}

}

int main(int argc, char** argv)
{
    try {
        bool smoke = false;
        Next mode = Next::arena;
        for (int i = 1; i < argc; ++i) {
            const std::string_view arg = argv[i];
            if (arg == "--smoke") smoke = true;
            else if (arg == "surge-tracking") mode = Next::surge;
            else if (arg == "arena") mode = Next::arena;
            else throw std::runtime_error("Usage: aimval [arena|surge-tracking] [--smoke]");
        }
        Display display;
        display.open(smoke);
        const char* base = SDL_GetBasePath();
        check(base);
        while (mode != Next::quit) mode = play(display, fs::path(base) / "data", mode, smoke);
    } catch (const std::exception& e) {
        std::cerr << "AimVal: " << e.what() << '\n';
        return 1;
    }
}
