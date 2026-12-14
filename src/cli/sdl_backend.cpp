/*
 * fm77-cli - OPTIONAL SDL2 display backend.
 *
 * This file is compiled only when the project is configured with
 * -DWITH_SDL=ON.  The default build has zero SDL/X/Windows dependencies.
 */
#include "osd.h"

#include <SDL2/SDL.h>

namespace fm77cli {

class SDLBackend : public DisplayBackend
{
private:
    SDL_Window* window;
    SDL_Renderer* renderer;
    SDL_Texture* texture;
    bool closing;

public:
    SDLBackend() : window(NULL), renderer(NULL), texture(NULL), closing(false) {}

    bool init(int width, int height) override
    {
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
            fprintf(stderr, "fm77cli: SDL_Init failed: %s\n", SDL_GetError());
            return false;
        }
        window = SDL_CreateWindow("fm77-cli", SDL_WINDOWPOS_CENTERED,
                                  SDL_WINDOWPOS_CENTERED, width, height, 0);
        if (!window) {
            fprintf(stderr, "fm77cli: SDL_CreateWindow failed: %s\n", SDL_GetError());
            return false;
        }
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
        if (!renderer) {
            fprintf(stderr, "fm77cli: SDL_CreateRenderer failed: %s\n", SDL_GetError());
            return false;
        }
        texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB555,
                                    SDL_TEXTUREACCESS_STREAMING, width, height);
        if (!texture) {
            fprintf(stderr, "fm77cli: SDL_CreateTexture failed: %s\n", SDL_GetError());
            return false;
        }
        return true;
    }

    void present(const scrntype_t* pixels, int width, int height) override
    {
        if (!texture || !pixels || width <= 0 || height <= 0) return;
        SDL_UpdateTexture(texture, NULL, pixels, width * (int)sizeof(scrntype_t));
        SDL_RenderClear(renderer);
        SDL_RenderCopy(renderer, texture, NULL, NULL);
        SDL_RenderPresent(renderer);
    }

    void poll_events() override
    {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) closing = true;
            if (ev.type == SDL_KEYDOWN && ev.key.keysym.sym == SDLK_ESCAPE) closing = true;
        }
    }

    bool should_close() const override { return closing; }

    void close() override
    {
        if (texture) { SDL_DestroyTexture(texture); texture = NULL; }
        if (renderer) { SDL_DestroyRenderer(renderer); renderer = NULL; }
        if (window) { SDL_DestroyWindow(window); window = NULL; }
        SDL_Quit();
    }
};

DisplayBackend* create_sdl_backend()
{
    return new SDLBackend();
}

} /* namespace fm77cli */
