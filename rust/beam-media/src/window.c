#include <stdlib.h>
#include <stdint.h>
#include <assert.h>
#include "d3d11.h"
#include <dxgi1_2.h>

#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include "Limelight.h"
#include "overlay.h"

enum {
    BEAM_CLOSE = 1,
    BEAM_REDRAW = 2,
    BEAM_GAMEPAD = 32,
    BEAM_DEVICE_RESET = 128,
    BEAM_DEVICE_FAILED = 1 << 12,
};

typedef struct {
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Texture *texture;
    ID3D11Multithread *context_lock;
    ID3D11Device *lock_device;
    HRESULT device_error;
    SDL_PixelFormat texture_format;
    Uint32 id, wake_event;
    int width, height;
    SDL_Colorspace colorspace;
    bool drawing, watching;
    bool stretch;
    bool gamepad;
    SDL_Gamepad *pads[16];
    SDL_JoystickID pad_ids[16];
    uint32_t pad_buttons[16];
    beam_overlay *overlay;
    bool icon_loaded;
    SDL_Surface *overlay_logo;
    SDL_Texture *preview;
    SDL_Cursor *drawing_cursor;
    SDL_Cursor *pip_cursors[3];
    Uint8 pip_cursor;
    bool drawing_mode;
    SDL_FRect preview_rect;
    Uint8 preview_opacity;
} beam_window;

typedef struct {
    uint32_t kind, code, modifiers, flags;
    float x, y, dx, dy;
    int32_t width, height;
    int32_t desktop_x, desktop_y;
} beam_input_event;

typedef struct {
    beam_input_event input;
    int32_t actions;
    bool flush;
} beam_window_event_data;

static_assert(sizeof(beam_window_event_data) == 56, "Update Rust window event layout");

enum {
    BEAM_KEY = 1,
    BEAM_MOTION,
    BEAM_BUTTON,
    BEAM_WHEEL,
    BEAM_FOCUS_LOST,
    BEAM_FOCUS_GAINED,
    BEAM_POINTER_LEAVE,
};

typedef struct {
    uint32_t id, kind, supported, buttons;
    int16_t axes[6];
    uint16_t caps;
} beam_gamepad;

static_assert(sizeof(beam_gamepad) == 32 && LI_CCAP_RUMBLE == 2 &&
    LI_CCAP_TRIGGER_RUMBLE == 4 && LI_CCAP_RGB_LED == 0x80, "Update Rust gamepad capability layout");

void beam_window_gamepad_feedback(const beam_window *view, uint32_t id, int kind, const uint16_t data[3])
{
    for (int i = 0; i < 16; ++i) {
        SDL_Gamepad *pad = view->pads[i];
        if (!pad || view->pad_ids[i] != id) continue;
        if (kind == 0) SDL_RumbleGamepad(pad, data[0], data[1], 30000);
        else if (kind == 1) SDL_RumbleGamepadTriggers(pad, data[0], data[1], 30000);
        else if (kind == 2) SDL_SetGamepadLED(pad, (Uint8)data[0], (Uint8)data[1], (Uint8)data[2]);
        return;
    }
}

static void close_gamepad(SDL_Gamepad *pad)
{
    SDL_RumbleGamepad(pad, 0, 0, 0);
    SDL_RumbleGamepadTriggers(pad, 0, 0, 0);
    SDL_CloseGamepad(pad);
}

static void add_gamepad(beam_window *view, SDL_JoystickID id)
{
    int available = -1;
    for (int i = 0; i < 16; ++i) {
        if (view->pads[i] && view->pad_ids[i] == id) return;
        if (available < 0 && !view->pads[i]) available = i;
    }
    if (available < 0) return;
    SDL_Gamepad *pad = SDL_OpenGamepad(id);
    if (!pad) return;
    view->pads[available] = pad;
    view->pad_ids[available] = id;
    view->pad_buttons[available] = 0;
    for (int button = 0; button < SDL_GAMEPAD_BUTTON_COUNT && button < 32; ++button) {
        if (SDL_GetGamepadButton(pad, (SDL_GamepadButton)button)) view->pad_buttons[available] |= 1u << button;
    }
}

static void remove_gamepad(beam_window *view, SDL_JoystickID id)
{
    for (int i = 0; i < 16; ++i) {
        if (view->pads[i] && view->pad_ids[i] == id) {
            close_gamepad(view->pads[i]);
            view->pads[i] = NULL;
            return;
        }
    }
}

size_t beam_window_gamepads(const beam_window *view, beam_gamepad *states, size_t capacity)
{
    size_t count = 0;
    for (int i = 0; i < 16 && count < capacity; ++i) {
        SDL_Gamepad *pad = view->pads[i];
        if (!pad || !SDL_GamepadConnected(pad)) continue;
        beam_gamepad state = {0};
        state.id = view->pad_ids[i];
        state.kind = SDL_GetGamepadType(pad);
        state.buttons = view->pad_buttons[i];
        SDL_PropertiesID properties = SDL_GetGamepadProperties(pad);
        if (SDL_GetBooleanProperty(properties, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false)) state.caps |= LI_CCAP_RUMBLE;
        if (SDL_GetBooleanProperty(properties, SDL_PROP_GAMEPAD_CAP_TRIGGER_RUMBLE_BOOLEAN, false)) state.caps |= LI_CCAP_TRIGGER_RUMBLE;
        if (SDL_GetBooleanProperty(properties, SDL_PROP_GAMEPAD_CAP_RGB_LED_BOOLEAN, false)) state.caps |= LI_CCAP_RGB_LED;
        for (int button = 0; button < SDL_GAMEPAD_BUTTON_COUNT && button < 32; ++button) {
            if (SDL_GamepadHasButton(pad, (SDL_GamepadButton)button)) state.supported |= 1u << button;
        }
        for (int axis = 0; axis < 6; ++axis) state.axes[axis] = SDL_GetGamepadAxis(pad, (SDL_GamepadAxis)axis);
        states[count++] = state;
    }
    return count;
}

static bool draw_video(beam_window *view)
{
    if (!view->texture) return true;
    SDL_FRect presentation;
    SDL_ScaleMode current;
    if (SDL_GetRenderLogicalPresentationRect(view->renderer, &presentation) &&
            SDL_GetTextureScaleMode(view->texture, &current)) {
        const SDL_ScaleMode desired = presentation.w == view->width && presentation.h == view->height
            ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR;
        if (desired != current && !SDL_SetTextureScaleMode(view->texture, desired)) return false;
    }
    return SDL_RenderTexture(view->renderer, view->texture, NULL, NULL);
}

static float window_dpi(const beam_window *view)
{
    HWND hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(view->window),
        SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
    UINT dpi = hwnd ? GetDpiForWindow(hwnd) : 0;
    return dpi ? (float)dpi : 96.0f;
}

bool beam_window_overlay_metrics(const beam_window *view, float output[2])
{
    SDL_FRect presentation;
    if (!view->renderer || !view->texture || !SDL_GetRenderLogicalPresentationRect(view->renderer, &presentation) ||
            presentation.w <= 0 || presentation.h <= 0) return false;
    const float factor = 96.0f / window_dpi(view);
    output[0] = presentation.w * factor;
    output[1] = presentation.h * factor;
    return true;
}

uint32_t beam_window_overlay_renders(const beam_window *view)
{
    return beam_overlay_render_count(view->overlay);
}

static int draw(beam_window *view)
{
    if (!view->renderer || view->drawing || (SDL_GetWindowFlags(view->window) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN))) {
        return 0;
    }
    view->drawing = true;
    if (view->context_lock) ID3D11Multithread_Enter(view->context_lock);
    bool drawn = SDL_RenderClear(view->renderer) && draw_video(view);
    if (drawn && view->texture) {
        if (view->preview && view->preview_opacity && view->preview_rect.w > 0) {
            const SDL_FRect rect = view->preview_rect;
            const float radius = SDL_min(rect.h / 4.0f, rect.w / 20.0f);
            const float alpha = view->preview_opacity / 255.0f;
            if (!beam_rounded_rect(view->renderer, view->preview, rect, radius, (SDL_FColor){1, 1, 1, alpha})) {
                SDL_SetTextureAlphaMod(view->preview, view->preview_opacity);
                SDL_RenderTexture(view->renderer, view->preview, NULL, &rect);
                SDL_SetTextureAlphaMod(view->preview, SDL_ALPHA_OPAQUE);
            }
        }
        SDL_FRect plane;
        if (view->overlay && SDL_GetRenderLogicalPresentationRect(view->renderer, &plane)) {
            drawn = beam_overlay_draw(view->overlay, view->renderer, (int)SDL_roundf(plane.w),
                (int)SDL_roundf(plane.h), window_dpi(view), view->overlay_logo);
        }
    }
    drawn = drawn && SDL_RenderPresent(view->renderer);
    if (view->context_lock) ID3D11Multithread_Leave(view->context_lock);
    view->drawing = false;
    return drawn ? 1 : -1;
}

static bool redraw_while_resizing(void *userdata, SDL_Event *event)
{
    // Windows can hold the event loop inside the native resize dialog. Repaint
    // the last texture in that dialog without waiting for the decoder or its lock.
    if (event->type == SDL_EVENT_WINDOW_EXPOSED && event->window.data1 == 1 && SDL_IsMainThread()) {
        beam_window *view = userdata;
        if (event->window.windowID == view->id) draw(view);
    }
    return true;
}

void beam_window_free(beam_window *view)
{
    if (view->watching) SDL_RemoveEventWatch(redraw_while_resizing, view);
    beam_overlay_clear(&view->overlay);
    if (view->overlay_logo) SDL_DestroySurface(view->overlay_logo);
    if (view->preview) SDL_DestroyTexture(view->preview);
    SDL_SetCursor(SDL_GetDefaultCursor());
    if (view->drawing_cursor) {
        SDL_DestroyCursor(view->drawing_cursor);
    }
    for (int i = 0; i < 3; ++i) {
        if (view->pip_cursors[i]) SDL_DestroyCursor(view->pip_cursors[i]);
    }
    for (int i = 0; i < 16; ++i) {
        if (view->pads[i]) close_gamepad(view->pads[i]);
    }
    if (view->context_lock) ID3D11Multithread_Release(view->context_lock);
    if (view->lock_device) ID3D11Device_Release(view->lock_device);
    if (view->renderer) SDL_DestroyRenderer(view->renderer);
    if (view->window) SDL_DestroyWindow(view->window);
    free(view);
}

static void update_cursor(beam_window *view)
{
    SDL_Cursor *cursor = view->drawing_mode ? view->drawing_cursor
        : (view->pip_cursor ? view->pip_cursors[view->pip_cursor - 1] : NULL);
    SDL_SetCursor(cursor ? cursor : SDL_GetDefaultCursor());
}

void beam_window_drawing_cursor(beam_window *view, bool drawing)
{
    if (drawing && !view->drawing_cursor) {
        view->drawing_cursor = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_CROSSHAIR);
    }
    view->drawing_mode = drawing;
    update_cursor(view);
}

void beam_window_pip_cursor(beam_window *view, Uint8 cursor)
{
    if (cursor > 3 || cursor == view->pip_cursor) return;
    if (cursor && !view->pip_cursors[cursor - 1]) {
        static const SDL_SystemCursor icons[] = {
            SDL_SYSTEM_CURSOR_MOVE, SDL_SYSTEM_CURSOR_NWSE_RESIZE, SDL_SYSTEM_CURSOR_NESW_RESIZE,
        };
        view->pip_cursors[cursor - 1] = SDL_CreateSystemCursor(icons[cursor - 1]);
    }
    view->pip_cursor = cursor;
    update_cursor(view);
}

static void fit_initial_window(SDL_Window *window, int width, int height)
{
    HWND hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(window),
        SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
    if (!hwnd) return;
    MONITORINFO monitor = {sizeof(MONITORINFO)};
    RECT outer, client;
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor) ||
            !GetWindowRect(hwnd, &outer) || !GetClientRect(hwnd, &client)) return;

    const int available_width = monitor.rcWork.right - monitor.rcWork.left
        - ((outer.right - outer.left) - (client.right - client.left));
    const int available_height = monitor.rcWork.bottom - monitor.rcWork.top
        - ((outer.bottom - outer.top) - (client.bottom - client.top));
    if (available_width <= 0 || available_height <= 0) return;
    const double scale = SDL_min((double)available_width / width, (double)available_height / height);
    if (scale < 1.0) {
        SDL_SetWindowSize(window, SDL_max(1, (int)SDL_floor(width * scale)),
            SDL_max(1, (int)SDL_floor(height * scale)));
        const SDL_DisplayID display = SDL_GetDisplayForWindow(window);
        if (display) {
            SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED_DISPLAY(display),
                SDL_WINDOWPOS_CENTERED_DISPLAY(display));
        }
    }
}

beam_window *beam_window_create(const char *title, int width, int height, bool gamepad, bool fullscreen)
{
    beam_window *view = calloc(1, sizeof(*view));
    if (!view) {
        SDL_OutOfMemory();
        return NULL;
    }
    SDL_WindowFlags flags = SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (fullscreen) flags |= SDL_WINDOW_FULLSCREEN;
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
    view->window = SDL_CreateWindow(title, width, height, flags);
    if (view->window) {
        if (!fullscreen) fit_initial_window(view->window, width, height);
        view->renderer = SDL_CreateRenderer(view->window, NULL);
    }
    if (!view->renderer) {
        beam_window_free(view);
        return NULL;
    }
    view->id = SDL_GetWindowID(view->window);
    view->wake_event = SDL_RegisterEvents(1);
    if (!view->wake_event || !SDL_SetWindowMinimumSize(view->window, 320, 200) ||
            !SDL_SetRenderDrawColor(view->renderer, 0, 0, 0, SDL_ALPHA_OPAQUE) ||
            !SDL_AddEventWatch(redraw_while_resizing, view)) {
        beam_window_free(view);
        return NULL;
    }
    view->watching = true;
    view->gamepad = gamepad && SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    if (view->gamepad) {
        int count = 0;
        SDL_JoystickID *pads = SDL_GetGamepads(&count);
        for (int i = 0; pads && i < count; ++i) add_gamepad(view, pads[i]);
        SDL_free(pads);
    }
    // The display may fall back to a renderer without a VSync setting.
    SDL_SetRenderVSync(view->renderer, 1);
    return view;
}

static ID3D11Device *renderer_device(const beam_window *view)
{
    return SDL_GetPointerProperty(SDL_GetRendererProperties(view->renderer),
        SDL_PROP_RENDERER_D3D11_DEVICE_POINTER, NULL);
}

void beam_window_geometry(const beam_window *view, uint32_t out[9])
{
    SDL_memset(out, 0, 9 * sizeof(*out));
    HWND hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(view->window),
        SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
    RECT client;
    if (hwnd && GetClientRect(hwnd, &client) && client.right > client.left && client.bottom > client.top) {
        out[0] = (uint32_t)(client.right - client.left);
        out[1] = (uint32_t)(client.bottom - client.top);
    }
    if (hwnd) out[2] = GetDpiForWindow(hwnd);
    if (!view->renderer) return;
    SDL_FRect presentation;
    if (view->texture && SDL_GetRenderLogicalPresentationRect(view->renderer, &presentation)) {
        out[7] = (uint32_t)SDL_roundf(presentation.w);
        out[8] = (uint32_t)SDL_roundf(presentation.h);
    }

    // SDL owns the swap chain and calls ResizeBuffers on physical pixel-size
    // events. Query the actual buffers here without retaining a reference.
    IDXGISwapChain1 *swapchain = SDL_GetPointerProperty(SDL_GetRendererProperties(view->renderer),
        SDL_PROP_RENDERER_D3D11_SWAPCHAIN_POINTER, NULL);
    DXGI_SWAP_CHAIN_DESC1 desc;
    if (swapchain && SUCCEEDED(IDXGISwapChain1_GetDesc1(swapchain, &desc))) {
        out[3] = desc.Width;
        out[4] = desc.Height;
    }
    ID3D11Device *device = renderer_device(view);
    if (device) {
        ID3D11DeviceContext *context;
        ID3D11Device_GetImmediateContext(device, &context);
        if (context) {
            D3D11_VIEWPORT viewport = {0};
            UINT count = 1;
            ID3D11DeviceContext_RSGetViewports(context, &count, &viewport);
            if (count && viewport.Width > 0 && viewport.Height > 0) {
                out[5] = (uint32_t)viewport.Width;
                out[6] = (uint32_t)viewport.Height;
            }
            ID3D11DeviceContext_Release(context);
        }
    }
}

static bool restore_renderer(beam_window *view, HRESULT reason)
{
    view->device_error = reason;
    view->drawing = true;
    ID3D11Multithread *lock = view->context_lock;
    if (lock) ID3D11Multithread_Enter(lock);
    beam_overlay_clear(&view->overlay);
    if (view->preview) SDL_DestroyTexture(view->preview);
    if (view->texture) SDL_DestroyTexture(view->texture);
    view->preview = NULL;
    view->texture = NULL;
    view->texture_format = SDL_PIXELFORMAT_UNKNOWN;
    if (view->renderer) SDL_DestroyRenderer(view->renderer);
    view->renderer = NULL;
    if (lock) {
        ID3D11Multithread_Leave(lock);
        ID3D11Multithread_Release(lock);
    }
    if (view->lock_device) ID3D11Device_Release(view->lock_device);
    view->context_lock = NULL;
    view->lock_device = NULL;
    view->renderer = SDL_CreateRenderer(view->window, "direct3d11");
    if (!view->renderer) view->renderer = SDL_CreateRenderer(view->window, "software");
    view->drawing = false;
    if (!view->renderer) return false;
    SDL_SetRenderDrawColor(view->renderer, 0, 0, 0, SDL_ALPHA_OPAQUE);
    SDL_SetRenderVSync(view->renderer, 1);
    return true;
}

int32_t beam_window_device_error(const beam_window *view)
{
    return (int32_t)view->device_error;
}

static int failed_draw(beam_window *view, int otherwise)
{
    ID3D11Device *device = renderer_device(view);
    const HRESULT reason = device ? ID3D11Device_GetDeviceRemovedReason(device) : S_OK;
    if (FAILED(reason)) {
        return restore_renderer(view, reason) ? -3 : -1;
    }
    return otherwise;
}

extern bool beam_decoder_enable_d3d11(void *decoder, ID3D11Device *device, ID3D11Multithread *lock);

bool beam_window_enable_d3d11(beam_window *view, void *decoder)
{
    ID3D11Device *device = renderer_device(view);
    ID3D11Multithread *lock = beam_d3d11_lock(device);
    if (!lock) return false;
    ID3D11Multithread_SetMultithreadProtected(lock, TRUE);
    if (!beam_decoder_enable_d3d11(decoder, device, lock)) {
        ID3D11Multithread_Release(lock);
        return false;
    }
    ID3D11Device_AddRef(device);
    view->context_lock = lock;
    view->lock_device = device;
    return true;
}

const char *beam_window_renderer(const beam_window *view)
{
    return view->renderer ? SDL_GetRendererName(view->renderer) : NULL;
}

bool beam_window_show(beam_window *view)
{
    return SDL_ShowWindow(view->window);
}

bool beam_window_drop_area(beam_window *view, int32_t x, int32_t y, int32_t out[6])
{
    const SDL_Point point = {x, y};
    const SDL_DisplayID display = SDL_GetDisplayForPoint(&point);
    SDL_Rect area;
    int width, height;
    if (!display || !SDL_GetDisplayUsableBounds(display, &area) ||
            !SDL_GetWindowSize(view->window, &width, &height)) return false;
    out[0] = area.x;
    out[1] = area.y;
    out[2] = area.w;
    out[3] = area.h;
    out[4] = width;
    out[5] = height;
    return true;
}

void beam_window_place(beam_window *view, int32_t x, int32_t y, int32_t width, int32_t height)
{
    int current_width, current_height;
    if (SDL_GetWindowSize(view->window, &current_width, &current_height) &&
            (current_width != width || current_height != height)) {
        SDL_SetWindowSize(view->window, width, height);
    }
    SDL_SetWindowPosition(view->window, x, y);
}

bool beam_window_focused(const beam_window *view)
{
    return (SDL_GetWindowFlags(view->window) & SDL_WINDOW_INPUT_FOCUS) != 0;
}

bool beam_window_minimized(const beam_window *view)
{
    return (SDL_GetWindowFlags(view->window) & SDL_WINDOW_MINIMIZED) != 0;
}

// SDL's Windows backend owns WH_KEYBOARD_LL and updates ClipCursor on move/DPI changes.
void beam_window_grab(beam_window *view, bool keyboard, bool mouse)
{
    SDL_SetHint(SDL_HINT_ALLOW_ALT_TAB_WHILE_GRABBED, "0");
    SDL_SetHint(SDL_HINT_WINDOWS_CLOSE_ON_ALT_F4, keyboard ? "0" : "1");
    SDL_SetWindowKeyboardGrab(view->window, keyboard);
    SDL_SetWindowMouseGrab(view->window, mouse);
}

bool beam_window_relative_mouse(beam_window *view, bool capture)
{
    return SDL_SetWindowRelativeMouseMode(view->window, capture);
}

void beam_window_drawing_position(beam_window *view, beam_input_event *input)
{
    if (input->width < 2 || input->height < 2) return;
    if (input->x < 0 || input->x >= input->width || input->y < 0 || input->y >= input->height) {
        input->x = (input->width - 1) / 2.0f;
        input->y = (input->height - 1) / 2.0f;
    }
    float x, y;
    if (SDL_RenderCoordinatesToWindow(view->renderer, input->x, input->y, &x, &y)) {
        // Keep the first point and the restored cursor at the same position.
        SDL_WarpMouseInWindow(view->window, x, y);
    }
}

void beam_window_title(beam_window *view, const char *title)
{
    SDL_SetWindowTitle(view->window, title);
}

void beam_window_overlay(beam_window *view, const beam_overlay_item *items, size_t count,
    const beam_overlay_ink *ink, size_t ink_count, const uint8_t *logo, size_t logo_bytes)
{
    if (!view->icon_loaded) {
        view->icon_loaded = true;
        SDL_IOStream *io = SDL_IOFromConstMem(logo, logo_bytes);
        SDL_Surface *surface = io ? SDL_LoadPNG_IO(io, true) : NULL;
        if (surface) {
            SDL_SetWindowIcon(view->window, surface);
            view->overlay_logo = SDL_ConvertSurface(surface, SDL_PIXELFORMAT_BGRA32);
            if (view->overlay_logo && !SDL_PremultiplySurfaceAlpha(view->overlay_logo, false)) {
                SDL_DestroySurface(view->overlay_logo);
                view->overlay_logo = NULL;
            }
            SDL_DestroySurface(surface);
        }
    }
    beam_overlay_update(&view->overlay, items, count, ink, ink_count);
}

bool beam_window_preview(beam_window *view, const uint8_t *frame, int width, int height)
{
    if (!frame) {
        if (view->preview) SDL_DestroyTexture(view->preview);
        view->preview = NULL;
        return true;
    }
    if (!view->preview) {
        view->preview = SDL_CreateTexture(view->renderer, SDL_PIXELFORMAT_IYUV, SDL_TEXTUREACCESS_STREAMING, width, height);
        if (!view->preview) return false;
        SDL_SetTextureBlendMode(view->preview, SDL_BLENDMODE_BLEND);
    }
    const size_t y = (size_t)width * height;
    return SDL_UpdateYUVTexture(view->preview, NULL, frame, width, frame + y, width / 2, frame + y + y / 4, width / 2);
}

void beam_window_preview_rect(beam_window *view, float x, float y, float w, float h, uint8_t opacity)
{
    view->preview_rect = (SDL_FRect){x, y, w, h};
    view->preview_opacity = opacity;
}

bool beam_window_fullscreen(beam_window *view)
{
    const bool fullscreen = (SDL_GetWindowFlags(view->window) & SDL_WINDOW_FULLSCREEN) != 0;
    return SDL_SetWindowFullscreen(view->window, !fullscreen);
}

bool beam_window_is_fullscreen(const beam_window *view)
{
    return (SDL_GetWindowFlags(view->window) & SDL_WINDOW_FULLSCREEN) != 0;
}

bool beam_window_stretch(beam_window *view, bool stretch)
{
    if (view->texture && !SDL_SetRenderLogicalPresentation(view->renderer, view->width, view->height,
            stretch ? SDL_LOGICAL_PRESENTATION_STRETCH : SDL_LOGICAL_PRESENTATION_LETTERBOX)) {
        return false;
    }
    view->stretch = stretch;
    return true;
}

Uint32 beam_window_wake_event(const beam_window *view)
{
    return view->wake_event;
}

void beam_window_wake(Uint32 type)
{
    SDL_Event event = {0};
    event.type = type;
    SDL_PushEvent(&event);
}

static void pointer_location(beam_window *view, beam_input_event *event, float x, float y)
{
    if (event->kind == BEAM_BUTTON && !event->flags) {
        int width, height;
        if (SDL_GetWindowSize(view->window, &width, &height) && (x < 0 || x >= width || y < 0 || y >= height)) {
            event->flags = 4;
            int left, top;
            if (SDL_GetWindowPosition(view->window, &left, &top)) {
                event->flags |= 8;
                event->desktop_x = left + (int)SDL_roundf(x);
                event->desktop_y = top + (int)SDL_roundf(y);
            }
        }
    }
    if (view->texture && SDL_RenderCoordinatesFromWindow(view->renderer, x, y, &event->x, &event->y)) {
        event->width = view->width;
        event->height = view->height;
    }
}

static uint32_t input_modifiers(SDL_Keymod keys)
{
    return (keys & SDL_KMOD_SHIFT ? MODIFIER_SHIFT : 0)
        | (keys & SDL_KMOD_CTRL ? MODIFIER_CTRL : 0)
        | (keys & SDL_KMOD_ALT ? MODIFIER_ALT : 0)
        | (keys & SDL_KMOD_GUI ? MODIFIER_META : 0);
}

bool beam_window_event(beam_window *view, int timeout_ms, beam_window_event_data *output)
{
    SDL_Event event;
    const bool ready = timeout_ms == 0
        ? SDL_PollEvent(&event)
        : SDL_WaitEventTimeout(&event, timeout_ms);
    if (!ready) return false;

    beam_input_event input = {0};
    int actions = 0;
    output->flush = false;
    switch (event.type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        actions |= BEAM_CLOSE;
        break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        if (event.key.windowID != view->id) break;
        input.kind = BEAM_KEY;
        input.code = event.key.scancode;
        input.flags = (event.key.down ? 1 : 0) | (event.key.repeat ? 2 : 0);
        input.modifiers = input_modifiers(event.key.mod);
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (event.motion.windowID != view->id || event.motion.which == SDL_TOUCH_MOUSEID) break;
        input.kind = BEAM_MOTION;
        input.dx = event.motion.xrel;
        input.dy = event.motion.yrel;
        pointer_location(view, &input, event.motion.x, event.motion.y);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (event.button.windowID != view->id || event.button.which == SDL_TOUCH_MOUSEID) break;
        input.kind = BEAM_BUTTON;
        input.code = event.button.button;
        input.flags = event.button.down ? 1 : 0;
        pointer_location(view, &input, event.button.x, event.button.y);
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (event.wheel.windowID != view->id || event.wheel.which == SDL_TOUCH_MOUSEID) break;
        input.kind = BEAM_WHEEL;
        pointer_location(view, &input, event.wheel.mouse_x, event.wheel.mouse_y);
        const float direction = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
        input.dx = direction * event.wheel.x;
        input.dy = direction * event.wheel.y;
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    case SDL_EVENT_WINDOW_MINIMIZED:
    case SDL_EVENT_WINDOW_HIDDEN:
        if (event.window.windowID == view->id) {
            beam_window_grab(view, false, false);
            SDL_SetWindowRelativeMouseMode(view->window, false);
            output->flush = true;
            input.kind = BEAM_FOCUS_LOST;
            actions |= BEAM_GAMEPAD;
        }
        break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        if (event.window.windowID == view->id) {
            input.kind = BEAM_FOCUS_GAINED;
            input.modifiers = input_modifiers(SDL_GetModState());
            actions |= BEAM_GAMEPAD;
        }
        break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        if (event.window.windowID == view->id) input.kind = BEAM_POINTER_LEAVE;
        break;
    case SDL_EVENT_RENDER_DEVICE_RESET:
        view->device_error = DXGI_ERROR_DEVICE_RESET;
        beam_overlay_clear(&view->overlay);
        beam_window_preview(view, NULL, 0, 0);
        SDL_DestroyTexture(view->texture);
        view->texture = NULL;
        actions |= BEAM_REDRAW | BEAM_DEVICE_RESET;
        break;
    case SDL_EVENT_RENDER_DEVICE_LOST:
    {
        ID3D11Device *device = renderer_device(view);
        const HRESULT reason = device ? ID3D11Device_GetDeviceRemovedReason(device) : E_FAIL;
        actions |= restore_renderer(view, FAILED(reason) ? reason : E_FAIL)
            ? BEAM_REDRAW | BEAM_DEVICE_RESET : BEAM_DEVICE_FAILED;
        break;
    }
    case SDL_EVENT_GAMEPAD_ADDED:
        if (view->gamepad) add_gamepad(view, event.gdevice.which);
        actions |= BEAM_GAMEPAD;
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        remove_gamepad(view, event.gdevice.which);
        actions |= BEAM_GAMEPAD;
        break;
    case SDL_EVENT_GAMEPAD_REMAPPED:
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        actions |= BEAM_GAMEPAD;
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (event.gbutton.button < 32) {
            for (int i = 0; i < 16; ++i) {
                if (view->pads[i] && view->pad_ids[i] == event.gbutton.which) {
                    const uint32_t button = 1u << event.gbutton.button;
                    if (event.gbutton.down) view->pad_buttons[i] |= button;
                    else view->pad_buttons[i] &= ~button;
                    // Flush each press and release before reading the next event.
                    actions |= BEAM_GAMEPAD;
                    output->flush = true;
                    break;
                }
            }
        }
        break;
    case SDL_EVENT_WINDOW_EXPOSED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
        actions |= BEAM_REDRAW;
        break;
    default:
        break;
    }
    output->input = input;
    output->actions = actions;
    return true;
}

static bool ensure_texture(beam_window *view, const AVFrame *frame, SDL_PixelFormat format)
{
    const bool hd = frame->colorspace == AVCOL_SPC_BT709 ||
        (frame->colorspace == AVCOL_SPC_UNSPECIFIED && frame->height >= 720);
    const bool full = frame->color_range == AVCOL_RANGE_JPEG || frame->format == AV_PIX_FMT_YUVJ420P;
    const SDL_Colorspace colorspace = hd
        ? (full ? SDL_COLORSPACE_BT709_FULL : SDL_COLORSPACE_BT709_LIMITED)
        : (full ? SDL_COLORSPACE_BT601_FULL : SDL_COLORSPACE_BT601_LIMITED);
    if (view->texture && view->width == frame->width && view->height == frame->height &&
            view->colorspace == colorspace && view->texture_format == format) {
        return true;
    }
    SDL_PropertiesID props = SDL_CreateProperties();
    if (!props) return false;
    const bool configured = SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, frame->width) &&
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, frame->height) &&
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, format) &&
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER,
            format == SDL_PIXELFORMAT_NV12 ? SDL_TEXTUREACCESS_STATIC : SDL_TEXTUREACCESS_STREAMING) &&
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER, colorspace);
    SDL_Texture *texture = configured ? SDL_CreateTextureWithProperties(view->renderer, props) : NULL;
    SDL_DestroyProperties(props);
    if (!texture) return false;
    if (!SDL_SetRenderLogicalPresentation(view->renderer, frame->width, frame->height,
            view->stretch ? SDL_LOGICAL_PRESENTATION_STRETCH : SDL_LOGICAL_PRESENTATION_LETTERBOX)) {
        SDL_DestroyTexture(texture);
        return false;
    }
    SDL_DestroyTexture(view->texture);
    view->texture = texture;
    view->width = frame->width;
    view->height = frame->height;
    view->colorspace = colorspace;
    view->texture_format = format;
    return true;
}

static bool copy_d3d11_frame(beam_window *view, const AVFrame *frame)
{
    if (!view->context_lock || !frame->hw_frames_ctx || !frame->data[0]) return false;
    const AVHWFramesContext *frames = (const AVHWFramesContext *)frame->hw_frames_ctx->data;
    if (!frames || !frames->device_ctx || !frames->device_ctx->hwctx) return false;
    const AVD3D11VADeviceContext *d3d = frames->device_ctx->hwctx;
    // Beam negotiates 8-bit formats. P010 requires a separate Main10 and
    // HDR/transfer-function contract and must never be treated as NV12.
    if (frames->sw_format != AV_PIX_FMT_NV12 || d3d->device != renderer_device(view) ||
        frame->width <= 0 || frame->height <= 0 || (frame->width | frame->height) & 1 ||
        frame->crop_left || frame->crop_top) return false;
    if (!ensure_texture(view, frame, SDL_PIXELFORMAT_NV12)) return false;
    ID3D11Texture2D *source = (ID3D11Texture2D *)frame->data[0];
    ID3D11Texture2D *target = SDL_GetPointerProperty(SDL_GetTextureProperties(view->texture),
        SDL_PROP_TEXTURE_D3D11_TEXTURE_POINTER, NULL);
    if (!target) return false;
    D3D11_TEXTURE2D_DESC src, dst;
    ID3D11Texture2D_GetDesc(source, &src);
    ID3D11Texture2D_GetDesc(target, &dst);
    const uintptr_t slice = (uintptr_t)frame->data[1];
    if (src.Format != DXGI_FORMAT_NV12 || dst.Format != src.Format || slice >= src.ArraySize ||
        dst.Width != (UINT)frame->width || dst.Height != (UINT)frame->height ||
        dst.Width > src.Width || dst.Height > src.Height) return false;
    const D3D11_BOX region = {0, 0, 0, dst.Width, dst.Height, 1};
    ID3D11Multithread_Enter(view->context_lock);
    ID3D11DeviceContext_CopySubresourceRegion(d3d->device_context, (ID3D11Resource *)target, 0,
        0, 0, 0, (ID3D11Resource *)source, (UINT)slice * src.MipLevels, &region);
    ID3D11Multithread_Leave(view->context_lock);
    return true;
}

int beam_window_draw(beam_window *view, const AVFrame *frame)
{
    if (!view->renderer) return -1;
    if (!frame) {
        const int result = draw(view);
        return result < 0 ? failed_draw(view, result) : result;
    }
    if (SDL_GetWindowFlags(view->window) & SDL_WINDOW_MINIMIZED) return 0;
    if (frame->format == AV_PIX_FMT_D3D11) {
        // Request software decode in the same stream if the GPU path cannot present.
        if (!copy_d3d11_frame(view, frame)) return failed_draw(view, -2);
        const int result = draw(view);
        return result < 0 ? failed_draw(view, -2) : result;
    }
    if ((frame->format != AV_PIX_FMT_YUV420P && frame->format != AV_PIX_FMT_YUVJ420P) ||
            frame->width <= 0 || frame->width > 16384 || frame->height <= 0 || frame->height > 16384 ||
            !frame->data[0] || !frame->data[1] || !frame->data[2] ||
            frame->linesize[0] < frame->width ||
            frame->linesize[1] < (frame->width + 1) / 2 || frame->linesize[2] < (frame->width + 1) / 2) {
        SDL_SetError("invalid decoded video frame (%d, %d x %d)", frame->format, frame->width, frame->height);
        // A bad frame is discarded. The next frame can carry a usable format.
        return -4;
    }
    if (!ensure_texture(view, frame, SDL_PIXELFORMAT_IYUV) || !SDL_UpdateYUVTexture(view->texture, NULL,
            frame->data[0], frame->linesize[0], frame->data[1], frame->linesize[1],
            frame->data[2], frame->linesize[2])) {
        return failed_draw(view, -1);
    }
    const int result = draw(view);
    return result < 0 ? failed_draw(view, result) : result;
}
